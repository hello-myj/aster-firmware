/* SPDX-License-Identifier: MIT */
#ifndef ASTER_APP_MEMORY_H
#define ASTER_APP_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ASTER_WASM_PAGE_SIZE 65536u

/* The legacy shared profile needs a contiguous allocation at startup. */
static inline uint32_t aster_app_memory_budget(size_t largest, uint32_t app_maximum)
{
    size_t budget = largest;
#if SIZE_MAX > UINT32_MAX
    if (budget > UINT32_MAX)
        budget = UINT32_MAX;
#endif
    if (app_maximum && budget > app_maximum)
        budget = app_maximum;
    return (uint32_t)budget / ASTER_WASM_PAGE_SIZE * ASTER_WASM_PAGE_SIZE;
}

/* IDF may have to host a full 480x480 RGB565 canvas even when an app asks
 * for a platform-owned canvas. Keep the existing heap target, but never
 * grow past the package ceiling or the current contiguous PSRAM budget. */
#define ASTER_IDF_DEFAULT_HEAP (1024u * 1024u)

typedef struct {
    uint32_t initial, available, heap, max_pages;
} aster_idf_memory_plan_t;

static inline bool aster_idf_memory_plan(aster_idf_memory_plan_t *p, size_t largest,
                                         uint32_t initial, uint32_t maximum, uint32_t heap,
                                         uint32_t module_initial, uint32_t module_maximum,
                                         bool shared)
{
    p->initial = initial > module_initial ? initial : module_initial;
    p->available = aster_app_memory_budget(largest, maximum);
    if (p->available < ASTER_WASM_PAGE_SIZE || p->initial > p->available)
        return false;

    uint32_t room = p->available - p->initial;
    const bool growable = module_initial != module_maximum;
    if (growable)
        room = room > ASTER_WASM_PAGE_SIZE ? room - ASTER_WASM_PAGE_SIZE : 0;
    if (heap < ASTER_IDF_DEFAULT_HEAP)
        heap = ASTER_IDF_DEFAULT_HEAP;
    if (heap > 2u * ASTER_IDF_DEFAULT_HEAP)
        heap = 2u * ASTER_IDF_DEFAULT_HEAP;
    p->heap = heap < room ? heap : room;

    /* A validated AOT has a nonzero module maximum. A fixed AOT can be
     * folded into one irregular page, so leave its page count untouched.
     * A growable heap can consume one extra page for alignment. */
    uint32_t ceiling = shared ? p->available : maximum;
    p->max_pages = module_maximum && !growable ? 0 : ceiling / ASTER_WASM_PAGE_SIZE;
    if (p->max_pages && growable && p->heap)
        p->max_pages -= 1 + (p->heap + ASTER_WASM_PAGE_SIZE - 1) / ASTER_WASM_PAGE_SIZE;
    return true;
}

#endif
