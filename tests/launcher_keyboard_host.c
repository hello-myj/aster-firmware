/* SPDX-License-Identifier: MIT */
#include "keyboard.h"

#include <assert.h>
#include <string.h>

static void keyboard_press(lv_obj_t *keys, const char *name)
{
    uint32_t button = 0;
    const char *const *map = lv_buttonmatrix_get_map(keys);
    for (; **map; ++map) {
        if (strcmp(*map, "\n") == 0)
            continue;
        if (strcmp(*map, name) == 0) {
            lv_buttonmatrix_set_selected_button(keys, button);
            lv_obj_send_event(keys, LV_EVENT_VALUE_CHANGED, NULL);
            return;
        }
        ++button;
    }
    assert(!"missing keyboard key");
}

static void keyboard_ready(lv_event_t *event)
{
    unsigned *calls = lv_event_get_user_data(event);
    ++*calls;
}

void check_launcher_keyboard(void)
{
    lv_obj_t *page = lv_obj_create(lv_screen_active());
    lv_obj_set_size(page, 480, 480);
    lv_obj_t *first = lv_textarea_create(page);
    lv_obj_t *second = lv_textarea_create(page);
    lv_textarea_set_text(first, "");
    lv_textarea_set_text(second, "");
    const aster_launcher_keyboard_layout_t geometry = aster_launcher_keyboard_geometry(480, 480);
    const aster_launcher_keyboard_theme_t theme = {0};
    aster_launcher_keyboard_t *a = aster_launcher_keyboard_create(page, &geometry, &theme);
    aster_launcher_keyboard_t *b = aster_launcher_keyboard_create(page, &geometry, &theme);
    assert(a && b);
    lv_obj_t *a_keys = aster_launcher_keyboard_get_obj(a);
    lv_obj_t *b_keys = aster_launcher_keyboard_get_obj(b);
    unsigned completed = 0;
    lv_obj_add_event_cb(a_keys, keyboard_ready, LV_EVENT_READY, &completed);

    assert(aster_launcher_keyboard_show(a, first));
    assert(aster_launcher_keyboard_show(b, second));
    const aster_launcher_keyboard_layout_t compact = aster_launcher_keyboard_geometry(320, 240);
    aster_launcher_keyboard_set_layout(a, &compact);
    lv_obj_update_layout(page);
    assert(lv_obj_get_width(a_keys) == compact.width && lv_obj_get_height(a_keys) == compact.height);
    keyboard_press(a_keys, "Aa");
    keyboard_press(a_keys, "Q");
    keyboard_press(b_keys, "q");
    keyboard_press(b_keys, "空格");
    keyboard_press(b_keys, "123");
    keyboard_press(b_keys, "1");
    keyboard_press(b_keys, "删除");
    assert(strcmp(lv_textarea_get_text(first), "Q") == 0);
    assert(strcmp(lv_textarea_get_text(second), "q ") == 0);

    keyboard_press(a_keys, "完成");
    assert(completed == 1 && lv_obj_has_flag(a_keys, LV_OBJ_FLAG_HIDDEN));
    keyboard_press(a_keys, "Q");
    assert(strcmp(lv_textarea_get_text(first), "Q") == 0);
    assert(!lv_obj_has_flag(b_keys, LV_OBJ_FLAG_HIDDEN));

    lv_obj_delete(second);
    assert(lv_obj_has_flag(b_keys, LV_OBJ_FLAG_HIDDEN));
    keyboard_press(b_keys, "1");
    assert(aster_launcher_keyboard_show(b, first));
    assert(!lv_obj_has_flag(b_keys, LV_OBJ_FLAG_HIDDEN));
    lv_obj_delete(b_keys);
    lv_obj_delete(first);
    lv_obj_delete(page);
}

#ifdef ASTER_KEYBOARD_STANDALONE
#include "ui_controls.h"
#include "ui_font.h"
#include "aster_mem.h"
#include <stdio.h>
#include <stdlib.h>

void *aster_psram_alloc(size_t size)
{
    return malloc(size);
}

void aster_ui_lvgl_assert(void)
{
    assert(!"LVGL assertion");
}

static bool glyph_descriptor(const lv_font_t *font, lv_font_glyph_dsc_t *glyph,
                             uint32_t letter, uint32_t next)
{
    (void)font;
    (void)glyph;
    (void)letter;
    (void)next;
    return false;
}

const lv_font_t aster_ui_placeholder_font = {.get_glyph_dsc = glyph_descriptor, .line_height = 16};

const lv_font_t *aster_ui_font(uint8_t px)
{
    (void)px;
    return &aster_ui_placeholder_font;
}

void aster_ui_font_warm(uint8_t px, const char *text)
{
    (void)px;
    (void)text;
}

static void check_dialog_targets(lv_display_t *display)
{
    const int sizes[][2] = {{240, 320}, {320, 240}, {460, 460}, {480, 480},
                            {1024, 768}, {768, 1024}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        const int w = sizes[i][0], h = sizes[i][1];
        lv_display_set_resolution(display, w, h);
        const aster_ui_metrics_t metrics = aster_ui_metrics(w, h);
        lv_obj_t *card = aster_ui_confirm_card(lv_screen_active(), w, h, "返回主页？", "当前应用",
            "结束当前应用并返回主页。取消可继续使用。", 0x243044, 0xf1f4f8, 0x96a3b5, 0x7db2ff);
        lv_obj_update_layout(card);
        const aster_ui_rect_t left = aster_ui_confirm_action(card, &metrics, false);
        const aster_ui_rect_t right = aster_ui_confirm_action(card, &metrics, true);
        lv_obj_t *cancel = aster_ui_action_button(card, left, &metrics, "取消",
                                                  0x243044, 0x33485f, 0xf1f4f8, NULL, NULL);
        lv_obj_t *yes = aster_ui_action_button(card, right, &metrics, "返回主页",
                                               0x243044, 0x33485f, 0xf1f4f8, NULL, NULL);
        lv_obj_update_layout(card);
        lv_area_t a, b;
        lv_obj_get_coords(cancel, &a);
        lv_obj_get_coords(yes, &b);
        const lv_point_t edge = {a.x2, a.y2}, gap = {a.x2 + 1, a.y2};
        assert(a.x1 >= 0 && b.x2 < w && a.y1 >= 0 && b.y2 < h);
        assert(a.y2 - a.y1 + 1 == metrics.tap && b.y2 - b.y1 + 1 == metrics.tap);
        assert(lv_obj_hit_test(cancel, &edge) && !lv_obj_hit_test(yes, &edge));
        assert(!lv_obj_hit_test(cancel, &gap) && !lv_obj_hit_test(yes, &gap));
        lv_obj_delete(card);
    }
}

int main(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(480, 480);
    assert(display);
    check_launcher_keyboard();
    check_dialog_targets(display);
    lv_display_delete(display);
    puts("PASS launcher keyboard lifecycle and responsive LVGL dialog touch targets");
    return 0;
}
#endif
