/* SPDX-License-Identifier: MIT
 * Included after service_dispatch.h. Native operations and instance teardown
 * are serialized by the VM worker. The device producer has no WAMR access.
 * A failed start or a completed stop guarantees no outstanding callbacks. */
#include "aster_camera_stream.h"
#include "aster_device.h"
#include "aster_os.h"
#include <errno.h>

static aster_camera_stream_t camera_stream;
static aster_os_mutex_t camera_frame_lock;

static int camera_stream_error(int err)
{
    switch (err) {
    case 0: return ASTER_OK;
    case -ENOMEM: return ASTER_ENOMEM;
    case -EBUSY: return ASTER_EBUSY;
    case -ENODEV: return ASTER_ENODEV;
    case -ENOTSUP: return ASTER_ENOTSUP;
    case -EAGAIN:
    case -ETIMEDOUT: return ASTER_ETIMEDOUT;
    default: return ASTER_EIO;
    }
}

static void camera_stream_sink(void *ctx, const uint8_t *pixels, size_t bytes,
                               uint32_t timestamp_ms, int error)
{
    if (aster_os_mutex_lock(&camera_frame_lock, ASTER_OS_WAIT_FOREVER))
        return;
    aster_camera_publish(ctx, pixels, bytes, timestamp_ms, camera_stream_error(error));
    aster_os_mutex_unlock(&camera_frame_lock);
}

static int32_t n_cam_stream_open(wasm_exec_env_t env, uint32_t fps, uint32_t out)
{
    wasm_module_inst_t owner = wasm_runtime_get_module_inst(env);
    if (cam_gate() != ASTER_OK ||
        !aster_device_has(ASTER_DEVICE_METHOD_cam_info) ||
        !aster_device_has(ASTER_DEVICE_METHOD_cam_stream_start) ||
        !aster_device_has(ASTER_DEVICE_METHOD_cam_stream_stop))
        return ASTER_ENODEV;
    void *dst = svc_span(env, out, sizeof(aster_handle_t));
    if (!dst || !fps || fps > ASTER_CAM_MAX_FPS)
        return ASTER_EINVAL;
    if (camera_stream.owner)
        return ASTER_EBUSY;
    uint32_t w = 0, h = 0;
    int rc = camera_stream_error(aster_device_cam_info(&w, &h));
    if (rc)
        return rc;
    rc = aster_camera_begin(&camera_stream, owner, fps, w, h, aster_os_alloc_external);
    if (rc)
        return rc;
    rc = camera_stream_error(aster_os_mutex_create(&camera_frame_lock));
    if (!rc) {
        rc = camera_stream_error(aster_device_cam_stream_start(camera_stream_sink, &camera_stream));
        if (rc)
            aster_os_mutex_destroy(&camera_frame_lock);
    }
    if (rc) {
        aster_camera_end(&camera_stream, aster_os_free_external);
        return rc;
    }
    memcpy(dst, &camera_stream.handle, sizeof(camera_stream.handle));
    return ASTER_OK;
}

static int32_t n_cam_stream_read(wasm_exec_env_t env, uint32_t handle, uint32_t off,
                                 uint32_t capacity, uint32_t out)
{
    wasm_module_inst_t owner = wasm_runtime_get_module_inst(env);
    if (!aster_camera_owns(&camera_stream, owner, handle))
        return ASTER_EBADF;
    if ((uint64_t)off + capacity > out && (uint64_t)out + sizeof(aster_cam_frame_t) > off)
        return ASTER_EINVAL;
    uint8_t *pixels = svc_span(env, off, capacity);
    void *frame = svc_span(env, out, sizeof(aster_cam_frame_t));
    if (!pixels || !frame)
        return ASTER_EINVAL;
    if (aster_os_mutex_lock(&camera_frame_lock, ASTER_OS_WAIT_FOREVER))
        return ASTER_EIO;
    int rc = aster_camera_read(&camera_stream, owner, handle, pixels, capacity, frame);
    aster_os_mutex_unlock(&camera_frame_lock);
    return rc;
}

static int32_t n_cam_stream_status(wasm_exec_env_t env, uint32_t handle, uint32_t out)
{
    wasm_module_inst_t owner = wasm_runtime_get_module_inst(env);
    if (!aster_camera_owns(&camera_stream, owner, handle))
        return ASTER_EBADF;
    void *dst = svc_span(env, out, sizeof(aster_cam_stream_status_t));
    if (!dst)
        return ASTER_EINVAL;
    if (aster_os_mutex_lock(&camera_frame_lock, ASTER_OS_WAIT_FOREVER))
        return ASTER_EIO;
    int rc = aster_camera_status(&camera_stream, owner, handle, dst);
    aster_os_mutex_unlock(&camera_frame_lock);
    return rc;
}

static int camera_stream_stop(void)
{
    /* Never wait for a producer while holding its publication lock. */
    int rc = camera_stream_error(aster_device_cam_stream_stop());
    aster_os_mutex_destroy(&camera_frame_lock);
    aster_camera_end(&camera_stream, aster_os_free_external);
    return rc;
}

void aster_camera_stream_cleanup(wasm_module_inst_t inst)
{
    if (inst && inst == camera_stream.owner)
        (void)camera_stream_stop();
}

static int32_t n_cam_stream_close(wasm_exec_env_t env, uint32_t handle)
{
    if (!aster_camera_owns(&camera_stream, wasm_runtime_get_module_inst(env), handle))
        return ASTER_EBADF;
    return camera_stream_stop();
}
