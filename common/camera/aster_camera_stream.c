/* SPDX-License-Identifier: MIT */
#include "aster_camera_stream.h"
#include <string.h>

#define CAMERA_TAG UINT32_C(0x0c000000)
#define CAMERA_GENERATIONS UINT32_C(0x00ffffff)
#define CAMERA_DIM_LIMIT 8192u

_Static_assert(sizeof(aster_cam_frame_t) == 12, "camera frame ABI");
_Static_assert(sizeof(aster_cam_stream_status_t) == 40, "camera status ABI");

int aster_camera_begin(aster_camera_stream_t *cam, const void *owner, uint32_t fps,
                       uint32_t width, uint32_t height, void *(*allocate)(size_t))
{
    if (!owner || !fps || fps > ASTER_CAM_MAX_FPS || !allocate)
        return ASTER_EINVAL;
    if (cam->owner)
        return ASTER_EBUSY;
    /* Never recycle an old generation, even if WAMR reuses the instance
     * address. Exhaustion requires 16,777,215 opens in a single boot. */
    if (cam->generation >= CAMERA_GENERATIONS)
        return ASTER_ENOSPC;
    if (!width || !height || width > CAMERA_DIM_LIMIT || height > CAMERA_DIM_LIMIT)
        return ASTER_EIO;
    uint32_t bytes = width * height * 2u;
    uint8_t *slot = allocate(bytes);
    if (!slot)
        return ASTER_ENOMEM;
    cam->owner = owner;
    cam->handle = CAMERA_TAG | ++cam->generation;
    cam->slot = slot;
    cam->status = (aster_cam_stream_status_t){
        .width = width, .height = height, .format = ASTER_PIXEL_RGB565,
        .frame_bytes = bytes, .max_fps = fps,
    };
    return ASTER_OK;
}

void aster_camera_end(aster_camera_stream_t *cam, void (*release)(void *))
{
    if (cam->slot)
        release(cam->slot);
    *cam = (aster_camera_stream_t){.generation = cam->generation};
}

bool aster_camera_owns(const aster_camera_stream_t *cam, const void *owner, aster_handle_t handle)
{
    return owner && owner == cam->owner && handle && handle == cam->handle;
}

void aster_camera_publish(aster_camera_stream_t *cam, const uint8_t *pixels, size_t bytes,
                         uint32_t timestamp_ms, int error)
{
    aster_cam_stream_status_t *s = &cam->status;
    if (!cam->owner || s->last_error)
        return;
    if (error || !pixels || bytes != s->frame_bytes) {
        s->last_error = error < 0 ? error : ASTER_EIO;
        s->ready = 0;
        return;
    }
    if (cam->started) {
        /* Unsigned deltas cover the millisecond clock wrapping. Keep less
         * than 1 ms of rounding credit so 30 fps can alternate 33 and 34 ms
         * intervals without accumulating a burst after a sensor stall. */
        uint32_t elapsed = timestamp_ms - s->latest.timestamp_ms;
        uint64_t ticks = (uint64_t)elapsed * s->max_fps + cam->credit;
        if (ticks < 1000)
            return;
        ticks -= 1000;
        cam->credit = ticks < s->max_fps ? (uint32_t)ticks : s->max_fps - 1;
    }
    memcpy(cam->slot, pixels, bytes);
    cam->started = true;
    s->latest.dropped += s->ready;
    s->latest.sequence++;
    s->latest.timestamp_ms = timestamp_ms;
    s->ready = 1;
}

int aster_camera_read(aster_camera_stream_t *cam, const void *owner, aster_handle_t handle,
                      uint8_t *pixels, uint32_t capacity, void *metadata)
{
    if (!aster_camera_owns(cam, owner, handle))
        return ASTER_EBADF;
    aster_cam_stream_status_t *s = &cam->status;
    if (!pixels || capacity < s->frame_bytes || !metadata)
        return ASTER_EINVAL;
    if (s->last_error)
        return s->last_error;
    if (!s->ready)
        return ASTER_EAGAIN;
    memcpy(pixels, cam->slot, s->frame_bytes);
    memcpy(metadata, &s->latest, sizeof(s->latest));
    s->ready = 0;
    return ASTER_OK;
}

int aster_camera_status(const aster_camera_stream_t *cam, const void *owner,
                        aster_handle_t handle, void *out)
{
    if (!aster_camera_owns(cam, owner, handle))
        return ASTER_EBADF;
    if (!out)
        return ASTER_EINVAL;
    memcpy(out, &cam->status, sizeof(cam->status));
    return ASTER_OK;
}
