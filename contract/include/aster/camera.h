/* SPDX-License-Identifier: MIT
 * RGB565 camera. Geometry discovery needs no permission.
 * Reading a frame requires the camera permission and ASTER_FEATURE_CAMERA.
 * Use the nonblocking stream interface for preview.
 */
#ifndef ASTER_CAMERA_H
#define ASTER_CAMERA_H

#include "services.h"

/* Native capture geometry, RGB565 (2 bytes/px). out_w/out_h may be NULL.
 * ASTER_ENODEV if the board has no camera. */
ASTER_API(7, 5, 2, int32_t, aster_cam_info, (uint32_t *out_w, uint32_t *out_h), (out_w, out_h));

/* Capture one RGB565 frame into `buf` (a wasm offset). `size` must be at
 * least w*h*2. Returns ASTER_OK on success; ASTER_ENODEV (no camera),
 * ASTER_EINVAL (buffer too small / bad ptr), or ASTER_EIO (capture failed). */
ASTER_API(7, 6, 2, int32_t, aster_cam_read, (uint8_t *buf, uint32_t size), (buf, size));

/* CAMERA_STREAM 1.0. A single latest-frame slot, with a delivery limit of
 * 1..30 fps. Native geometry, tightly packed ASTER_PIXEL_RGB565 (LE).
 * All counters and the monotonic millisecond timestamp wrap at 2^32.
 * sequence starts at one. dropped counts unread frames overwritten in
 * the slot, excluding sensor frames skipped by the rate limit. */
#define ASTER_CAM_MAX_FPS 30u
typedef struct {
	uint32_t sequence, timestamp_ms, dropped;
} aster_cam_frame_t;

typedef struct {
	uint32_t width, height, format, frame_bytes, max_fps;
	uint32_t ready; /* one unread frame available */
	aster_cam_frame_t latest; /* zero until the first frame */
	int32_t last_error; /* terminal capture failure, close before retry */
} aster_cam_stream_status_t;

/* Requires "camera". Only one session per camera, ASTER_EBUSY if occupied.
 * Success returns ASTER_OK and writes a nonzero, instance-owned handle. */
ASTER_API(17, 1, 2, int32_t, aster_cam_stream_open, (uint32_t max_fps, aster_handle_t *out), (max_fps, out));

/* Copy and consume the latest unread frame. capacity >= frame_bytes.
 * The buffer and metadata must be disjoint. On failure neither is changed.
 * ASTER_EAGAIN means retry at a later event. */
ASTER_API(17, 2, 4, int32_t, aster_cam_stream_read, (aster_handle_t handle, uint8_t *buf, uint32_t capacity, aster_cam_frame_t *out), (handle, buf, capacity, out));

/* Snapshot without consuming the frame. */
ASTER_API(17, 3, 2, int32_t, aster_cam_stream_status, (aster_handle_t handle, aster_cam_stream_status_t *out), (handle, out));

/* Stop capture and discard any unread frame. No permission required.
 * Closed, stale or foreign handles return ASTER_EBADF. */
ASTER_API(17, 4, 1, int32_t, aster_cam_stream_close, (aster_handle_t handle), (handle));

#endif /* ASTER_CAMERA_H */
