/* SPDX-License-Identifier: MIT */
#ifndef ASTER_UI_LAYOUT_H
#define ASTER_UI_LAYOUT_H

#include <stdbool.h>

typedef struct { int x, y, w, h; } aster_ui_rect_t;

typedef struct {
    int scale, margin, gap, tap, body_font, title_font, content_w;
} aster_ui_metrics_t;

static inline int aster_ui_scale(int width, int height)
{
    const int shorter = width < height ? width : height;
    return shorter <= 360 ? 100 : shorter >= 720 ? 200 : shorter * 100 / 360;
}

static inline int aster_ui_px(int scale, int pixels)
{
    return (pixels * scale + 50) / 100;
}

static inline aster_ui_metrics_t aster_ui_metrics(int width, int height)
{
    const int scale = aster_ui_scale(width, height);
    const int margin = aster_ui_px(scale, 12);
    const int available = width - 2 * margin;
    const int limit = aster_ui_px(scale, 400);
    return (aster_ui_metrics_t){scale, margin, aster_ui_px(scale, 8), aster_ui_px(scale, 44),
                                aster_ui_px(scale, 16), aster_ui_px(scale, 20),
                                available < limit ? available : limit};
}

static inline bool aster_ui_contains(aster_ui_rect_t box, int x, int y)
{
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

static inline aster_ui_rect_t aster_ui_action_pair(int width, int gap, int height, bool right)
{
    const int left_width = (width - gap) / 2;
    return right ? (aster_ui_rect_t){left_width + gap, 0, width - gap - left_width, height}
                 : (aster_ui_rect_t){0, 0, left_width, height};
}

typedef struct {
    aster_ui_rect_t stage, caption, launch, track, previous, next;
    int status_h;
    bool compact, narrow_portrait;
} aster_ui_launcher_home_t;

static inline int aster_ui_launcher_status_height(int width, int height)
{
    const int base = aster_ui_px(aster_ui_scale(width, height), 33);
    const int minimum = base > 44 ? base : 44;
    return height / 12 > minimum ? height / 12 : minimum;
}

/* Coordinates relative to the launcher view below its status bar. */
static inline aster_ui_launcher_home_t aster_ui_launcher_home(int width, int height, int status_h,
                                                             int caption_h)
{
    const aster_ui_metrics_t m = aster_ui_metrics(width, height);
    const int design_tap = aster_ui_px(m.scale, 33);
    const int tap = design_tap > 44 ? design_tap : 44;
    const bool compact = height - status_h < 6 * tap + 2 * m.gap;
    const bool narrow_portrait = compact && width < 320 && height > width;
    const int home_status_h = narrow_portrait ? m.body_font + m.gap / 2 : status_h;
    const int body_h = height - home_status_h;
    const int track_h = narrow_portrait ? tap - m.margin : tap;
    const int arrow_w = narrow_portrait ? track_h : tap;
    const int arrow_margin = narrow_portrait ? 0 : m.margin;
    const int bottom_gap = narrow_portrait ? m.gap / 4 : compact ? m.gap : 0;
    const int footer = body_h - tap - bottom_gap;
    const int launch_y = compact ? footer : footer - tap;
    const int content_x = narrow_portrait ? m.margin + m.gap / 2 : width * 17 / 320;
    const int side = narrow_portrait ? arrow_w
                                    : compact ? arrow_margin + arrow_w + m.gap : content_x;
    const int stage_y = narrow_portrait ? tap - m.gap - m.gap / 2
                                        : tap + m.gap + (compact ? 0 : m.gap / 2);
    const int caption_y = launch_y - m.gap / 2 - caption_h;
    const int height_for_stage = caption_y - stage_y;
    return (aster_ui_launcher_home_t){
        .stage = {0, stage_y, width, height_for_stage > 0 ? height_for_stage : 1},
        .caption = {content_x, caption_y, width - 2 * content_x, caption_h},
        .launch = {side, launch_y, width - 2 * side, tap},
        .track = {side, launch_y + (tap - track_h) / 2, width - 2 * side, track_h},
        .previous = {arrow_margin, footer, arrow_w, tap},
        .next = {width - arrow_margin - arrow_w, footer, arrow_w, tap},
        .status_h = home_status_h,
        .compact = compact,
        .narrow_portrait = narrow_portrait,
    };
}

#endif
