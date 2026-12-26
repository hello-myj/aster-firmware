/* SPDX-License-Identifier: MIT */
#ifndef ASTER_CAMERA_STREAM_MODEL_H
#define ASTER_CAMERA_STREAM_MODEL_H

#include <aster/camera.h>
#include <stddef.h>
#include <stdbool.h>

/* A zero-initialized model lives for the lifetime of the device, across
 * module instances. The caller serializes consumers with the producer, and
 * joins the producer before releasing the slot. Only the consumer ever sees
 * guest addresses. Neither addresses nor native buffers cross the ABI. */
typedef struct {
    const void *owner;
    aster_handle_t handle;
    uint32_t generation, credit;
    bool started;
    uint8_t *slot;
    aster_cam_stream_status_t status;
} aster_camera_stream_t;

int aster_camera_begin(aster_camera_stream_t *cam, const void *owner, uint32_t fps,
                       uint32_t width, uint32_t height, void *(*allocate)(size_t));
void aster_camera_end(aster_camera_stream_t *cam, void (*release)(void *));
bool aster_camera_owns(const aster_camera_stream_t *cam, const void *owner, aster_handle_t handle);

/* Producer delivers complete, packed little-endian RGB565 or a terminal
 * ASTER_E* error. The callback borrows pixels only for the duration of this call. */
void aster_camera_publish(aster_camera_stream_t *cam, const uint8_t *pixels, size_t bytes,
                         uint32_t timestamp_ms, int error);

/* Byte destinations may be unaligned. The bridge checks complete guest
 * ranges (including overlap) before entering the model. */
int aster_camera_read(aster_camera_stream_t *cam, const void *owner, aster_handle_t handle,
                      uint8_t *pixels, uint32_t capacity, void *metadata);
int aster_camera_status(const aster_camera_stream_t *cam, const void *owner,
                        aster_handle_t handle, void *out);

#endif
