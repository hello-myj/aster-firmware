/* SPDX-License-Identifier: MIT */
#ifndef ASTER_INSTALL_PROGRESS_VIEW_H
#define ASTER_INSTALL_PROGRESS_VIEW_H

#include <stdio.h>
#include "aster_deploy.h"
#include "ui_controls.h"

typedef struct {
    lv_obj_t *root, *body, *stage, *progress, *bar, *timing, *file, *details;
    int body_font;
} aster_install_view_t;

static inline void aster_install_view_details(lv_event_t *event)
{
    aster_install_view_t *view = lv_event_get_user_data(event);
    bool show = lv_obj_has_flag(view->file, LV_OBJ_FLAG_HIDDEN);
    if (show)
        lv_obj_remove_flag(view->file, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(view->file, LV_OBJ_FLAG_HIDDEN);
    aster_ui_update_label(view->details, show ? "收起详情" : "查看详情", view->body_font);
    if (show)
        lv_obj_scroll_to_view_recursive(view->file, LV_ANIM_OFF);
}

static inline void aster_install_view_create(aster_install_view_t *view, lv_obj_t *parent,
                                             int width, int height, uint32_t bg, uint32_t fg,
                                             uint32_t accent, uint32_t surface)
{
    const aster_ui_metrics_t m = aster_ui_metrics(width, height);
    const int x = (width - m.content_w) / 2;
    const int body_y = m.margin + m.tap;
    const int footer = height - m.margin - m.tap;
    *view = (aster_install_view_t){.body_font = m.body_font};
    view->root = aster_ui_container(parent, (aster_ui_rect_t){0, 0, width, height});
    lv_obj_add_flag(view->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(view->root, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
    aster_ui_page_title(view->root, (aster_ui_rect_t){x, m.gap, m.content_w, m.tap},
                        &m, "正在安装应用", fg);
    view->body = aster_ui_scroll_column(view->root,
        (aster_ui_rect_t){x, body_y, m.content_w, footer - body_y - m.gap}, m.gap);
    view->stage = aster_ui_control_label(view->body, "正在检查安装包", m.content_w, m.body_font, fg);
    view->bar = lv_bar_create(view->body);
    lv_obj_set_size(view->bar, m.content_w, aster_ui_px(m.scale, 12));
    lv_bar_set_range(view->bar, 0, 1000);
    lv_obj_set_style_bg_color(view->bar, lv_color_hex(surface), LV_PART_MAIN);
    lv_obj_set_style_bg_color(view->bar, lv_color_hex(accent), LV_PART_INDICATOR);
    view->progress = aster_ui_control_label(view->body, "准备中…", m.content_w, m.body_font, fg);
    view->timing = aster_ui_control_label(view->body, "", m.content_w, m.body_font, fg);
    view->file = aster_ui_control_label(view->body, "", m.content_w, m.body_font, fg);
    lv_obj_add_flag(view->file, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *button = aster_ui_action_button(view->root,
        (aster_ui_rect_t){x, footer, m.content_w, m.tap}, &m, "查看详情", surface, accent, fg,
        aster_install_view_details, view);
    view->details = lv_obj_get_child(button, 0);
}

static inline void aster_install_view_update(aster_install_view_t *view, aster_install_phase phase,
                                             uint64_t done, uint64_t total, uint64_t elapsed_ms,
                                             const char *file)
{
    static const char *const names[] = {"正在检查安装包", "正在复制资源", "正在同步文件",
                                         "正在提交版本", "安装完成"};
    const unsigned index = (unsigned)phase <= ASTER_INSTALL_DONE ? (unsigned)phase : ASTER_INSTALL_CHECK;
    aster_ui_update_label(view->stage, names[index], view->body_font);
    unsigned value = total ? (unsigned)((done > total ? total : done) * 990 / total) : 0;
    if (phase == ASTER_INSTALL_COMMIT)
        value = 990;
    if (phase == ASTER_INSTALL_DONE)
        value = 1000;
    lv_bar_set_value(view->bar, value, LV_ANIM_OFF);
    char text[128];
    if (total || phase == ASTER_INSTALL_DONE)
        snprintf(text, sizeof(text), "%u%% · %llu / %llu KiB", value / 10,
                 (unsigned long long)(done / 1024), (unsigned long long)(total / 1024));
    else
        snprintf(text, sizeof(text), "准备中…");
    aster_ui_update_label(view->progress, text, view->body_font);
    snprintf(text, sizeof(text), "用时 %llu 秒", (unsigned long long)(elapsed_ms / 1000));
    aster_ui_update_label(view->timing, text, view->body_font);
    const char *base = file ? strrchr(file, '/') : NULL;
    aster_ui_update_label(view->file, base ? base + 1 : file ? file : "", view->body_font);
}

#endif
