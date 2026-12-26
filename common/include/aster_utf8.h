/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

static inline bool aster_utf8_valid(const void *data, size_t n)
{
    const uint8_t *p = data;
    size_t i = 0;
    if (!p && n)
        return false;
    while (i < n) {
        unsigned c = p[i++], count;
        uint32_t code, min;
        if (c < 128)
            continue;
        if (c >= 0xc2 && c <= 0xdf) {
            count = 1;
            code = c & 31;
            min = 0x80;
        } else if (c >= 0xe0 && c <= 0xef) {
            count = 2;
            code = c & 15;
            min = 0x800;
        } else if (c >= 0xf0 && c <= 0xf4) {
            count = 3;
            code = c & 7;
            min = 0x10000;
        } else
            return false;
        if (count > n - i)
            return false;
        while (count--) {
            c = p[i++];
            if ((c & 0xc0) != 0x80)
                return false;
            code = (code << 6) | (c & 63);
        }
        if (code < min || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
            return false;
    }
    return true;
}
