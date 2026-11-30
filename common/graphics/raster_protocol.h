/* SPDX-License-Identifier: MIT */
#pragma once

#include <aster/gfx_accel.h>

enum {
    RASTER_BSP_MAX_FACES = 256,
    RASTER_BSP_MAX_SPANS = 2048,
    RASTER_BSP_MAX_PIXELS = 320 * 64,
    RASTER_BSP_MAX_POINTS = 4096,
    RASTER_BSP_CLEAR = ASTER_RASTER_CLEAR,
    RASTER_BSP_TEXTURED = ASTER_RASTER_TEXTURED,
    RASTER_BSP_BOUNDED_TEXTURE = ASTER_RASTER_BOUNDED_TEXTURE,
    RASTER_MODEL_MAX_DRAWS = 512,
    RASTER_MODEL_MAX_SPANS = 1024,
    RASTER_MODEL_COLOR_KEY = ASTER_RASTER_COLOR_KEY,
    RASTER_MODEL_SIGNED_DEPTH = ASTER_RASTER_SIGNED_DEPTH,
};

typedef aster_raster_material_t RasterMaterial;

typedef struct {
    uint16_t offset, count;
    int32_t depth, ray_u, ray_v;
} RasterBspSpan;

typedef aster_raster_indexed_draw_t RasterIndexedDraw;

typedef aster_raster_indexed_span_t RasterIndexedSpan;

typedef struct {
    uint32_t color, depth, pixels;
    uint32_t bsp_faces, bsp_faces_count, bsp_spans, bsp_spans_count;
    uint32_t model_draws, model_draw_count, model_spans, model_span_count;
    uint32_t use_sram;
} RasterSpanTile;

typedef aster_raster_point_t RasterPoint;

typedef aster_raster_polygon_t RasterPolygon;

typedef struct RasterPolygonTile {
    RasterSpanTile tile;
    uint32_t first_row, end_row;
    int32_t center_x, center_y;
    uint32_t polygons, polygon_count, points, point_count;
    uint32_t active, active_count, copy_depth;
} RasterPolygonTile;
