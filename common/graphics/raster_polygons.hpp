/* SPDX-License-Identifier: MIT */
#pragma once

#include "raster_bsp_pixels.h"
#include "raster_scan.hpp"

namespace soft3d {

template<class Resolve>
bool ShadeBspPolygons(const RasterPolygonTile& request, uint16_t* color, uint16_t* depth,
                      Resolve resolve, unsigned width = 320, unsigned height = 240,
                      unsigned maxPolygonVertices = 128, bool publicProfile = false)
{
    if (request.first_row >= request.end_row || request.end_row > height ||
        !width || width > 8192 || !height || height > 8192 ||
        request.tile.pixels != width * (request.end_row - request.first_row) ||
        request.polygon_count > RASTER_BSP_MAX_FACES || request.point_count > RASTER_BSP_MAX_POINTS ||
        request.active_count > request.polygon_count) return false;
    if (!request.active_count) return true;
    const auto* polygons = static_cast<const RasterPolygon*>(
        resolve(request.polygons, request.polygon_count * sizeof(RasterPolygon), 4));
    const auto* points = static_cast<const RasterPoint*>(
        resolve(request.points, request.point_count * sizeof(RasterPoint), 4));
    const auto* active = static_cast<const uint32_t*>(
        resolve(request.active, request.active_count * sizeof(uint32_t), 4));
    if (!polygons || !points || !active) return false;
    struct PolygonView {
        const RasterPoint* points;
        std::size_t count;
        std::size_t size() const { return count; }
        const RasterPoint& operator[](std::size_t i) const { return points[i]; }
    };

    auto add = [](int32_t a, int32_t b) {
        return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
    };
    for (unsigned i = 0; i < request.active_count; ++i) {
        const auto index = active[i];
        if (index >= request.polygon_count) return false;
        const RasterPolygon command = polygons[index];
        if (command.first_point > request.point_count ||
            command.point_count > request.point_count - command.first_point ||
            command.point_count < 3 || command.point_count > maxPolygonVertices) return false;
        const PolygonView view{points + command.first_point, command.point_count};
        constexpr int32_t coordinateLimit = 8192 * 65536;
        for (unsigned vertex = 0; vertex < command.point_count; ++vertex) {
            const auto& p = view[vertex];
            if (p.x < -coordinateLimit || p.x > coordinateLimit ||
                p.y < -coordinateLimit || p.y > coordinateLimit) return false;
        }

        const auto& face = command.material;
        const uint16_t* texels = nullptr;
        if (face.material > RASTER_BSP_BOUNDED_TEXTURE || (publicProfile && face.span_count))
            return false;
        if (face.material != RASTER_BSP_CLEAR) {
            if (!face.texel_count || face.texel_count > UINT32_MAX / sizeof(uint16_t) ||
                face.width_shift > 16 || face.max_u < 0 || face.max_v < 0) return false;
            texels = static_cast<const uint16_t*>(resolve(face.texels, face.texel_count * sizeof(uint16_t), 2));
            if (!texels) return false;
            if (face.material == RASTER_BSP_BOUNDED_TEXTURE) {
                const auto mask = ~uint32_t{0} << face.width_shift;
                const auto maxIndex = (mask & (static_cast<uint32_t>(face.max_v) >> (16 - face.width_shift))) +
                    (static_cast<uint32_t>(face.max_u) >> 16);
                if (maxIndex >= face.texel_count) return false;
            }
        }
        auto draw = [&](int y, int first, int last) __attribute__((always_inline)) {
            const int32_t dx = static_cast<int32_t>((static_cast<uint32_t>(first) << 16) -
                                                   static_cast<uint32_t>(request.center_x));
            const int32_t dy = static_cast<int32_t>((static_cast<uint32_t>(y) << 16) -
                                                   static_cast<uint32_t>(request.center_y));
            const RasterBspSpan span{
                static_cast<uint16_t>((y - request.first_row) * width + first),
                static_cast<uint16_t>(last - first + 1),
                add(command.depth_base, add(raster_fixed_mul(dx, face.depth_x), raster_fixed_mul(dy, command.depth_y))),
                add(add(raster_fixed_mul(dx, face.ray_ux), raster_fixed_mul(dy, command.ray_uy)), command.ray_uz),
                add(add(raster_fixed_mul(dx, face.ray_vx), raster_fixed_mul(dy, command.ray_vy)), command.ray_vz)
            };
            raster_shade_bsp_span(color, depth, texels, &face, &span);
        };
        if (!ScanConvexSpans(view, width, height, draw, request.first_row, request.end_row))
            ScanTriangleSpans(view, width, height, draw, request.first_row, request.end_row);
    }
    return true;
}

} // namespace soft3d
