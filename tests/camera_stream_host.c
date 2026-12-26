/* SPDX-License-Identifier: MIT
 * Execute the production VM bridge and model with a synchronous fake sensor.
 * The driver test separately exercises the producer thread and DMA pool. */
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "aster_device.h"
#include "aster_os.h"
#include "aster_camera_stream.h"

struct guest { uint8_t memory[256]; };
typedef struct guest *wasm_exec_env_t, *wasm_module_inst_t;
static wasm_module_inst_t wasm_runtime_get_module_inst(wasm_exec_env_t env) { return env; }
static bool wasm_runtime_get_app_addr_range(wasm_module_inst_t inst, uint32_t off,
                                            uint64_t *begin, uint64_t *end)
{
    (void)begin;
    *end = sizeof(inst->memory);
    return off < *end;
}
static void *wasm_runtime_addr_app_to_native(wasm_module_inst_t inst, uint32_t off)
{
    return inst->memory + off;
}

#include "../systems/shared/port/service_dispatch.h"

static uint32_t width = 2, height = 1;
static int feature = 1, locks, fail_alloc, fail_mutex, fail_start, fail_stop;
static int allocated, active_mutex, starts, stops;
static aster_cam_sink_t sink;
static void *sink_ctx;

static int cam_gate(void) { return feature ? ASTER_OK : ASTER_ENODEV; }
static int info(uint32_t *w, uint32_t *h)
{
    *w = width;
    *h = height;
    return 0;
}
static int start(aster_cam_sink_t cb, void *ctx)
{
    assert(!locks && !sink && allocated && active_mutex);
    if (fail_start)
        return fail_start;
    sink = cb;
    sink_ctx = ctx;
    starts++;
    return 0;
}
static int stop(void)
{
    assert(!locks && sink && allocated && active_mutex);
    /* A final callback may arrive while join is in progress. */
    sink(sink_ctx, NULL, 0, 0, -EIO);
    sink = NULL;
    sink_ctx = NULL;
    stops++;
    return fail_stop;
}
static void *allocate(size_t bytes, unsigned region)
{
    assert(bytes == 4 && region == ASTER_OS_MEM_EXTERNAL && !allocated);
    if (fail_alloc)
        return NULL;
    allocated++;
    return malloc(bytes);
}
static void release(void *ptr, unsigned region)
{
    assert(allocated && ptr && region == ASTER_OS_MEM_EXTERNAL && !sink && !active_mutex);
    free(ptr);
    allocated--;
}
static int create(aster_os_mutex_t *m)
{
    assert(!m->handle && !active_mutex);
    if (fail_mutex)
        return -ENOMEM;
    active_mutex++;
    m->handle = &locks;
    return 0;
}
static int lock(aster_os_mutex_t *m, uint32_t timeout)
{
    assert(!locks && m->handle == &locks && timeout == ASTER_OS_WAIT_FOREVER);
    locks++;
    return 0;
}
static int unlock(aster_os_mutex_t *m)
{
    assert(locks == 1 && m->handle == &locks);
    locks--;
    return 0;
}
static int destroy(aster_os_mutex_t *m)
{
    assert(!locks && m->handle == &locks && !sink);
    active_mutex--;
    m->handle = NULL;
    return 0;
}

const aster_device_ops_t aster_device_backend = {
    .size = sizeof(aster_device_ops_t), .version = ASTER_DEVICE_API_VERSION, .name = "fixture",
    .cam_info = info, .cam_stream_start = start, .cam_stream_stop = stop,
};
const aster_os_ops_t aster_os_backend = {
    .size = sizeof(aster_os_ops_t), .version = ASTER_OS_API_VERSION, .name = "fixture",
    .alloc = allocate, .free = release, .mutex_create = create, .mutex_destroy = destroy,
    .mutex_lock = lock, .mutex_unlock = unlock,
};
#include "../systems/shared/port/camera_stream.inc"

static uint32_t word(struct guest *g, unsigned off)
{
    uint32_t value;
    memcpy(&value, g->memory + off, sizeof(value));
    return value;
}

int main(void)
{
    struct guest a, b;
    memset(&a, 0xaa, sizeof(a));
    feature = 0;
    assert(n_cam_stream_open(&a, 10, 1) == ASTER_ENODEV);
    feature = 1;
    assert(n_cam_stream_open(&a, 0, 1) == ASTER_EINVAL);
    assert(n_cam_stream_open(&a, 31, 1) == ASTER_EINVAL);
    assert(n_cam_stream_open(&a, 10, 0) == ASTER_EINVAL);
    assert(n_cam_stream_open(&a, 10, 253) == ASTER_EINVAL);
    width = UINT32_MAX;
    height = UINT32_MAX;
    assert(n_cam_stream_open(&a, 10, 1) == ASTER_EIO);
    width = 2;
    height = 1;
    fail_alloc = 1;
    assert(n_cam_stream_open(&a, 10, 1) == ASTER_ENOMEM);
    fail_alloc = 0;
    fail_mutex = 1;
    assert(n_cam_stream_open(&a, 10, 1) == ASTER_ENOMEM);
    fail_mutex = 0;
    fail_start = -EBUSY;
    assert(n_cam_stream_open(&a, 10, 1) == ASTER_EBUSY);
    fail_start = 0;
    assert(!allocated && !active_mutex && !sink && !starts && word(&a, 1) == 0xaaaaaaaau);
    assert(!n_cam_stream_open(&a, 10, 1));
    uint32_t h = word(&a, 1);
    assert(h && starts == 1 && !stops);
    assert(n_cam_stream_open(&b, 10, 5) == ASTER_EBUSY);
    assert(n_cam_stream_status(&b, h, 9) == ASTER_EBADF);
    assert(n_cam_stream_read(&b, h, 5, 4, 9) == ASTER_EBADF);
    assert(n_cam_stream_close(&b, h) == ASTER_EBADF);
    aster_camera_stream_cleanup(&b);
    assert(n_cam_stream_read(&a, h, 5, 4, 9) == ASTER_EAGAIN);
    assert(word(&a, 5) == 0xaaaaaaaau && word(&a, 9) == 0xaaaaaaaau);

    uint8_t pixels[] = {0, 0xf8, 0xe0, 7};
    sink(sink_ctx, pixels, sizeof(pixels), UINT32_MAX - 49, 0);
    pixels[0] = 0xff;
    sink(sink_ctx, pixels, sizeof(pixels), 49, 0); /* 99 ms, still rate-limited */
    assert(n_cam_stream_status(&a, h, 217) == ASTER_EINVAL);
    assert(!n_cam_stream_status(&a, h, 217 - 1));
    assert(word(&a, 216) == 2 && word(&a, 220) == 1 && word(&a, 224) == ASTER_PIXEL_RGB565);
    assert(word(&a, 228) == 4 && word(&a, 232) == 10 && word(&a, 236) == 1);
    assert(word(&a, 240) == 1 && word(&a, 244) == UINT32_MAX - 49 && !word(&a, 248));
    struct guest before = a;
    const uint32_t bad[][3] = {
        {0, 4, 9}, {5, 4, 0}, {5, 3, 9}, {5, 5, 9}, {5, 4, 4},
        {5, UINT32_MAX, 9}, {UINT32_MAX, 4, 9}, {5, 4, 245}, {253, 4, 9}, {252, 5, 9}
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        assert(n_cam_stream_read(&a, h, bad[i][0], bad[i][1], bad[i][2]) == ASTER_EINVAL);
    assert(!memcmp(&before, &a, sizeof(a)));
    assert(!n_cam_stream_read(&a, h, 5, 4, 9));
    assert(word(&a, 5) == 0x07e0f800u && word(&a, 9) == 1 && word(&a, 17) == 0);
    assert(n_cam_stream_read(&a, h, 5, 4, 9) == ASTER_EAGAIN);
    sink(sink_ctx, pixels, sizeof(pixels), 50, 0);
    sink(sink_ctx, pixels, sizeof(pixels), 150, 0);
    sink(sink_ctx, pixels, sizeof(pixels), 250, 0);
    assert(!n_cam_stream_read(&a, h, 5, 4, 9));
    assert(word(&a, 5) == 0x07e0f8ffu && word(&a, 9) == 4 && word(&a, 13) == 250);
    assert(word(&a, 17) == 2);
    sink(sink_ctx, pixels, 3, 350, 0);
    assert(n_cam_stream_read(&a, h, 5, 4, 9) == ASTER_EIO);
    assert(!n_cam_stream_status(&a, h, 21) && (int32_t)word(&a, 57) == ASTER_EIO);
    assert(!n_cam_stream_close(&a, h));
    assert(n_cam_stream_close(&a, h) == ASTER_EBADF);
    assert(!n_cam_stream_open(&a, 30, 1));
    assert(word(&a, 1) != h && n_cam_stream_status(&a, h, 5) == ASTER_EBADF);
    h = word(&a, 1);
    for (uint32_t i = 0; i <= 30; i++)
        sink(sink_ctx, pixels, 4, (i * 1000 + 29) / 30, 0);
    assert(!n_cam_stream_read(&a, h, 5, 4, 9) && word(&a, 9) == 31 && word(&a, 17) == 30);
    sink(sink_ctx, NULL, 0, 1001, -EAGAIN);
    assert(n_cam_stream_read(&a, h, 5, 4, 9) == ASTER_ETIMEDOUT);
    aster_camera_stream_cleanup(&a);
    aster_camera_stream_cleanup(&a);
    assert(!n_cam_stream_open(&b, 1, 1));
    assert(n_cam_stream_close(&b, h) == ASTER_EBADF);
    fail_stop = -EIO;
    assert(n_cam_stream_close(&b, word(&b, 1)) == ASTER_EIO);
    assert(n_cam_stream_close(&b, word(&b, 1)) == ASTER_EBADF);
    assert(n_cam_stream_read(&b, word(&b, 1), 5, 4, 9) == ASTER_EBADF);
    assert(!sink && !allocated && !locks && !active_mutex && starts == stops);
    /* Teardown and permission cleanup also invalidate the handle if the
     * backend cannot confirm sensor power-down. */
    assert(!n_cam_stream_open(&a, 10, 1));
    aster_camera_stream_cleanup(&a);
    assert(n_cam_stream_status(&a, word(&a, 1), 21) == ASTER_EBADF);
    assert(!sink && !allocated && !locks && !active_mutex && starts == stops);
    camera_stream.generation = 0xffffff;
    assert(n_cam_stream_open(&a, 30, 1) == ASTER_ENOSPC);
    return 0;
}
