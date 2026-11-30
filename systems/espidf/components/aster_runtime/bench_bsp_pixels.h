/* SPDX-License-Identifier: MIT */
#pragma once

#include "bench_bsp_protocol.h"
#include "../../../../common/graphics/raster_bsp_pixels.h"

#define bench_fixed_mul raster_fixed_mul
#define bench_clamp_texel raster_clamp_texel
#define bench_bsp_recip raster_bsp_recip
#define bench_shade_clear_span raster_shade_clear_span
#define bench_shade_texture_span raster_shade_texture_span
#define bench_constant_recip raster_constant_recip
#define bench_shade_bsp_span raster_shade_bsp_span
