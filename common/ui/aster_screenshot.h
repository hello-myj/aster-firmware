/* SPDX-License-Identifier: MIT */
#ifndef ASTER_SCREENSHOT_H
#define ASTER_SCREENSHOT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const uint8_t *pixels;
    uint32_t width, height, stride; /* stride in pixels */
    bool big_endian;
} aster_shot_frame_t;

typedef void (*aster_shot_emit_fn)(void *context, const char *line);

/* The caller keeps the frame stable until transmission returns. */
bool aster_shot_send(const aster_shot_frame_t *frame, aster_shot_emit_fn emit, void *context);

#endif
