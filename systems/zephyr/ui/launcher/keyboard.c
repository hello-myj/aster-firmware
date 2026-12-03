/* SPDX-License-Identifier: MIT */
#include "keyboard.h"

#include <string.h>
#include "../ui_font.h"

struct aster_launcher_keyboard {
	lv_obj_t *widget;
	lv_obj_t *target;
	lv_event_dsc_t *target_deleted;
	bool caps, numeric, symbols;
};

static const char key_chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                                "!@#$%^&*()-_+=[]{}\\|;:'\",.<>/?~`空格删除完成";

/* clang-format off */
static const char *const letters[] = {
 "q","w","e","r","t","y","u","i","o","p","\n",
 "a","s","d","f","g","h","j","k","l","\n",
 "z","x","c","v","b","n","m","-","_","\n",
 "123","Aa","空格","删除","完成",""
};
static const char *const capitals[] = {
 "Q","W","E","R","T","Y","U","I","O","P","\n",
 "A","S","D","F","G","H","J","K","L","\n",
 "Z","X","C","V","B","N","M","-","_","\n",
 "123","Aa","空格","删除","完成",""
};
static const char *const digits[] = {
 "1","2","3","4","5","6","7","8","9","0","\n",
 "!","@","#","$","%","^","&","*","(",")","\n",
 "+","=","[","]","{","}","/","\\",".",",","\n",
 "abc","#+=","空格","删除","完成",""
};
static const char *const punctuation[] = {
 ":",";","'","\"","?","<",">","|","~","`","\n",
 "!","@","#","$","%","^","&","*","(",")","\n",
 "+","=","[","]","{","}","/","\\",".",",","\n",
 "abc","123","空格","删除","完成",""
};
/* clang-format on */

static void unbind(aster_launcher_keyboard_t *keyboard)
{
	if (keyboard->target_deleted)
		lv_obj_remove_event_dsc(keyboard->target, keyboard->target_deleted);
	keyboard->target = NULL;
	keyboard->target_deleted = NULL;
}

void aster_launcher_keyboard_hide(aster_launcher_keyboard_t *keyboard)
{
	if (keyboard) {
		unbind(keyboard);
		lv_obj_add_flag(keyboard->widget, LV_OBJ_FLAG_HIDDEN);
	}
}

static void target_deleted(lv_event_t *event)
{
	aster_launcher_keyboard_t *keyboard = lv_event_get_user_data(event);
	keyboard->target = NULL;
	keyboard->target_deleted = NULL;
	lv_obj_add_flag(keyboard->widget, LV_OBJ_FLAG_HIDDEN);
}

static void keyboard_deleted(lv_event_t *event)
{
	aster_launcher_keyboard_t *keyboard = lv_event_get_user_data(event);
	unbind(keyboard);
	lv_free(keyboard);
}

bool aster_launcher_keyboard_show(aster_launcher_keyboard_t *keyboard, lv_obj_t *text_area)
{
	if (!keyboard || !text_area || !lv_obj_has_class(text_area, &lv_textarea_class))
		return false;
	if (keyboard->target != text_area) {
		aster_launcher_keyboard_hide(keyboard);
		lv_event_dsc_t *deleted = lv_obj_add_event_cb(text_area, target_deleted, LV_EVENT_DELETE,
		                                             keyboard);
		if (!deleted)
			return false;
		keyboard->target = text_area;
		keyboard->target_deleted = deleted;
	}
	lv_obj_clear_flag(keyboard->widget, LV_OBJ_FLAG_HIDDEN);
	return true;
}

lv_obj_t *aster_launcher_keyboard_get_obj(aster_launcher_keyboard_t *keyboard)
{
	return keyboard ? keyboard->widget : NULL;
}

static void key_pressed(lv_event_t *event)
{
	aster_launcher_keyboard_t *keyboard = lv_event_get_user_data(event);
	lv_obj_t *widget = keyboard->widget;
	uint32_t selected = lv_buttonmatrix_get_selected_button(widget);
	const char *key = lv_buttonmatrix_get_button_text(widget, selected);
	if (!key || !keyboard->target)
		return;
	if (!strcmp(key, "完成")) {
		aster_launcher_keyboard_hide(keyboard);
		lv_obj_send_event(widget, LV_EVENT_READY, NULL);
		return;
	}
	if (!strcmp(key, "删除")) {
		lv_textarea_delete_char(keyboard->target);
		return;
	}
	if (!strcmp(key, "Aa")) {
		keyboard->caps = !keyboard->caps;
		keyboard->numeric = keyboard->symbols = false;
	} else if (!strcmp(key, "123") || !strcmp(key, "abc") || !strcmp(key, "#+=")) {
		keyboard->numeric = strcmp(key, "abc") != 0;
		keyboard->symbols = !strcmp(key, "#+=");
	} else {
		lv_textarea_add_text(keyboard->target, !strcmp(key, "空格") ? " " : key);
		return;
	}
	const char *const *map = letters;
	if (keyboard->symbols)
		map = punctuation;
	else if (keyboard->numeric)
		map = digits;
	else if (keyboard->caps)
		map = capitals;
	lv_buttonmatrix_set_map(widget, map);
}

void aster_launcher_keyboard_set_layout(aster_launcher_keyboard_t *keyboard,
                                        const aster_launcher_keyboard_layout_t *layout)
{
	if (!keyboard || !layout || layout->width <= 0 || layout->height <= 0)
		return;
	lv_obj_t *widget = keyboard->widget;
	int scale = layout->scale;
	uint8_t font_px = aster_launcher_keyboard_px(scale, 16);
	aster_ui_font_warm(font_px, key_chars);
	lv_obj_set_pos(widget, layout->x, layout->y);
	lv_obj_set_size(widget, layout->width, layout->height);
	lv_obj_set_style_pad_row(widget, aster_launcher_keyboard_px(scale, 3), 0);
	lv_obj_set_style_pad_column(widget, aster_launcher_keyboard_px(scale, 2), 0);
	lv_obj_set_style_text_font(widget, aster_ui_font(font_px), LV_PART_ITEMS);
}

aster_launcher_keyboard_t *aster_launcher_keyboard_create(
        lv_obj_t *parent, const aster_launcher_keyboard_layout_t *layout,
        const aster_launcher_keyboard_theme_t *theme)
{
	static const aster_launcher_keyboard_theme_t default_theme = {0x1c232d, 0x2c3542, 0xf1f4f8};
	if (!parent || !layout || layout->width <= 0 || layout->height <= 0)
		return NULL;
	if (!theme)
		theme = &default_theme;
	aster_launcher_keyboard_t *keyboard = lv_malloc_zeroed(sizeof(*keyboard));
	if (!keyboard)
		return NULL;
	lv_obj_t *widget = lv_buttonmatrix_create(parent);
	if (!widget) {
		lv_free(keyboard);
		return NULL;
	}
	keyboard->widget = widget;
	if (!lv_obj_add_event_cb(widget, keyboard_deleted, LV_EVENT_DELETE, keyboard)) {
		lv_obj_delete(widget);
		lv_free(keyboard);
		return NULL;
	}
	if (!lv_obj_add_event_cb(widget, key_pressed, LV_EVENT_VALUE_CHANGED, keyboard)) {
		lv_obj_delete(widget);
		return NULL;
	}
	lv_obj_set_style_bg_color(widget, lv_color_hex(theme->panel), 0);
	lv_obj_set_style_bg_opa(widget, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(widget, 0, 0);
	lv_obj_set_style_pad_all(widget, 0, 0);
	lv_obj_set_style_shadow_width(widget, 0, 0);
	lv_obj_set_style_text_color(widget, lv_color_hex(theme->text), LV_PART_ITEMS);
	lv_obj_set_style_bg_color(widget, lv_color_hex(theme->key), LV_PART_ITEMS);
	lv_obj_set_style_border_width(widget, 0, LV_PART_ITEMS);
	lv_obj_set_style_shadow_width(widget, 0, LV_PART_ITEMS);
	lv_obj_set_style_pad_all(widget, 0, LV_PART_ITEMS);
	lv_obj_clear_flag(widget, LV_OBJ_FLAG_SCROLLABLE);
	lv_buttonmatrix_set_map(widget, letters);
	aster_launcher_keyboard_set_layout(keyboard, layout);
	lv_obj_add_flag(widget, LV_OBJ_FLAG_HIDDEN);
	return keyboard;
}
