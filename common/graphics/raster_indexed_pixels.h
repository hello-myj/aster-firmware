/* SPDX-License-Identifier: MIT */
#pragma once

#include "raster_protocol.h"
#include <stdbool.h>

static inline __attribute__((always_inline)) bool raster_shade_model_span_impl(
    uint16_t *color, uint16_t *depth, const uint8_t *texels, const uint16_t *palette,
    const RasterIndexedDraw *draw, const RasterIndexedSpan *span, bool color_key, bool signed_depth,
    bool bounded_tone)
{
    color += span->offset;
    depth += span->offset;
    uint32_t z = (uint32_t)span->depth, u = (uint32_t)span->u, v = (uint32_t)span->v;
    uint32_t tone = (uint32_t)span->tone;
    const uint32_t dz = (uint32_t)draw->step_depth;
    const uint32_t du = (uint32_t)draw->step_u;
    const uint32_t dv = (uint32_t)draw->step_v;
    const uint32_t dt = (uint32_t)draw->step_tone;
    const uint32_t max_u = draw->max_u, max_v = draw->max_v, shift = draw->width_shift;
    const uint32_t palette_count = draw->palette_count;
    const uint8_t transparent = (uint8_t)draw->color_key;
    const uint16_t order = signed_depth ? 0x8000U : 0;
    for (unsigned i = 0; i < span->count; ++i, z += dz, u += du, v += dv, tone += dt) {
        const uint16_t next = (uint16_t)(z >> 8), previous = depth[i];
        const bool visible = previous == next ? color[i] == 0 :
            (previous ^ order) < (next ^ order);
        if (!visible) continue;
        const uint32_t offset = (((v & max_v) << shift) + (u & max_u)) >> 16;
        const uint8_t index = texels[offset];
        if (color_key && index == transparent) continue;
        const uint32_t intensity = (int32_t)tone > 0 ? tone >> 8 : 0;
        const uint32_t entry = ((uint32_t)index << 5) | intensity;
        if (!bounded_tone && entry >= palette_count) return false;
        color[i] = palette[entry];
        depth[i] = next;
    }
    return true;
}

static inline bool raster_shade_model_span(uint16_t *color, uint16_t *depth, const uint8_t *texels,
                                          const uint16_t *palette, const RasterIndexedDraw *draw,
                                          const RasterIndexedSpan *span)
{
    const int64_t final_tone = (int64_t)span->tone + (int64_t)draw->step_tone * (span->count - 1);
    const bool bounded = draw->palette_count >= 8192 && span->tone < 8192 &&
                         final_tone >= INT32_MIN && final_tone < 8192;
    if (draw->flags & RASTER_MODEL_SIGNED_DEPTH) {
        return bounded ? raster_shade_model_span_impl(color, depth, texels, palette, draw, span,
                                                     false, true, true)
                       : raster_shade_model_span_impl(color, depth, texels, palette, draw, span,
                                                     false, true, false);
    }
    const bool keyed = (draw->flags & RASTER_MODEL_COLOR_KEY) != 0;
    return bounded ? raster_shade_model_span_impl(color, depth, texels, palette, draw, span,
                                                 keyed, false, true)
                   : raster_shade_model_span_impl(color, depth, texels, palette, draw, span,
                                                 keyed, false, false);
}
