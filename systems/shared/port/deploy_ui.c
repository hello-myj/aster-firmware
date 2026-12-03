/* SPDX-License-Identifier: MIT. Shared serial-deployment overlay, UI worker only. */
#include "aster_deploy_ui.h"
#include "aster_deploy.h"
#include "aster_device.h"
#include "aster_os.h"
#include "ui_lvgl.h"
#include "ui_font.h"
#include "ui_controls.h"
#include "touch_ui.h"
#include "gesture.h"
#include <stdio.h>
static lv_obj_t *root, *title, *stage, *bar, *detail, *clock_label, *button;
static aster_deploy_snapshot shown;
static struct aster_touch_ui_state touch;
static uint64_t last_draw;

static void dismiss(lv_event_t *e)
{
    (void)e;
    aster_deploy_dismiss(shown.generation);
}

void aster_deploy_ui_close(void)
{
    if (root) {
        lv_obj_delete(root);
        root = NULL;
        aster_ui_lvgl_pointer(0, 0, 0);
        aster_gesture_reset();
        aster_touch_ui_reset(&touch);
    }
}

bool aster_deploy_ui_tick(void)
{
    aster_deploy_snapshot s;
    if (!aster_deploy_get(&s)) {
        aster_deploy_ui_close();
        return false;
    }
    if (!root) {
        aster_ui_lvgl_resync_window();
        int w = aster_ui_lvgl_layout_width(), h = aster_ui_lvgl_layout_height();
        if (!aster_ui_lvgl_screen())
            return false;
        const aster_ui_metrics_t m = aster_ui_metrics(w, h);
        const int x = (w - m.content_w) / 2;
        const int y = m.margin + m.tap;
        const int footer = h - m.margin - m.tap;
        root = aster_ui_container(lv_layer_top(), (aster_ui_rect_t){0, 0, w, h});
        lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(root, lv_color_hex(0xf2f5fa), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        title = aster_ui_page_title(root, (aster_ui_rect_t){x, m.gap, m.content_w, m.tap},
                                   &m, "串口传输与安装", 0x203048);
        lv_obj_t *body = aster_ui_scroll_column(root,
            (aster_ui_rect_t){x, y, m.content_w, footer - y - m.gap}, m.gap);
        stage = aster_ui_control_label(body, "", m.content_w, m.body_font, 0x203048);
        bar = lv_bar_create(body);
        lv_obj_set_size(bar, m.content_w, aster_ui_px(m.scale, 12));
        lv_bar_set_range(bar, 0, 1000);
        detail = aster_ui_control_label(body, "", m.content_w, m.body_font, 0x203048);
        clock_label = aster_ui_control_label(body, "", m.content_w, m.body_font, 0x203048);
        button = aster_ui_action_button(root, (aster_ui_rect_t){x, footer, m.content_w, m.tap},
                    &m, "返回桌面", 0x2466dc, 0x214d90, 0xf2f5fa, dismiss, NULL);
        aster_touch_ui_reset(&touch);
        last_draw = 0;
    }
    uint64_t now = aster_os_uptime_ms();
    if (now - last_draw >= 100 || shown.phase != s.phase || shown.generation != s.generation) {
        static const char *names[] = {"",
                                      "正在接收文件",
                                      "正在校验文件",
                                      "文件接收完成，等待安装",
                                      "正在检查安装包",
                                      "正在复制程序和资源",
                                      "正在同步文件",
                                      "正在提交安装结果",
                                      "安装成功",
                                      "安装失败"};
        bool result = s.phase == ASTER_DEPLOY_DONE || s.phase == ASTER_DEPLOY_ERROR;
        bool transfer_error = s.error && (s.failed_phase == ASTER_DEPLOY_RECEIVE ||
                                          s.failed_phase == ASTER_DEPLOY_VERIFY);
        lv_label_set_text(
            title, result ? (s.error ? (transfer_error ? "传输失败" : "安装失败") : "安装成功")
                          : "串口传输与安装");
        lv_label_set_text(stage, names[s.phase]);
        char line[240];
        unsigned percent =
            s.total ? (unsigned)((s.done > s.total ? s.total : s.done) * 100 / s.total) : 0;
        snprintf(line, sizeof(line), "%u%%  %llu / %llu KiB\n%.120s", percent,
                 (unsigned long long)(s.done / 1024), (unsigned long long)(s.total / 1024), s.file);
        lv_label_set_text(detail, line);
        if (s.error)
            snprintf(line, sizeof(line), "错误 %d  ·  用时 %u 秒", s.error,
                     (unsigned)((now - s.since_ms) / 1000));
        else
            snprintf(line, sizeof(line), "用时 %u 秒", (unsigned)((now - s.since_ms) / 1000));
        lv_label_set_text(clock_label, line);
        lv_bar_set_value(bar, s.phase == ASTER_DEPLOY_DONE ? 1000 : (int)(percent * 10),
                         LV_ANIM_OFF);
        if (result || s.phase == ASTER_DEPLOY_RECEIVED)
            lv_obj_remove_flag(button, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
        shown = s;
        last_draw = now;
    }
    aster_touch_evt_t events[16];
    lv_indev_t *pointer = aster_ui_lvgl_indev();
    for (unsigned batch = 0; batch < 4; batch++) {
        int n = aster_device_input_poll(events, 16);
        if (n <= 0)
            break;
        uint32_t masks[16];
        for (int i = 0; i < n; i++)
            masks[i] = events[i].contact_mask;
        aster_touch_ui_begin_batch(&touch, masks, (uint8_t)n);
        for (int i = 0; i < n; i++) {
            struct aster_touch_ui_decision d = aster_touch_ui_accept(
                &touch, (uint8_t)i, events[i].action, events[i].slot, events[i].contact_mask);
            if (d.release_pointer)
                aster_ui_lvgl_pointer(0, 0, 0);
            if (d.route)
                aster_ui_lvgl_pointer(events[i].x, events[i].y, events[i].action != 3);
            if (pointer)
                lv_indev_read(pointer);
        }
    }
    if (aster_ui_fonts_poll())
        lv_obj_invalidate(root);
    aster_ui_lvgl_request_frame();
    aster_ui_lvgl_pump();
    return true;
}
