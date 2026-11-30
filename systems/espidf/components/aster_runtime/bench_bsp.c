/* SPDX-License-Identifier: MIT */
#include "bench_bsp_pixels.h"
#include "bench_model_pixels.h"
#include "bench_rows.h"

#include <aster/error.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint16_t *planes[2];
    uint32_t capacity[2];
} TileScratch;
static TileScratch scratch[2];

void aster_bench_bsp_cleanup(void)
{
    for (unsigned core = 0; core < 2; ++core) {
        for (unsigned plane = 0; plane < 2; ++plane)
            free(scratch[core].planes[plane]);
        scratch[core] = (TileScratch){0};
    }
}

static void *checked_ptr(wasm_module_inst_t instance, uint32_t offset, uint32_t bytes,
                         unsigned alignment)
{
    if ((offset & (alignment - 1)) || !wasm_runtime_validate_app_addr(instance, offset, bytes))
        return NULL;
    return wasm_runtime_addr_app_to_native(instance, offset);
}

static bool tile_sram(uint32_t pixels, uint16_t **color, uint16_t **depth)
{
    TileScratch *lane = &scratch[xPortGetCoreID()];
    for (unsigned plane = 0; plane < 2; ++plane) {
        if (lane->capacity[plane] >= pixels) continue;
        uint16_t *next = heap_caps_realloc(lane->planes[plane], pixels * sizeof(uint16_t),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!next) return false;
        lane->planes[plane] = next;
        lane->capacity[plane] = pixels;
    }
    *color = lane->planes[0];
    *depth = lane->planes[1];
    return true;
}

static int32_t shade_bsp(wasm_module_inst_t instance, uint16_t *color, uint16_t *depth,
                         uint32_t pixels, uint32_t faces_off, uint32_t face_count,
                         uint32_t spans_off, uint32_t span_count)
{
    if (face_count > BENCH_BSP_MAX_FACES || span_count > BENCH_BSP_MAX_SPANS)
        return ASTER_EINVAL;
    const BenchBspFace *faces = checked_ptr(instance, faces_off, face_count * sizeof(*faces), 4);
    const BenchBspSpan *spans = checked_ptr(instance, spans_off, span_count * sizeof(*spans), 4);
    if (!faces || !spans)
        return ASTER_EINVAL;

    uint32_t cursor = 0;
    for (uint32_t i = 0; i < face_count; ++i) {
        const BenchBspFace face = faces[i];
        if (face.span_count > span_count - cursor || face.material > BENCH_BSP_BOUNDED_TEXTURE)
            return ASTER_EINVAL;
        const uint16_t *texels = NULL;
        if (face.material != BENCH_BSP_CLEAR) {
            if (!face.texel_count || face.texel_count > UINT32_MAX / sizeof(uint16_t) ||
                face.width_shift > 16 || face.max_u < 0 || face.max_v < 0)
                return ASTER_EINVAL;
            texels = checked_ptr(instance, face.texels, face.texel_count * sizeof(uint16_t), 2);
            if (!texels)
                return ASTER_EINVAL;
            if (face.material == BENCH_BSP_BOUNDED_TEXTURE) {
                const uint32_t mask = ~(uint32_t)0 << face.width_shift;
                const uint32_t max_index = (mask & ((uint32_t)face.max_v >> (16 - face.width_shift))) +
                    ((uint32_t)face.max_u >> 16);
                if (max_index >= face.texel_count)
                    return ASTER_EINVAL;
            }
        }
        for (uint32_t s = 0; s < face.span_count; ++s) {
            const BenchBspSpan span = spans[cursor++];
            if (!span.count || span.count > 320 || span.offset + span.count > pixels)
                return ASTER_EINVAL;
            bench_shade_bsp_span(color, depth, texels, &face, &span);
        }
    }
    return cursor == span_count ? ASTER_OK : ASTER_EINVAL;
}

int32_t aster_bench_bsp_shade(wasm_exec_env_t env, uint32_t color_off, uint32_t depth_off,
                             uint32_t pixels, uint32_t faces_off, uint32_t face_count,
                             uint32_t spans_off, uint32_t span_count, uint32_t use_sram)
{
    if (!aster_bench_rows_allows(env))
        return ASTER_ENOTSUP;
    if (!pixels || pixels > BENCH_BSP_MAX_PIXELS || use_sram > 1)
        return ASTER_EINVAL;
    wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
    const uint32_t plane_bytes = pixels * sizeof(uint16_t);
    uint16_t *guest_color = checked_ptr(instance, color_off, plane_bytes, 2);
    uint16_t *guest_depth = checked_ptr(instance, depth_off, plane_bytes, 2);
    if (!guest_color || !guest_depth)
        return ASTER_EINVAL;
    uint16_t *color = guest_color, *depth = guest_depth;
    if (use_sram) {
        if (!tile_sram(pixels, &color, &depth)) return ASTER_ENOMEM;
        memset(color, 0, plane_bytes);
        memset(depth, 0, plane_bytes);
    }
    int32_t rc = shade_bsp(instance, color, depth, pixels, faces_off, face_count, spans_off, span_count);
    if (rc != ASTER_OK)
        return rc;
    if (use_sram) {
        memcpy(guest_color, color, plane_bytes);
        memcpy(guest_depth, depth, plane_bytes);
    }
    return ASTER_OK;
}

static int32_t shade_models(wasm_module_inst_t instance, uint16_t *color, uint16_t *depth,
                            const BenchNativeTile *tile)
{
    if (tile->model_draw_count > BENCH_MODEL_MAX_DRAWS || tile->model_span_count > BENCH_MODEL_MAX_SPANS)
        return ASTER_EINVAL;
    const BenchModelDraw *draws = checked_ptr(instance, tile->model_draws,
        tile->model_draw_count * sizeof(*draws), 4);
    const BenchModelSpan *spans = checked_ptr(instance, tile->model_spans,
        tile->model_span_count * sizeof(*spans), 4);
    if (!draws || !spans)
        return ASTER_EINVAL;
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < tile->model_draw_count; ++i) {
        const BenchModelDraw draw = draws[i];
        if (draw.span_count > tile->model_span_count - cursor || draw.width_shift >= 16 ||
            draw.flags & ~(BENCH_MODEL_COLOR_KEY | BENCH_MODEL_SIGNED_DEPTH) ||
            !draw.palette_count || draw.palette_count > UINT32_MAX / sizeof(uint16_t))
            return ASTER_EINVAL;
        const uint64_t max_index = ((uint64_t)draw.max_v << draw.width_shift) + draw.max_u;
        if (max_index > UINT32_MAX || (max_index >> 16) >= draw.texel_count)
            return ASTER_EINVAL;
        const uint8_t *texels = checked_ptr(instance, draw.texels, draw.texel_count, 1);
        const uint16_t *palette = checked_ptr(instance, draw.palette,
            draw.palette_count * sizeof(*palette), 2);
        if (!texels || !palette)
            return ASTER_EINVAL;
        for (uint32_t s = 0; s < draw.span_count; ++s) {
            const BenchModelSpan span = spans[cursor++];
            if (!span.count || span.count > 320 || span.offset + span.count > tile->pixels ||
                !bench_shade_model_span(color, depth, texels, palette, &draw, &span))
                return ASTER_EINVAL;
        }
    }
    return cursor == tile->model_span_count ? ASTER_OK : ASTER_EINVAL;
}

extern bool aster_bench_geometry_shade(wasm_module_inst_t instance, const BenchPolygonTile *tile,
                                       uint16_t *color, uint16_t *depth);

static int32_t shade_tile(wasm_exec_env_t env, uint32_t tile_off, bool use_polygons)
{
    if (!aster_bench_rows_allows(env)) return ASTER_ENOTSUP;
    wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
    BenchPolygonTile polygon_tile;
    BenchNativeTile tile;
    if (use_polygons) {
        const BenchPolygonTile *request = checked_ptr(instance, tile_off, sizeof(*request), 4);
        if (!request) return ASTER_EINVAL;
        polygon_tile = *request;
        tile = polygon_tile.tile;
    } else {
        const BenchNativeTile *request = checked_ptr(instance, tile_off, sizeof(*request), 4);
        if (!request) return ASTER_EINVAL;
        tile = *request;
    }
    if (!tile.pixels || tile.pixels > BENCH_BSP_MAX_PIXELS || tile.use_sram > 1)
        return ASTER_EINVAL;
    const uint32_t plane_bytes = tile.pixels * sizeof(uint16_t);
    uint16_t *guest_color = checked_ptr(instance, tile.color, plane_bytes, 2);
    if (!guest_color)
        return ASTER_EINVAL;
    uint16_t *color = guest_color, *depth = NULL;
    if (tile.use_sram) {
        if (!tile_sram(tile.pixels, &color, &depth)) return ASTER_ENOMEM;
        memset(color, 0, plane_bytes);
        memset(depth, 0, plane_bytes);
    } else {
        depth = checked_ptr(instance, tile.depth, plane_bytes, 2);
        if (!depth) return ASTER_EINVAL;
    }
    int32_t rc;
    if (use_polygons)
        rc = aster_bench_geometry_shade(instance, &polygon_tile, color, depth) ? ASTER_OK : ASTER_EINVAL;
    else
        rc = shade_bsp(instance, color, depth, tile.pixels, tile.bsp_faces, tile.bsp_faces_count,
                       tile.bsp_spans, tile.bsp_spans_count);
    if (rc == ASTER_OK && (tile.model_draw_count || tile.model_span_count))
        rc = shade_models(instance, color, depth, &tile);
    if (rc == ASTER_OK && tile.use_sram) {
        if (use_polygons && polygon_tile.copy_depth) {
            uint16_t *guest_depth = checked_ptr(instance, tile.depth, plane_bytes, 2);
            if (!guest_depth) return ASTER_EINVAL;
            memcpy(guest_depth, depth, plane_bytes);
        }
        memcpy(guest_color, color, plane_bytes);
    }
    return rc;
}

int32_t aster_bench_tile_shade(wasm_exec_env_t env, uint32_t tile_off)
{
    return shade_tile(env, tile_off, false);
}

int32_t aster_bench_polygon_tile_shade(wasm_exec_env_t env, uint32_t tile_off)
{
    return shade_tile(env, tile_off, true);
}
