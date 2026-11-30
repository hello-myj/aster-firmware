/* SPDX-License-Identifier: MIT */
#pragma once

#include "../../../../common/graphics/raster_protocol.h"

typedef RasterMaterial BenchBspFace;
typedef RasterBspSpan BenchBspSpan;
typedef RasterIndexedDraw BenchModelDraw;
typedef RasterIndexedSpan BenchModelSpan;
typedef RasterPoint BenchProjectedPoint;
typedef RasterPolygon BenchBspPolygon;
typedef RasterSpanTile BenchNativeTile;
typedef RasterPolygonTile BenchPolygonTile;
#define BENCH_BSP_MAX_FACES RASTER_BSP_MAX_FACES
#define BENCH_BSP_MAX_SPANS RASTER_BSP_MAX_SPANS
#define BENCH_BSP_MAX_PIXELS RASTER_BSP_MAX_PIXELS
#define BENCH_BSP_MAX_POINTS RASTER_BSP_MAX_POINTS
#define BENCH_BSP_CLEAR RASTER_BSP_CLEAR
#define BENCH_BSP_TEXTURED RASTER_BSP_TEXTURED
#define BENCH_BSP_BOUNDED_TEXTURE RASTER_BSP_BOUNDED_TEXTURE
#define BENCH_MODEL_MAX_DRAWS RASTER_MODEL_MAX_DRAWS
#define BENCH_MODEL_MAX_SPANS RASTER_MODEL_MAX_SPANS
#define BENCH_MODEL_COLOR_KEY RASTER_MODEL_COLOR_KEY
#define BENCH_MODEL_SIGNED_DEPTH RASTER_MODEL_SIGNED_DEPTH
