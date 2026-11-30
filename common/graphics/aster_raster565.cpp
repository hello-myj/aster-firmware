/* SPDX-License-Identifier: MIT */
#include "aster_raster565.h"

#include <aster/error.h>
#include <cstring>
#include "raster_polygons.hpp"
#include "raster_indexed_pixels.h"

namespace {

template<typename T>
const T *resolve_array(const aster_raster_memory_t *memory, uint32_t offset, uint32_t count)
{
    if (count > UINT32_MAX / sizeof(T))
        return nullptr;
    return static_cast<const T *>(aster_raster_range(memory, offset, count * sizeof(T), alignof(T)));
}

bool valid_run_edge(const aster_raster_run_edge_t& e)
{
    return e.x >= -131072 && e.x <= 131072 && e.step >= -65536 && e.step <= 65536 &&
        e.height && e.height <= UINT16_MAX && e.error < e.height && e.remainder < e.height;
}

inline unsigned run_edge_carry(aster_raster_run_edge_t& e)
{
    e.error += e.remainder;
    const bool carry = e.error >= e.height;
    if (carry)
        e.error -= e.height;
    e.x += e.step + static_cast<int32_t>(carry);
    return carry;
}

bool shade_run(uint16_t *color, uint16_t *depth, const uint8_t *texels,
               const uint16_t *palette, const aster_raster_indexed_draw_t& draw,
               aster_raster_indexed_run_t run, uint32_t rows, uint32_t width)
{
    if (!run.rows || run.first_row >= rows || run.rows > rows - run.first_row ||
        !valid_run_edge(run.left) || !valid_run_edge(run.right))
        return false;

    const uint32_t du = static_cast<uint32_t>(draw.step_u);
    const uint32_t dv = static_cast<uint32_t>(draw.step_v);
    const uint32_t dz = static_cast<uint32_t>(draw.step_depth);
    const uint32_t dt = static_cast<uint32_t>(draw.step_tone);
    const uint32_t sl = static_cast<uint32_t>(run.left.step);
    const uint32_t advance_u = run.step_u_y + sl * du;
    const uint32_t advance_v = run.step_v_y + sl * dv;
    const uint32_t advance_z = run.step_depth_y + sl * dz;
    const uint32_t advance_t = run.step_tone_y + sl * dt;
    uint32_t u = run.u, v = run.v, z = run.depth, tone = run.tone;
    uint32_t offset = run.first_row * width;
    for (uint32_t row = 0; row < run.rows; row++, offset += width) {
        const int32_t first = std::max<int32_t>(0, run.left.x);
        const int32_t end = std::min(static_cast<int32_t>(width), run.right.x);
        if (first < end) {
            const uint32_t skip = first - run.left.x;
            const aster_raster_indexed_span_t span{
                static_cast<uint16_t>(offset + first), static_cast<uint16_t>(end - first),
                static_cast<int32_t>(u + skip * du), static_cast<int32_t>(v + skip * dv),
                static_cast<int32_t>(z + skip * dz), static_cast<int32_t>(tone + skip * dt)
            };
            if (!raster_shade_model_span(color, depth, texels, palette, &draw, &span))
                return false;
        }
        const unsigned carry = run_edge_carry(run.left);
        run_edge_carry(run.right);
        u += advance_u + carry * du;
        v += advance_v + carry * dv;
        z += advance_z + carry * dz;
        tone += advance_t + carry * dt;
    }
    return true;
}

bool shade_indexed(const aster_raster_memory_t *memory, const aster_gfx_accel_tile_t& tile,
                   uint32_t pixels, uint16_t *color, uint16_t *depth)
{
    if (!tile.indexed_draw_count && !tile.indexed_span_count)
        return true;
    const auto *draws = resolve_array<aster_raster_indexed_draw_t>(
        memory, tile.indexed_draws, tile.indexed_draw_count);
    const bool indexed_runs = (tile.flags & ASTER_RASTER_INDEXED_RUNS) != 0;
    const auto *spans = indexed_runs ? nullptr : resolve_array<aster_raster_indexed_span_t>(
        memory, tile.indexed_spans, tile.indexed_span_count);
    const auto *runs = indexed_runs ? resolve_array<aster_raster_indexed_run_t>(
        memory, tile.indexed_spans, tile.indexed_span_count) : nullptr;
    if (!draws || (!spans && !runs))
        return false;

    uint32_t cursor = 0;
    for (uint32_t i = 0; i < tile.indexed_draw_count; i++) {
        const auto draw = draws[i];
        if (draw.span_count > tile.indexed_span_count - cursor || draw.width_shift >= 16 ||
            (draw.flags & ~(ASTER_RASTER_COLOR_KEY | ASTER_RASTER_SIGNED_DEPTH)) ||
            ((draw.flags & ASTER_RASTER_COLOR_KEY) &&
             ((draw.flags & ASTER_RASTER_SIGNED_DEPTH) || draw.color_key > 255)))
            return false;
        const uint64_t max_index = (uint64_t{draw.max_v} << draw.width_shift) + draw.max_u;
        if (max_index > UINT32_MAX || (max_index >> 16) >= draw.texel_count ||
            draw.palette_count == 0 || draw.palette_count > 8192)
            return false;
        const auto *texels = resolve_array<uint8_t>(memory, draw.texels, draw.texel_count);
        const auto *palette = resolve_array<uint16_t>(memory, draw.palette, draw.palette_count);
        if (!texels || !palette)
            return false;
        for (uint32_t s = 0; s < draw.span_count; s++) {
            if (runs) {
                if (!shade_run(color, depth, texels, palette, draw, runs[cursor++],
                               tile.end_row - tile.first_row, tile.width))
                    return false;
                continue;
            }
            const auto span = spans[cursor++];
            if (!span.count || span.offset >= pixels ||
                span.count > tile.width - span.offset % tile.width ||
                !raster_shade_model_span(color, depth, texels, palette, &draw, &span))
                return false;
        }
    }
    return cursor == tile.indexed_span_count;
}

} // namespace

extern "C" int aster_raster565_shade(const aster_raster_memory_t *memory,
                                       const aster_gfx_accel_info_t *limits,
                                       const aster_gfx_accel_tile_t *request,
                                       uint16_t *color, uint16_t *depth,
                                      aster_raster565_result_t *result)
{
    const auto& tile = *request;
    if ((tile.flags & ASTER_RASTER_INDEXED_RUNS) &&
        !(limits->profiles & ASTER_GFX_ACCEL_RASTER565_INDEXED_RUNS))
        return ASTER_ENOTSUP;
    if (tile.version != ASTER_GFX_ACCEL_VERSION || tile.size < sizeof(tile) ||
        (tile.flags & ~(ASTER_RASTER_COPY_DEPTH | ASTER_RASTER_INDEXED_RUNS)) ||
        !tile.width || tile.width > limits->max_width || !tile.height ||
        tile.height > limits->max_height || tile.first_row >= tile.end_row ||
        tile.end_row > tile.height || tile.polygon_count > limits->max_polygons ||
        tile.point_count > limits->max_vertices || tile.active_count > tile.polygon_count ||
        tile.indexed_draw_count > limits->max_indexed_draws ||
        tile.indexed_span_count > limits->max_indexed_spans)
        return ASTER_EINVAL;

    const uint64_t area = uint64_t{tile.width} * (tile.end_row - tile.first_row);
    if (area > limits->max_tile_pixels || area > UINT16_MAX)
        return ASTER_EINVAL;
    const auto pixels = static_cast<uint32_t>(area);
    const auto bytes = pixels * static_cast<uint32_t>(sizeof(uint16_t));
    void *out = aster_raster_range(memory, tile.color, bytes, alignof(uint16_t));
    void *out_depth = nullptr;
    if (tile.flags & ASTER_RASTER_COPY_DEPTH) {
        out_depth = aster_raster_range(memory, tile.depth, bytes, alignof(uint16_t));
        if (!out_depth || (uint64_t{tile.color} < uint64_t{tile.depth} + bytes &&
                           uint64_t{tile.depth} < uint64_t{tile.color} + bytes))
            return ASTER_EINVAL;
    }
    if (!out)
        return ASTER_EINVAL;

    RasterPolygonTile shape{};
    shape.tile.pixels = pixels;
    shape.first_row = tile.first_row;
    shape.end_row = tile.end_row;
    shape.center_x = tile.center_x;
    shape.center_y = tile.center_y;
    shape.polygons = tile.polygons;
    shape.polygon_count = tile.polygon_count;
    shape.points = tile.points;
    shape.point_count = tile.point_count;
    shape.active = tile.active;
    shape.active_count = tile.active_count;

    std::memset(color, 0, bytes);
    std::memset(depth, 0, bytes);
    auto resolve = [memory](uint32_t offset, uint32_t size, unsigned alignment) {
        return aster_raster_range(memory, offset, size, alignment);
    };
    if (!soft3d::ShadeBspPolygons(shape, color, depth, resolve, tile.width, tile.height,
                                 limits->max_polygon_vertices, true) ||
        !shade_indexed(memory, tile, pixels, color, depth))
        return ASTER_EINVAL;

    *result = {out, out_depth, color, depth, bytes};
    return ASTER_OK;
}

extern "C" void aster_raster565_publish(const aster_raster565_result_t *result)
{
    if (result->out_depth)
        std::memcpy(result->out_depth, result->depth, result->bytes);
    std::memcpy(result->out_color, result->color, result->bytes);
}

static bool overlap(const void *a, size_t a_size, const void *b, size_t b_size)
{
    if (!a || !b)
        return false;
    const auto x = reinterpret_cast<uintptr_t>(a);
    const auto y = reinterpret_cast<uintptr_t>(b);
    return x <= y ? y - x < a_size : x - y < b_size;
}

extern "C" int aster_raster565_publish_pair(const aster_raster565_result_t *pair)
{
    const auto& a = pair[0];
    const auto& b = pair[1];
    if (overlap(a.out_color, a.bytes, b.out_color, b.bytes) ||
        overlap(a.out_color, a.bytes, b.out_depth, b.bytes) ||
        overlap(a.out_depth, a.bytes, b.out_color, b.bytes) ||
        overlap(a.out_depth, a.bytes, b.out_depth, b.bytes))
        return ASTER_EINVAL;
    aster_raster565_publish(&a);
    aster_raster565_publish(&b);
    return ASTER_OK;
}

extern "C" int aster_raster565_render(const aster_raster_memory_t *memory,
                                      const aster_gfx_accel_info_t *limits,
                                      const aster_gfx_accel_tile_t *tile,
                                      uint16_t *color, uint16_t *depth)
{
    aster_raster565_result_t result;
    int rc = aster_raster565_shade(memory, limits, tile, color, depth, &result);
    if (rc == ASTER_OK)
        aster_raster565_publish(&result);
    return rc;
}
