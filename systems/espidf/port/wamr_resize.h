/* SPDX-License-Identifier: MIT */
#ifndef ASTER_IDF_WAMR_RESIZE_H
#define ASTER_IDF_WAMR_RESIZE_H

#include <stdint.h>
#include <string.h>

#define ASTER_WAMR_DATA_ALIGNMENT 16u
#define ASTER_WAMR_PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

/* Store the distance to the heap block in a small tag ahead of the payload.
 * The tag describes this alignment, even after the heap moves the block. */
static inline size_t aster_idf_wamr_displacement(const uint8_t *data)
{
    size_t displacement;
    memcpy(&displacement, data - sizeof(displacement), sizeof(displacement));
    return displacement;
}

static inline uint8_t *aster_idf_wamr_attach(uint8_t *block, size_t alignment,
                                           size_t source, size_t bytes)
{
    const size_t tag = sizeof(size_t);
    size_t remainder = ((uintptr_t)block + tag) % alignment;
    size_t displacement = tag + (remainder ? alignment - remainder : 0);
    if (bytes && source != displacement)
        memmove(block + displacement, block + source, bytes);
    memcpy(block + displacement - tag, &displacement, tag);
    return block + displacement;
}

static inline void *aster_idf_wamr_map(size_t size, size_t alignment)
{
    size_t padding = sizeof(size_t) + alignment - 1;
    if (size > SIZE_MAX - padding)
        return NULL;
    uint8_t *block = heap_caps_malloc(size + padding, ASTER_WAMR_PSRAM_CAPS);
    return block ? aster_idf_wamr_attach(block, alignment, 0, 0) : NULL;
}

static inline void aster_idf_wamr_unmap(uint8_t *data)
{
    if (data)
        heap_caps_free(data - aster_idf_wamr_displacement(data));
}

static inline void *aster_idf_wamr_grow(uint8_t *old, size_t before, size_t after)
{
    const size_t padding = sizeof(size_t) + ASTER_WAMR_DATA_ALIGNMENT - 1;
    if (!old || after <= before || after > SIZE_MAX - padding)
        return NULL;
    size_t displacement = aster_idf_wamr_displacement(old);
    uint8_t *block = heap_caps_realloc(old - displacement, after + padding, ASTER_WAMR_PSRAM_CAPS);
    if (!block)
        return NULL;
    uint8_t *payload = aster_idf_wamr_attach(block, ASTER_WAMR_DATA_ALIGNMENT, displacement, before);
    memset(payload + before, 0, after - before);
    return payload;
}

#endif
