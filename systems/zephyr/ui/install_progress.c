#include "aster_device.h"
/* SPDX-License-Identifier: MIT. Cooperative install UI on the existing worker. */
#include "install_progress.h"
#include "install_progress_view.h"
#include "ui_lvgl.h"
#include "ui_font.h"
#include "aster_platform.h"
#include "touch_ui.h"
#include "gesture.h"
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
static aster_install_view_t view;
static uint32_t since, last_pump, last_draw;
static int previous = -1;
static struct aster_touch_ui_state touch_state;

static void create(void)
{
    aster_ui_lvgl_resync_window();
    lv_obj_t *screen = aster_ui_lvgl_screen();
    if (!screen)
        return;
    aster_install_view_create(&view, screen, aster_ui_lvgl_layout_width(),
                              aster_ui_lvgl_layout_height(), 0xf2f5fa, 0x26364c,
                              0x2466dc, 0xdce4f0);
    since = lv_tick_get();
    last_pump = last_draw = since - 1000;
    previous = -1;
    aster_touch_ui_reset(&touch_state);
}

void aster_ui_install_progress(void *context, aster_install_phase phase, uint64_t done,
                               uint64_t total, const char *file)
{
    (void)context;
    if (!view.root)
        create();
    if (!view.root)
        return;
    static uint32_t diagnostic_at;
    if (lv_tick_get() - diagnostic_at >= 5000 || (int)phase != previous) {
        size_t unused = 0;
        (void)k_thread_stack_space_get(k_current_get(), &unused);
        printk("INSTALL phase=%u copied=%llu/%llu stack_free=%u\n", (unsigned)phase,
               (unsigned long long)done, (unsigned long long)total, (unsigned)unused);
        diagnostic_at = lv_tick_get();
    }
    uint32_t now = lv_tick_get();
    if (now - last_pump < 50 && (int)phase == previous)
        return;
    last_pump = now;
    lv_indev_t *pointer = aster_ui_lvgl_indev();
    aster_touch_evt_t events[16];
    for (unsigned batch = 0; batch < 4; batch++) {
        int n = aster_device_input_poll(events, 16);
        if (n <= 0)
            break;
        uint32_t masks[16];
        for (int i = 0; i < n; i++)
            masks[i] = events[i].contact_mask;
        aster_touch_ui_begin_batch(&touch_state, masks, (uint8_t)n);
        for (int i = 0; i < n; i++) {
            struct aster_touch_ui_decision d = aster_touch_ui_accept(
                &touch_state, (uint8_t)i, events[i].action, events[i].slot, events[i].contact_mask);
            if (d.release_pointer) {
                lv_indev_wait_release(pointer);
                aster_ui_lvgl_pointer(0, 0, 0);
            }
            if (d.route)
                aster_ui_lvgl_pointer(events[i].x, events[i].y, events[i].action != ASTER_TOUCH_UP);
            if (pointer)
                lv_indev_read(pointer);
        }
    }
    if (now - last_draw >= 200 || (int)phase != previous) {
        aster_install_view_update(&view, phase, done, total, now - since, file);
        previous = (int)phase;
        last_draw = now;
    }
    if (aster_ui_fonts_poll())
        lv_obj_invalidate(view.root);
    aster_ui_lvgl_request_frame();
    aster_ui_lvgl_pump();
}

void aster_ui_install_end(void)
{
    if (!view.root)
        return;
    lv_obj_delete(view.root);
    view = (aster_install_view_t){0};
    aster_ui_lvgl_pointer(0, 0, 0);
    lv_indev_wait_release(aster_ui_lvgl_indev());
    aster_gesture_reset();
    aster_touch_ui_reset(&touch_state);
}
