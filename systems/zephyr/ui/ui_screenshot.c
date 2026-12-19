/* SPDX-License-Identifier: MIT */
#include "ui_screenshot.h"
#include <zephyr/sys/util.h>

#if IS_ENABLED(CONFIG_ASTER_SCREENSHOT)

#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include "aster_device.h"
#include "aster_screenshot.h"
#include "ui_gfx.h"

static struct k_sem request = Z_SEM_INITIALIZER(request, 0, 1);
static struct k_sem done = Z_SEM_INITIALIZER(done, 0, 1);
static const struct shell *console;

static void emit_line(void *context, const char *line)
{
    shell_fprintf(context, SHELL_NORMAL, "%s\n", line);
}

/* Runs between display updates. The display record stays owned by the UI
 * worker until the stream completes and the record is released. */
void aster_screenshot_poll(void)
{
    if (k_sem_take(&request, K_NO_WAIT))
        return;

    aster_shot_frame_t frame = {.big_endian = true};
    const bool has_display = aster_device_display_glass_frame(
        &frame.pixels, &frame.width, &frame.height, &frame.stride);
    if (has_display || aster_gfx_last_frame(
            &frame.pixels, &frame.width, &frame.height, &frame.stride, &frame.big_endian)) {
        aster_shot_send(&frame, emit_line, (void *)console);
    } else {
        emit_line((void *)console, "SHOT err no-frame");
    }
    aster_device_display_glass_drop();
    k_sem_give(&done);
}

int aster_screenshot_request(const struct shell *sh)
{
    static struct k_mutex gate = Z_MUTEX_INITIALIZER(gate);
    k_mutex_lock(&gate, K_FOREVER);
    console = sh;
    k_sem_give(&request);
    int err = k_sem_take(&done, K_SECONDS(180));
    k_mutex_unlock(&gate);
    return err ? -ETIMEDOUT : 0;
}

#endif /* CONFIG_ASTER_SCREENSHOT */
