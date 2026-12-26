/* SPDX-License-Identifier: MIT */
#pragma once
#include <wasm_export.h>
#include <aster/event.h>
/* Reset cursor to zero and capture now_ms once at the start of a frame. */
bool aster_idf_next_timer(aster_event_t *event, unsigned *cursor, uint64_t now_ms);
void aster_idf_timers_cleanup(void);
