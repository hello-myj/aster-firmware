/* SPDX-License-Identifier: MIT */
#include "screenshot.h"
#include "aster_idf_runtime.h"
#include "aster_platform.h"
#include "aster_mem.h"
#include "aster_screenshot.h"
#include "launcher.h"
#include "ui_lvgl.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { SHOT_IDLE, SHOT_RESERVED, SHOT_PENDING, SHOT_COPYING, SHOT_READY };
enum { SHOT_CURRENT = -1, SHOT_HOME, SHOT_APPS };
static atomic_int state;
static struct {
    uint8_t *pixels;
    uint32_t width, height;
    const char *error;
    int page;
} job;

/* Desktop, guest and system overlays present on this same worker. The board's
 * present waits for transfers, so the copy is taken between completed writes. */
void aster_idf_screenshot_poll(bool allow_page)
{
    int expected = SHOT_PENDING;
    if (!atomic_compare_exchange_strong(&state, &expected, SHOT_COPYING))
        return;

    if (job.page != SHOT_CURRENT) {
        if (!allow_page) {
            job.error = "launcher-page-unavailable";
            goto done;
        }
        aster_launcher_show_page(job.page);
        aster_launcher_pump_idle();
        aster_ui_lvgl_request_frame();
        aster_ui_lvgl_pump();
    }

    aster_display_info_t info;
    const uint8_t *pixels = aster_idf_capture();
    if (!pixels || aster_plat_display_get_info(0, &info) || !info.width || !info.height ||
        info.width > 1024 || info.height > 1024) {
        job.error = "no-frame";
        goto done;
    }
    const size_t bytes = (size_t)info.width * info.height * 2;
    job.pixels = aster_psram_alloc(bytes);
    if (!job.pixels) {
        job.error = "no-memory";
        goto done;
    }
    memcpy(job.pixels, pixels, bytes);
    job.width = info.width;
    job.height = info.height;
done:
    atomic_store(&state, SHOT_READY);
}

static void emit_console(void *context, const char *line)
{
    (void)context;
    puts(line);
}

int aster_idf_screenshot_command(const char *page)
{
    int target = SHOT_CURRENT;
    if (page && !strcmp(page, "home"))
        target = SHOT_HOME;
    else if (page && !strcmp(page, "apps"))
        target = SHOT_APPS;
    else if (page) {
        puts("SHOT err invalid-page");
        return ASTER_EINVAL;
    }
    int expected = SHOT_IDLE;
    if (!atomic_compare_exchange_strong(&state, &expected, SHOT_RESERVED)) {
        puts("SHOT err busy");
        return ASTER_EBUSY;
    }
    job.page = target;
    job.error = NULL;
    job.pixels = NULL;
    atomic_store(&state, SHOT_PENDING);
    int64_t deadline = esp_timer_get_time() + 3000000;
    while (atomic_load(&state) != SHOT_READY) {
        expected = SHOT_PENDING;
        if (esp_timer_get_time() >= deadline &&
            atomic_compare_exchange_strong(&state, &expected, SHOT_IDLE)) {
            puts("SHOT err capture-timeout");
            return ASTER_ETIMEDOUT;
        }
        vTaskDelay(1);
    }

    int result = 0;
    if (job.error) {
        printf("SHOT err %s\n", job.error);
        result = ASTER_EIO;
    } else {
        const aster_shot_frame_t frame = {
            .pixels = job.pixels, .width = job.width, .height = job.height, .stride = job.width,
        };
        if (!aster_shot_send(&frame, emit_console, NULL))
            result = ASTER_EIO;
    }
    aster_psram_free(job.pixels);
    atomic_store(&state, SHOT_IDLE);
    return result;
}
