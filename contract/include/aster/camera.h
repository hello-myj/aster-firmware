/* SPDX-License-Identifier: MIT
 * Single-shot RGB565 camera. Geometry discovery needs no permission.
 * Reading a frame requires the camera permission and ASTER_FEATURE_CAMERA.
 * Capture is synchronous. Call it on demand outside a high-rate frame loop.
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

#endif /* ASTER_CAMERA_H */
