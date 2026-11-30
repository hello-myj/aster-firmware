/* SPDX-License-Identifier: MIT */
#pragma once

#include "raster_protocol.h"
#include <stdbool.h>

static inline int32_t raster_fixed_mul(int32_t a, int32_t b)
{
    return (int32_t)(uint32_t)((uint64_t)((int64_t)a * b) >> 16);
}

static inline int32_t raster_clamp_texel(int32_t value, int32_t max)
{
    return value < 0 ? 0 : value > max ? max : value;
}

static inline uint32_t raster_bsp_recip(uint32_t depth)
{
    uint32_t index = (depth >> 7) & 0xffffU;
    return index == 0 ? 0x7fffffffU : 0x40000000U / index;
}

static inline void raster_shade_clear_span(uint16_t *color, uint16_t *depth, const RasterMaterial *face,
                                         const RasterBspSpan *span)
{
    uint32_t z = (uint32_t)span->depth;
    const uint32_t increment = (uint32_t)face->depth_x;
    for (unsigned i = 0; i < span->count; ++i, z += increment) {
        if ((int32_t)z > 0 && depth[i] == 0) {
            color[i] = 0;
            depth[i] = 1;
        }
    }
}

static inline __attribute__((always_inline)) void raster_shade_texture_span(
    uint16_t *color, uint16_t *depth, const uint16_t *texels, const RasterMaterial *face,
    const RasterBspSpan *span, bool bounded, bool cached, uint32_t span_recip, bool depth_safe)
{
    uint32_t z = (uint32_t)span->depth, u = (uint32_t)span->ray_u, v = (uint32_t)span->ray_v;
    const uint32_t depth_x = (uint32_t)face->depth_x;
    const uint32_t step_u = (uint32_t)face->ray_ux, step_v = (uint32_t)face->ray_vx;
    const uint32_t mask = ~(uint32_t)0 << face->width_shift;
    const unsigned v_shift = 16 - face->width_shift;
    const uint32_t base_u = (uint32_t)face->base_u, base_v = (uint32_t)face->base_v;
    const int32_t max_u = face->max_u, max_v = face->max_v;
    const uint32_t texel_count = face->texel_count;
    for (unsigned i = 0; i < span->count; ++i, z += depth_x, u += step_u, v += step_v) {
        if (!depth_safe && (int32_t)z <= 0)
            continue;
        const uint16_t next = (uint16_t)(z >> 8), previous = depth[i];
        if ((depth_safe || previous != 0) && next <= previous)
            continue;
        const uint32_t reciprocal = cached ? span_recip : raster_bsp_recip(z);
        const int32_t perspective = (int32_t)(reciprocal << 3);
        const uint32_t x = (uint32_t)raster_clamp_texel(
            (int32_t)(base_u + (uint32_t)raster_fixed_mul(perspective, (int32_t)u)), max_u);
        const uint32_t y = (uint32_t)raster_clamp_texel(
            (int32_t)(base_v + (uint32_t)raster_fixed_mul(perspective, (int32_t)v)), max_v);
        const uint32_t index = (mask & (y >> v_shift)) + (x >> 16);
        if (bounded || index < texel_count) {
            color[i] = texels[index];
            depth[i] = next;
        }
    }
}

static inline bool raster_constant_recip(const RasterMaterial *face, const RasterBspSpan *span)
{
    const uint32_t pos = (uint32_t)span->depth & 127U;
    const uint32_t room = face->depth_x < 0 ? pos : 127U - pos;
    const uint32_t step = (uint32_t)face->depth_x;
    const uint32_t stride = face->depth_x < 0 ? 0U - step : step;
    return span->depth > 0 && span->count >= 4 && stride <= 127U &&
           stride * (span->count - 1) <= room;
}

static inline void raster_shade_bsp_span(uint16_t *color, uint16_t *depth, const uint16_t *texels,
                                       const RasterMaterial *face, const RasterBspSpan *span)
{
    color += span->offset;
    depth += span->offset;
    if (face->material == RASTER_BSP_CLEAR) {
        raster_shade_clear_span(color, depth, face, span);
    } else if (face->material == RASTER_BSP_BOUNDED_TEXTURE) {
        const int64_t last = (int64_t)span->depth + (int64_t)face->depth_x * (span->count - 1);
        // Every sample is positive and quantizes to a nonzero Z16 word,
        // so a previous word of zero can use the same comparison.
        const bool safe = span->depth >= 256 && span->depth <= 0xffffff &&
                          last >= 256 && last <= 0xffffff;
        const bool cached = raster_constant_recip(face, span);
        if (safe && cached) {
            raster_shade_texture_span(color, depth, texels, face, span, true, true,
                                     raster_bsp_recip((uint32_t)span->depth), true);
        } else if (safe) {
            raster_shade_texture_span(color, depth, texels, face, span, true, false, 0, true);
        } else if (cached) {
            raster_shade_texture_span(color, depth, texels, face, span, true, true,
                                     raster_bsp_recip((uint32_t)span->depth), false);
        } else {
            raster_shade_texture_span(color, depth, texels, face, span, true, false, 0, false);
        }
    } else {
        raster_shade_texture_span(color, depth, texels, face, span, false, false, 0, false);
    }
}
