/* SPDX-License-Identifier: MIT */
#ifndef ASTER_UI_CONTROLS_H
#define ASTER_UI_CONTROLS_H

#include <stdint.h>
#include <string.h>
#include <lvgl.h>
#include "ui_font.h"
#include "ui_layout.h"

static inline void aster_ui_place(lv_obj_t *obj, aster_ui_rect_t rect)
{
    lv_obj_set_pos(obj, rect.x, rect.y);
    lv_obj_set_size(obj, rect.w, rect.h);
}

static inline lv_obj_t *aster_ui_container(lv_obj_t *parent, aster_ui_rect_t rect)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    aster_ui_place(obj, rect);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static inline lv_obj_t *aster_ui_scroll_column(lv_obj_t *parent, aster_ui_rect_t rect, int gap)
{
    lv_obj_t *obj = aster_ui_container(parent, rect);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(obj, gap, 0);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(obj, LV_DIR_VER);
    return obj;
}

static inline lv_obj_t *aster_ui_control_label(lv_obj_t *parent, const char *text, int width,
                                               int px, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_width(obj, width);
    lv_obj_set_style_text_font(obj, aster_ui_font(px), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    aster_ui_font_warm(px, text);
    lv_label_set_text(obj, text);
    return obj;
}

static inline void aster_ui_update_label(lv_obj_t *label, const char *text, int font_px)
{
    if (label && strcmp(lv_label_get_text(label), text) != 0) {
        aster_ui_font_warm(font_px, text);
        lv_label_set_text(label, text);
    }
}

static inline lv_obj_t *aster_ui_action_button(lv_obj_t *parent, aster_ui_rect_t rect,
                                                const aster_ui_metrics_t *m, const char *text,
                                                uint32_t bg, uint32_t pressed, uint32_t fg,
                                                lv_event_cb_t callback, void *data)
{
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_remove_style_all(obj);
    aster_ui_place(obj, rect);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(obj, m->gap, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(pressed), LV_STATE_PRESSED);
    if (text) {
        lv_obj_t *label = aster_ui_control_label(obj, text, rect.w - m->gap, m->body_font, fg);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(label);
    }
    if (callback)
        lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, data);
    return obj;
}

static inline lv_obj_t *aster_ui_page_title(lv_obj_t *parent, aster_ui_rect_t rect,
                                            const aster_ui_metrics_t *m, const char *title,
                                            uint32_t color)
{
    lv_obj_t *label = aster_ui_control_label(parent, title, rect.w, m->title_font, color);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, rect.x,
                 rect.y + (rect.h - lv_font_get_line_height(aster_ui_font(m->title_font))) / 2);
    return label;
}

/* The card owns its scrollable message and the stationary action row. */
static inline lv_obj_t *aster_ui_confirm_card(lv_obj_t *parent, int width, int height, bool extra_action,
                                             const char *title, const char *name,
                                             const char *message, uint32_t bg,
                                             uint32_t fg, uint32_t dim, uint32_t accent)
{
    const aster_ui_metrics_t m = aster_ui_metrics(width, height);
    const int w = m.content_w;
    const int extra = extra_action ? m.tap + m.gap : 0;
    int h = aster_ui_px(m.scale, 224) + extra;
    if (h > height - 2 * m.margin)
        h = height - 2 * m.margin;
    lv_obj_t *card = aster_ui_container(parent, (aster_ui_rect_t){(width - w) / 2,
                                               (height - h) / 2, w, h});
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, m.gap * 2, 0);
    lv_obj_t *text = aster_ui_scroll_column(card, (aster_ui_rect_t){m.margin, m.margin,
         w - m.margin * 2, h - m.margin * 2 - m.tap - m.gap - extra}, m.gap);
    const int line_w = w - m.margin * 2;
    aster_ui_control_label(text, title, line_w, m.title_font, accent);
    if (name && *name)
        aster_ui_control_label(text, name, line_w, m.body_font, fg);
    aster_ui_control_label(text, message, line_w, m.body_font, dim);
    return card;
}

static inline aster_ui_rect_t aster_ui_confirm_action(const lv_obj_t *card,
                                                      const aster_ui_metrics_t *m, bool right)
{
    aster_ui_rect_t rect = aster_ui_action_pair(lv_obj_get_width(card) - m->margin * 2,
                                                m->gap, m->tap, right);
    rect.x += m->margin;
    rect.y = lv_obj_get_height(card) - m->margin - m->tap;
    return rect;
}

#endif
