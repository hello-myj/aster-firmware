/* SPDX-License-Identifier: MIT */
#pragma once
#include <aster/aster.h>
#include <wasm_export.h>
#include "aster_idf_runtime.h"
void aster_idf_graphics_cleanup(void);
bool aster_idf_touch_event(aster_event_t *event);
bool aster_idf_app_touch_event(aster_event_t *event, bool *injected);
int aster_idf_touch_command(int argc, char **argv);
void aster_idf_map_touch(aster_event_t *event);
void aster_idf_graphics_reset_touch(void);
int aster_idf_feature(uint32_t bit);
int aster_idf_display_count(void);

uint32_t aster_idf_touch_mask(void);
bool aster_idf_touch_pending(void);

void aster_idf_graphics_perf_reset(void);
void aster_idf_graphics_perf_report(void);

void aster_idf_graphics_abort_frame(void);
