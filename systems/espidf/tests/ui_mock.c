/* SPDX-License-Identifier: MIT. Hardware callbacks here are test doubles. */
#include "aster_idf_ui.h"
#include "aster_idf_runtime.h"
#include "graphics.h"
#include "aster_platform.h"
#include "aster_storage.h"
#include "aster_app_mgr.h"
#include "font_sd.h"
#include "ui_lvgl.h"
#include "launcher.h"
#include "qpanel.h"
#include "ui_layout.h"
#include "aster_device.h"
#include "aster_services.h"
#include "aster_deploy.h"
#include "aster_kv.h"
#include "aster_touch_cal.h"
#include "aster_touch_cal_ui.h"
#include "wifi_service.h"
#include "wifi_settings.h"
#include <aster/event.h>
#include <aster/time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "../../shared/port/files.inc"
static uint16_t pixels[1024 * 1024], snapshot[1024 * 1024];
static uint32_t panel_w = 480, panel_h = 480;

static size_t panel_bytes(void)
{
    return (size_t)panel_w * panel_h * sizeof(pixels[0]);
}
static uint32_t x, y;
static bool contact;
static bool scan_complete;
static bool wifi_connected;
static int audio_volume = 70;
static bool empty_catalog;
static unsigned launch_attempts;
static unsigned removals, data_clears;
static bool purged;
static bool watch_cards;
static unsigned watched_updates, dimmest_card;
static bool deferred, recovered;
static bool restoring, refused_restore;
static unsigned restored_frames;

/* Watch the actual scanout after every submitted rectangle, not only after
 * the animation settles. A clear or an empty intermediate card must never
 * reach the P4 panel. This is a software check, not a physical scan trace. */
static void check_card_coverage(void)
{
    unsigned lit = 0;
    for (unsigned row = 120; row < 340; row += 4)
        for (unsigned col = 80; col < 400; col += 4) {
            uint16_t p = pixels[row * panel_w + col];
            lit += (p >> 11) + ((p >> 6) & 31) + (p & 31) > 24;
        }
    if (!watched_updates || lit < dimmest_card)
        dimmest_card = lit;
    ++watched_updates;
}

static int present(const uint8_t *source, uint32_t left, uint32_t top, uint32_t width,
                   uint32_t height, uint32_t pitch)
{
    if (left + width > panel_w || top + height > panel_h || pitch < width)
        return -1;
    if (restoring) {
        /* An empty LVGL tree during close must never reach the panel. */
        if (left || top || width != panel_w || height != panel_h || pitch != panel_w)
            abort();
        for (unsigned i = 0; i < width * height; i++)
            if (((const uint16_t *)source)[i] != 0x001f)
                abort();
        ++restored_frames;
    }
    /* The UI must never start a render pass in the live scanout. */
    if ((uintptr_t)source >= (uintptr_t)pixels &&
        (uintptr_t)source < (uintptr_t)pixels + panel_bytes())
        abort();
    for (unsigned row = 0; row < height; row++)
        memcpy(pixels + (top + row) * panel_w + left, source + row * pitch * 2, width * 2);
    if (watch_cards)
        check_card_coverage();
    return 0;
}

/* P4 publishes once per drawing pass. Hold one completed canvas back to
 * check recovery without clearing the visible image. Other boards still
 * run the pitched rectangle path. */
static int present_canvas(const uint8_t *canvas, uint32_t y, uint32_t height, bool last)
{
    if (!height || y + height > panel_h || canvas == (uint8_t *)pixels)
        abort();
    if (!last)
        return 0;
    if (restoring && !refused_restore) {
        refused_restore = true;
        return -1;
    }
    if (watch_cards && !deferred) {
        deferred = true;
        return -1;
    }
    if (deferred && y == 0 && height == panel_h)
        recovered = true;
    return present(canvas, 0, 0, panel_w, panel_h, panel_w);
}

static int touch(uint32_t *out_x, uint32_t *out_y)
{
    *out_x = x;
    *out_y = y;
    return contact;
}

static bool touch_available(void)
{
    return aster_idf_touch_capacity() != 0;
}

static const uint8_t *capture(void)
{
    return (uint8_t *)pixels;
}

static int launch(const char *id)
{
    (void)id;
    ++launch_attempts;
    return ASTER_ESTATE;
}

static void pause_ms(unsigned ms)
{
    struct timespec delay = {ms / 1000, (ms % 1000) * 1000000};
    nanosleep(&delay, NULL);
}

static void pump(unsigned ms)
{
    for (unsigned n = 0; n < ms; n += 5) {
        aster_idf_ui_idle();
        pause_ms(5);
    }
}

static bool font_caches_released(void)
{
    for (uint32_t i = 0; i < aster_font_sd_face_n(); i++) {
        aster_font_cache_status_t face;
        if (!aster_font_sd_cache_status(i, &face) || face.bytes || face.glyphs)
            return false;
    }
    return true;
}

static int save(const char *directory, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", directory, name);
    FILE *file = fopen(path, "wb");
    if (!file)
        return 1;
    fprintf(file, "P6\n%u %u\n255\n", panel_w, panel_h);
    for (unsigned i = 0; i < panel_w * panel_h; i++) {
        uint16_t p = pixels[i];
        uint8_t rgb[] = {(uint8_t)(((p >> 11) & 31) * 255 / 31),
                         (uint8_t)(((p >> 5) & 63) * 255 / 63), (uint8_t)((p & 31) * 255 / 31)};
        fwrite(rgb, 1, 3, file);
    }
    return fclose(file) != 0;
}

static lv_obj_t *find_label(lv_obj_t *node, const char *text)
{
    if (lv_obj_has_class(node, &lv_label_class) && !strcmp(lv_label_get_text(node), text))
        return node;
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); i++) {
        lv_obj_t *label = find_label(lv_obj_get_child(node, i), text);
        if (label)
            return label;
    }
    return NULL;
}

extern bool aster_idf_touch_event(aster_event_t *event);
extern bool aster_idf_ui_test_touch(aster_event_t *event);

static bool app_touch_at(uint32_t px, uint32_t py, bool down)
{
    x = px;
    y = py;
    contact = down;
    aster_event_t event;
    const bool consumed = aster_idf_touch_event(&event) && aster_idf_ui_test_touch(&event);
    pause_ms(35);
    if (aster_qpanel_is_open())
        aster_ui_lvgl_pump();
    return consumed;
}

static bool swipe_up_to_exit(void)
{
    return !app_touch_at(2, panel_h - 2, true) &&
           app_touch_at(2, panel_h - 42, true) &&
           aster_qpanel_exit_is_open();
}

static bool check_exit_swipe(void)
{
    if (!swipe_up_to_exit() || !app_touch_at(2, panel_h - 42, false) ||
        !aster_qpanel_exit_is_open() || aster_qpanel_take_exit_confirmed())
        return false;

    /* A new tap can cancel, even at the same point where the swipe ended. */
    if (!app_touch_at(2, panel_h - 42, true) || !app_touch_at(2, panel_h - 42, false) ||
        aster_qpanel_exit_is_open() || !swipe_up_to_exit())
        return false;

    lv_obj_t *label = find_label(aster_ui_lvgl_screen(), "返回主页");
    if (!label)
        return false;
    lv_area_t button;
    lv_obj_get_coords(lv_obj_get_parent(label), &button);
    const uint32_t bx = (button.x1 + button.x2) / 2, by = (button.y1 + button.y2) / 2;
    if (!app_touch_at(bx, by, true) || !app_touch_at(bx, by, false) ||
        !aster_qpanel_exit_is_open() || aster_qpanel_take_exit_confirmed())
        return false;
    return app_touch_at(bx, by, true) && app_touch_at(bx, by, false) &&
           aster_qpanel_take_exit_confirmed();
}

static bool panel_address_fits(void)
{
    const char *address = "IP  192.168.123.254";
    lv_obj_t *screen = aster_ui_lvgl_screen();
    lv_obj_t *ip = find_label(screen, address);
    lv_obj_t *settings = find_label(screen, "设置");
    if (!ip || !settings)
        return false;
    lv_obj_t *status = lv_obj_get_child(lv_obj_get_parent(ip), lv_obj_get_index(ip) - 1);
    lv_area_t text_area, button_area, status_area;
    lv_obj_get_coords(ip, &text_area);
    lv_obj_get_coords(status, &status_area);
    lv_obj_get_coords(lv_obj_get_parent(settings), &button_area);
    const lv_font_t *font = lv_obj_get_style_text_font(ip, 0);
    lv_point_t text_size;
    lv_text_get_size(&text_size, address, font, lv_obj_get_style_text_letter_space(ip, 0),
                     0, lv_obj_get_content_width(ip), LV_TEXT_FLAG_EXPAND);
    return text_size.x <= lv_obj_get_content_width(ip) && text_area.y1 > button_area.y2 &&
           text_area.y1 > status_area.y2 && text_size.y <= lv_obj_get_content_height(ip);
}

/* Radio and codec are absent in this host test. Only native UI logic runs. */
int aster_idf_wifi_snapshot(aster_wifi_info_t *out)
{
    *out = (aster_wifi_info_t){.size = sizeof(*out), .version = 1,
        .state = wifi_connected ? ASTER_WIFI_STATE_COMPLETED : ASTER_WIFI_STATE_DISABLED,
        .last_operation = scan_complete ? ASTER_WIFI_OP_SCAN : 0};
    if (wifi_connected) {
        strcpy(out->ssid, "QA-long-network-name-0123456789A");
        strcpy(out->ipv4, "192.168.123.254");
    }
    return 0;
}

int aster_idf_wifi_results(aster_wifi_ap_info_t *out, uint32_t max)
{
    if (!scan_complete)
        return ASTER_ENOENT;
    const uint32_t count = max < 12 ? max : 12;
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = (aster_wifi_ap_info_t){.size = sizeof(out[i]), .version = 1,
                                      .channel = 6, .rssi = -45 - (int)i * 3};
        snprintf(out[i].ssid, sizeof(out[i].ssid), "Test Wi-Fi network %02u", i + 1);
    }
    return (int)count;
}

int aster_idf_wifi_saved(char out[33])
{
    out[0] = 0;
    return ASTER_ENOENT;
}

int aster_idf_wifi_submit(uint32_t op, const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    if (op == ASTER_WIFI_OP_SCAN) {
        scan_complete = true;
        return 0;
    }
    return ASTER_ESTATE;
}

int aster_idf_wifi_hotspot_submit(bool enable, const char *ssid, const char *password)
{
    (void)enable;
    (void)ssid;
    (void)password;
    return ASTER_ESTATE;
}

void aster_idf_wifi_hotspot_snapshot(char ssid[33], bool *enabled, bool *configured)
{
    ssid[0] = 0;
    *enabled = *configured = false;
}

int aster_plat_audio_get_volume(void)
{
    return audio_volume;
}

int aster_plat_audio_set_volume(int level)
{
    audio_volume = level;
    return 0;
}

int aster_plat_audio_ui_play(const int16_t *pcm, size_t frames, unsigned gain, unsigned priority)
{
    (void)pcm;
    (void)frames;
    (void)gain;
    (void)priority;
    return -ENODEV;
}

void aster_plat_audio_ui_stop(void)
{
}

void aster_plat_audio_ui_release(void)
{
}

const aster_device_ops_t aster_device_backend = {
    .size = sizeof(aster_device_ops_t), .version = ASTER_DEVICE_API_VERSION, .name = "idf-ui-test",
    .display_count = aster_plat_display_count,
    .display_get_info = aster_plat_display_get_info,
    .display_write_at = aster_plat_display_write_at,
    .display_write_at_ex = aster_plat_display_write_at_ex,
    .display_glass_frame = aster_plat_display_glass_frame,
    .display_flush_drain = aster_plat_display_flush_drain,
    .display_orientation_set = aster_plat_display_orientation_set,
    .display_orientation_get = aster_plat_display_orientation_get,
    .backlight_set = aster_plat_backlight_set,
    .input_poll = aster_plat_input_poll,
    .input_touch_available = touch_available,
    .input_keys_poll = aster_plat_input_keys_poll,
    .audio_get_volume = aster_plat_audio_get_volume,
    .audio_set_volume = aster_plat_audio_set_volume,
    .audio_ui_play = aster_plat_audio_ui_play,
    .audio_ui_stop = aster_plat_audio_ui_stop,
    .audio_ui_release = aster_plat_audio_ui_release,
    .wifi_status = aster_plat_wifi_status,
    .wifi_scan_start = aster_plat_wifi_scan_start,
    .wifi_scan_results = aster_plat_wifi_scan_results,
    .wifi_operation = aster_plat_wifi_operation,
    .wifi_last_ssid = aster_plat_wifi_last_ssid,
    .wifi_hotspot_status = aster_plat_wifi_hotspot_status,
    .wifi_security_class = aster_plat_wifi_security_class,
};

int aster_time_read(aster_time_info_t *out)
{
    *out = (aster_time_info_t){.size = sizeof(*out),
                               .version = 1,
                               .year = 2026,
                               .month = 10,
                               .day = 31,
                               .hour = 12,
                               .minute = 34};
    return 0;
}

static uint64_t host_clock_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (unsigned)now.tv_nsec / 1000000;
}

static void *host_alloc(size_t size, unsigned region)
{
    (void)region;
    return malloc(size);
}

static void host_free(void *memory, unsigned region)
{
    (void)region;
    free(memory);
}

int fs_statvfs(const char *path, struct fs_statvfs *stat)
{
    (void)path;
    (void)stat;
    return -ENOTSUP;
}

static int host_app_count(void)
{
    return empty_catalog ? 0 : aster_app_mgr_count();
}

static bool host_app_snapshot(int index, aster_service_app_t *out)
{
    aster_app_rec_t record;
    if (empty_catalog || !aster_app_mgr_snapshot(index, &record))
        return false;
    *out = (aster_service_app_t){.state = record.state, .has_icon = record.has_icon,
                                .has_aot = record.has_aot, .generation = record.generation};
    memcpy(out->id, record.id, sizeof(out->id));
    memcpy(out->name, record.name, sizeof(out->name));
    memcpy(out->description, record.description, sizeof(out->description));
    memcpy(out->version, record.version, sizeof(out->version));
    memcpy(out->category, record.category, sizeof(out->category));
    return true;
}

static bool host_app_find(const char *id, aster_service_app_t *out)
{
    for (int i = 0; i < host_app_count(); i++)
        if (host_app_snapshot(i, out) && !strcmp(id, out->id))
            return true;
    return false;
}

static int host_app_clear_data(const char *id, uint32_t generation)
{
    aster_service_app_t app;
    if (!host_app_find(id, &app) || !generation || generation != app.generation)
        return ASTER_ESTATE;
    ++data_clears;
    return ASTER_OK;
}

static int host_app_uninstall(const char *id, bool purge_data, uint32_t generation)
{
    aster_service_app_t app;
    if (!host_app_find(id, &app) || !generation || generation != app.generation)
        return ASTER_ESTATE;
    ++removals;
    purged = purge_data;
    if (purge_data) {
        /* Commit succeeded; storage failed during later private cleanup. */
        empty_catalog = true;
        aster_launcher_on_registry_change();
        return ASTER_EIO;
    }
    return 0;
}

static int host_mutex_create(aster_os_mutex_t *mutex) { mutex->handle = mutex; return 0; }
static int host_mutex_lock(aster_os_mutex_t *mutex, uint32_t timeout)
{
    (void)mutex;
    (void)timeout;
    return 0;
}
static int host_mutex_unlock(aster_os_mutex_t *mutex) { (void)mutex; return 0; }

static int host_system_info(aster_system_info_t *info)
{
    strcpy(info->board, "test.idf.calibration");
    return 0;
}

static void calibration_tap(uint32_t tx, uint32_t ty)
{
    x = tx;
    y = ty;
    contact = true;
    pump(5);
    contact = false;
    pump(5);
}

static bool feedback_fits(const char *text)
{
    lv_obj_t *label = find_label(aster_ui_lvgl_screen(), text);
    if (!label || !lv_obj_is_visible(label))
        return false;
    lv_area_t outer, inner;
    lv_obj_get_coords(lv_obj_get_parent(label), &outer);
    lv_obj_get_coords(label, &inner);
    lv_point_t size;
    lv_text_get_size(&size, text, lv_obj_get_style_text_font(label, 0),
                     lv_obj_get_style_text_letter_space(label, 0), 0,
                     lv_obj_get_content_width(label), LV_TEXT_FLAG_EXPAND);
    return inner.x1 >= outer.x1 && inner.x2 <= outer.x2 && inner.y1 >= outer.y1 &&
           inner.y2 <= outer.y2 && size.x <= lv_obj_get_content_width(label) &&
           size.y <= lv_obj_get_content_height(label);
}

static bool check_home_feedback(const char *directory)
{
    /* Hide the test catalog, leaving only the built-in pages. Neither empty
     * category should offer a launch or dispatch a command to the runtime. */
    empty_catalog = true;
    aster_launcher_on_registry_change();
    pump(100);
    lv_obj_t *screen = aster_ui_lvgl_screen();
    /* Exercise the same named page requests as serial screenshot capture. */
    if (aster_launcher_view("home") != 0 || aster_launcher_view("apps") != 1 ||
        aster_launcher_view("unknown") >= 0)
        return false;
    const char *const categories[] = {"media", "games", "explore", "all"};
    const char *const captions[] = {"媒体", "玩乐", "探索", "全部"};
    for (unsigned i = 0; i < 4; i++) {
        int view = aster_launcher_view(categories[i]);
        if (view < 0)
            return false;
        aster_launcher_show_page(view);
        pump(80);
        if (!find_label(screen, captions[i]) ||
            (find_label(screen, "返回全部") != NULL) != (i < 2) || launch_attempts)
            return false;
    }
    const char *filters[] = {"媒体  ·  0", "玩乐  ·  0"};
    for (unsigned i = 0; i < 2; i++) {
        aster_launcher_show_page(1);
        pump(100);
        lv_obj_t *filter = find_label(screen, filters[i]);
        if (!filter)
            return false;
        lv_obj_send_event(lv_obj_get_parent(filter), LV_EVENT_CLICKED, NULL);
        pump(100);
        if (!feedback_fits("该分类暂无应用") || !feedback_fits("返回全部") ||
            find_label(screen, "向右拉开") || find_label(screen, "拉开应用") ||
            find_label(screen, "上下拨动浏览") || (!i && save(directory, "empty-category")))
            return false;
        lv_area_t button;
        lv_obj_get_coords(lv_obj_get_parent(find_label(screen, "返回全部")), &button);
        x = (button.x1 + button.x2) / 2;
        y = (button.y1 + button.y2) / 2;
        contact = true;
        pump(35);
        if (i) {
            x = panel_w - 1; /* pull past the button edge before release */
            pump(35);
        }
        contact = false;
        pump(100);
        if (launch_attempts || find_label(screen, "返回全部") || !find_label(screen, "全部"))
            return false;
    }
    /* Reveal the nine installed test cards. A failed real launch gesture
     * should leave the launcher usable and display an actionable reason. */
    empty_catalog = false;
    aster_launcher_on_registry_change();
    pump(100);
    const int h = aster_ui_launcher_status_height(panel_w, panel_h);
    const aster_ui_launcher_home_t home = aster_ui_launcher_home(panel_w, panel_h, h, 24);
    calibration_tap(home.launch.x + home.launch.w / 2,
                    home.status_h + home.launch.y + home.launch.h / 2);
    pump(450);
    return launch_attempts == 1 && feedback_fits("系统未就绪，稍后重试") &&
           !save(directory, "launch-error");
}

static bool press_action(const char *label)
{
    if (!feedback_fits(label))
        return false;
    lv_obj_t *button = lv_obj_get_parent(find_label(aster_ui_lvgl_screen(), label));
    lv_obj_send_event(button, LV_EVENT_CLICKED, NULL);
    pump(80);
    return true;
}

static bool check_removal(const char *directory)
{
    int h = aster_ui_launcher_status_height(panel_w, panel_h);
    const aster_ui_launcher_home_t home = aster_ui_launcher_home(panel_w, panel_h, h, 24);
    for (int step = 0; step < 5; step++) {
        x = home.stage.x + home.stage.w / 2;
        y = home.status_h + home.stage.y + home.stage.h / 2;
        contact = true;
        pump(720);
        contact = false;
        pump(90);
        if (!feedback_fits("仅卸载") || !feedback_fits("取消") || !feedback_fits("清除数据…") ||
            !feedback_fits("卸载并清除"))
            return false;
        if (step == 0) {
            if (save(directory, "uninstall") || !press_action("清除数据…") ||
                save(directory, "clear-data-confirm") || !press_action("取消") || removals || data_clears)
                return false;
        } else if (step == 1) {
            if (!press_action("清除数据…") || data_clears || !press_action("确认清除") ||
                data_clears != 1 || removals || !feedback_fits("已清除数据，应用保留") ||
                !host_app_count())
                return false;
        } else if (step == 2) {
            if (!press_action("卸载并清除") || !press_action("取消") || removals || data_clears != 1)
                return false;
        } else if (step == 3) {
            if (!press_action("仅卸载") || removals != 1 || purged || data_clears != 1)
                return false;
        } else if (!press_action("卸载并清除") || removals != 1 ||
                   save(directory, "purge-confirm") || !press_action("确认卸载") ||
                   removals != 2 || !purged || !feedback_fits("已卸载，清理未完成"))
            return false;
    }
    empty_catalog = false;
    aster_launcher_on_registry_change();
    pump(100);
    return true;
}

static bool check_calibration(const char *directory)
{
    if (panel_w > panel_h)
        return true;
    aster_touch_cal_ui_request();
    pump(40);
    if (!aster_touch_cal_ui_active() || save(directory, "touch-calibration"))
        return false;
    const uint32_t button_y = panel_h * 5 / 8 + 12;
    const uint32_t left = panel_w / 3, right = panel_w * 2 / 3;
    calibration_tap(right, button_y);
    for (unsigned i = 0; i < ASTER_CAL_POINTS; i++) {
        const aster_cal_point_t p = aster_cal_target(panel_w, panel_h, i);
        const unsigned bias = (i / 6 == ASTER_CAL_RIGHT) ? 8 : 0;
        calibration_tap(p.x + bias, p.y);
        calibration_tap(p.x + bias, p.y);
    }
    const uint32_t cx = panel_w / 2, cy = panel_h / 2;
    const uint32_t in_x = panel_w / 12, in_y = panel_h / 12;
    const aster_cal_point_t validation[5] = {
        {cx, cy}, {in_x, cy}, {panel_w - 1 - in_x + 8, cy}, {cx, in_y},
        {cx, panel_h - 1 - in_y},
    };
    for (unsigned i = 0; i < 5; i++) {
        calibration_tap(validation[i].x, validation[i].y);
        calibration_tap(validation[i].x, validation[i].y);
    }
    calibration_tap(right, button_y);
    if (!aster_touch_cal_enabled() || aster_touch_cal_ui_active())
        return false;
    uint32_t tx = validation[2].x, ty = cy;
    aster_touch_cal_map(panel_w, panel_h, &tx, &ty, false);
    if (tx >= validation[2].x)
        return false;
    aster_touch_cal_ui_request();
    pump(40);
    calibration_tap(30, 26); /* Back leaves the saved profile installed. */
    if (aster_touch_cal_ui_active() || !aster_touch_cal_enabled())
        return false;
    aster_touch_cal_ui_request();
    pump(40);
    calibration_tap(left, button_y); /* Restore default from the menu. */
    return !aster_touch_cal_ui_active() && !aster_touch_cal_enabled();
}

static const aster_os_ops_t ui_os = {
    .size = sizeof(ui_os), .version = ASTER_OS_API_VERSION, .name = "idf-ui-test",
    .alloc = host_alloc, .free = host_free, .uptime_ms = host_clock_ms,
    .sleep_ms = pause_ms, .wall_clock = aster_time_read, ASTER_OS_FILE_BINDINGS,
    .mutex_create = host_mutex_create, .mutex_lock = host_mutex_lock,
    .mutex_unlock = host_mutex_unlock,
};

static const aster_services_ops_t ui_services = {
    .size = sizeof(ui_services), .version = ASTER_SERVICES_API_VERSION, .name = "idf-ui-test",
    .app_count = host_app_count, .app_snapshot = host_app_snapshot, .app_start = launch,
    .app_find = host_app_find, .app_uninstall = host_app_uninstall,
    .app_clear_data = host_app_clear_data,
    .registry_callback = aster_app_mgr_set_change_cb, .app_code_dir = aster_storage_app_code_dir,
    .storage_mounted = aster_storage_mounted, .kv_get = aster_kv_get, .kv_set = aster_kv_set,
    .kv_delete = aster_kv_delete,
    .system_info = host_system_info,
};

int main(int argc, char **argv)
{
    if (argc == 5) {
        panel_w = (uint32_t)atoi(argv[3]);
        panel_h = (uint32_t)atoi(argv[4]);
    }
    if ((argc != 3 && argc != 5) || panel_w < 240 || panel_w > 1024 ||
        panel_h < 240 || panel_h > 1024 || aster_os_bind(&ui_os) || aster_services_bind(&ui_services) ||
        aster_storage_init() || aster_app_mgr_init() < 0)
        return 2;
    for (unsigned i = 0; i < 9; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/SD:/test.ui.%u.ast", i);
        if (aster_app_mgr_install(path))
            return 10;
    }
    const aster_idf_io_t io = {.width = panel_w, .height = panel_h, .present = present, .touch = touch,
                               .present_ui = panel_w == 480 ? present_canvas : NULL};
    aster_idf_set_io(&io);
    aster_idf_set_capture(capture);
    if (aster_idf_ui_init(launch))
        return 3;
    extern void check_flux_pixels(void);
    check_flux_pixels();
    /* Give the actual cpfont reader and FLUX splash/catalog warmup time. */
    for (unsigned n = 0; n < 14000; n += 50) {
        pump(50);
        if (n > 1000 && aster_font_sd_get(ASTER_FONT_UI_PX) && !aster_font_sd_busy()) {
            pump(300);
            break;
        }
    }
    if (save(argv[1], "desktop"))
        return 4;
    if (panel_w == 480 && panel_h == 480) {
        uint32_t before, after, hits, bytes;
        pump(1300);
        aster_launcher_art_stats(&before, &hits, &bytes);
        if (!bytes || bytes > 8 * 360 * 140 * 2)
            return 28;
        aster_launcher_show_page(0);
        pump(50);
        aster_launcher_art_stats(&after, &hits, &bytes);
        if (before != after)
            return 29;
        /* The deployment overlay must not strand the console mailbox or
         * start a delayed gesture after the user returns home. */
        aster_deploy_snapshot status;
        if (aster_deploy_init())
            return 30;
        aster_deploy_begin("ui.ast", 1000, 0);
        aster_deploy_finish(0);
        if (!aster_deploy_get(&status) || status.phase != ASTER_DEPLOY_DONE)
            return 31;
        char *bench[] = {"aster", "ui", "bench", "2"};
        char *perf[] = {"aster", "ui", "perf"};
        if (aster_idf_ui_command(4, bench))
            return 32;
        pump(30);
        if (aster_idf_ui_command(3, perf))
            return 33;
        pump(30);
        if (!aster_deploy_get(&status) || aster_idf_ui_command(3, perf))
            return 34;
        pump(30);
        aster_deploy_dismiss(status.generation);
        pump(100);
        puts("PASS desktop prewarm and deployment mailbox");
    }
    if (!check_calibration(argv[1])) {
        fputs("host touch calibration flow failed\n", stderr);
        return 16;
    }
    if (!check_home_feedback(argv[1])) {
        fputs("host empty category or launch feedback failed\n", stderr);
        return 20;
    }
    if (!check_removal(argv[1])) {
        fputs("host uninstall confirmation or private-data choice failed\n", stderr);
        save(argv[1], "removal-failed");
        return 22;
    }
    /* Cross more entries than the visible five, then revisit them. Exercise
     * real bake/retire/rebind paths, and require cached pixels to be reused. */
    watch_cards = panel_w == 480 && panel_h == 480;
    for (unsigned i = 0; i < 20; i++) {
        aster_launcher_step_page(1);
        pump(350);
    }
    if (watch_cards) {
        for (int direction = -1; direction <= 1; direction += 2) {
            contact = true;
            x = 216;
            for (int delta = -60; delta <= 60; delta += 12) {
                y = 232 + direction * delta;
                pump(20);
            }
            contact = false;
            pump(400);
        }
        /* Drag the launch handle horizontally, then return it before
         * releasing. The selected card moves without starting an app. */
        int status = aster_ui_launcher_status_height(panel_w, panel_h);
        aster_ui_launcher_home_t home = aster_ui_launcher_home(panel_w, panel_h, status, 24);
        unsigned attempts = launch_attempts, updates = watched_updates;
        y = home.status_h + home.launch.y + home.launch.h / 2;
        contact = true;
        for (int i = 0; i <= 20; ++i) {
            x = home.launch.x + home.launch.h / 2 + 10 * (i < 10 ? i : 20 - i);
            pump(25);
        }
        contact = false;
        pump(350);
        if (launch_attempts != attempts || watched_updates < updates + 8)
            return 27;
        printf("CARD horizontal updates=%u launches=0\n", watched_updates - updates);
        watch_cards = false;
        printf("CARD coverage updates=%u minimum=%u samples=4400\n", watched_updates, dimmest_card);
        if (watched_updates < 40 || dimmest_card < 1100 || !deferred || !recovered)
            return 26;
    }
    uint32_t bakes, hits, cached;
    aster_launcher_art_stats(&bakes, &hits, &cached);
    if (!hits || !cached)
        return 11;
    memcpy(snapshot, pixels, panel_bytes());
    x = 20;
    y = 5;
    contact = true;
    pump(50);
    y = 80;
    pump(50);
    contact = false;
    pump(100);
    /* FLUX maps the home pull-down to its full mixer page, not the APP sheet. */
    if (!memcmp(snapshot, pixels, panel_bytes())) {
        fputs("host desktop pull-down failed\n", stderr);
        return 5;
    }
    if (save(argv[1], "desktop-panel"))
        return 6;
    lv_obj_t *info_entry = find_label(aster_ui_lvgl_screen(), "设备信息");
    if (!info_entry)
        return 18;
    lv_obj_send_event(lv_obj_get_parent(info_entry), LV_EVENT_CLICKED, NULL);
    pump(100);
    if (!find_label(aster_ui_lvgl_screen(), "内存占用") ||
        !find_label(aster_ui_lvgl_screen(), "系统更新 · 功能预留") ||
        save(argv[1], "system-information"))
        return 19;
    lv_obj_t *wifi_parent = lv_obj_create(aster_ui_lvgl_screen());
    lv_obj_remove_style_all(wifi_parent);
    lv_obj_set_size(wifi_parent, panel_w, panel_h);
    aster_wifi_settings_open(wifi_parent, NULL);
    pump(250);
    if (!aster_wifi_settings_is_open() || save(argv[1], "wifi-settings"))
        return 15;
    lv_obj_delete(wifi_parent);
    aster_qpanel_force_close();
    aster_font_sd_warm(14, "应用");
    if (font_caches_released())
        return 35;
    char *bench_request[] = {"aster", "ui", "bench", "2"};
    char *stats_request[] = {"aster", "ui", "perf"};
    if (aster_idf_ui_command(4, bench_request))
        return 40;
    aster_idf_ui_before_app();
    if (aster_idf_ui_command(4, bench_request) != ASTER_EBUSY ||
        aster_idf_ui_command(3, stats_request) != ASTER_EBUSY)
        return 41;
    if (!font_caches_released())
        return 36;
    aster_launcher_art_stats(&bakes, &hits, &cached);
    if (cached)
        return 12;
    for (unsigned i = 0; i < panel_w * panel_h; i++)
        pixels[i] = 0x001f;
    wifi_connected = true;
    aster_qpanel_open(ASTER_QPANEL_OVER_APP);
    for (unsigned i = 0; i < 20; i++) {
        aster_qpanel_tick();
        aster_ui_lvgl_pump();
        pause_ms(5);
    }
    if (!aster_idf_app_glass_frozen() || save(argv[1], "app-panel"))
        return 7;
    if (!panel_address_fits()) {
        fputs("host quick controls clipped or covered the Wi-Fi address\n", stderr);
        return 16;
    }
    memcpy(snapshot, pixels, panel_bytes());
    if (aster_idf_run_wasm(argv[2]) || memcmp(snapshot, pixels, panel_bytes()))
        return 8;
    restoring = true;
    aster_qpanel_close(true);
    if (panel_w == 480) {
        if (!refused_restore || restored_frames || memcmp(snapshot, pixels, panel_bytes()))
            return 29;
        pause_ms(50);
        aster_idf_retry_restore();
    }
    restoring = false;
    if (restored_frames != 1)
        return 28;
    for (unsigned i = 0; i < panel_w * panel_h; i++)
        if (pixels[i] != 0x001f)
            return 9;
    if (!check_exit_swipe()) {
        fputs("host exit dialog did not isolate the swipe from the next tap\n", stderr);
        return 17;
    }
    aster_font_sd_warm(14, "应用");
    if (font_caches_released())
        return 37;
    aster_idf_ui_after_app(ASTER_OK);
    if (!font_caches_released())
        return 38;
    if (aster_idf_ui_command(3, stats_request))
        return 42;
    aster_idf_ui_before_app();
    for (unsigned i = 0; i < 5; i++) {
        aster_idf_ui_install_progress(NULL, ASTER_INSTALL_COPY, 1048576, 4194304,
                                      "/stage/assets/audio/music.mp3");
        pause_ms(70);
    }
    if (save(argv[1], "install-progress"))
        return 13;
    memcpy(snapshot, pixels, panel_bytes());
    x = panel_w / 2;
    const aster_ui_metrics_t metrics = aster_ui_metrics(panel_w, panel_h);
    y = panel_h - metrics.margin - metrics.tap / 2;
    contact = true;
    aster_idf_ui_install_progress(NULL, ASTER_INSTALL_COPY, 1048576, 4194304,
                                  "/stage/assets/audio/music.mp3");
    pause_ms(90);
    contact = false;
    aster_idf_ui_install_progress(NULL, ASTER_INSTALL_COPY, 1048576, 4194304,
                                  "/stage/assets/audio/music.mp3");
    pause_ms(90);
    aster_idf_ui_install_progress(NULL, ASTER_INSTALL_COPY, 1048576, 4194304,
                                  "/stage/assets/audio/music.mp3");
    if (!memcmp(snapshot, pixels, panel_bytes()) || save(argv[1], "install-details"))
        return 14;
    aster_idf_ui_install_progress(NULL, ASTER_INSTALL_COMMIT, 4194304, 4194304, "aster.opentyrian");
    aster_idf_ui_install_end();
    aster_idf_ui_after_app(ASTER_ETIMEDOUT);
    if (!font_caches_released())
        return 39;
    pump(150);
    lv_obj_t *home = aster_ui_lvgl_screen();
    if (!find_label(home, "应用无响应，已停止") || save(argv[1], "timeout"))
        return 18;
    aster_idf_ui_before_app();
    aster_idf_ui_after_app(ASTER_ENOMEM);
    pump(120);
    if (!find_label(home, "内存不足，稍后重试") || find_label(home, "应用无响应，已停止"))
        return 19;
    aster_idf_ui_before_app();
    aster_idf_ui_after_app(ASTER_EABI);
    /* A successful handoff before the next idle tick supersedes old errors. */
    aster_idf_ui_before_app();
    aster_idf_ui_after_app(ASTER_OK);
    pump(120);
    if (find_label(home, "版本不支持，请更新应用") || find_label(home, "内存不足，稍后重试"))
        return 20;
    aster_idf_ui_before_app();
    aster_idf_ui_after_app(ASTER_ECANCELLED);
    pump(120);
    if (find_label(home, "启动失败，请重试"))
        return 21;
    puts(
        "PASS native FLUX render, pull-down gesture, APP overlay freeze/restore and panel-canvas hint fallback");
    return 0;
}
