/* SPDX-License-Identifier: MIT */
#ifndef ASTER_UI_SLIDER_H
#define ASTER_UI_SLIDER_H

#include <stdlib.h>
#include <lvgl.h>
#include "ui_layout.h"

/* Decide the stroke before LVGL's slider class sees PRESSING/RELEASED.
 * A vertical stroke must never briefly change the value (which would also
 * disable LVGL's vertical scroll chain). Taps retain normal track selection. */
struct slider_axis_state {
    lv_point_t origin, last;
    uint8_t axis, horizontal_samples;
    int peak, vertical_slop, horizontal_slop;
};

static inline void slider_axis_guard(lv_event_t *event)
{
    lv_indev_t *indev = lv_indev_active();
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER)
        return;
    struct slider_axis_state *state = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &state->origin);
        state->last = state->origin;
        state->axis = state->horizontal_samples = 0;
        state->peak = 0;
        return;
    }
    if (code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST)
        return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    int dx = abs(point.x - state->origin.x), dy = abs(point.y - state->origin.y);
    state->peak = MAX(state->peak, MAX(dx, dy));
    if (!state->axis) {
        if (code == LV_EVENT_PRESS_LOST)
            state->axis = 2;
        else if (dy >= state->vertical_slop && dy >= dx)
            state->axis = 2;
        else if (dx >= state->horizontal_slop && dx >= 2 * dy) {
            /* Timer repeats at one coordinate do not confirm a horizontal stroke. */
            if (point.x != state->last.x)
                state->horizontal_samples++;
            if (state->horizontal_samples >= 2 || code == LV_EVENT_RELEASED)
                state->axis = 1;
        } else
            state->horizontal_samples = 0;
        /* A moved but undecided release is a canceled drag, never a track tap. */
        if (code == LV_EVENT_RELEASED && !state->axis && state->peak >= state->vertical_slop)
            state->axis = 2;
    }
    state->last = point;
    if (state->axis == 2 || (code == LV_EVENT_PRESSING && !state->axis))
        lv_event_stop_processing(event);
}

static inline void aster_ui_slider_prepare(lv_obj_t *slider, struct slider_axis_state *state,
                                           const aster_ui_metrics_t *metrics, int track_height)
{
    const int vertical = aster_ui_px(metrics->scale, 6);
    const int horizontal = aster_ui_px(metrics->scale, 9);
    *state = (struct slider_axis_state){.vertical_slop = vertical < 8 ? 8 : vertical,
                                       .horizontal_slop = horizontal < 12 ? 12 : horizontal};
    lv_obj_set_ext_click_area(slider, track_height < metrics->tap ? (metrics->tap - track_height + 1) / 2 : 0);
    lv_obj_add_flag(slider, LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_remove_flag(slider, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_add_event_cb(slider, slider_axis_guard, LV_EVENT_ALL | LV_EVENT_PREPROCESS, state);
}

#endif
