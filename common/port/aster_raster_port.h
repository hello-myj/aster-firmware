/* SPDX-License-Identifier: MIT */
#ifndef ASTER_RASTER_PORT_H
#define ASTER_RASTER_PORT_H

#include <aster/gfx_accel.h>

typedef struct {
    uint8_t *data;
    uint64_t size;
} aster_raster_memory_t;

/* A backend receives the guest memory for the duration of a synchronous call.
 * Offset zero is invalid for nonempty ranges. Never retain a guest pointer.
 */
static inline void *aster_raster_range(const aster_raster_memory_t *memory, uint32_t offset,
                                       uint32_t bytes, unsigned alignment)
{
    if (!memory->data || !offset || offset % alignment ||
        (uint64_t)offset + bytes > memory->size)
        return 0;
    return memory->data + offset;
}

#endif
