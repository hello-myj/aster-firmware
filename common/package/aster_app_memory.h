/* SPDX-License-Identifier: MIT */
#ifndef ASTER_APP_MEMORY_H
#define ASTER_APP_MEMORY_H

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

#endif
