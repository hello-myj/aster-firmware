/* SPDX-License-Identifier: MIT */
#include "aster_raster565.h"

#include <aster/error.h>
#include <esp_heap_caps.h>
#include <stdbool.h>
#include <stdlib.h>

#if ASTER_BOARD_RASTER_PAIRS
#include <esp_pthread.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <pthread.h>
#endif

typedef struct {
    uint16_t *planes[2];
    uint32_t capacity[2];
} raster_scratch_t;

/* A foreground VM owns this scratch until it exits. Each 320 x 32 tile
 * uses 40 KiB. The second set is only allocated for paired submissions. */
static raster_scratch_t foreground;
static const aster_gfx_accel_info_t limits = {
    .size = sizeof(aster_gfx_accel_info_t), .version = ASTER_GFX_ACCEL_VERSION,
    .profiles = ASTER_GFX_ACCEL_RASTER565 | ASTER_GFX_ACCEL_RASTER565_INDEXED_RUNS
#if ASTER_BOARD_RASTER_PAIRS
        | ASTER_GFX_ACCEL_RASTER565_PAIR
#endif
    ,
    .max_width = 480, .max_height = 480, .max_tile_pixels = 320 * 32,
    .max_polygons = 256, .max_vertices = 4096, .max_polygon_vertices = 128,
    .max_indexed_draws = 512, .max_indexed_spans = 1024,
};

static void release_scratch(raster_scratch_t *scratch)
{
    for (unsigned i = 0; i < 2; i++)
        free(scratch->planes[i]);
    *scratch = (raster_scratch_t){0};
}

static int shade(const aster_raster_memory_t *memory, const aster_gfx_accel_tile_t *tile,
                 raster_scratch_t *scratch, aster_raster565_result_t *result)
{
    if (tile->end_row <= tile->first_row)
        return ASTER_EINVAL;
    const uint64_t pixels = (uint64_t)tile->width * (tile->end_row - tile->first_row);
    if (!pixels || pixels > limits.max_tile_pixels)
        return ASTER_EINVAL;
    for (unsigned i = 0; i < 2; i++) {
        if (pixels <= scratch->capacity[i])
            continue;
        uint16_t *next = heap_caps_realloc(scratch->planes[i], (size_t)pixels * sizeof(*next),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!next)
            return ASTER_ENOMEM;
        scratch->planes[i] = next;
        scratch->capacity[i] = (uint32_t)pixels;
    }
    return aster_raster565_shade(memory, &limits, tile, scratch->planes[0], scratch->planes[1], result);
}

int aster_board_raster_info(aster_gfx_accel_info_t *info)
{
    *info = limits;
    return ASTER_OK;
}

int aster_board_raster_render(const aster_raster_memory_t *memory,
                             const aster_gfx_accel_tile_t *tile)
{
    aster_raster565_result_t result;
    int rc = shade(memory, tile, &foreground, &result);
    if (rc == ASTER_OK)
        aster_raster565_publish(&result);
    return rc;
}

#if ASTER_BOARD_RASTER_PAIRS
static struct {
    raster_scratch_t scratch;
    SemaphoreHandle_t ready, done;
    StaticSemaphore_t ready_storage, done_storage;
    pthread_t thread;
    const aster_raster_memory_t *memory;
    const aster_gfx_accel_tile_t *tile;
    aster_raster565_result_t *result;
    int status;
    bool started, stopping;
} worker;

static void *render_worker(void *unused)
{
    (void)unused;
    for (;;) {
        xSemaphoreTake(worker.ready, portMAX_DELAY);
        if (worker.stopping)
            return NULL;
        worker.status = shade(worker.memory, worker.tile, &worker.scratch, worker.result);
        xSemaphoreGive(worker.done);
    }
}

static int start_worker(void)
{
    if (worker.started)
        return ASTER_OK;

    esp_pthread_cfg_t old;
    if (esp_pthread_get_cfg(&old) != ESP_OK)
        old = esp_pthread_get_default_config();
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.pin_to_core = 1 - xPortGetCoreID();
    cfg.stack_size = 6144;
    cfg.prio = 4;
    cfg.thread_name = "aster_raster";
    if (esp_pthread_set_cfg(&cfg) != ESP_OK)
        return ASTER_ENOMEM;

    worker.ready = xSemaphoreCreateBinaryStatic(&worker.ready_storage);
    worker.done = xSemaphoreCreateBinaryStatic(&worker.done_storage);
    int rc = pthread_create(&worker.thread, NULL, render_worker, NULL);
    esp_pthread_set_cfg(&old);
    if (rc) {
        vSemaphoreDelete(worker.ready);
        vSemaphoreDelete(worker.done);
        return ASTER_ENOMEM;
    }
    worker.started = true;
    return ASTER_OK;
}

int aster_board_raster_render_batch(const aster_raster_memory_t *memory,
                                   const aster_gfx_accel_tile_t *tiles)
{
    int rc = start_worker();
    if (rc != ASTER_OK)
        return rc;
    aster_raster565_result_t results[ASTER_RASTER_PAIR_TILES];
    worker.memory = memory;
    worker.tile = &tiles[1];
    worker.result = &results[1];
    xSemaphoreGive(worker.ready);
    rc = shade(memory, &tiles[0], &foreground, &results[0]);
    xSemaphoreTake(worker.done, portMAX_DELAY);
    if (rc != ASTER_OK)
        return rc;
    if (worker.status != ASTER_OK)
        return worker.status;
    return aster_raster565_publish_pair(results);
}
#endif

void aster_board_raster_release(void)
{
#if ASTER_BOARD_RASTER_PAIRS
    if (worker.started) {
        worker.stopping = true;
        xSemaphoreGive(worker.ready);
        pthread_join(worker.thread, NULL);
        vSemaphoreDelete(worker.ready);
        vSemaphoreDelete(worker.done);
        worker.started = worker.stopping = false;
        release_scratch(&worker.scratch);
    }
#endif
    release_scratch(&foreground);
}
