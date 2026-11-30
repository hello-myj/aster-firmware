/* SPDX-License-Identifier: MIT */
#ifndef ASTER_RASTER565_H
#define ASTER_RASTER565_H

#include "aster_raster_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *out_color, *out_depth;
    const uint16_t *color, *depth;
    uint32_t bytes;
} aster_raster565_result_t;

/* Shade into private scratch; no guest writes until publication. */
int aster_raster565_shade(const aster_raster_memory_t *memory,
                         const aster_gfx_accel_info_t *limits,
                         const aster_gfx_accel_tile_t *tile,
                         uint16_t *color, uint16_t *depth,
                         aster_raster565_result_t *result);
void aster_raster565_publish(const aster_raster565_result_t *result);
int aster_raster565_publish_pair(const aster_raster565_result_t *pair);

/* The caller owns disjoint scratch planes, each at least max_tile_pixels long.
 * The renderer validates offsets and only publishes on success. */
int aster_raster565_render(const aster_raster_memory_t *memory,
                           const aster_gfx_accel_info_t *limits,
                           const aster_gfx_accel_tile_t *tile,
                           uint16_t *color, uint16_t *depth);

#ifdef __cplusplus
}
#endif
#endif
