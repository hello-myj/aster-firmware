/* SPDX-License-Identifier: MIT */
#include "graphics.h"
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
#include "aster_touch_cal.h"
#endif
#ifdef ESP_PLATFORM
#include <zephyr/sys/util.h>
#include "ui_gfx.h"
#include "ui_font.h"
#include "font_sd.h"
#include "aster_mem.h"
#include "files.h"
#include "../../../../common/graphics/aster_gfx_frame.h"
#include <esp_timer.h>
#include <lvgl.h>
#include <stdio.h>
#endif
#include <string.h>
#include <limits.h>
#include <stdlib.h>
#include "app_profile.h"

static aster_idf_io_t io;

int aster_idf_imu_read(float *ax, float *ay, float *az, float *gx, float *gy, float *gz)
{
    return io.imu_read ? io.imu_read(ax, ay, az, gx, gy, gz) : ASTER_ENODEV;
}

int aster_idf_board_backlight(bool on, uint8_t level)
{
    return io.backlight ? io.backlight(on, level) : ASTER_ENOTSUP;
}

void aster_idf_system_info(aster_system_info_t *info)
{
    *info = io.system_info ? *io.system_info : (aster_system_info_t){0};
}

void aster_idf_graphics_perf_reset(void)
{
    if (io.display_perf_reset)
        io.display_perf_reset();
}

void aster_idf_graphics_perf_report(void)
{
    if (io.display_perf_report)
        io.display_perf_report();
}

static const uint8_t *(*capture_callback)(void);

void aster_idf_set_capture(const uint8_t *(*capture)(void))
{
    capture_callback = io.present ? capture : NULL;
}

const uint8_t *aster_idf_capture(void)
{
    return capture_callback ? capture_callback() : NULL;
}

static struct {
    uint32_t handle, allocation, pixels, width, height;
    bool scale_fit, bars_current;
} surface;

#ifdef ESP_PLATFORM
/* Single UI/VM owner. Reuse the quick panel's byte-order conversion buffer
 * for a deferred restore. A display rejection must not leave the caller's
 * snapshot or a guest buffer borrowed across ticks. */
static struct {
    uint8_t *pixels;
    int64_t due_us;
    unsigned delay_ms;
    bool panel_order;
} glass;

void aster_idf_discard_glass(void)
{
    if (glass.pixels)
        aster_psram_free(glass.pixels);
    memset(&glass, 0, sizeof(glass));
}

static bool reserve_glass(void)
{
    if (!glass.pixels)
        glass.pixels = aster_psram_alloc((size_t)io.width * io.height * 2);
    return glass.pixels != NULL;
}

/* The snapshot API uses panel byte order, whereas app writes and the IDF
 * driver use native RGB565. Swapping in place also supports a fresh exit
 * dialog opened while the previous close is waiting for a writable page. */
static void swap_glass(const uint8_t *src, uint32_t pitch)
{
    uint8_t *dst = glass.pixels;
    for (uint32_t row = 0; row < io.height; row++)
        for (uint32_t col = 0; col < io.width; col++) {
            const uint8_t *p = src + ((size_t)row * pitch + col) * 2;
            uint8_t hi = p[0], lo = p[1];
            *dst++ = lo;
            *dst++ = hi;
        }
}

static void native_glass(void)
{
    if (glass.panel_order) {
        swap_glass(glass.pixels, io.width);
        glass.panel_order = false;
    }
}

bool aster_plat_display_glass_frame(const uint8_t **data, uint32_t *w, uint32_t *h, uint32_t *pitch)
{
    if (!io.present)
        return false;
    if (glass.delay_ms) {
        if (!glass.panel_order)
            swap_glass(glass.pixels, io.width);
    } else {
        const uint8_t *pixels = aster_idf_capture();
        if (!pixels || !reserve_glass())
            return false;
        swap_glass(pixels, io.width);
    }
    glass.panel_order = true;
    *data = glass.pixels;
    *w = *pitch = io.width;
    *h = io.height;
    return true;
}

static int submit_glass(void)
{
    native_glass();
    int rc = aster_idf_present_ui(glass.pixels, 0, 0, io.width, io.height, true);
    if (!rc) {
        glass.delay_ms = 0;
    } else {
        /* One bounded attempt per due tick. Even if scanout stops, the VM
         * continues servicing power, permissions, input and stop requests. */
        glass.delay_ms = !glass.delay_ms ? 20 : glass.delay_ms < 160 ? glass.delay_ms * 2 : 320;
        glass.due_us = esp_timer_get_time() + glass.delay_ms * 1000;
    }
    return rc;
}

int aster_idf_restore_glass(const uint8_t *data, uint32_t pitch)
{
    if (!io.present || !data || pitch < io.width)
        return ASTER_EINVAL;
    if (!reserve_glass())
        return ASTER_ENOMEM;
    swap_glass(data, pitch);
    glass.panel_order = false;
    glass.delay_ms = 0;
    return submit_glass();
}

void aster_idf_retry_restore(void)
{
    if (glass.delay_ms && !aster_idf_app_glass_frozen() && esp_timer_get_time() >= glass.due_us)
        (void)submit_glass();
}
#endif

static int present_app_pixels(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              uint32_t pitch)
{
#ifdef ESP_PLATFORM
    if (glass.delay_ms) {
        /* Merge every newer write before retrying. A partial update must
         * not land over the stale sheet, or be overwritten by an old retry. */
        if (!aster_idf_app_glass_frozen()) {
            native_glass();
            for (uint32_t row = 0; row < h; ++row)
                memcpy(glass.pixels + ((size_t)(y + row) * io.width + x) * 2,
                       p + (size_t)row * pitch * 2, (size_t)w * 2);
        }
        return 0;
    }
#endif
    return io.present(p, x, y, w, h, pitch);
}

static int guest_present(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         uint32_t pitch)
{
    if (aster_idf_app_glass_frozen()) {
        surface.bars_current = false;
        return 0;
    }
#if CONFIG_ASTER_APP_PROFILE
    uint64_t start = esp_timer_get_time();
#endif
    int rc = present_app_pixels(p, x, y, w, h, pitch);
    surface.bars_current = !rc && surface.scale_fit;
#if CONFIG_ASTER_APP_PROFILE
    if (!rc)
        app_profile_present(start);
#endif
    return rc;
}

#ifdef ESP_PLATFORM
static aster_frame_state_t frame;

static uint64_t frame_now(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}
#endif

void aster_idf_graphics_abort_frame(void)
{
    surface.bars_current = false;
#ifdef ESP_PLATFORM
    aster_frame_abort(&frame);
#endif
}

static uint16_t *scaled_pixels;
static uint32_t serial;
static aster_idf_touch_point_t contacts[ASTER_IDF_MAX_TOUCH];
static uint32_t contact_mask, delivered_mask;
static uint32_t actions[ASTER_IDF_MAX_TOUCH];
static aster_event_t touch_queue[ASTER_IDF_MAX_TOUCH];
static unsigned touch_next, touch_count;

static bool has_touch(void)
{
    return io.touch || io.touch_frame;
}

static uint32_t touch_capacity(void)
{
    return io.touch_frame ? io.max_touch_points : (io.touch ? 1 : 0);
}

#if CONFIG_ASTER_TOUCH_INJECTION
#include "touch_injection.inc"
#endif

uint32_t aster_idf_touch_capacity(void)
{
    return touch_capacity();
}

uint32_t aster_idf_touch_mask(void)
{
    return delivered_mask;
}

bool aster_idf_touch_pending(void)
{
#if CONFIG_ASTER_TOUCH_INJECTION
    if (injected_more)
        return true;
#endif
    return touch_next < touch_count;
}

void aster_idf_graphics_reset_touch(void)
{
#if CONFIG_ASTER_TOUCH_INJECTION
    injection_reset();
#endif
    contact_mask = delivered_mask = touch_next = touch_count = 0;
    memset(contacts, 0, sizeof(contacts));
    memset(actions, 0, sizeof(actions));
}

void aster_idf_set_io(const aster_idf_io_t *value)
{
#ifdef ESP_PLATFORM
    aster_idf_discard_glass();
#endif
    surface.bars_current = false;
    io = value ? *value : (aster_idf_io_t){0};
    /* The display, its touch coordinates and capture share the same limits.
     * Board identity and the IMU remain usable without a panel. */
    if (!io.present || !io.width || !io.height || io.width > 480 || io.height > 480) {
        io = (aster_idf_io_t){.system_info = io.system_info, .imu_read = io.imu_read};
        capture_callback = NULL;
    }
    if (io.touch_frame && (!io.max_touch_points || io.max_touch_points > ASTER_IDF_MAX_TOUCH))
        io.touch_frame = NULL;
    aster_idf_graphics_reset_touch();
}

int aster_idf_display_count(void)
{
    return io.present ? 1 : 0;
}

int aster_idf_feature(uint32_t bit)
{
    if (bit == ASTER_FEATURE_DISPLAY || bit == ASTER_FEATURE_FRAMEBUFFER)
        return io.present != NULL;
    if (bit == ASTER_FEATURE_TOUCH)
        return has_touch();
    if (bit == ASTER_FEATURE_ACCELEROMETER || bit == ASTER_FEATURE_GYROSCOPE)
        return io.imu_read != NULL;
    return 0;
}

static void *guest(wasm_module_inst_t instance, uint32_t offset, uint32_t bytes)
{
    uint64_t start, end;
    if (!offset || !wasm_runtime_get_app_addr_range(instance, offset, &start, &end) ||
        offset < start || offset > end || bytes > end - offset)
        return NULL;
    return wasm_runtime_addr_app_to_native(instance, offset);
}

#define INST wasm_runtime_get_module_inst(env)

static void fit_geometry(uint32_t *w, uint32_t *h, uint32_t *x, uint32_t *y)
{
    if ((uint64_t)io.width * surface.height <= (uint64_t)io.height * surface.width) {
        *w = io.width;
        *h = (uint64_t)surface.height * io.width / surface.width;
        if (!*h)
            *h = 1;
    } else {
        *h = io.height;
        *w = (uint64_t)surface.width * io.height / surface.height;
        if (!*w)
            *w = 1;
    }
    *x = (io.width - *w) / 2;
    *y = (io.height - *h) / 2;
}

void aster_idf_map_touch(aster_event_t *event)
{
    if (!surface.scale_fit)
        return;
    uint32_t w, h, x, y;
    fit_geometry(&w, &h, &x, &y);
    uint32_t tx = event->u.touch.x < x ? 0 : (uint32_t)event->u.touch.x - x;
    uint32_t ty = event->u.touch.y < y ? 0 : (uint32_t)event->u.touch.y - y;
    event->u.touch.x = tx >= w ? surface.width - 1 : (uint64_t)tx * surface.width / w;
    event->u.touch.y = ty >= h ? surface.height - 1 : (uint64_t)ty * surface.height / h;
}

/* Packed nearest-neighbor row expansions for common full-width fit ratios. */
static void expand_rgb565_row_3_over_2(const uint16_t *source, uint16_t *dest, uint32_t width)
{
    for (uint32_t col = 0; col < width; col += 4, source += 4, dest += 6) {
        uint32_t ab, cd;
        memcpy(&ab, source, sizeof(ab));
        memcpy(&cd, source + 2, sizeof(cd));
        const uint32_t a = ab & 0xffffu;
        const uint32_t c = cd & 0xffffu;
        const uint32_t expanded[] = {a | (a << 16), (ab >> 16) | (c << 16), cd};
        memcpy(dest, expanded, sizeof(expanded));
    }
}

static void expand_rgb565_row_4_over_3(const uint16_t *source, uint16_t *dest, uint32_t width)
{
    for (uint32_t col = 0; col < width; col += 6, source += 6, dest += 8) {
        uint32_t ab, cd, ef;
        memcpy(&ab, source, sizeof(ab));
        memcpy(&cd, source + 2, sizeof(cd));
        memcpy(&ef, source + 4, sizeof(ef));
        const uint32_t a = ab & 0xffffu;
        const uint32_t d = cd >> 16;
        const uint32_t expanded[] = {a | (a << 16), (ab >> 16) | (cd << 16), d | (d << 16), ef};
        memcpy(dest, expanded, sizeof(expanded));
    }
}

static void expand_rgb565_row_2x(const uint16_t *source, uint16_t *dest, uint32_t width)
{
    for (uint32_t col = 0; col < width; col += 2, source += 2, dest += 4) {
        uint32_t ab;
        memcpy(&ab, source, sizeof(ab));
        const uint32_t a = ab & 0xffffu;
        const uint32_t expanded[] = {a | (a << 16), (ab >> 16) | (ab & 0xffff0000u)};
        memcpy(dest, expanded, sizeof(expanded));
    }
}

typedef void (*rgb565_expand_row_t)(const uint16_t *source, uint16_t *dest, uint32_t width);

static bool expand_rgb565_exact(const uint16_t *source, uint16_t *dest, uint32_t width,
                                uint32_t height, uint32_t out_width, uint32_t out_height)
{
    rgb565_expand_row_t expand_row;
    uint32_t rows;
    if (width % 2 == 0 && out_width == 2 * width && out_height == 2 * height) {
        expand_row = expand_rgb565_row_2x;
        rows = 1;
    } else if (width % 4 == 0 && height % 2 == 0 &&
               2 * out_width == 3 * width && 2 * out_height == 3 * height) {
        expand_row = expand_rgb565_row_3_over_2;
        rows = 2;
    } else if (width % 6 == 0 && height % 3 == 0 &&
               3 * out_width == 4 * width && 3 * out_height == 4 * height) {
        expand_row = expand_rgb565_row_4_over_3;
        rows = 3;
    } else {
        return false;
    }

    // Each ratio repeats the first input row of every group.
    for (uint32_t row = 0; row < height; row += rows) {
        expand_row(source, dest, width);
        memcpy(dest + out_width, dest, out_width * sizeof(*dest));
        for (uint32_t i = 1; i < rows; i++)
            expand_row(source + i * width, dest + (i + 1) * out_width, width);
        dest += (rows + 1) * out_width;
        source += rows * width;
    }
    return true;
}

static int present_scaled_source(const uint16_t *source)
{
    if (!source || !scaled_pixels)
        return ASTER_EINVAL;
    if (surface.width == io.width && surface.height == io.height)
        return guest_present((const uint8_t *)source, 0, 0, io.width, io.height, io.width)
                   ? ASTER_EIO
                   : 0;
    uint32_t w, h, x, y;
    fit_geometry(&w, &h, &x, &y);
    if (w == io.width && expand_rgb565_exact(source, scaled_pixels + y * io.width,
                                             surface.width, surface.height, w, h)) {
#if CONFIG_ASTER_BOARD_OSPTEK_P4
        /* The P4 retains a single scanout. Its UI and guest share one worker
         * and each DMA completes before returning, including overlay writes. */
        if (surface.bars_current && h < io.height)
            return guest_present((const uint8_t *)(scaled_pixels + y * io.width), 0, y, w, h, w)
                       ? ASTER_EIO
                       : 0;
#endif
        return guest_present((const uint8_t *)scaled_pixels, 0, 0, io.width, io.height, io.width)
                   ? ASTER_EIO
                   : 0;
    }
    /* The mapping is separable: divide once per column/row, rather than two
     * software 64-bit divisions for every destination pixel on RV32. */
    uint16_t columns[480];
    for (uint32_t col = 0; col < w; col++)
        columns[col] = (uint64_t)col * surface.width / w;
    for (uint32_t row = 0; row < h; row++) {
        const uint16_t *src = source + ((uint64_t)row * surface.height / h) * surface.width;
        uint16_t *dst = scaled_pixels + (y + row) * io.width + x;
        for (uint32_t col = 0; col < w; col++)
            dst[col] = src[columns[col]];
    }
    return guest_present((uint8_t *)scaled_pixels, 0, 0, io.width, io.height, io.width) ? ASTER_EIO
                                                                                        : 0;
}

static int present_scaled(wasm_module_inst_t instance)
{
    return present_scaled_source(
        guest(instance, surface.pixels, surface.width * surface.height * 2));
}

static int32_t display_info(wasm_exec_env_t env, uint32_t index, uint32_t off, uint32_t bytes)
{
    if (index || !io.present)
        return ASTER_ENODEV;
    if (bytes < sizeof(aster_display_info_t))
        return ASTER_EINVAL;
    void *dst = guest(INST, off, sizeof(aster_display_info_t));
    if (!dst)
        return ASTER_EINVAL;
    aster_display_info_t value = {
        .size = sizeof(value),
        .version = 1,
        .width = io.width,
        .height = io.height,
        .app_width = surface.scale_fit ? surface.width : io.width,
        .app_height = surface.scale_fit ? surface.height : io.height,
        .native_format = ASTER_PIXEL_RGB565,
        .supported_formats = ASTER_FMT_BIT(ASTER_PIXEL_RGB565),
        .orientation = ASTER_ORIENT_PORTRAIT,
    };
    memcpy(dst, &value, sizeof(value));
    return ASTER_OK;
}

static int32_t create(wasm_exec_env_t env, uint32_t off, uint32_t bytes, uint32_t out)
{
    if (!io.present)
        return ASTER_ENODEV;
    if (bytes < sizeof(aster_surface_desc_t))
        return ASTER_EINVAL;
    void *src = guest(INST, off, sizeof(aster_surface_desc_t));
    if (!src || !guest(INST, out, 4))
        return ASTER_EINVAL;
    aster_surface_desc_t desc;
    memcpy(&desc, src, sizeof(desc));
    if (desc.size < sizeof(desc) || desc.version != 1)
        return ASTER_EINVAL;
    if (desc.flags & ~(ASTER_SURFACE_F_PANEL_CANVAS | ASTER_SURFACE_F_SCALE_FIT))
        return ASTER_EINVAL;
    bool fit = (desc.flags & ASTER_SURFACE_F_SCALE_FIT) != 0;
    if (fit && ((desc.flags & ASTER_SURFACE_F_PANEL_CANVAS) || !desc.width || !desc.height))
        return ASTER_EINVAL;
    /* PANEL_CANVAS is a hint. Decline it with an ordinary guest buffer. */
    if (desc.format != ASTER_PIXEL_RGB565 && desc.format != ASTER_PIXEL_NATIVE)
        return ASTER_ENOTSUP;
    uint32_t width = desc.width ? desc.width : io.width;
    uint32_t height = desc.height ? desc.height : io.height;
    if (!width || !height || width > 4096 || height > 4096 ||
        (uint64_t)width * height * 2 > 16 * 1024 * 1024 ||
        (!fit && (width > io.width || height > io.height)))
        return ASTER_EINVAL;
    if (surface.handle)
        return ASTER_EBUSY;
    void *native = NULL;
    /* Keep the backing allocation for free(), but publish cache-line aligned
     * pixels. The tail padding also belongs to us when PPA syncs whole lines. */
    uint32_t allocation =
        wasm_runtime_module_malloc(INST, ((width * height * 2 + 63u) & ~63u) + 63u, &native);
    if (!allocation)
        return ASTER_ENOMEM;
    uint32_t padding = (uint32_t)(-(uintptr_t)native & 63u);
    uint32_t pixels = allocation + padding;
    native = (uint8_t *)native + padding;
    if (fit) {
#ifdef ESP_PLATFORM
        scaled_pixels = aster_psram_alloc((size_t)io.width * io.height * 2);
#else
        scaled_pixels = malloc((size_t)io.width * io.height * 2);
#endif
        if (!scaled_pixels) {
            wasm_runtime_module_free(INST, allocation);
            return ASTER_ENOMEM;
        }
        /* Fit geometry is fixed for this private buffer's lifetime. Both
         * scalers overwrite only the image, so initialize black bars once. */
        if (width * io.height != height * io.width)
            memset(scaled_pixels, 0, (size_t)io.width * io.height * sizeof(*scaled_pixels));
    }
    /* module_malloc can grow guest memory: reacquire all output addresses. */
    void *dst = guest(INST, out, 4);
    if (!dst) {
        wasm_runtime_module_free(INST, allocation);
        free(scaled_pixels);
        scaled_pixels = NULL;
        return ASTER_EINVAL;
    }
    memset(native, 0, width * height * 2);
    serial = (serial & 0x00ffffffu) + 1;
    if (serial > 0x00ffffffu)
        serial = 1;
    serial |= ASTER_HTYPE_SURFACE;
    surface.handle = serial;
    surface.allocation = allocation;
    surface.pixels = pixels;
    surface.width = width;
    surface.height = height;
    surface.scale_fit = fit;
    memcpy(dst, &serial, 4);
    return ASTER_OK;
}

static int32_t destroy(wasm_exec_env_t env, uint32_t handle)
{
    if (!handle || handle != surface.handle)
        return ASTER_EBADF;
#ifdef ESP_PLATFORM
    aster_frame_release_cache(&frame, aster_psram_free);
#endif
    wasm_runtime_module_free(INST, surface.allocation);
    free(scaled_pixels);
    scaled_pixels = NULL;
    memset(&surface, 0, sizeof(surface));
    return ASTER_OK;
}

static int32_t acquire(wasm_exec_env_t env, uint32_t handle, uint32_t off, uint32_t bytes)
{
    if (!handle || handle != surface.handle)
        return ASTER_EBADF;

    /* Wire representation is always WASM32, including when tests run on x86_64. */
    struct {
        uint32_t size, version, ptr, width, height, pitch, format, flags;
    } value = {32,
               1,
               surface.pixels,
               surface.width,
               surface.height,
               surface.width * 2,
               ASTER_PIXEL_RGB565,
               surface.scale_fit ? ASTER_SURFACE_F_SCALE_FIT : 0};

    if (bytes < sizeof(value))
        return ASTER_EINVAL;
    void *dst = guest(INST, off, sizeof(value));
    if (!dst)
        return ASTER_EINVAL;
    memcpy(dst, &value, sizeof(value));
    return ASTER_OK;
}

static int32_t flush(wasm_exec_env_t env, uint32_t handle, uint32_t off, uint32_t x, uint32_t y,
                     uint32_t w, uint32_t h, uint32_t pitch)
{
    if (!handle || handle != surface.handle)
        return ASTER_EBADF;
#ifdef ESP_PLATFORM
    if (frame.state)
        return ASTER_EBUSY;
#endif
    if (!w || !h || x >= surface.width || y >= surface.height || w > surface.width - x ||
        h > surface.height - y || pitch < w)
        return ASTER_EINVAL;
    uint64_t span = ((uint64_t)(h - 1) * pitch + w) * 2;
    if (span > UINT32_MAX)
        return ASTER_EINVAL;
    void *src = guest(INST, off, (uint32_t)span);
    if (!src)
        return ASTER_EINVAL;
    if (surface.scale_fit) {
        void *destination = guest(INST, surface.pixels, surface.width * surface.height * 2);
        if (!destination)
            return ASTER_EINVAL;
        if (w == surface.width && h == surface.height && pitch == w) {
            /* Keep the acquired surface current for later partial updates.
             * Guest input can be unaligned or overlap it in either direction. */
            if (src != destination)
                memmove(destination, src, (size_t)span);
            return present_scaled_source(destination);
        }
#ifdef ESP_PLATFORM
        uint8_t *copy = aster_psram_alloc((size_t)w * h * 2);
#else
        uint8_t *copy = malloc((size_t)w * h * 2);
#endif
        if (!copy)
            return ASTER_ENOMEM;
        for (uint32_t row = 0; row < h; row++)
            memcpy(copy + (size_t)row * w * 2, (uint8_t *)src + (size_t)row * pitch * 2, w * 2);
        for (uint32_t row = 0; row < h; row++)
            memcpy((uint8_t *)destination + ((size_t)(y + row) * surface.width + x) * 2,
                   copy + (size_t)row * w * 2, w * 2);
        free(copy);
        return present_scaled(INST);
    }
    return guest_present(src, x, y, w, h, pitch) == 0 ? ASTER_OK : ASTER_EIO;
}

static int32_t present(wasm_exec_env_t env, uint32_t handle)
{
    if (!handle || handle != surface.handle)
        return ASTER_EBADF;
#ifdef ESP_PLATFORM
    if (frame.state)
        return ASTER_EBUSY;
#endif
    if (surface.scale_fit)
        return present_scaled(INST);
    return flush(env, handle, surface.pixels, 0, 0, surface.width, surface.height, surface.width);
}

static int32_t input_info(wasm_exec_env_t env, uint32_t off, uint32_t bytes)
{
    if (bytes < sizeof(aster_input_info_t))
        return ASTER_EINVAL;
    void *dst = guest(INST, off, sizeof(aster_input_info_t));
    if (!dst)
        return ASTER_EINVAL;
    aster_input_info_t value = {.size = sizeof(value),
                                .version = 1,
                                .kinds = has_touch() ? ASTER_INPUT_TOUCH : 0,
                                .max_points = touch_capacity()};
    memcpy(dst, &value, sizeof(value));
    return ASTER_OK;
}

static bool poll_touch(void)
{
    if (!has_touch())
        return false;
    if (touch_next == touch_count) {
        aster_idf_touch_point_t next[ASTER_IDF_MAX_TOUCH] = {0};
        int mask = io.touch_frame ? io.touch_frame(next) : io.touch(&next[0].x, &next[0].y);
        if (mask < 0)
            return false; /* No frame / I/O error must not release fingers. */
        if ((uint32_t)mask & ~((1u << touch_capacity()) - 1u))
            return false;
        for (unsigned slot = 0; slot < touch_capacity(); slot++)
            if ((mask & (1u << slot)) && (next[slot].x >= io.width || next[slot].y >= io.height))
                return false;
        touch_next = touch_count = 0;
        for (unsigned slot = 0; slot < touch_capacity(); slot++) {
            bool was = (contact_mask & (1u << slot)) != 0, now = (mask & (1u << slot)) != 0;
            uint32_t action;
            if (now) {
                action = was ? ASTER_TOUCH_MOVE : ASTER_TOUCH_DOWN;
                if (was && next[slot].x == contacts[slot].x && next[slot].y == contacts[slot].y)
                    continue;
                contacts[slot] = next[slot];
            } else {
                if (!was)
                    continue;
                action = ASTER_TOUCH_UP;
            }
            actions[slot] = action;
            aster_event_t *out = &touch_queue[touch_count++];
            memset(out, 0, sizeof(*out));
            out->size = sizeof(*out);
            out->version = 1;
            out->type = ASTER_EVENT_TOUCH;
            out->u.touch.x = contacts[slot].x;
            out->u.touch.y = contacts[slot].y;
            out->u.touch.action = action;
            out->u.touch.slot = slot;
        }
        contact_mask = (uint32_t)mask;
        if (!touch_count)
            return false;
    }
    return true;
}

bool aster_idf_app_touch_event(aster_event_t *event, bool *injected)
{
    bool physical = poll_touch();
    if (injected) {
        *injected = false;
#if CONFIG_ASTER_TOUCH_INJECTION
        if (injection_next(event, physical || contact_mask || aster_idf_app_glass_frozen())) {
            *injected = true;
            return true;
        }
#endif
    }
    if (!physical)
        return false;
    *event = touch_queue[touch_next++];
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
    aster_touch_cal_map(io.width, io.height, &event->u.touch.x, &event->u.touch.y, false);
#endif
    delivered_mask = contact_mask;
    return true;
}

bool aster_idf_touch_event(aster_event_t *event)
{
    /* Launcher, installer and paused applications see only hardware. */
    return aster_idf_app_touch_event(event, NULL);
}

static int32_t touch(wasm_exec_env_t env, uint32_t off, uint32_t max)
{
    uint32_t mask = contact_mask;
#if CONFIG_ASTER_TOUCH_INJECTION
    if (injected_snapshot)
        mask = injection.active;
#endif
    if (!has_touch() || !max || !mask)
        return 0;
    aster_touch_point_t values[ASTER_IDF_MAX_TOUCH];
    unsigned count = 0;
    for (unsigned slot = 0; slot < touch_capacity() && count < max; slot++) {
        if (!(mask & (1u << slot)))
            continue;
#if CONFIG_ASTER_TOUCH_INJECTION
        if (injected_snapshot) {
            values[count++] = injection.points[slot];
            continue;
        }
#endif
        aster_event_t event = {0};
        event.u.touch.x = contacts[slot].x;
        event.u.touch.y = contacts[slot].y;
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
        aster_touch_cal_map(io.width, io.height, &event.u.touch.x, &event.u.touch.y, false);
#endif
        aster_idf_map_touch(&event);
        values[count++] = (aster_touch_point_t){event.u.touch.x, event.u.touch.y, actions[slot]};
    }
    void *dst = guest(INST, off, count * sizeof(values[0]));
    if (!dst)
        return ASTER_EINVAL;
    memcpy(dst, values, count * sizeof(values[0]));
    return count;
}

void aster_idf_graphics_cleanup(void)
{
#ifdef ESP_PLATFORM
    aster_idf_discard_glass();
    aster_frame_release_cache(&frame, aster_psram_free);
#endif
    /* VM teardown reclaims all guest memory. Never enter guest free()
     * after a trap, a stop request or a callback deadline. */
    free(scaled_pixels);
    scaled_pixels = NULL;
    memset(&surface, 0, sizeof(surface));
    aster_idf_graphics_reset_touch();
#ifdef ESP_PLATFORM
    aster_gfx_drop_all();
#endif
}

#ifdef ESP_PLATFORM
/* Shared image-decoder display helpers use the same synchronous backend. */
int aster_plat_display_get_info(uint32_t index, aster_display_info_t *out)
{
    if (index || !io.present || !out)
        return ASTER_ENODEV;
    *out = (aster_display_info_t){.size = sizeof(*out),
                                  .version = 1,
                                  .width = io.width,
                                  .height = io.height,
                                  .app_width = io.width,
                                  .app_height = io.height,
                                  .native_format = ASTER_PIXEL_RGB565,
                                  .supported_formats = ASTER_FMT_BIT(ASTER_PIXEL_RGB565)};
    return 0;
}

int aster_plat_display_write_at(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                uint32_t pitch)
{
    if (!io.present)
        return ASTER_ENODEV;
    if (!p || !w || !h || x >= io.width || y >= io.height || w > io.width - x ||
        h > io.height - y || pitch < w)
        return ASTER_EINVAL;
    /* System UI, snapshot restore and image-decoder writes can touch the bars. */
    surface.bars_current = false;
    return present_app_pixels(p, x, y, w, h, pitch) == 0 ? 0 : ASTER_EIO;
}

int aster_idf_present_ui(const uint8_t *canvas, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, bool last)
{
    if (!io.present || !canvas || !w || !h || x >= io.width || y >= io.height ||
        w > io.width - x || h > io.height - y)
        return ASTER_EINVAL;
    surface.bars_current = false;
    if (io.present_ui)
        return io.present_ui(canvas, y, h, last) ? ASTER_EIO : ASTER_OK;
    const uint8_t *src = canvas + ((size_t)y * io.width + x) * 2;
    return io.present(src, x, y, w, h, io.width) ? ASTER_EIO : ASTER_OK;
}

int aster_plat_display_clear(uint16_t color)
{
    uint16_t line[480];
    for (unsigned x = 0; x < io.width; x++)
        line[x] = color;
    for (unsigned y = 0; y < io.height; y++) {
        int r = aster_plat_display_write_at((uint8_t *)line, 0, y, io.width, 1, io.width);
        if (r)
            return r;
    }
    return io.present ? 0 : ASTER_ENODEV;
}

void aster_plat_display_flush_drain(void)
{ /* present() already completes every source read. */
}

/* Private PSRAM staging is allocated on first BEGIN, reused and freed with
 * the surface. Legacy clients retain their immediate publication behavior. */
static int32_t frame_control(wasm_exec_env_t env, uint32_t handle, uint32_t off, uint32_t len)
{
    if (!off || (off & 3))
        return ASTER_EINVAL;
    if (len == sizeof(aster_gfx_frame_clip_t)) {
        const aster_gfx_frame_clip_t *c = guest(INST, off, len);
        if (!c || c->size != len || c->version != 1 || c->action != ASTER_GFX_FRAME_SET_CLIP)
            return ASTER_EINVAL;
        return aster_frame_set_clip(&frame, handle, c, frame_now());
    }
    if (len != sizeof(aster_gfx_frame_control_t))
        return ASTER_EINVAL;
    aster_gfx_frame_control_t *out = guest(INST, off, len);
    if (!out)
        return ASTER_EINVAL;
    aster_gfx_frame_control_t c = *out;
    if (c.size != len || c.version != 1 || c.flags || c.error)
        return ASTER_EINVAL;
    if (c.action == ASTER_GFX_FRAME_QUERY) {
        if (c.frame_id)
            return ASTER_EINVAL;
        (void)aster_font_sd_repaint_pending();
        out->flags = ASTER_GFX_FRAME_SUPPORTED | ASTER_GFX_FRAME_CLIP_SUPPORTED |
                     ASTER_GFX_FRAME_FONT_EPOCH_SUPPORTED;
        out->frame_id = aster_font_sd_generation();
        return 0;
    }
    if (c.action == ASTER_GFX_FRAME_BEGIN) {
        if (c.frame_id)
            return ASTER_EINVAL;
        if (aster_idf_app_glass_frozen())
            return ASTER_EBUSY;
        const uint8_t *base = guest(INST, surface.pixels, surface.width * surface.height * 2);
        int e = aster_frame_start_bounded(&frame, handle, surface.width, surface.height, false,
                                          base, surface.width, frame_now(), aster_psram_alloc,
                                          aster_psram_free, ASTER_GFX_FRAME_MAX_PIXELS);
        if (!e)
            out->frame_id = frame.id;
        return e;
    }
    if (frame.state != ASTER_FRAME_DRAWING || frame.surface != handle || c.frame_id != frame.id)
        return ASTER_ESTATE;
    if (c.action == ASTER_GFX_FRAME_CANCEL) {
        aster_frame_abort(&frame);
        return 0;
    }
    if (c.action != ASTER_GFX_FRAME_END)
        return ASTER_EINVAL;
    int e = aster_frame_check(&frame, frame_now());
    if (!e && aster_idf_app_glass_frozen())
        e = ASTER_EBUSY;
    uint8_t *base = guest(INST, surface.pixels, surface.width * surface.height * 2);
    if (!base && !e)
        e = ASTER_EINVAL;
    if (!e) {
        frame.state = ASTER_FRAME_IN_FLIGHT;
        if (surface.scale_fit)
            e = present_scaled_source((const uint16_t *)frame.pixels);
        else
            e = guest_present(frame.pixels, 0, 0, surface.width, surface.height, surface.width)
                    ? ASTER_EIO
                    : 0;
        if (!e) {
            aster_frame_commit_guest(&frame, base, surface.width);
            aster_gfx_note_committed_frame(base, surface.width, surface.height, surface.width,
                                           false);
        }
    }
    out->error = e;
    aster_frame_abort(&frame);
    return e;
}

static int32_t gfx_exec(wasm_exec_env_t env, uint32_t handle, uint32_t cmd_off, uint32_t n,
                        uint32_t arena_off, uint32_t arena_len, uint32_t x, uint32_t y, uint32_t w,
                        uint32_t h)
{
    if (!handle || handle != surface.handle)
        return ASTER_EBADF;
    if (n == ASTER_GFX_FRAME_CONTROL && cmd_off == 0 && x == ASTER_GFX_FRAME_MAGIC &&
        y == ASTER_GFX_FRAME_VERSION && !w && !h)
        return frame_control(env, handle, arena_off, arena_len);
    bool tagged = y == ASTER_GFX_FRAME_MAGIC && !w && !h;
    if (tagged && !frame.state)
        return ASTER_ESTATE;
    if (frame.state) {
        if (!tagged || x != frame.id)
            return aster_frame_fail(&frame, ASTER_ESTATE);
        int e = aster_frame_check(&frame, frame_now());
        if (e)
            return e;
        if (aster_idf_app_glass_frozen())
            return aster_frame_fail(&frame, ASTER_EBUSY);
    }
    if (tagged) {
        x = y = 0;
    }
    if (n > 256 || arena_len > ASTER_GFX_FRAME_MAX_ARENA)
        return aster_frame_fail(&frame, ASTER_EINVAL);
    if ((w == 0) != (h == 0) || (w && (x >= surface.width || y >= surface.height ||
                                       w > surface.width - x || h > surface.height - y)))
        return ASTER_EINVAL;
    if (!n && !tagged)
        return 0;
    const void *source = guest(INST, cmd_off, n * sizeof(aster_gfx_cmd_t));
    const void *arena_source = arena_len ? guest(INST, arena_off, arena_len) : NULL;
    if ((n && !source) || (arena_len && !arena_source))
        return aster_frame_fail(&frame, ASTER_EINVAL);
    aster_gfx_cmd_t *commands = aster_psram_alloc((n ? n : 1) * sizeof(*commands));
    uint8_t *arena = arena_len ? aster_psram_alloc(arena_len) : NULL;
    if (!commands || (arena_len && !arena)) {
        aster_psram_free(commands);
        aster_psram_free(arena);
        return aster_frame_fail(&frame, ASTER_ENOMEM);
    }
    if (n)
        memcpy(commands, source, n * sizeof(*commands));
    if (arena_len)
        memcpy(arena, arena_source, arena_len);
    int result = ASTER_EINVAL;
    /* Validate the entire batch before drawing, including aliased input. */
    for (uint32_t i = 0; i < n; i++) {
        uint32_t op = ASTER_GFX_OP(commands + i);
        if (op == 8 || op > ASTER_GFX_BMP_SA)
            goto done;
        if (op == ASTER_GFX_TEXT &&
            (commands[i].w[3] > arena_len ||
             ASTER_GFX_U16(commands[i].w[4]) > arena_len - commands[i].w[3]))
            goto done;
    }
    if (tagged) {
        result = aster_frame_batch(&frame, handle, commands, n, arena_len, frame_now());
        if (result < 0)
            goto done;
    }
    uint8_t *pixels =
        tagged ? frame.pixels : guest(INST, surface.pixels, surface.width * surface.height * 2);
    if (!pixels)
        goto done;
    uint32_t dx = 0, dy = 0, dw = 0, dh = 0;
    if (tagged)
        aster_gfx_set_clip(frame.clip_x, frame.clip_y, frame.clip_w, frame.clip_h);
    else
        aster_gfx_set_clip(x, y, w, h);
    if (tagged)
        result =
            aster_gfx_exec_unpublished_into(pixels, surface.width, surface.height, surface.width,
                                            commands, n, arena, arena_len, &dx, &dy, &dw, &dh);
    else
        result = aster_gfx_exec_into(pixels, surface.width, surface.height, surface.width, commands,
                                     n, arena, arena_len, &dx, &dy, &dw, &dh, false);
    aster_gfx_set_clip(0, 0, 0, 0);
    if (tagged && result >= 0) {
        aster_dirty_set_t dirty;
        aster_gfx_last_dirty(&dirty);
        aster_dirty_append(&frame.dirty, &dirty, frame.w, frame.h);
    }
    if (!tagged && result >= 0) {
        if (!w) {
            x = dx;
            y = dy;
            w = dw;
            h = dh;
        }
        if (w && h) {
            if (surface.scale_fit) {
                if (present_scaled(INST))
                    result = ASTER_EIO;
            } else if (guest_present(pixels + ((size_t)y * surface.width + x) * 2, x, y, w, h,
                                     surface.width) != 0)
                result = ASTER_EIO;
        }
    }
done:
    aster_psram_free(commands);
    aster_psram_free(arena);
    return result < 0 ? aster_frame_fail(&frame, result) : result;
}

static int32_t text_width(wasm_exec_env_t env, uint32_t px, uint32_t off, uint32_t len)
{
    if (px > 255 || len > 65535)
        return ASTER_EINVAL;
    const char *text = len ? guest(INST, off, len) : "";
    if (!text)
        return ASTER_EINVAL;
    return aster_gfx_text_measure(px, text, len);
}

static int32_t fonts_pending(wasm_exec_env_t env)
{
    (void)env;
    return aster_ui_fonts_poll();
}

static int32_t bmp_load(wasm_exec_env_t env, uint32_t off, uint32_t len, uint32_t cw, uint32_t ch,
                        uint32_t oh, uint32_t ow, uint32_t out_height)
{
    if (!len || (len >= 192 && len != UINT32_MAX) || !cw || !ch || cw > 480 || ch > 480)
        return ASTER_EINVAL;
    if (!guest(INST, oh, 4) || !guest(INST, ow, 4) || !guest(INST, out_height, 4))
        return ASTER_EINVAL;
    char real[256];
    int resolved = aster_idf_resolve_path(env, off, len, false, real);
    if (resolved)
        return resolved;
    uint32_t handle, width, height;
    int result = aster_gfx_bmp_load_into(real, cw, ch, &handle, &width, &height);
    if (result)
        return result;
    memcpy(guest(INST, oh, 4), &handle, 4);
    memcpy(guest(INST, ow, 4), &width, 4);
    memcpy(guest(INST, out_height, 4), &height, 4);
    return 0;
}

static int32_t bmp_free(wasm_exec_env_t env, uint32_t handle)
{
    (void)env;
    return aster_gfx_bmp_release(handle);
}
#endif

#include "services.h"

static int32_t display_count(wasm_exec_env_t env)
{
    (void)env;
    return aster_idf_display_count();
}

int32_t aster_idf_svc_graphics(SVC_PARAMS)
{
    switch (route) {
#ifdef ESP_PLATFORM
    SVC_DRAW(9, aster_gfx_exec, gfx_exec);
    SVC_CASE(3, aster_gfx_text_w, text_width);
    SVC_CASE(0, aster_gfx_fonts_pending, fonts_pending);
    SVC_DRAW(7, aster_gfx_bmp_load, bmp_load);
    SVC_CASE(1, aster_gfx_bmp_free, bmp_free);
#endif
    SVC_CASE(0, aster_display_count, display_count);
    SVC_CASE(3, aster_display_get_info, display_info);
    SVC_CASE(3, aster_surface_create, create);
    SVC_CASE(1, aster_surface_destroy, destroy);
    SVC_CASE(3, aster_surface_acquire, acquire);
    SVC_CASE(1, aster_surface_present, present);
    SVC_DRAW(7, aster_surface_flush, flush);
    SVC_CASE(2, aster_input_get_info, input_info);
    SVC_CASE(2, aster_input_touch, touch);
    default: return ASTER_ENOTSUP;
    }
}
