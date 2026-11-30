/* SPDX-License-Identifier: MIT */
#include "aster_raster565.h"
#include <aster/error.h>
#include <array>
#include <cassert>
#include <cstddef>

struct Fixture {
    uint32_t unused;
    aster_raster_point_t points[4];
    aster_raster_polygon_t polygon;
    uint32_t active;
    aster_raster_indexed_draw_t draw;
    aster_raster_indexed_span_t span;
    aster_raster_indexed_run_t run;
    uint16_t texture;
    uint8_t index;
    uint16_t palette;
    uint16_t color[960];
    uint16_t depth[960];
    uint16_t second[960];
};

int main()
{
    Fixture fixture{};
    fixture.points[0] = {0, 0};
    fixture.points[1] = {479 << 16, 0};
    fixture.points[2] = {479 << 16, 1 << 16};
    fixture.points[3] = {0, 1 << 16};
    fixture.polygon.material = {0, offsetof(Fixture, texture), 1, 0, ASTER_RASTER_BOUNDED_TEXTURE,
                                0, 0, 0, 0, 0, 0, 0};
    fixture.polygon.point_count = 4;
    fixture.polygon.depth_base = 512;
    fixture.texture = 0x07e0;
    fixture.palette = 0xf800;
    fixture.draw.span_count = 1;
    fixture.draw.texels = offsetof(Fixture, index);
    fixture.draw.texel_count = 1;
    fixture.draw.palette = offsetof(Fixture, palette);
    fixture.draw.palette_count = 1;
    fixture.span = {480, 1, 0, 0, 768, 0};

    const aster_gfx_accel_info_t limits = {
        sizeof(limits), ASTER_GFX_ACCEL_VERSION,
        ASTER_GFX_ACCEL_RASTER565 | ASTER_GFX_ACCEL_RASTER565_INDEXED_RUNS,
        480, 480, 10240, 256, 4096, 128, 512, 1024,
    };
    const aster_raster_memory_t memory{reinterpret_cast<uint8_t *>(&fixture), sizeof(fixture)};
    const aster_gfx_accel_tile_t tile = {
        sizeof(tile), ASTER_GFX_ACCEL_VERSION, ASTER_RASTER_COPY_DEPTH, 480, 480, 0, 2, 0, 0,
        offsetof(Fixture, color), offsetof(Fixture, depth),
        offsetof(Fixture, polygon), 1, offsetof(Fixture, points), 4,
        offsetof(Fixture, active), 1, offsetof(Fixture, draw), 1, offsetof(Fixture, span), 1,
    };
    std::array<uint16_t, 960> color, depth;
    auto render = [&](const aster_gfx_accel_tile_t& req) {
        return aster_raster565_render(&memory, &limits, &req, color.data(), depth.data());
    };

    assert(render(tile) == ASTER_OK);
    for (unsigned i = 0; i < 960; i++) {
        assert(fixture.color[i] == (i == 480 ? 0xf800 : 0x07e0));
        assert(fixture.depth[i] == (i == 480 ? 3 : 2));
    }

    fixture.texture = 0x001f;
    fixture.span = {479, 2, 0, 0, 768, 0};
    assert(render(tile) == ASTER_EINVAL);
    assert(fixture.color[0] == 0x07e0 && fixture.color[480] == 0xf800);
    fixture.span.offset = 480;
    fixture.span.count = 1;
    auto malformed = tile;
    malformed.depth = malformed.color + 2;
    assert(render(malformed) == ASTER_EINVAL);
    malformed = tile;
    malformed.points = UINT32_MAX - 3;
    assert(render(malformed) == ASTER_EINVAL);
    malformed = tile;
    malformed.flags = 0;
    malformed.depth = 0;
    assert(render(malformed) == ASTER_OK);
    assert(fixture.color[0] == 0x001f && fixture.depth[480] == 3);

    fixture.texture = 0x07e0;
    auto other = tile;
    other.flags = 0;
    other.color = offsetof(Fixture, second);
    std::array<uint16_t, 960> other_color, other_depth;
    aster_raster565_result_t pair[ASTER_RASTER_PAIR_TILES];
    assert(aster_raster565_shade(&memory, &limits, &tile, color.data(), depth.data(), &pair[0]) == ASTER_OK);
    assert(aster_raster565_shade(&memory, &limits, &other, other_color.data(), other_depth.data(), &pair[1]) == ASTER_OK);
    assert(fixture.color[0] == 0x001f && fixture.second[0] == 0);
    auto overlap = pair[1];
    pair[1].out_color = fixture.depth + 1;
    assert(aster_raster565_publish_pair(pair) == ASTER_EINVAL);
    assert(fixture.color[0] == 0x001f && fixture.second[0] == 0);
    pair[1] = overlap;
    assert(aster_raster565_publish_pair(pair) == ASTER_OK);
    assert(fixture.color[0] == 0x07e0 && fixture.second[0] == 0x07e0);
    assert(fixture.color[480] == 0xf800 && fixture.second[480] == 0xf800);

    auto runs = tile;
    runs.flags |= ASTER_RASTER_INDEXED_RUNS;
    runs.indexed_spans = offsetof(Fixture, run);
    fixture.run = {1, 1, {0, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, 0, 0, 768, 0, 0, 0, 0, 0};
    assert(render(runs) == ASTER_OK);
    assert(fixture.color[479] == 0x07e0 && fixture.color[480] == 0xf800);
    assert(fixture.depth[479] == 2 && fixture.depth[480] == 3);

    fixture.texture = 0x001f;
    fixture.run.left.height = 0;
    assert(render(runs) == ASTER_EINVAL);
    assert(fixture.color[479] == 0x07e0);

}
