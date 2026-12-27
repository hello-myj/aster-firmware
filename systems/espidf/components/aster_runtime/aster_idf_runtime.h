/* SPDX-License-Identifier: MIT */
#pragma once
/* Single VM owner. Raw diagnostics stop after 600 frames; installed apps do not. */
int aster_idf_run_wasm(const char *path);
/* Queue owner clears stop before publication, so an intervening stop survives. */
int aster_idf_run_queued_diagnostic(const char *path);

#include <stdint.h>
#include <stdbool.h>
#include <aster/system.h>
#include "aster_launch_state.h"
/* Call before starting the VM; callbacks run synchronously on its owning task.
 * present must finish reading guest pixels before returning. */
#define ASTER_IDF_MAX_TOUCH 5

typedef struct {
    uint32_t x, y;
} aster_idf_touch_point_t;

typedef struct {
    uint32_t width, height;
    int (*present)(const uint8_t *pixels, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                   uint32_t pitch_pixels);
    /* 1 contact, 0 released, negative I/O failure; failure preserves last state. */
    int (*touch)(uint32_t *x, uint32_t *y);
    /* Fixed hardware slots; returns active bitmask, negative = no valid frame. */
    int (*touch_frame)(aster_idf_touch_point_t points[ASTER_IDF_MAX_TOUCH]);
    uint32_t max_touch_points;
    int (*backlight)(bool on, uint8_t level);
    int (*imu_read)(float *ax, float *ay, float *az, float *gx, float *gy, float *gz);
    void (*display_perf_reset)(void);
    void (*display_perf_report)(void);
    const aster_system_info_t *system_info;
    /* Optional desktop path. The canvas is full sized and private to LVGL.
     * Only the last rectangle of a draw pass may publish a completed frame. */
    int (*present_ui)(const uint8_t *canvas, uint32_t y, uint32_t height, bool last);
} aster_idf_io_t;

void aster_idf_set_io(const aster_idf_io_t *io);
int aster_idf_present_ui(const uint8_t *canvas, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, bool last);
int aster_idf_board_backlight(bool on, uint8_t level);

void aster_idf_request_stop(void);
int aster_idf_request_pause(bool pause);
int aster_idf_run_installed(const char *path, const aster_launch_transfer_t *request, uint32_t permissions);
/* Trusted serial console only. No guest entry point. */
int aster_idf_permissions_command(int argc, char **argv);

void aster_idf_clear_stop(void);

bool aster_idf_is_running(void);
uint32_t aster_idf_touch_capacity(void);
bool aster_idf_stop_is_requested(void);
void aster_idf_check_watchdog(void);
bool aster_idf_image_progress(void *previous_ms);
void aster_idf_exit_current(int code);
bool aster_idf_exit_pending(void);
bool aster_idf_take_handoff(aster_launch_transfer_t *out);
void aster_idf_begin_launch(const aster_launch_transfer_t *request);

typedef struct {
    bool (*touch)(void *event);
    void (*tick)(void);
    bool (*holds_glass)(void);
} aster_idf_ui_hooks_t;

void aster_idf_set_ui_hooks(const aster_idf_ui_hooks_t *hooks);
bool aster_idf_app_glass_frozen(void);
void aster_idf_set_capture(const uint8_t *(*capture)(void));
void aster_idf_system_info(aster_system_info_t *info);
const uint8_t *aster_idf_capture(void);

int aster_idf_imu_read(float *ax, float *ay, float *az, float *gx, float *gy, float *gz);
