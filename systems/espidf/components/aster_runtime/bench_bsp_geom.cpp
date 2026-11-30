/* SPDX-License-Identifier: MIT */
#include "bench_geom_shade.hpp"
#include "wasm_export.h"

extern "C" bool aster_bench_geometry_shade(wasm_module_inst_t instance,
                                           const BenchPolygonTile* tile, uint16_t* color, uint16_t* depth)
{
    auto resolve = [&](uint32_t offset, uint32_t bytes, unsigned alignment) -> const void* {
        if ((offset & (alignment - 1)) ||
            !wasm_runtime_validate_app_addr(instance, offset, bytes)) return nullptr;
        return wasm_runtime_addr_app_to_native(instance, offset);
    };
    return soft3d::ShadeBspPolygons(*tile, color, depth, resolve);
}
