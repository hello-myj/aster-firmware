/* SPDX-License-Identifier: MIT */
/* Include once in each WAMR bridge. APP_PERMITTED(env, bit) is supplied by it. */
#if ASTER_APP_EXTENSION_PORT
#include "aster_device.h"
#include "aster_cli.h"
#include "aster_perms.h"
#include <string.h>

static aster_raster_memory_t extension_memory(wasm_exec_env_t env)
{
    wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
    wasm_memory_inst_t memory = wasm_runtime_get_default_memory(instance);
    if (!memory)
        return (aster_raster_memory_t){0};
    return (aster_raster_memory_t){
        .data = wasm_memory_get_base_address(memory),
        .size = wasm_memory_get_cur_page_count(memory) * (uint64_t)wasm_memory_get_bytes_per_page(memory),
    };
}

static int32_t n_gfx_accel_info(wasm_exec_env_t env, uint32_t address, uint32_t size)
{
    if (!aster_device_has(ASTER_DEVICE_METHOD_raster_render))
        return ASTER_ENOTSUP;

    aster_gfx_accel_info_t info;
    const aster_raster_memory_t memory = extension_memory(env);
    void *output = aster_raster_range(&memory, address, sizeof(info), 4);
    if (size < sizeof(info) || !output)
        return ASTER_EINVAL;

    memcpy(&info, output, sizeof(info));
    if (info.size < sizeof(info) || info.size > size || info.version != ASTER_GFX_ACCEL_VERSION)
        return ASTER_EINVAL;
    int result = aster_device_raster_info(&info);
    if (result == ASTER_OK) {
        if (!aster_device_has(ASTER_DEVICE_METHOD_raster_render_batch))
            info.profiles &= ~ASTER_GFX_ACCEL_RASTER565_PAIR;
        memcpy(output, &info, sizeof(info));
    }
    return result;
}

static int32_t n_gfx_accel_render(wasm_exec_env_t env, uint32_t address, uint32_t size)
{
    if (!aster_device_has(ASTER_DEVICE_METHOD_raster_render))
        return ASTER_ENOTSUP;

    aster_gfx_accel_tile_t tile;
    const aster_raster_memory_t memory = extension_memory(env);
    const void *input = aster_raster_range(&memory, address, sizeof(tile), 4);
    if (size < sizeof(tile) || !input)
        return ASTER_EINVAL;

    memcpy(&tile, input, sizeof(tile));
    if (tile.size < sizeof(tile) || tile.size > size || tile.version != ASTER_GFX_ACCEL_VERSION)
        return ASTER_EINVAL;
    return aster_device_raster_render(&memory, &tile);
}

static int32_t n_gfx_accel_render_batch(wasm_exec_env_t env, uint32_t address, uint32_t count)
{
    if (!aster_device_has(ASTER_DEVICE_METHOD_raster_render_batch))
        return ASTER_ENOTSUP;
    if (count != ASTER_RASTER_PAIR_TILES)
        return ASTER_EINVAL;

    aster_gfx_accel_tile_t tiles[ASTER_RASTER_PAIR_TILES];
    const aster_raster_memory_t memory = extension_memory(env);
    const void *input = aster_raster_range(&memory, address, sizeof(tiles), 4);
    if (!input)
        return ASTER_EINVAL;

    memcpy(tiles, input, sizeof(tiles));
    for (uint32_t i = 0; i < count; i++) {
        if (tiles[i].size != sizeof(tiles[i]) || tiles[i].version != ASTER_GFX_ACCEL_VERSION)
            return ASTER_EINVAL;
    }
    int result = aster_device_raster_render_batch(&memory, tiles);
#ifdef APP_RASTER_BATCH_COMPLETED
    if (result == ASTER_OK)
        APP_RASTER_BATCH_COMPLETED();
#endif
    return result;
}

static int32_t n_cli_exec(wasm_exec_env_t env, uint32_t address, uint32_t length,
                          uint32_t output_address, uint32_t capacity)
{
    if (!APP_PERMITTED(env, ASTER_PERM_CLI))
        return ASTER_EPERM;
    if (!length || length > ASTER_CLI_COMMAND_MAX)
        return ASTER_EINVAL;
    if (capacity < ASTER_CLI_OUTPUT_MIN)
        return ASTER_ENOSPC;

    const aster_raster_memory_t memory = extension_memory(env);
    const char *input = aster_raster_range(&memory, address, length, 1);
    char *output = aster_raster_range(&memory, output_address, capacity, 1);
    if (!input || !output)
        return ASTER_EINVAL;

    char result[ASTER_CLI_OUTPUT_MIN];
    int status = aster_cli_dispatch(input, length, result, sizeof(result),
                                    APP_PERMITTED(env, ASTER_PERM_WIFI));
    if (status == ASTER_OK)
        memcpy(output, result, strlen(result) + 1);
    return status;
}

#else

static int32_t n_gfx_accel_info(wasm_exec_env_t env, uint32_t address, uint32_t size)
{
    (void)env;
    (void)address;
    (void)size;
    return ASTER_ENOTSUP;
}

#define n_gfx_accel_render n_gfx_accel_info
#define n_gfx_accel_render_batch n_gfx_accel_info

static int32_t n_cli_exec(wasm_exec_env_t env, uint32_t address, uint32_t length,
                          uint32_t output_address, uint32_t capacity)
{
    (void)env;
    (void)address;
    (void)length;
    (void)output_address;
    (void)capacity;
    return ASTER_ENOTSUP;
}
#endif
