/* SPDX-License-Identifier: MIT */
#ifndef ASTER_WIFI_EDITOR_LAYOUT_H
#define ASTER_WIFI_EDITOR_LAYOUT_H

#include <stdbool.h>
#include "launcher/keyboard_layout.h"

struct wifi_editor_layout {
	aster_launcher_keyboard_layout_t keyboard;
	int form_x, form_w;
	int submit_y;
	bool single_field, show_hint, show_submit;
};

static inline struct wifi_editor_layout wifi_editor_geometry(int width, int height)
{
	aster_launcher_keyboard_layout_t keyboard = aster_launcher_keyboard_geometry(width, height);
	int scale = keyboard.scale;
	int form_width = keyboard.width - 2 * aster_launcher_keyboard_px(scale, 8);
	int submit_y = keyboard.y - aster_launcher_keyboard_px(scale, 48);
	return (struct wifi_editor_layout){
		.keyboard = keyboard,
		.form_x = (width - form_width) / 2,
		.form_w = form_width,
		.submit_y = submit_y,
		.single_field = keyboard.y < aster_launcher_keyboard_px(scale, 184),
		.show_hint = keyboard.y >= aster_launcher_keyboard_px(scale, 212),
		.show_submit = submit_y >= aster_launcher_keyboard_px(scale, 208),
	};
}

#endif
