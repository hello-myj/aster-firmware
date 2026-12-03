/* SPDX-License-Identifier: MIT */
#ifndef ASTER_LAUNCHER_KEYBOARD_LAYOUT_H
#define ASTER_LAUNCHER_KEYBOARD_LAYOUT_H

typedef struct {
	int scale;
	int x, y, width, height;
} aster_launcher_keyboard_layout_t;

static inline int aster_launcher_keyboard_px(int scale, int value)
{
	return (value * scale + 50) / 100;
}

/* Geometry in the caller's content coordinates, with padding on every edge. */
static inline aster_launcher_keyboard_layout_t
aster_launcher_keyboard_geometry(int width, int height)
{
	int shorter = width < height ? width : height;
	int scale = shorter <= 360 ? 100 : shorter >= 720 ? 200 : shorter * 100 / 360;
	int margin = aster_launcher_keyboard_px(scale, 4);
	if (width <= 2 * margin || height <= 2 * margin)
		return (aster_launcher_keyboard_layout_t){.scale = scale};
	int keyboard_width = width - 2 * margin;
	int max_width = height + height / 4;
	if (max_width < 320)
		max_width = 320;
	if (keyboard_width > max_width)
		keyboard_width = max_width;
	int keyboard_height = aster_launcher_keyboard_px(scale, 120);
	if (keyboard_height > height - 2 * margin)
		keyboard_height = height - 2 * margin;
	return (aster_launcher_keyboard_layout_t){
		.scale = scale,
		.x = (width - keyboard_width) / 2,
		.y = height - keyboard_height - margin,
		.width = keyboard_width,
		.height = keyboard_height,
	};
}

#endif
