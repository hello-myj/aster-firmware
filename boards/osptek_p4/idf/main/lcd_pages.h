/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* The UI draws into a separate, persistent canvas. These three pages belong
 * exclusively to the panel. The active page, and a page the display engine
 * may have fetched before the latest submission, must both remain intact. */
enum { P4_LCD_PAGES = 3, P4_LCD_BAND = 8 };
typedef struct {
    uint8_t *data;
    uint64_t dirty;
    uint32_t retired_at;
    bool retired;
} p4_lcd_page_t;

typedef struct {
    p4_lcd_page_t pages[P4_LCD_PAGES];
    unsigned active;
    uint32_t published_at;
    bool published;
} p4_lcd_pages_t;

static inline void p4_lcd_damage(p4_lcd_pages_t *p, unsigned y, unsigned height)
{
    unsigned first = y / P4_LCD_BAND;
    unsigned last = (y + height - 1) / P4_LCD_BAND;
    uint64_t mask = (UINT64_MAX >> (63 - (last - first))) << first;
    for (unsigned i = 0; i < P4_LCD_PAGES; ++i)
        p->pages[i].dirty |= mask;
}

static inline int p4_lcd_writable(const p4_lcd_pages_t *p, uint32_t scan)
{
    if (p->published && p->published_at == scan)
        return -1;
    for (unsigned i = 1; i < P4_LCD_PAGES; ++i) {
        const unsigned slot = (p->active + i) % P4_LCD_PAGES;
        const p4_lcd_page_t *page = &p->pages[slot];
        if (!page->retired || (uint32_t)(scan - page->retired_at) >= 2)
            return (int)slot;
    }
    return -1;
}

/* Record retirement only AFTER the replacement was accepted. VSYNC and the
 * GDMA descriptor update are separate events on P4. A single VSYNC can
 * still belong to an already latched transfer from the previous page. */
static inline void p4_lcd_published(p4_lcd_pages_t *p, unsigned slot, uint32_t scan)
{
    p->pages[p->active].retired = true;
    p->pages[p->active].retired_at = scan;
    p->pages[slot].dirty = 0;
    p->pages[slot].retired = false;
    p->active = slot;
    p->published_at = scan;
    p->published = true;
}

/* Adjacent damaged bands use one contiguous copy. Every page accumulates
 * changes until it has received a complete update from the current canvas. */
static inline size_t p4_lcd_copy(p4_lcd_page_t *page, const uint8_t *src,
                                 unsigned stride, unsigned height)
{
    size_t copied = 0;
    uint64_t mask = page->dirty;
    unsigned row = 0;
    while (mask) {
        while (!(mask & 1)) {
            row += P4_LCD_BAND;
            mask >>= 1;
        }
        unsigned start = row;
        do {
            row += P4_LCD_BAND;
            mask >>= 1;
        } while (mask & 1);
        size_t offset = (size_t)start * stride;
        size_t bytes = (size_t)((row < height ? row : height) - start) * stride;
        memcpy(page->data + offset, src + offset, bytes);
        copied += bytes;
    }
    return copied;
}
