/* SPDX-License-Identifier: MIT */
#ifndef ASTER_GFX_ACCEL_H
#define ASTER_GFX_ACCEL_H

#include "services.h"

#define ASTER_GFX_ACCEL_VERSION 1u
#define ASTER_GFX_ACCEL_RASTER565 (1u << 0)
#define ASTER_GFX_ACCEL_RASTER565_PAIR (1u << 1)
#define ASTER_GFX_ACCEL_RASTER565_INDEXED_RUNS (1u << 2)
#define ASTER_RASTER_PAIR_TILES 2u

enum {
    ASTER_RASTER_CLEAR = 0,
    ASTER_RASTER_TEXTURED = 1,
    ASTER_RASTER_BOUNDED_TEXTURE = 2,
    ASTER_RASTER_COLOR_KEY = 1u << 0,
    ASTER_RASTER_SIGNED_DEPTH = 1u << 1,
    ASTER_RASTER_COPY_DEPTH = 1u << 0,
    ASTER_RASTER_INDEXED_RUNS = 1u << 1,
};

typedef struct {
    uint32_t size, version, profiles;
    uint32_t max_width, max_height, max_tile_pixels;
    uint32_t max_polygons, max_vertices, max_polygon_vertices;
    uint32_t max_indexed_draws, max_indexed_spans;
} aster_gfx_accel_info_t;

typedef struct {
    int32_t x, y; /* Screen coordinates in signed 16.16 fixed point. */
} aster_raster_point_t;

typedef struct {
    uint32_t span_count; /* Reserved for the polygon profile. Set to zero. */
    uint32_t texels, texel_count; /* RGB565 texture in row-major order. */
    uint32_t width_shift, material;
    int32_t depth_x, ray_ux, ray_vx;
    int32_t base_u, base_v, max_u, max_v;
} aster_raster_material_t;

typedef struct {
    aster_raster_material_t material;
    uint32_t first_point, point_count; /* Polygon vertices in winding order. */
    int32_t depth_y, depth_base, ray_uy, ray_uz, ray_vy, ray_vz;
} aster_raster_polygon_t;

typedef struct {
    uint32_t span_count, texels, texel_count, palette, palette_count;
    uint32_t width_shift, max_u, max_v, flags, color_key;
    int32_t step_u, step_v, step_depth, step_tone;
} aster_raster_indexed_draw_t;

typedef struct {
    uint16_t offset, count; /* Tile-relative pixel offset and length within one scanline. */
    int32_t u, v, depth, tone;
} aster_raster_indexed_span_t;

typedef struct {
    int32_t x, step; /* Integer pixel coordinate and base step per row. */
    uint32_t error, remainder, height; /* 0 <= error, remainder < height <= 65535. */
} aster_raster_run_edge_t;

/* Optional indexed scanline run. X bounds are half-open. When error plus
 * remainder crosses height, add one extra x step and subtract height.
 * Attributes at the left edge advance by step_*_y + actual_x_step * step_*.
 * Attribute arithmetic wraps at 32 bits, as for explicit indexed spans. */
typedef struct {
    uint16_t first_row, rows; /* Relative to the tile, not the viewport. */
    aster_raster_run_edge_t left, right;
    int32_t u, v, depth, tone;
    int32_t step_u_y, step_v_y, step_depth_y, step_tone_y;
} aster_raster_indexed_run_t;

/* All addresses inside the request and its arrays are wasm32 byte offsets.
 * Output is a tightly packed tile. On success it replaces width*(end-first)
 * pixels starting at color (and depth when ASTER_RASTER_COPY_DEPTH is set).
 * The backend clears both working planes, draws polygons in active-list order,
 * then the indexed spans in draw order. It never presents to the display.
 * Keep inputs stable during the synchronous call. On error no tile is published.
 */
typedef struct {
    uint32_t size, version, flags;
    uint32_t width, height, first_row, end_row;
    int32_t center_x, center_y; /* 16.16 projection origin. */
    uint32_t color, depth;
    uint32_t polygons, polygon_count, points, point_count;
    uint32_t active, active_count; /* Ordered uint32_t polygon indices. */
    uint32_t indexed_draws, indexed_draw_count;
    /* With ASTER_RASTER_INDEXED_RUNS this array contains indexed runs. */
    uint32_t indexed_spans, indexed_span_count;
} aster_gfx_accel_tile_t;

/* ENOTSUP when the installed firmware has no backend. Other failures, including
 * ENOMEM, also allow the caller to draw the same tile using its software path. */
ASTER_API(14, 1, 2, int32_t, aster_gfx_accel_get_info,
	  (aster_gfx_accel_info_t *info, uint32_t size), (info, size));

ASTER_API(14, 2, 2, int32_t, aster_gfx_accel_render,
	  (const aster_gfx_accel_tile_t *tile, uint32_t size), (tile, size));

/* Synchronously render exactly two tiles described by a tightly packed array.
 * Their color/depth output ranges must be disjoint. Both tiles are published
 * only after both finish successfully. Unsupported devices return ENOTSUP. */
ASTER_API(14, 3, 2, int32_t, aster_gfx_accel_render_batch,
	  (const aster_gfx_accel_tile_t *tiles, uint32_t count), (tiles, count));

#endif
