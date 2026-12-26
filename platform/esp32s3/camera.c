/* SPDX-License-Identifier: MIT
 * GC0308 via ESP32-S3 LCD_CAM DVP, single-shot and continuous RGB565.
 */
#include "aster_platform.h"
#include "aster_mem.h"
#include "aster_storage.h"

#include <errno.h>
#include <string.h>
#include <zephyr/cache.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/video.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(aster_cam, LOG_LEVEL_INF);

/* Capture geometry is this board's (Kconfig), not a hardware-neutral
 * constant: the runtime used to size-check app buffers against a copy of
 * these numbers baked into the shared port contract header. */
#define CAM_W CONFIG_ASTER_CAM_WIDTH
#define CAM_H CONFIG_ASTER_CAM_HEIGHT
#define CAM_BYTES (CAM_W * CAM_H * 2)
#define CAM_NBUF 3
#define CAM_PWDN_ATTEMPTS 3

/* Named, not indexed -- see the zephyr,user block in the board overlay for why
 * a positional array of control pins is a silent-wrong-pin bug waiting for the
 * first board that writes its pins down in a different order. */
static const struct gpio_dt_spec cam_pwdn =
	GPIO_DT_SPEC_GET_OR(DT_PATH(zephyr_user), cam_pwdn_gpios, {0});

/* The GC0308 sends RGB565 high byte first and the LCD_CAM stores the pair in
 * that order, so the DMA buffer reads as big-endian u16: byte 0 carries
 * R[4:0] G[5:3], byte 1 carries G[2:0] B[4:0]. Every other ASTER buffer --
 * surfaces, the ABI's ASTER_PIXEL_RGB565 (contract/include/aster/types.h),
 * the panel path's `src_le` -- is little-endian, so an unswapped frame shows
 * up as swapped colours: red where blue/green should be, mottled
 * green/magenta confetti over the whole picture.
 *
 * Swapping is done here rather than with the DVP node's `invert-byte-order`
 * property: that sets LCD_CAM's cam_byte_order bit, which in 8-bit input
 * mode (cam_2byte_en = 0) makes the DMA write nothing at all -- a capture
 * comes back as 153600 zero bytes.
 */
static void swap_bytes_rgb565(uint8_t *buf, size_t len)
{
	for (size_t i = 0; i + 1 < len; i += 2) {
		uint8_t b0 = buf[i];

		buf[i] = buf[i + 1];
		buf[i + 1] = b0;
	}
}

/* Single shots and the stream share one DVP engine. The control lock is
 * held only by callers. The producer owns the pipeline from start until
 * join and never takes that lock or touches guest memory. */
static K_MUTEX_DEFINE(cam_control);
static struct {
	const struct device *dev;
	struct video_buffer *pool[CAM_NBUF];
	bool queued, started;
} dvp;
/* Kept outside the DMA pool so a GPIO failure survives cam_release(). */
static bool pwdn_pending;

static struct {
	struct k_thread worker;
	void *stack;
	atomic_t stopping;
	aster_cam_sink_t sink;
	void *ctx;
	int stop_error;
} stream;

static int cam_power_down(void)
{
	if (!pwdn_pending)
		return 0;
	int err = 0;
	for (int i = 0; i < CAM_PWDN_ATTEMPTS; i++) {
		if (i)
			k_msleep(2);
		err = gpio_is_ready_dt(&cam_pwdn) ?
		      gpio_pin_configure_dt(&cam_pwdn, GPIO_OUTPUT_ACTIVE) : -ENODEV;
		if (!err) {
			pwdn_pending = false;
			return 0;
		}
	}
	LOG_ERR("camera PWDN failed: %d, sensor may still be powered", err);
	return -EIO;
}

static int cam_halt_dma(void)
{
	int err = 0;
	if (dvp.started) {
		/* stream_stop cancels queued buffers as well. */
		err = video_stream_stop(dvp.dev, VIDEO_BUF_TYPE_OUTPUT);
	} else if (dvp.queued) {
		err = video_flush(dvp.dev, true);
	}
	if (err) {
		/* Never release a DMA buffer while the engine may still own it.
		 * A later open must finish shutdown before using this pool. */
		LOG_ERR("camera stop failed: %d", err);
		return err;
	}
	if (dvp.queued) {
		struct video_buffer *vb;
		/* At most CAM_NBUF completed or cancelled buffers can be returned. */
		for (int i = 0; i < CAM_NBUF; i++) {
			if (video_dequeue(dvp.dev, &vb, K_NO_WAIT))
				break;
		}
	}
	return 0;
}

static void cam_release(void)
{
	for (int i = 0; i < CAM_NBUF; i++) {
		if (dvp.pool[i])
			video_buffer_release(dvp.pool[i]);
	}
	memset(&dvp, 0, sizeof(dvp));
}

static int cam_shutdown(bool retain_frame)
{
	int dma_error = cam_halt_dma();
	/* Try PWDN even if the DMA engine could not be stopped. Only a
	 * successful still capture may hold the pool beyond this call. */
	int power_error = cam_power_down();
	if (!dma_error && (!retain_frame || power_error))
		cam_release();
	return dma_error ? dma_error : power_error;
}

static int cam_start(void)
{
	if ((dvp.dev || pwdn_pending) && cam_shutdown(false))
		return -EIO;

	const struct device *dev = DEVICE_DT_GET_OR_NULL(DT_CHOSEN(zephyr_camera));
	if (!dev || !device_is_ready(dev))
		return -ENODEV;
	dvp.dev = dev;
	int err;
	if (cam_pwdn.port) {
		if (!gpio_is_ready_dt(&cam_pwdn)) {
			err = -ENODEV;
			goto fail;
		}
		/* A failed expander write can leave the output indeterminate. */
		pwdn_pending = true;
		err = gpio_pin_configure_dt(&cam_pwdn, GPIO_OUTPUT_INACTIVE);
		if (err)
			goto fail;
		k_msleep(20);
	}

	struct video_format fmt = {
		.pixelformat = VIDEO_PIX_FMT_RGB565,
		.width = CAM_W,
		.height = CAM_H,
		.type = VIDEO_BUF_TYPE_OUTPUT,
	};
	err = video_set_format(dev, &fmt);
	if (!err)
		err = video_get_format(dev, &fmt);
	if (err)
		goto fail;
	if (fmt.width != CAM_W || fmt.height != CAM_H ||
	    fmt.pixelformat != VIDEO_PIX_FMT_RGB565 ||
	    (fmt.pitch && fmt.pitch != CAM_W * 2) || (fmt.size && fmt.size < CAM_BYTES)) {
		err = -ENOTSUP;
		goto fail;
	}

	/* Allocate the entire pool before handing anything to the driver. */
	size_t bsz = fmt.size ? fmt.size : CAM_BYTES;
	for (int i = 0; i < CAM_NBUF; i++) {
		dvp.pool[i] = video_buffer_aligned_alloc(bsz, CONFIG_VIDEO_BUFFER_POOL_ALIGN,
		                                        K_NO_WAIT);
		if (!dvp.pool[i]) {
			err = -ENOMEM;
			goto fail;
		}
		dvp.pool[i]->type = VIDEO_BUF_TYPE_OUTPUT;
	}
	for (int i = 0; i < CAM_NBUF; i++) {
		err = video_enqueue(dev, dvp.pool[i]);
		if (err)
			goto fail;
		dvp.queued = true;
	}
	dvp.started = true;
	err = video_stream_start(dev, VIDEO_BUF_TYPE_OUTPUT);
	if (!err)
		return 0;
fail:
	return cam_shutdown(false) ? -EIO : err;
}

static int cam_next(struct video_buffer **out, k_timeout_t timeout)
{
	struct video_buffer *vb = NULL;
	int err = video_dequeue(dvp.dev, &vb, timeout);
	if (err)
		return err;
	for (int i = 0; i < CAM_NBUF; i++) {
		if (vb && vb == dvp.pool[i] && vb->buffer &&
		    vb->size >= CAM_BYTES && vb->bytesused == CAM_BYTES) {
			*out = vb;
			return 0;
		}
	}
	return -EIO;
}

static void cam_convert(struct video_buffer *vb)
{
	sys_cache_data_invd_range(vb->buffer, CAM_BYTES);
	swap_bytes_rgb565(vb->buffer, CAM_BYTES);
	sys_cache_data_flush_range(vb->buffer, CAM_BYTES);
}

#define CAM_WARMUP 4

static int cam_capture_core(int (*sink)(const uint8_t *rgb565, size_t len, void *u),
                            void *ud)
{
	if (k_mutex_lock(&cam_control, K_NO_WAIT))
		return -EBUSY;
	int err = -EBUSY;
	if (stream.stack)
		goto out;
	err = cam_start();
	if (err)
		goto out;
	struct video_buffer *vb = NULL;
	for (int i = 0; i <= CAM_WARMUP; i++) {
		err = cam_next(&vb, K_MSEC(500));
		if (err || i == CAM_WARMUP)
			break;
		err = video_enqueue(dvp.dev, vb);
		if (err)
			break;
	}
	/* Stop before a potentially slow file write. Retain the borrowed frame
	 * until the sink finishes, and never publish on a failed shutdown. */
	int stop_error = cam_shutdown(!err);
	if (stop_error) {
		err = stop_error;
		goto out;
	}
	if (!err) {
		cam_convert(vb);
		err = sink(vb->buffer, CAM_BYTES, ud);
		cam_release();
	}
out:
	k_mutex_unlock(&cam_control);
	return err;
}

static void cam_worker(void *arg1, void *arg2, void *arg3)
{
	(void)arg1;
	(void)arg2;
	(void)arg3;
	int err = 0;
	int warm = CAM_WARMUP;
	uint32_t last_frame = k_uptime_get_32();
	while (!atomic_get(&stream.stopping)) {
		struct video_buffer *vb;
		/* Poll in short slices so stop is responsive even with no sensor
		 * clock. A stalled source is a terminal error after 500 ms. */
		err = cam_next(&vb, K_MSEC(50));
		uint32_t now = k_uptime_get_32();
		if ((err == -EAGAIN || err == -ETIMEDOUT) && now - last_frame < 500)
			continue;
		if (err || atomic_get(&stream.stopping))
			break;
		last_frame = now;
		if (warm) {
			warm--;
		} else {
			cam_convert(vb);
			stream.sink(stream.ctx, vb->buffer, CAM_BYTES, now, 0);
		}
		err = video_enqueue(dvp.dev, vb);
		if (err)
			break;
	}
	stream.stop_error = cam_shutdown(false);
	if (err && !atomic_get(&stream.stopping))
		stream.sink(stream.ctx, NULL, 0, k_uptime_get_32(), err);
}

int aster_plat_cam_stream_start(aster_cam_sink_t sink, void *ctx)
{
	if (!sink)
		return -EINVAL;
	if (k_mutex_lock(&cam_control, K_NO_WAIT))
		return -EBUSY;
	int err = -EBUSY;
	if (stream.stack)
		goto out;
	stream.stack = aster_dram_alloc(K_KERNEL_STACK_LEN(4096));
	if (!stream.stack) {
		err = -ENOMEM;
		goto out;
	}
	err = cam_start();
	if (err) {
		aster_dram_free(stream.stack);
		stream.stack = NULL;
		goto out;
	}
	stream.sink = sink;
	stream.ctx = ctx;
	stream.stop_error = 0;
	atomic_set(&stream.stopping, 0);
	k_thread_create(&stream.worker, stream.stack,
	                K_KERNEL_STACK_LEN(4096) - K_KERNEL_STACK_RESERVED,
	                cam_worker, NULL, NULL, NULL, K_PRIO_PREEMPT(6), 0, K_NO_WAIT);
out:
	k_mutex_unlock(&cam_control);
	return err;
}

int aster_plat_cam_stream_stop(void)
{
	k_mutex_lock(&cam_control, K_FOREVER);
	int err = -EBADF;
	if (stream.stack) {
		atomic_set(&stream.stopping, 1);
		k_thread_join(&stream.worker, K_FOREVER);
		err = stream.stop_error;
		aster_dram_free(stream.stack);
		stream.stack = NULL;
		stream.sink = NULL;
		stream.ctx = NULL;
	}
	k_mutex_unlock(&cam_control);
	return err;
}

static int sink_memcpy(const uint8_t *frame, size_t len, void *u)
{
	memcpy(u, frame, len);
	return 0;
}

int aster_plat_cam_grab_rgb565(uint8_t *dst, size_t dst_len)
{
	if (!dst || dst_len < CAM_BYTES) {
		return -EINVAL;
	}
	return cam_capture_core(sink_memcpy, dst);
}

int aster_plat_cam_info(uint32_t *w, uint32_t *h)
{
	if (w) {
		*w = CAM_W;
	}
	if (h) {
		*h = CAM_H;
	}
	return 0;
}

static int sink_file(const uint8_t *frame, size_t len, void *u)
{
	const char *path = u;
	struct fs_file_t f;
	fs_file_t_init(&f);
	int err = fs_open(&f, path, FS_O_WRITE | FS_O_CREATE | FS_O_TRUNC);
	if (err) {
		return err;
	}
	int written = aster_fs_write_safe(&f, frame, len);
	err = fs_close(&f);
	if (written < 0 || (size_t)written != len)
		err = written < 0 ? written : -EIO;
	if (err) {
		(void)fs_unlink(path); /* drop a half-written file on failure */
		return err;
	}
	LOG_INF("cam: wrote %s (%u bytes)", path, (unsigned)CAM_BYTES);
	return 0;
}

int aster_plat_cam_capture_rgb565(const char *path)
{
	/* A busy stream must not truncate a caller's file. */
	return path ? cam_capture_core(sink_file, (void *)path) : -EINVAL;
}
