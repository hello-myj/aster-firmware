/* SPDX-License-Identifier: MIT */
#pragma once
#include "wasm_export.h"

int32_t aster_bench_dispatch(wasm_exec_env_t env, uint32_t route, uint32_t a, uint32_t b,
                             uint32_t c, uint32_t d, uint32_t e);
void aster_bench_rows_set_owner(wasm_exec_env_t owner);
void aster_bench_rows_cleanup(void);
bool aster_bench_rows_allows(wasm_exec_env_t env);
bool aster_bench_fast_frame_pacing(void);
void aster_bench_bsp_cleanup(void);
int32_t aster_bench_bsp_shade(wasm_exec_env_t env, uint32_t color_off, uint32_t depth_off,
                             uint32_t pixels, uint32_t faces_off, uint32_t face_count,
                             uint32_t spans_off, uint32_t span_count, uint32_t use_sram);
int32_t aster_bench_tile_shade(wasm_exec_env_t env, uint32_t tile_off);
int32_t aster_bench_polygon_tile_shade(wasm_exec_env_t env, uint32_t tile_off);
