/* SPDX-License-Identifier: MIT */
#ifndef ASTER_TOUCH_CAL_UI_H
#define ASTER_TOUCH_CAL_UI_H

#include "aster_platform.h"
#include <lvgl.h>

void aster_touch_cal_ui_open(lv_obj_t *root);
void aster_touch_cal_ui_close(void);
bool aster_touch_cal_ui_active(void);
bool aster_touch_cal_ui_feed(const aster_touch_evt_t *event);
void aster_touch_cal_ui_request(void);
bool aster_touch_cal_ui_requested(void);

#endif
