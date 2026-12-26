/* SPDX-License-Identifier: MIT */
#include "bench_rows.h"

#include <aster/error.h>
#include <esp_heap_caps.h>
#include <esp_pthread.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <pthread.h>
#include <stdio.h>

/* Private benchmark service. Only the owning VM can submit a single
 * outstanding job, and the helper is joined before the module unloads. */
static bool fast_frame_pacing;
static struct {
    wasm_exec_env_t owner, helper;
    wasm_function_inst_t function;
    pthread_t worker;
    SemaphoreHandle_t ready, done;
    StaticSemaphore_t ready_storage, done_storage;
    uint32_t args[3];
    bool started, busy, stopping;
    int result, core;
    uint32_t elapsed_us;
} rows;

void aster_bench_rows_set_owner(wasm_exec_env_t owner)
{
    rows.owner = owner;
}

bool aster_bench_rows_allows(wasm_exec_env_t env)
{
    return env && (env == rows.owner || env == rows.helper);
}

bool aster_bench_fast_frame_pacing(void)
{
    return fast_frame_pacing;
}

static void *worker(void *unused)
{
    (void)unused;
    bool initialized = wasm_runtime_init_thread_env();
    rows.core = xPortGetCoreID();
    printf("runtime: benchmark AOT helper started on CPU%d (env=%d)\n", rows.core, initialized);
    while (xSemaphoreTake(rows.ready, portMAX_DELAY) == pdTRUE && !rows.stopping) {
        const int64_t start = esp_timer_get_time();
        rows.result = initialized && rows.core == 0 &&
            wasm_runtime_call_wasm(rows.helper, rows.function, 3, rows.args) ?
            ASTER_OK : ASTER_EIO;
        rows.elapsed_us = esp_timer_get_time() - start;
        xSemaphoreGive(rows.done);
    }
    if (initialized)
        wasm_runtime_destroy_thread_env();
    return NULL;
}

static int start_helper(wasm_exec_env_t owner)
{
    int error = ASTER_ENOMEM;
    rows.helper = wasm_runtime_spawn_exec_env(owner);
    if (!rows.helper)
        return error;
    wasm_module_inst_t instance = wasm_runtime_get_module_inst(rows.helper);
    wasm_memory_inst_t memory = wasm_runtime_get_default_memory(instance);
    if (!memory || memory != wasm_runtime_get_default_memory(wasm_runtime_get_module_inst(owner)) ||
        !wasm_memory_get_shared(memory)) {
        error = ASTER_EABI;
        goto failed;
    }
    rows.function = wasm_runtime_lookup_function(instance, "aster_lab_draw_rows");
    if (!rows.function || wasm_func_get_param_count(rows.function, instance) != 3 ||
        wasm_func_get_result_count(rows.function, instance) != 0) {
        error = ASTER_EABI;
        goto failed;
    }
    wasm_valkind_t types[3];
    wasm_func_get_param_types(rows.function, instance, types);
    if (types[0] != WASM_I32 || types[1] != WASM_I32 || types[2] != WASM_I32) {
        error = ASTER_EABI;
        goto failed;
    }
    rows.ready = xSemaphoreCreateBinaryStatic(&rows.ready_storage);
    rows.done = xSemaphoreCreateBinaryStatic(&rows.done_storage);
    esp_pthread_cfg_t old;
    if (esp_pthread_get_cfg(&old) != ESP_OK)
        old = esp_pthread_get_default_config();
    esp_pthread_cfg_t config = esp_pthread_get_default_config();
    config.pin_to_core = 0;
    config.stack_size = 12 * 1024;
    config.prio = 4;
    config.thread_name = "aster_bench_cpu0";
    if (esp_pthread_set_cfg(&config) != ESP_OK)
        goto failed;
    int rc = pthread_create(&rows.worker, NULL, worker, NULL);
    esp_pthread_set_cfg(&old);
    if (rc != 0)
        goto failed;
    rows.started = true;
    printf("runtime: benchmark rows owner=CPU%d helper=CPU0 stack=%u\n",
           xPortGetCoreID(), (unsigned)config.stack_size);
    return ASTER_OK;

failed:
    if (rows.ready)
        vSemaphoreDelete(rows.ready);
    if (rows.done)
        vSemaphoreDelete(rows.done);
    rows.ready = rows.done = NULL;
    wasm_runtime_destroy_spawned_exec_env(rows.helper);
    rows.helper = NULL;
    return error;
}

static int32_t bench_rows(wasm_exec_env_t env, int32_t wait, int32_t stage,
                          int32_t first, int32_t last)
{
    if (env != rows.owner || xPortGetCoreID() != 1)
        return ASTER_ENOTSUP;
    if (wait == 4 && !rows.busy && (stage == 0 || stage == 1)) {
        fast_frame_pacing = stage != 0;
        return ASTER_OK;
    }
    if (wait == 3 && !rows.busy) {
        aster_bench_bsp_cleanup();
        return ASTER_OK;
    }
    if (wait == 2 && (stage == 0 || stage == 1)) {
        uint32_t caps = stage == 0 ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM;
        return (int32_t)heap_caps_get_free_size(caps | MALLOC_CAP_8BIT);
    }
    if (wait == 1) {
        if (!rows.busy)
            return ASTER_ESTATE;
        xSemaphoreTake(rows.done, portMAX_DELAY);
        rows.busy = false;
        return rows.result == ASTER_OK ? (int32_t)rows.elapsed_us : rows.result;
    }
    if (wait != 0 || stage < 0 || stage > 2 || first < 0 || first >= last || last > 240)
        return ASTER_EINVAL;
    if (rows.busy)
        return ASTER_EBUSY;
    if (!rows.started) {
        int result = start_helper(env);
        if (result != ASTER_OK)
            return result;
    }
    rows.args[0] = stage;
    rows.args[1] = first;
    rows.args[2] = last;
    rows.busy = true;
    xSemaphoreGive(rows.ready);
    return ASTER_OK;
}

void aster_bench_rows_cleanup(void)
{
    if (rows.started) {
        if (rows.busy)
            xSemaphoreTake(rows.done, portMAX_DELAY);
        rows.stopping = true;
        xSemaphoreGive(rows.ready);
        pthread_join(rows.worker, NULL);
        vSemaphoreDelete(rows.ready);
        vSemaphoreDelete(rows.done);
        wasm_runtime_destroy_spawned_exec_env(rows.helper);
    }
    aster_bench_bsp_cleanup();
    rows.owner = rows.helper = NULL;
    rows.function = NULL;
    rows.ready = rows.done = NULL;
    rows.started = rows.busy = rows.stopping = false;
    fast_frame_pacing = false;
}

#include "../../../shared/port/service_dispatch.h"

/* The private lab is only available to the benchmark's own execution
 * environments and never adds names to the WASM import list. */
int32_t aster_bench_dispatch(SVC_PARAMS)
{
    if (!aster_bench_rows_allows(env))
        return ASTER_ENOTSUP;
    switch (route) {
    case ASTER_ROUTE(0xfffe, 1):
        return e ? ASTER_EINVAL : bench_rows(env, a, b, c, d);
    case ASTER_ROUTE(0xfffe, 2): {
        uint32_t v[8];
        if (a || c != sizeof(v) || d || e)
            return ASTER_EINVAL;
        const void *args = svc_span(env, b, c);
        if (!args)
            return ASTER_EINVAL;
        memcpy(v, args, sizeof(v));
        return aster_bench_bsp_shade(env, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    case ASTER_ROUTE(0xfffe, 3):
        return (b | c | d | e) ? ASTER_EINVAL : aster_bench_tile_shade(env, a);
    case ASTER_ROUTE(0xfffe, 4):
        return (b | c | d | e) ? ASTER_EINVAL : aster_bench_polygon_tile_shade(env, a);
    default: return ASTER_ENOTSUP;
    }
}
