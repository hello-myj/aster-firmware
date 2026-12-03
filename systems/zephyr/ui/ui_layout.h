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
    aster_ui_rect_t stage, caption, launch, previous, next;
    bool compact;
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
    const int body_h = height - status_h;
    const int design_tap = aster_ui_px(m.scale, 33);
    const int tap = design_tap > 44 ? design_tap : 44;
    const bool compact = body_h < 6 * tap + 2 * m.gap;
    const int footer = body_h - tap - (compact ? m.gap : 0);
    const int launch_y = compact ? footer : footer - tap;
    const int side = compact ? m.margin + tap + m.gap : width * 17 / 320;
    const int stage_y = tap + (compact ? m.gap : m.gap + m.gap / 2);
    const int caption_y = launch_y - m.gap / 2 - caption_h;
    const int height_for_stage = caption_y - stage_y;
    return (aster_ui_launcher_home_t){
        .stage = {0, stage_y, width, height_for_stage > 0 ? height_for_stage : 1},
        .caption = {width * 17 / 320, caption_y, width - 2 * (width * 17 / 320), caption_h},
        .launch = {side, launch_y, width - 2 * side, tap},
        .previous = {m.margin, footer, tap, tap},
        .next = {width - m.margin - tap, footer, tap, tap},
        .compact = compact,
    };
}

#endif
