/* SPDX-License-Identifier: MIT */
#include "aster_idf_ui.h"
#include "aster_idf_runtime.h"
#include "graphics.h"
#include "aster_platform.h"
#include "aster_device.h"
#include "aster_power.h"
#include "ui_lvgl.h"
#include "ui_font.h"
#include "font_sd.h"
#include "launcher.h"
#include "qpanel.h"
#include "install_progress_view.h"
#include "wifi_settings.h"
#include "aster_deploy.h"
#include "aster_deploy_ui.h"
#include "gesture.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "flux_draw.h"
#ifndef ASTER_IDF_HOST_TEST
#include "ppa_fill.h"
#include "render_workers.h"
#include "screenshot.h"
#include "aster_touch_cal_ui.h"
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static lv_display_t *display;
static lv_indev_t *pointer;
static uint32_t pointer_x, pointer_y;
static bool pressed, app_active;
static bool redraw_after_error;
static int (*launch_callback)(const char *);
/* The consumer is the idle UI worker. A negative mailbox value closes the
 * queue atomically while that worker belongs to an app or its installer. */
enum { PERF_APP_BUSY = -1 };
static atomic_int perf_request;

static struct {
    uint64_t since, render_start, last_frame, render_us, flush_us, bytes, pump_us;
    uint32_t frames, flushes, max_render_us, max_pump_us, interval[256];
    uint32_t steps, step_us;
    aster_font_sd_stats_t fonts;
} perf;

static uint64_t bench_warm, bench_end, bench_step;

static void perf_reset(void)
{
    aster_idf_graphics_perf_reset();
    memset(&perf, 0, sizeof(perf));
    aster_font_sd_stats(&perf.fonts);
    perf.since = esp_timer_get_time();
    aster_flux_draw_time_reset();
#ifndef ASTER_IDF_HOST_TEST
    aster_idf_ppa_fill_reset();
    aster_idf_render_workers_reset();
#endif
}

static void perf_print(void)
{
    uint32_t bakes, hits, cached;
    aster_launcher_art_stats(&bakes, &hits, &cached);
    uint64_t elapsed = esp_timer_get_time() - perf.since;
    unsigned p95 = 0, total = 0, goal = perf.frames > 1 ? (perf.frames - 1) * 95 / 100 : 0;
    for (unsigned i = 0; i < 256; i++) {
        total += perf.interval[i];
        if (total >= goal) {
            p95 = i;
            break;
        }
    }
    printf(
        "UI PERF frames=%lu elapsed_ms=%llu fps_x10=%llu render_avg_us=%llu render_max_us=%lu "
        "interval_p95_ms=%u flush_us=%llu flushes=%lu bytes=%llu pump_us=%llu pump_max_us=%lu ribbon_us=%lu\n",
        (unsigned long)perf.frames, (unsigned long long)(elapsed / 1000),
        (unsigned long long)(elapsed ? (uint64_t)perf.frames * 10000000 / elapsed : 0),
        (unsigned long long)(perf.frames ? perf.render_us / perf.frames : 0),
        (unsigned long)perf.max_render_us, p95, (unsigned long long)perf.flush_us,
        (unsigned long)perf.flushes, (unsigned long long)perf.bytes,
        (unsigned long long)perf.pump_us, (unsigned long)perf.max_pump_us,
        (unsigned long)aster_flux_draw_time_reset());
    aster_idf_graphics_perf_report();
    printf("UI ART bakes=%lu hits=%lu inactive_bytes=%lu\n", (unsigned long)bakes,
           (unsigned long)hits, (unsigned long)cached);
    aster_font_sd_stats_t fonts;
    aster_font_sd_stats(&fonts);
    printf("UI FONT misses=%lu evictions=%lu load_us=%lu warm_us=%lu steps=%lu step_us=%lu\n",
           (unsigned long)(fonts.misses - perf.fonts.misses),
           (unsigned long)(fonts.evictions - perf.fonts.evictions),
           (unsigned long)(fonts.load_us - perf.fonts.load_us),
           (unsigned long)(fonts.warm_us - perf.fonts.warm_us),
           (unsigned long)perf.steps, (unsigned long)perf.step_us);
    aster_launcher_slider_stats_t slider;
    aster_launcher_slider_stats(&slider);
    printf(
        "UI SLIDER presses=%lu releases=%lu changes=%lu value=%ld saves=%lu set_max_us=%lu save_max_ms=%lu\n",
        (unsigned long)slider.presses, (unsigned long)slider.releases,
        (unsigned long)slider.changes, (long)slider.value, (unsigned long)slider.saves,
        (unsigned long)slider.max_set_us, (unsigned long)slider.max_save_ms);
#ifndef ASTER_IDF_HOST_TEST
    aster_idf_ppa_fill_report();
    aster_idf_render_workers_report();
#endif
}

static void perf_event(lv_event_t *event)
{
    uint64_t now = esp_timer_get_time();
    if (lv_event_get_code(event) == LV_EVENT_RENDER_START) {
        perf.render_start = now;
        if (perf.last_frame) {
            unsigned ms = (now - perf.last_frame) / 1000;
            perf.interval[ms < 255 ? ms : 255]++;
        }
        perf.last_frame = now;
    } else {
        uint32_t us = (uint32_t)(now - perf.render_start);
        perf.frames++;
        perf.render_us += us;
        if (us > perf.max_render_us)
            perf.max_render_us = us;
    }
}

int aster_idf_ui_command(int argc, char **argv)
{
#ifndef ASTER_IDF_HOST_TEST
    if ((argc == 3 || argc == 4) && !strcmp(argv[2], "screenshot"))
        return aster_idf_screenshot_command(argc == 4 ? argv[3] : NULL);
    if (argc == 3 && !strcmp(argv[2], "touch-calibrate")) {
        if (aster_idf_is_running())
            return ASTER_EBUSY;
        if (!aster_device_input_touch_available())
            return ASTER_ENOTSUP;
        aster_touch_cal_ui_request();
        return ASTER_OK;
    }
#endif
    int request;
    if (argc == 4 && !strcmp(argv[2], "volume")) {
        char *end = NULL;
        long value = strtol(argv[3], &end, 10);
        if (*end || value < 0 || value > 100)
            return ASTER_EINVAL;
        request = 1000 + (int)value;
    } else if (argc == 3 && !strcmp(argv[2], "perf"))
        request = 1;
    else if (argc == 3 && !strcmp(argv[2], "power-status"))
        request = 2;
    else if ((argc == 3 || argc == 4) && !strcmp(argv[2], "bench")) {
        char *end = NULL;
        long seconds = argc == 4 ? strtol(argv[3], &end, 10) : 8;
        if (seconds < 2 || seconds > 20 || (end && *end))
            return ASTER_EINVAL;
        request = 100 + (int)seconds;
    } else
        return ASTER_EINVAL;
    int empty = 0;
    return atomic_compare_exchange_strong(&perf_request, &empty, request) ? 0 : ASTER_EBUSY;
}

static void perf_tick(bool deploying)
{
    uint64_t now = esp_timer_get_time();
    int request = atomic_exchange(&perf_request, 0);
    if (deploying && bench_end) {
        bench_end = bench_warm = 0;
        puts("UI BENCH interrupted by deployment");
    }
    if (request == 1)
        perf_print();
    else if (request == 2) {
        aster_power_caps_t caps = {0};
        aster_power_battery_t battery = {0};
        int c = aster_power_caps(&caps), b = aster_power_battery(&battery);
        const aster_power_ops_t *ops = aster_power_ops();
        printf(
            "POWER adapter=%s caps_status=%d modes=%lu screen_wake=%lu battery_status=%d flags=%lu percent=%lu keys=%d\n",
            ops ? ops->name : "none", c, (unsigned long)caps.modes, (unsigned long)caps.screen_wake,
            b, (unsigned long)battery.flags, (unsigned long)battery.percent, caps.keys);
    } else if (request >= 1000 && request <= 1100) {
        uint64_t start = esp_timer_get_time();
        int result = aster_device_audio_set_volume(request - 1000);
        printf("UI VOLUME percent=%d result=%d elapsed_us=%llu\n", request - 1000, result,
               (unsigned long long)(esp_timer_get_time() - start));
    } else if (request > 100) {
        if (deploying) {
            puts("UI BENCH busy: close the deployment result first");
            return;
        }
        if (app_active) {
            puts("UI BENCH busy: stop the application first");
            return;
        }
        aster_launcher_show_page(0);
        bench_step = now;
        bench_warm = now + 2000000;
        bench_end = bench_warm + (request - 100) * 1000000ULL;
        printf("UI BENCH warmup=2s measurement=%ds\n", request - 100);
    }
    if (!bench_end)
        return;
    if (now >= bench_end) {
        bench_end = 0;
        perf_print();
        puts("UI BENCH done");
        return;
    }
    if (bench_warm && now >= bench_warm) {
        bench_warm = 0;
        perf_reset();
    }
    if (now >= bench_step) {
        uint64_t start = esp_timer_get_time();
        aster_launcher_step_page(1);
        perf.steps++;
        perf.step_us += (uint32_t)(esp_timer_get_time() - start);
        bench_step = now + 180000;
    }
}

static uint32_t tick(void)
{
    return esp_timer_get_time() / 1000;
}

static bool ui_visible(void)
{
    /* During teardown the guest is still frozen but the sheet has already
     * been deleted. Do not publish its cleared background before restore. */
    return !app_active || (aster_qpanel_app_holds_glass() && aster_qpanel_is_open());
}

static void flush(lv_display_t *d, const lv_area_t *area, uint8_t *pixels)
{
    if (ui_visible()) {
        uint32_t w = area->x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
        uint64_t start = esp_timer_get_time();
        if (aster_idf_present_ui(pixels, area->x1, area->y1, w, h, lv_display_flush_is_last(d)))
            redraw_after_error = true;
        perf.flush_us += esp_timer_get_time() - start;
        perf.flushes++;
        perf.bytes += (uint64_t)w * h * 2;
    }
    lv_display_flush_ready(d);
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *out)
{
    (void)indev;
    out->point.x = pointer_x;
    out->point.y = pointer_y;
    out->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

int aster_ui_lvgl_init(void)
{
    if (display)
        return 0;
    extern void aster_idf_render_init(void);
    aster_idf_render_init();
    aster_display_info_t info;
    if (aster_plat_display_get_info(0, &info))
        return ASTER_ENODEV;
    /* Keep a fixed full-screen stride while drawing only damaged areas.
     * Cache-aligned rows permit PPA and independent SMP rows even for narrow
     * damage rectangles. Flush remains synchronous with one owned buffer. */
    size_t bytes = ((size_t)info.width * info.height * 2 + 63) & ~(size_t)63;
    void *a = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a)
        return ASTER_ENOMEM;
    display = lv_display_create(info.width, info.height);
    if (!display) {
        free(a);
        return ASTER_ENOMEM;
    }
    lv_tick_set_cb(tick);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, a, NULL, bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush);
    perf_reset();
    lv_display_add_event_cb(display, perf_event, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(display, perf_event, LV_EVENT_RENDER_READY, NULL);
#ifndef ASTER_IDF_HOST_TEST
    (void)aster_idf_ppa_fill_init();
#endif
    pointer = lv_indev_create();
    if (!pointer) {
        lv_display_delete(display);
        display = NULL;
        free(a);
        return ASTER_ENOMEM;
    }
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, read_pointer);
    aster_font_sd_init();
    return 0;
}

void aster_ui_lvgl_pointer(uint32_t x, uint32_t y, int down)
{
    pointer_x = x;
    pointer_y = y;
    pressed = down != 0;
}

void aster_ui_lvgl_pump(void)
{
    if (!display)
        return;
    if (redraw_after_error) {
        redraw_after_error = false;
        if (ui_visible())
            lv_obj_invalidate(lv_display_get_screen_active(display));
    }
    lv_timer_handler();
}

void aster_ui_lvgl_request_frame(void)
{
    if (display)
        lv_timer_ready(lv_display_get_refr_timer(display));
}

lv_obj_t *aster_ui_lvgl_screen(void)
{
    return display ? lv_screen_active() : NULL;
}

uint32_t aster_ui_lvgl_width(void)
{
    return display ? lv_display_get_horizontal_resolution(display) : 0;
}

uint32_t aster_ui_lvgl_height(void)
{
    return display ? lv_display_get_vertical_resolution(display) : 0;
}

uint32_t aster_ui_lvgl_layout_width(void)
{
    return aster_ui_lvgl_width();
}

uint32_t aster_ui_lvgl_layout_height(void)
{
    return aster_ui_lvgl_height();
}

void aster_ui_lvgl_resync_window(void)
{
}

lv_indev_t *aster_ui_lvgl_indev(void)
{
    return pointer;
}

int aster_runtime_launch_async(const char *id)
{
    return launch_callback ? launch_callback(id) : ASTER_ESTATE;
}

static struct {
    uint32_t primary_slot;
    bool suppress_multi, suppress_gesture;
} app_touch = {.primary_slot = UINT32_MAX};

static void reset_app_touch(void)
{
    app_touch.primary_slot = UINT32_MAX;
    app_touch.suppress_multi = false;
    app_touch.suppress_gesture = false;
    aster_gesture_reset();
}

static void release_app_pointer(const aster_event_t *event)
{
    lv_indev_wait_release(pointer);
    aster_ui_lvgl_pointer(event->u.touch.x, event->u.touch.y, false);
    lv_indev_read(pointer);
}

static bool touch(void *value)
{
    aster_event_t *event = value;
    bool down = event->u.touch.action != ASTER_TOUCH_UP;
    uint32_t mask = aster_idf_touch_mask();
    const bool power_consumed = aster_launcher_power_touch(mask != 0);
    if (app_touch.suppress_gesture) {
        if (!mask)
            reset_app_touch();
        return true;
    }
    if (power_consumed)
        return true;
    bool open = aster_qpanel_is_open();
    if ((mask & (mask - 1)) && !app_touch.suppress_multi) {
        app_touch.suppress_multi = true;
        app_touch.primary_slot = UINT32_MAX;
        aster_gesture_reset();
        if (open)
            release_app_pointer(event);
    }
    if (app_touch.suppress_multi) {
        if (!mask)
            app_touch.suppress_multi = false;
        return open;
    }
    if (event->u.touch.action == ASTER_TOUCH_DOWN &&
        (app_touch.primary_slot == UINT32_MAX || !(mask & (1u << app_touch.primary_slot))))
        app_touch.primary_slot = event->u.touch.slot;
    if (app_touch.primary_slot != event->u.touch.slot)
        return open;
    if (!down)
        app_touch.primary_slot = UINT32_MAX;
    aster_gest_t gesture = aster_gesture_feed(event->u.touch.x, event->u.touch.y, down,
                                              aster_qpanel_allow(false), aster_ui_lvgl_height());
    if (gesture != ASTER_GEST_NONE) {
        /* A gesture takes the entire contact. The newly opened sheet must
         * never see its MOVE as a press or its UP as a tap on the backdrop. */
        app_touch.suppress_gesture = true;
        release_app_pointer(event);
        if (gesture == ASTER_GEST_PANEL_UP)
            aster_qpanel_request_exit("应用");
        else
            aster_qpanel_on_gesture(gesture, ASTER_QPANEL_OVER_APP);
        return true;
    }
    if (open) {
        aster_ui_lvgl_pointer(event->u.touch.x, event->u.touch.y, down);
        return true;
    }
    return false;
}

#ifdef ASTER_IDF_HOST_TEST
bool aster_idf_ui_test_touch(aster_event_t *event)
{
    return touch(event);
}
#endif

static void app_tick(void)
{
    aster_ui_fonts_advance();
    aster_qpanel_tick();
    aster_idf_retry_restore();
    if (aster_qpanel_is_open())
        aster_ui_lvgl_pump();
#ifndef ASTER_IDF_HOST_TEST
    aster_idf_screenshot_poll(false);
#endif
    if (aster_qpanel_take_exit_confirmed())
        aster_idf_exit_current(0);
}

int aster_idf_ui_init(int (*launch)(const char *))
{
    launch_callback = launch;
    int r = aster_ui_lvgl_init();
    if (r)
        return r;
    aster_launcher_init();
    aster_launcher_request_show();
    const aster_idf_ui_hooks_t hooks = {touch, app_tick, aster_qpanel_app_holds_glass};
    aster_idf_set_ui_hooks(&hooks);
    return 0;
}

void aster_idf_ui_idle(void)
{
    if (!display)
        return;
    /* The transfer result can stay visible until the user dismisses it.
     * Drain queries here so a request cannot block the next shell command. */
    bool deploying = aster_deploy_ui_tick();
    perf_tick(deploying);
    if (deploying) {
#ifndef ASTER_IDF_HOST_TEST
        aster_idf_screenshot_poll(false);
#endif
        return;
    }
    uint64_t start = esp_timer_get_time();
    aster_launcher_pump_idle();
#ifndef ASTER_IDF_HOST_TEST
    aster_idf_screenshot_poll(true);
#endif
    uint32_t us = (uint32_t)(esp_timer_get_time() - start);
    perf.pump_us += us;
    if (us > perf.max_pump_us)
        perf.max_pump_us = us;
}

void aster_idf_ui_before_app(void)
{
    if (atomic_exchange(&perf_request, PERF_APP_BUSY) > 0)
        puts("UI request cancelled: application started");
    aster_deploy_snapshot s;
    if (aster_deploy_get(&s))
        aster_deploy_dismiss(s.generation);
    aster_deploy_ui_close();
    bench_end = bench_warm = 0;
    app_active = true;
    aster_launcher_hide();
    aster_qpanel_force_close();
    aster_font_sd_session_begin();
    reset_app_touch();
}

void aster_idf_ui_after_app(int result)
{
    app_active = false;
    aster_qpanel_on_app_stop();
    aster_idf_discard_glass();
    aster_font_sd_session_end();
    reset_app_touch();
    aster_launcher_app_finished(result);
    atomic_store(&perf_request, 0);
}

/* Installer runs on this same UI/APP worker after the guest has stopped.
 * Pumping here keeps LVGL/touch alive without adding a task or SRAM stack. */
static aster_install_view_t install_view;
static uint64_t install_since, install_last_pump, install_last_draw;
static aster_install_phase install_previous;

void aster_idf_ui_install_progress(void *context, aster_install_phase phase, uint64_t done,
                                   uint64_t total, const char *file)
{
    (void)context;
    if (!display)
        return;
    uint64_t now = esp_timer_get_time();
    if (!install_view.root) {
        app_active = false;
        aster_qpanel_force_close();
        aster_gesture_reset();
        install_since = now;
        install_last_pump = install_last_draw = 0;
        install_previous = ASTER_INSTALL_DONE;
        aster_install_view_create(&install_view, lv_layer_top(), aster_ui_lvgl_layout_width(),
                                  aster_ui_lvgl_layout_height(), 0x101820, 0xe7edf5,
                                  0x459ae5, 0x33485f);
    }
    if (now - install_last_pump < 50000 && phase == install_previous)
        return;
    install_last_pump = now;
    aster_touch_evt_t touch_events[16];
    int n;
    for (unsigned batch = 0; batch < 16 && (n = aster_plat_input_poll(touch_events, 16)) > 0;
         batch++)
        for (int i = 0; i < n; i++) {
            aster_touch_evt_t *t = &touch_events[i];
            bool one = !(t->contact_mask & (t->contact_mask - 1));
            aster_ui_lvgl_pointer(t->x, t->y, one && t->action != ASTER_TOUCH_UP);
            lv_indev_read(pointer);
        }
    if (now - install_last_draw >= 200000 || phase != install_previous) {
        aster_install_view_update(&install_view, phase, done, total,
                                  (now - install_since) / 1000, file);
        install_previous = phase;
        install_last_draw = now;
    }
    if (aster_ui_fonts_poll())
        lv_obj_invalidate(install_view.root);
    aster_ui_lvgl_request_frame();
    aster_ui_lvgl_pump();
}

void aster_idf_ui_install_end(void)
{
    if (!install_view.root)
        return;
    lv_obj_delete(install_view.root);
    install_view = (aster_install_view_t){0};
    aster_ui_lvgl_pointer(0, 0, 0);
    aster_gesture_reset();
}
