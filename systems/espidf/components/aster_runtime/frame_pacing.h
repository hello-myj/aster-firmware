/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

/* The frame-rate service accepts 1..120 Hz. Keep the fractional microseconds
 * so the callback clock stays in phase with fixed-rate audio producers. */
typedef struct {
    int64_t next_us;
    uint32_t fps, fraction;
} frame_pacer_t;

static inline frame_pacer_t frame_pacer_start(int64_t now, uint32_t fps)
{
    return (frame_pacer_t){.next_us = now, .fps = fps};
}

static inline int64_t frame_pacer_wait(frame_pacer_t *clock, int64_t now, uint32_t fps)
{
    if (clock->fps != fps)
        *clock = frame_pacer_start(now, fps);
    const int64_t period = 1000000u / fps;
    clock->next_us += period;
    clock->fraction += 1000000u % fps;
    if (clock->fraction >= fps) {
        clock->next_us++;
        clock->fraction -= fps;
    }
    int64_t remaining = clock->next_us - now;
    /* A short overrun is recoverable on the next light frame. Re-anchoring
     * on every overrun accumulates permanent lag and drains the PCM ring.
     * After an entire extra period, discard the debt to bound catch-up. */
    if (remaining <= -period)
        *clock = frame_pacer_start(now, fps);
    return remaining;
}
