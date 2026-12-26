/* SPDX-License-Identifier: MIT
 * Real S3 producer, synthetic DVP queue and pthread-backed worker. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "aster_platform.h"

#define CONFIG_ASTER_CAM_WIDTH 2
#define CONFIG_ASTER_CAM_HEIGHT 1
#define CONFIG_VIDEO_BUFFER_POOL_ALIGN 4
#define LOG_MODULE_REGISTER(...)
#define LOG_ERR(...)
#define LOG_INF(...)
#define GPIO_DT_SPEC_GET_OR(...) {.port = &device}
#define GPIO_OUTPUT_ACTIVE 1
#define GPIO_OUTPUT_INACTIVE 0
#define DEVICE_DT_GET_OR_NULL(...) (&device)
#define VIDEO_BUF_TYPE_OUTPUT 1
#define VIDEO_PIX_FMT_RGB565 2
#define K_MUTEX_DEFINE(name) pthread_mutex_t name = PTHREAD_MUTEX_INITIALIZER
#define K_FOREVER (-1)
#define K_NO_WAIT 0
#define K_MSEC(ms) (ms)
#define K_PRIO_PREEMPT(n) (n)
#define K_KERNEL_STACK_LEN(n) (n)
#define K_KERNEL_STACK_RESERVED 0
#define atomic_get atomic_load
#define atomic_set atomic_store
#define aster_dram_alloc malloc
#define aster_dram_free free
#define k_mutex_unlock pthread_mutex_unlock
#define k_msleep(ms) ((void)(ms))
#define sys_cache_data_invd_range(...) ((void)0)
#define sys_cache_data_flush_range(...) ((void)0)
#define FS_O_WRITE 1
#define FS_O_CREATE 2
#define FS_O_TRUNC 4
#define fs_file_t_init(f) ((void)(f))
#define fs_open(f,p,m) ((void)(p), ++opens, -EIO)
#define fs_close(f) ((void)(f), 0)
#define fs_unlink(p) (0)
#define aster_fs_write_safe(f,d,n) ((void)(f), (void)(d), (int)(n))
typedef int k_timeout_t;
typedef atomic_int atomic_t;
struct device { int ready; };
struct gpio_dt_spec { const struct device *port; };
struct fs_file_t { int unused; };
struct video_format { unsigned pixelformat, width, height, type, pitch, size; };
struct video_buffer { uint8_t *buffer; unsigned size, bytesused, type; };
struct k_thread { pthread_t thread; void (*run)(void *, void *, void *); };
static struct device device = {1};
static struct video_buffer *queue[3];
static int power_down, allocated, queued, running, starts, frames, callbacks, last_error, opens;
static int alloc_fail, enqueue_fail, start_fail, stop_fail, short_frame, stall;
static int pwdn_attempts, pwdn_failures, gpio_unavailable, wake_fail;
static unsigned now;
static sem_t delivered, halt;

static int k_mutex_lock(pthread_mutex_t *m, int wait)
{
    return wait ? pthread_mutex_lock(m) : pthread_mutex_trylock(m);
}
static void *worker(void *arg)
{
    struct k_thread *thread = arg;
    thread->run(NULL, NULL, NULL);
    return NULL;
}
static void k_thread_create(struct k_thread *t, void *stack, int bytes,
                            void (*run)(void *, void *, void *), void *a, void *b, void *c,
                            int prio, int flags, int delay)
{
    assert(stack && bytes && !a && !b && !c && prio && !flags && !delay);
    t->run = run;
    assert(!sem_init(&delivered, 0, 0));
    assert(!sem_init(&halt, 0, 0));
    assert(!pthread_create(&t->thread, NULL, worker, t));
}
static void k_thread_join(struct k_thread *t, int wait)
{
    assert(wait == K_FOREVER);
    assert(!sem_post(&halt));
    assert(!pthread_join(t->thread, NULL));
    assert(!sem_destroy(&delivered));
    assert(!sem_destroy(&halt));
}
static unsigned k_uptime_get_32(void) { return now; }
static bool device_is_ready(const struct device *dev) { return dev->ready; }
static bool gpio_is_ready_dt(const struct gpio_dt_spec *gpio)
{
    return gpio->port != NULL && !gpio_unavailable;
}
static int gpio_pin_configure_dt(const struct gpio_dt_spec *gpio, int value)
{
    assert(gpio_is_ready_dt(gpio));
    if (value == GPIO_OUTPUT_ACTIVE) {
        pwdn_attempts++;
        if (pwdn_failures) {
            pwdn_failures--;
            return -EIO;
        }
    }
    power_down = value;
    if (wake_fail && value == GPIO_OUTPUT_INACTIVE)
        return -EIO;
    return 0;
}
static int video_set_format(const struct device *dev, struct video_format *fmt)
{
    assert(dev && !power_down && fmt->width == 2 && fmt->height == 1);
    fmt->size = fmt->pitch = 4;
    return 0;
}
#define video_get_format video_set_format
static struct video_buffer *video_buffer_aligned_alloc(size_t bytes, int align, int delay)
{
    assert(bytes == 4 && align == 4 && !delay && allocated < 3);
    if (allocated + 1 == alloc_fail)
        return NULL;
    struct video_buffer *vb = calloc(1, sizeof(*vb));
    vb->buffer = malloc(bytes);
    vb->size = bytes;
    allocated++;
    return vb;
}
static void video_buffer_release(struct video_buffer *vb)
{
    assert(!running && !queued && allocated);
    free(vb->buffer);
    free(vb);
    allocated--;
}
static int video_enqueue(const struct device *dev, struct video_buffer *vb)
{
    assert(dev && vb && queued < 3);
    for (int i = 0; i < queued; i++)
        assert(queue[i] != vb);
    if (enqueue_fail && queued == 1)
        return -EIO;
    queue[queued++] = vb;
    return 0;
}
static int video_stream_start(const struct device *dev, unsigned type)
{
    assert(dev && type && queued == 3 && !running);
    if (start_fail)
        return -EIO;
    frames = callbacks = last_error = now = 0;
    running = 1;
    starts++;
    return 0;
}
static int video_flush(const struct device *dev, bool cancel)
{
    assert(dev && cancel && !running);
    return 0;
}
static int video_stream_stop(const struct device *dev, unsigned type)
{
    assert(dev && type);
    if (stop_fail)
        return -EIO;
    running = 0;
    return 0;
}
static int video_dequeue(const struct device *dev, struct video_buffer **out, int timeout)
{
    assert(dev && (!timeout || (running && queued == 3)));
    if (!queued)
        return -EAGAIN;
    if (timeout && stall) {
        now += timeout;
        return -EAGAIN;
    }
    if (timeout && frames == 12) {
        assert(!sem_wait(&halt));
        return -EAGAIN;
    }
    *out = queue[0];
    memmove(queue, queue + 1, (--queued) * sizeof(*queue));
    if (timeout) {
        now += 40;
        frames++;
        (*out)->bytesused = short_frame && frames == 5 ? 3 : 4;
        memcpy((*out)->buffer, (uint8_t[]){0xf8, 0, 7, 0xe0}, 4);
    }
    return 0;
}

#include "../platform/esp32s3/camera.c"

static void receive(void *ctx, const uint8_t *frame, size_t bytes, uint32_t at, int err)
{
    assert(ctx == &callbacks);
    if (err) {
        assert(!frame && !bytes);
        last_error = err;
    } else {
        assert(bytes == 4 && !memcmp(frame, (uint8_t[]){0, 0xf8, 0xe0, 7}, 4));
        assert(at == (unsigned)(++callbacks + 4) * 40);
    }
    if (err || callbacks == 8)
        assert(!sem_post(&delivered));
}

int main(void)
{
    uint8_t still[4];
    assert(aster_plat_cam_stream_start(NULL, NULL) == -EINVAL);
    device.ready = 0;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -ENODEV);
    device.ready = 1;
    alloc_fail = 2;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -ENOMEM);
    assert(!allocated && !queued && power_down);
    alloc_fail = 0;
    enqueue_fail = 1;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -EIO);
    assert(!allocated && !queued && power_down);
    enqueue_fail = 0;
    start_fail = 1;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -EIO);
    assert(!allocated && !queued && power_down);
    start_fail = 0;
    for (int i = 0; i < 4; i++) {
        short_frame = i == 1;
        stall = i == 2;
        stop_fail = i == 3;
        assert(!aster_plat_cam_stream_start(receive, &callbacks));
        assert(aster_plat_cam_stream_start(receive, &callbacks) == -EBUSY);
        assert(aster_plat_cam_grab_rgb565(still, sizeof(still)) == -EBUSY);
        assert(aster_plat_cam_capture_rgb565("existing") == -EBUSY && !opens);
        assert(!sem_wait(&delivered));
        assert(aster_plat_cam_stream_stop() == (stop_fail ? -EIO : 0));
        assert(aster_plat_cam_stream_stop() == -EBADF);
        assert(starts == i + 1 && power_down);
        assert(allocated == (stop_fail ? 3 : 0));
        assert(callbacks == (short_frame || stall ? 0 : 8));
        assert(last_error == (short_frame ? -EIO : stall ? -EAGAIN : 0));
    }
    stop_fail = 0;
    assert(!aster_plat_cam_grab_rgb565(still, sizeof(still)));
    assert(!memcmp(still, (uint8_t[]){0, 0xf8, 0xe0, 7}, 4));
    assert(power_down && !allocated && !queued && !running && frames == 5);

    /* The GPIO can fail after the output changes. Undo a partial wake. */
    wake_fail = 1;
    int prior = starts;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -EIO);
    assert(power_down && !allocated && !queued && !running && starts == prior);
    wake_fail = 0;
    gpio_unavailable = 1;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -ENODEV);
    assert(power_down && starts == prior);
    gpio_unavailable = 0;

    /* The third PWDN write succeeds. No further retries or stale DMA. */
    pwdn_attempts = 0;
    pwdn_failures = 2;
    assert(!aster_plat_cam_stream_start(receive, &callbacks));
    assert(!sem_wait(&delivered));
    assert(!aster_plat_cam_stream_stop());
    assert(pwdn_attempts == 3 && power_down && !allocated && !queued && !running);

    /* A permanent expander error must not pin a safely stopped DMA pool.
     * A new session may not start until PWDN recovery succeeds. */
    pwdn_attempts = 0;
    pwdn_failures = 6;
    assert(!aster_plat_cam_stream_start(receive, &callbacks));
    assert(!sem_wait(&delivered));
    assert(aster_plat_cam_stream_stop() == -EIO);
    assert(aster_plat_cam_stream_stop() == -EBADF);
    assert(pwdn_attempts == 3 && !power_down && !allocated && !queued && !running);
    prior = starts;
    assert(aster_plat_cam_stream_start(receive, &callbacks) == -EIO);
    assert(pwdn_attempts == 6 && starts == prior && !allocated && !running);
    assert(!aster_plat_cam_grab_rgb565(still, sizeof(still)));
    assert(pwdn_attempts == 8 && power_down && !allocated && !queued && !running);

    /* The single-shot sink is never invoked on a shutdown error. */
    pwdn_failures = 3;
    memset(still, 0xaa, sizeof(still));
    assert(aster_plat_cam_grab_rgb565(still, sizeof(still)) == -EIO);
    assert(!memcmp(still, (uint8_t[]){0xaa, 0xaa, 0xaa, 0xaa}, 4));
    assert(!power_down && !allocated && !queued && !running);
    assert(!aster_plat_cam_grab_rgb565(still, sizeof(still)));

    /* The expander can also disappear while the producer is running. */
    assert(!aster_plat_cam_stream_start(receive, &callbacks));
    assert(!sem_wait(&delivered));
    gpio_unavailable = 1;
    assert(aster_plat_cam_stream_stop() == -EIO);
    assert(!power_down && !allocated && !queued && !running);
    gpio_unavailable = 0;
    assert(!aster_plat_cam_grab_rgb565(still, sizeof(still)));

    /* A simultaneous failure still owns all three DMA buffers. Even when
     * the next PWDN succeeds, the buffers must stay live until DMA stops. */
    stop_fail = 1;
    pwdn_failures = 3;
    assert(!aster_plat_cam_stream_start(receive, &callbacks));
    assert(!sem_wait(&delivered));
    assert(aster_plat_cam_stream_stop() == -EIO);
    assert(!power_down && allocated == 3 && running);
    assert(aster_plat_cam_grab_rgb565(still, sizeof(still)) == -EIO);
    assert(power_down && allocated == 3 && running);
    stop_fail = 0;
    assert(!aster_plat_cam_grab_rgb565(still, sizeof(still)));
    assert(power_down && !allocated && !queued && !running);
    return 0;
}
