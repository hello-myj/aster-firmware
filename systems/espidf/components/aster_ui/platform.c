/* SPDX-License-Identifier: MIT */
#include "aster_platform.h"
#include "aster_idf_runtime.h"
#include "graphics.h"
#include "driver/ledc.h"
#include "sdkconfig.h"

int aster_plat_display_count(void)
{
    return aster_idf_display_count();
}

int aster_plat_display_orientation_get(void)
{
    return ASTER_ORIENT_PORTRAIT;
}

int aster_plat_display_orientation_set(int orientation)
{
    return orientation == ASTER_ORIENT_PORTRAIT ? 0 : ASTER_ENOTSUP;
}

int aster_plat_display_write_at_ex(const uint8_t *data, uint32_t x, uint32_t y, uint32_t w,
                                   uint32_t h, uint32_t pitch, bool swapped)
{
    if (!swapped)
        return aster_plat_display_write_at(data, x, y, w, h, pitch);
    if (!data || !w || !h || w > 480 || h > 480 || pitch < w)
        return ASTER_EINVAL;
    aster_display_info_t info;
    if (aster_plat_display_get_info(0, &info) || x >= info.width || y >= info.height ||
        w > info.width - x || h > info.height - y)
        return ASTER_EINVAL;
    /* A complete snapshot must never fall back to writing the active page. */
    if (!x && !y && w == info.width && h == info.height)
        return aster_idf_restore_glass(data, pitch);
    uint16_t line[480];
    for (uint32_t row = 0; row < h; row++) {
        const uint8_t *p = data + (size_t)row * pitch * 2;
        for (uint32_t col = 0; col < w; col++)
            line[col] = ((uint16_t)p[col * 2] << 8) | p[col * 2 + 1];
        int r = aster_plat_display_write_at((uint8_t *)line, x, y + row, w, 1, w);
        if (r)
            return r;
    }
    return 0;
}

int aster_plat_input_poll(aster_touch_evt_t *out, int capacity)
{
    if (!capacity)
        return 0;
    aster_event_t event;
    if (!aster_idf_touch_event(&event))
        return 0;
    *out = (aster_touch_evt_t){.x = event.u.touch.x,
                               .y = event.u.touch.y,
                               .action = event.u.touch.action,
                               .slot = event.u.touch.slot,
                               .contact_mask = aster_idf_touch_mask()};
    return 1;
}

int aster_plat_input_keys_poll(aster_key_evt_t *out, int capacity)
{
    (void)out;
    (void)capacity;
    return 0;
}

int aster_plat_backlight_set(bool on, uint8_t level)
{
    return aster_idf_board_backlight(on, level);
}
