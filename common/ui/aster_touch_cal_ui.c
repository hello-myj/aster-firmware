/* SPDX-License-Identifier: MIT */
#include "aster_touch_cal_ui.h"
#include "aster_touch_cal.h"
#include "aster_device.h"
#include "ui_controls.h"
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

enum { MENU, COLLECT, CHECK, REVIEW };
enum { CHECK_POINTS = 5, TAPS = 2 };
static atomic_bool show_requested;

static struct {
    lv_obj_t *panel;
    aster_cal_profile_t old, candidate;
    aster_cal_point_t samples[ASTER_CAL_POINTS], first, down;
    uint32_t valid;
    uint16_t w, h;
    unsigned stage, index, repeats, raw_hits, adjusted_hits, raw_error, adjusted_error, score;
    bool old_enabled, pressed, retry, error;
} cal;

static unsigned delta(unsigned a, unsigned b)
{
    return a > b ? a - b : b - a;
}

static unsigned error_distance(aster_cal_point_t a, aster_cal_point_t b)
{
    const unsigned dx = delta(a.x, b.x), dy = delta(a.y, b.y);
    return dx > dy ? dx : dy;
}

void aster_touch_cal_ui_request(void)
{
    atomic_store(&show_requested, true);
}

bool aster_touch_cal_ui_requested(void)
{
    return atomic_exchange(&show_requested, false);
}

static aster_cal_point_t target(void)
{
    if (cal.stage == COLLECT)
        return aster_cal_target(cal.w, cal.h, cal.index);
    const int x = cal.w / 2, y = cal.h / 2;
    const int inset_x = cal.w / 12, inset_y = cal.h / 12;
    switch (cal.index) {
    case 1: return (aster_cal_point_t){inset_x, y};
    case 2: return (aster_cal_point_t){cal.w - 1 - inset_x, y};
    case 3: return (aster_cal_point_t){x, inset_y};
    case 4: return (aster_cal_point_t){x, cal.h - 1 - inset_y};
    default: return (aster_cal_point_t){x, y};
    }
}

static aster_ui_rect_t button_rect(unsigned index)
{
    const int margin = cal.w / 6, gap = cal.w / 25;
    const int width = (cal.w - 2 * margin - gap) / 2;
    const int height = LV_MAX(34, cal.h / 10);
    return (aster_ui_rect_t){margin + (int)index * (width + gap), cal.h * 5 / 8,
                            width, height};
}

static bool can_save(void)
{
    return cal.score > 0 && cal.adjusted_hits >= cal.raw_hits &&
           cal.adjusted_error <= cal.raw_error;
}

static void label(const char *text, int y, int size, uint32_t color)
{
    lv_obj_t *object = aster_ui_control_label(cal.panel, text, cal.w - 28, size, color);
    lv_obj_set_pos(object, 14, y);
    lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
}

static void bar(int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *item = lv_obj_create(cal.panel);
    lv_obj_remove_style_all(item);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_size(item, w, h);
    lv_obj_set_style_bg_color(item, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
}

static void draw(void)
{
    const uint32_t fg = 0xe7edf5, accent = 0xdbef77;
    const aster_ui_metrics_t m = aster_ui_metrics(cal.w, cal.h);
    const int line = lv_font_get_line_height(aster_ui_font(m.body_font));
    char status[100];
    lv_obj_clean(cal.panel);
    label("触摸校准", cal.h / 9, m.title_font, fg);
    const char *left = "取消", *right = "跳过";
    if (cal.stage == MENU) {
        label(cal.old_enabled ? "已启用校准" : "当前使用原始坐标", cal.h / 3, m.body_font, accent);
        label("完成后可查看对比并保存", cal.h / 3 + line * 2, m.body_font, fg);
        left = cal.old_enabled ? "恢复默认" : "返回";
        right = "开始校准";
        if (cal.old_enabled) {
            aster_ui_action_button(cal.panel,
                (aster_ui_rect_t){12, 12, LV_MAX(52, cal.w / 5), m.tap}, &m,
                "返回", 0x242d36, 0x344757, fg, NULL, NULL);
        }
    } else if (cal.stage == REVIEW) {
        snprintf(status, sizeof(status), "原设置 %u/%u  新设置 %u/%u",
                 cal.raw_hits, TAPS * CHECK_POINTS, cal.adjusted_hits, TAPS * CHECK_POINTS);
        label(status, cal.h / 3, m.body_font, accent);
        label(cal.error ? "保存失败，请检查 SD 卡" :
              can_save() ? "保存后应用到系统和 APP" : "本次数据不足或偏差未改善",
              cal.h / 3 + line * 2, m.body_font, fg);
        right = can_save() ? "保存" : "重测";
    } else {
        snprintf(status, sizeof(status), "%s %u/%u  ·  第 %u 次",
                 cal.stage == COLLECT ? "取样" : "验证", cal.index + 1,
                 cal.stage == COLLECT ? ASTER_CAL_POINTS : CHECK_POINTS, cal.repeats + 1);
        label(status, cal.h / 9 + line * 2, m.body_font, accent);
        label(cal.retry ? "落点变化较大，请重新点" : "轻点黄色十字两次",
              cal.h / 9 + line * 3, m.body_font, fg);
        const aster_cal_point_t p = target();
        bar(p.x - 8, p.y, 17, 2, accent);
        bar(p.x, p.y - 8, 2, 17, accent);
        if (cal.stage == CHECK)
            right = NULL;
    }
    if (cal.error && cal.stage == MENU)
        label("无法保存，请检查 SD 卡", cal.h / 2, m.body_font, accent);
    aster_ui_action_button(cal.panel, button_rect(0), &m, left, 0x242d36, 0x344757,
                           fg, NULL, NULL);
    if (right)
        aster_ui_action_button(cal.panel, button_rect(1), &m, right, 0x35462d, 0x536f42,
                               fg, NULL, NULL);
}

static void on_delete(lv_event_t *event)
{
    (void)event;
    cal.panel = NULL;
    aster_touch_cal_sampling(false);
}

bool aster_touch_cal_ui_active(void)
{
    return cal.panel != NULL;
}

void aster_touch_cal_ui_close(void)
{
    if (cal.panel)
        lv_obj_delete(cal.panel);
}

void aster_touch_cal_ui_open(lv_obj_t *root)
{
    if (cal.panel || !root)
        return;
    aster_display_info_t info;
    if (aster_device_display_get_info(0, &info) ||
        !aster_device_input_touch_available() || info.width < 160 || info.height < 160 ||
        info.width > 2048 || info.height > 2048 ||
        info.width > info.height || aster_device_display_rotation_get() > 0)
        return;
    memset(&cal, 0, sizeof(cal));
    cal.w = info.width;
    cal.h = info.height;
    cal.old_enabled = aster_touch_cal_current(&cal.old);
    if (cal.old_enabled && (cal.old.width != cal.w || cal.old.height != cal.h))
        cal.old_enabled = false;
    cal.panel = lv_obj_create(root);
    lv_obj_remove_style_all(cal.panel);
    lv_obj_set_size(cal.panel, cal.w, cal.h);
    lv_obj_set_pos(cal.panel, 0, 0);
    lv_obj_clear_flag(cal.panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(cal.panel, lv_color_hex(0x0d1820), 0);
    lv_obj_set_style_bg_opa(cal.panel, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(cal.panel, on_delete, LV_EVENT_DELETE, NULL);
    lv_obj_move_foreground(cal.panel);
    draw();
}

static void restart(void)
{
    cal.stage = COLLECT;
    cal.index = cal.repeats = cal.raw_hits = cal.adjusted_hits = 0;
    cal.raw_error = cal.adjusted_error = cal.valid = 0;
    cal.retry = cal.error = false;
    memset(cal.samples, 0, sizeof(cal.samples));
    aster_touch_cal_sampling(true);
}

static void advance(void)
{
    cal.index++;
    cal.repeats = 0;
    cal.retry = false;
    if (cal.stage == COLLECT && cal.index == ASTER_CAL_POINTS) {
        cal.score = aster_cal_fit(&cal.candidate, cal.w, cal.h, cal.samples, cal.valid);
        cal.stage = CHECK;
        cal.index = 0;
    } else if (cal.stage == CHECK && cal.index == CHECK_POINTS) {
        cal.stage = REVIEW;
    }
}

static void record(aster_cal_point_t p, aster_cal_point_t up)
{
    const aster_cal_point_t aim = target();
    if (error_distance(p, aim) > LV_MIN(cal.w, cal.h) / 6u) {
        cal.retry = true;
        cal.repeats = 0;
        return;
    }
    if (cal.stage == COLLECT) {
        if (!cal.repeats || error_distance(p, cal.first) > LV_MAX(10u, cal.w / 32u)) {
            cal.retry = cal.repeats != 0;
            cal.first = p;
            cal.repeats = 1;
            return;
        }
        cal.samples[cal.index] = (aster_cal_point_t){
            (cal.first.x + p.x + 1) / 2, (cal.first.y + p.y + 1) / 2};
        cal.valid |= 1u << cal.index;
    } else {
        const aster_cal_point_t old_down = cal.old_enabled ? aster_cal_apply(&cal.old, p) : p;
        const aster_cal_point_t old_up = cal.old_enabled ? aster_cal_apply(&cal.old, up) : up;
        const aster_cal_point_t new_down = aster_cal_apply(&cal.candidate, p);
        const aster_cal_point_t new_up = aster_cal_apply(&cal.candidate, up);
        const unsigned old_error = LV_MAX(error_distance(old_down, aim), error_distance(old_up, aim));
        const unsigned new_error = LV_MAX(error_distance(new_down, aim), error_distance(new_up, aim));
        const unsigned radius = LV_MAX(8u, LV_MIN(cal.w, cal.h) / 40u);
        cal.raw_error += old_error;
        cal.adjusted_error += new_error;
        cal.raw_hits += old_error <= radius;
        cal.adjusted_hits += new_error <= radius;
        if (++cal.repeats < TAPS) {
            cal.retry = false;
            return;
        }
    }
    advance();
}

bool aster_touch_cal_ui_feed(const aster_touch_evt_t *event)
{
    if (!cal.panel)
        return false;
    if (event->x >= cal.w || event->y >= cal.h ||
        (event->contact_mask & (event->contact_mask - 1))) {
        cal.pressed = false;
        return true;
    }
    if (event->action == ASTER_TOUCH_DOWN) {
        cal.pressed = true;
        cal.down = (aster_cal_point_t){event->x, event->y};
        return true;
    }
    if (event->action != ASTER_TOUCH_UP || !cal.pressed)
        return true;
    cal.pressed = false;
    const aster_cal_point_t up = {event->x, event->y};
    if (error_distance(up, cal.down) > LV_MAX(10u, cal.w / 32u))
        return true;
    if (cal.stage == MENU && cal.old_enabled) {
        const aster_ui_metrics_t m = aster_ui_metrics(cal.w, cal.h);
        const aster_ui_rect_t back = {12, 12, LV_MAX(52, cal.w / 5), m.tap};
        if (aster_ui_contains(back, cal.down.x, cal.down.y) && aster_ui_contains(back, up.x, up.y)) {
            aster_touch_cal_ui_close();
            return true;
        }
    }
    const aster_ui_rect_t left = button_rect(0), right = button_rect(1);
    if (aster_ui_contains(left, cal.down.x, cal.down.y) && aster_ui_contains(left, up.x, up.y)) {
        if (cal.stage == MENU && cal.old_enabled) {
            if (aster_touch_cal_reset()) {
                cal.error = true;
                draw();
            } else {
                aster_touch_cal_ui_close();
            }
        } else {
            aster_touch_cal_ui_close();
        }
        return true;
    }
    if (aster_ui_contains(right, cal.down.x, cal.down.y) && aster_ui_contains(right, up.x, up.y)) {
        if (cal.stage == MENU || (cal.stage == REVIEW && !can_save()))
            restart();
        else if (cal.stage == COLLECT)
            advance();
        else if (cal.stage == REVIEW) {
            if (!aster_touch_cal_save(&cal.candidate)) {
                aster_touch_cal_ui_close();
                return true;
            }
            cal.error = true;
        }
    } else if (cal.stage == COLLECT || cal.stage == CHECK) {
        record(cal.down, up);
    }
    draw();
    return true;
}
