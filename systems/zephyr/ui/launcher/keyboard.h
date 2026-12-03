/* SPDX-License-Identifier: MIT */
#ifndef ASTER_LAUNCHER_KEYBOARD_H
#define ASTER_LAUNCHER_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>
#include "keyboard_layout.h"

typedef struct aster_launcher_keyboard aster_launcher_keyboard_t;
typedef struct {
	uint32_t panel, key, text;
} aster_launcher_keyboard_theme_t;

/* Owned by the returned LVGL widget and destroyed with its parent. An
 * optional theme supplies RGB888 colors. The keyboard starts hidden. */
aster_launcher_keyboard_t *aster_launcher_keyboard_create(
        lv_obj_t *parent, const aster_launcher_keyboard_layout_t *layout,
        const aster_launcher_keyboard_theme_t *theme);

/* Apply fresh geometry when the caller's available space changes. */
void aster_launcher_keyboard_set_layout(aster_launcher_keyboard_t *keyboard,
                                        const aster_launcher_keyboard_layout_t *layout);

/* Register LV_EVENT_READY on this widget to restore form focus or submit.
 * Done hides and unbinds the keyboard before emitting that event. */
lv_obj_t *aster_launcher_keyboard_get_obj(aster_launcher_keyboard_t *keyboard);
bool aster_launcher_keyboard_show(aster_launcher_keyboard_t *keyboard, lv_obj_t *text_area);
void aster_launcher_keyboard_hide(aster_launcher_keyboard_t *keyboard);

#endif
