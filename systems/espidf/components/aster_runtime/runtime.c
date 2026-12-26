/* SPDX-License-Identifier: MIT
 * Experimental IDF application runtime, sharing Aster device services.
 * Hardware behavior is unverified; no SDK implementation sources are linked.
 */
#include <aster/aster.h>
#include <wasm_export.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include "aster_idf_runtime.h"
#include "../../../shared/port/guest_lifecycle.h"
#include "aux_stack.h"
#include "graphics.h"
#include "timers.h"
#include "app_profile.h"
#include "frame_pacing.h"
#ifdef ESP_PLATFORM
#include "aster_app_memory.h"
#include "aster_pkg.h"
#include "aster_sig.h"
#include "aster_app_mgr.h"
#include "aster_perms.h"
#include "files.h"
#include "aster_storage.h"
#include "aster_player_service.h"
#include "aster_device.h"
#ifndef ASTER_IDF_HOST_TEST
#include "wifi_service.h"
#include "aster_idf_audio.h"
#endif
#endif
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
#include "bench_rows.h"
#endif

static void *vm_malloc(unsigned int size)
{
    return heap_caps_aligned_alloc(8, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void *vm_realloc(void *ptr, unsigned int size)
{
    if (!size) {
        free(ptr);
        return NULL;
    }
    void *next = vm_malloc(size);
    if (next && ptr) {
        size_t previous = heap_caps_get_allocated_size(ptr);
        memcpy(next, ptr, previous < size ? previous : size);
        free(ptr);
    }
    return next;
}

static int exited, exit_code;
static aster_idf_ui_hooks_t ui_hooks;

void aster_idf_set_ui_hooks(const aster_idf_ui_hooks_t *hooks)
{
    ui_hooks = hooks ? *hooks : (aster_idf_ui_hooks_t){0};
}

bool aster_idf_app_glass_frozen(void)
{
    return ui_hooks.holds_glass && ui_hooks.holds_glass();
}

void aster_idf_exit_current(int code)
{
    exited = 1;
    exit_code = code;
}

bool aster_idf_exit_pending(void)
{
    return exited || aster_idf_stop_is_requested();
}

static atomic_bool stop_requested;
static atomic_bool pause_requested;
static atomic_int stop_reason;
/* Protected by instance_guard. A deadline of zero means no guest callback
 * is armed. Keep the native clock width across the 32-bit guest ms wrap. */
static int64_t callback_deadline_us;
/* Owned by the VM task. Only verified decoder progress can spend this
 * allowance. Repeated native calls share it until the guest returns. */
enum { IMAGE_WORK_BUDGET_MS = 10000 };
static uint32_t image_work_left;
static wasm_module_inst_t active_instance;
#ifdef ESP_PLATFORM
#include <zephyr/kernel.h>
static K_MUTEX_DEFINE(instance_guard);

static void instance_lock(void)
{
    k_mutex_lock(&instance_guard, K_FOREVER);
}

static void instance_unlock(void)
{
    k_mutex_unlock(&instance_guard);
}
#else
#include <pthread.h>
static pthread_mutex_t instance_guard = PTHREAD_MUTEX_INITIALIZER;

static void instance_lock(void)
{
    pthread_mutex_lock(&instance_guard);
}

static void instance_unlock(void)
{
    pthread_mutex_unlock(&instance_guard);
}
#endif

bool aster_idf_is_running(void)
{
    instance_lock();
    bool value = active_instance != NULL;
    instance_unlock();
    return value;
}

void aster_idf_clear_stop(void)
{
    instance_lock();
    callback_deadline_us = 0;
    atomic_store(&stop_reason, 0);
    atomic_store(&pause_requested, false);
    atomic_store(&stop_requested, false);
    instance_unlock();
}

int aster_idf_request_pause(bool pause)
{
    instance_lock();
    bool running = active_instance != NULL && !atomic_load(&stop_requested);
    if (running)
        atomic_store(&pause_requested, pause);
    instance_unlock();
    return running ? 0 : ASTER_ESTATE;
}

bool aster_idf_stop_is_requested(void)
{
    return atomic_load(&stop_requested);
}

/* First stop wins. Keep the instance pinned until the interrupt has been
 * issued so a delayed watchdog cannot terminate a successor callback. */
static void stop_locked(int reason, bool interrupt)
{
    if (atomic_load(&stop_requested))
        return;
    callback_deadline_us = 0;
    atomic_store(&stop_reason, reason);
    atomic_store(&stop_requested, true);
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
    aster_idf_audio_cancel_record(true);
#endif
    if (interrupt && active_instance)
        wasm_runtime_terminate(active_instance);
}

void aster_idf_check_watchdog(void)
{
    instance_lock();
    if (active_instance && callback_deadline_us && esp_timer_get_time() >= callback_deadline_us)
        stop_locked(ASTER_ETIMEDOUT, true);
    instance_unlock();
}

bool aster_idf_image_progress(void *context)
{
    uint32_t *previous_ms = context;
    instance_lock();
    int64_t now_us = esp_timer_get_time();
    uint32_t now = (uint32_t)(now_us / 1000);
    uint32_t elapsed = now - *previous_ms;
    *previous_ms = now;
    bool allowed = now_us < callback_deadline_us &&
                   !atomic_load(&stop_requested) && elapsed <= image_work_left;
    if (allowed) {
        image_work_left -= elapsed;
        callback_deadline_us += (int64_t)elapsed * 1000;
    }
    instance_unlock();
    return allowed;
}

void aster_idf_request_stop(void)
{
    instance_lock();
    stop_locked(ASTER_OK, true);
    instance_unlock();
}

enum { DEFAULT_FPS = 30, MAX_FPS = 60 };
static uint32_t fps = DEFAULT_FPS;

static uint32_t now_ms(wasm_exec_env_t env)
{
    (void)env;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint32_t abi_version(wasm_exec_env_t env)
{
    (void)env;
    return ASTER_ABI_VERSION;
}

static int32_t has_feature(wasm_exec_env_t env, uint32_t bit)
{
    (void)env;
#ifdef ESP_PLATFORM
    if (bit == ASTER_FEATURE_MEDIA_PLAYER)
        return aster_player_service_available();
    if (bit == ASTER_FEATURE_FILESYSTEM)
        return aster_storage_mounted();
    if (bit == ASTER_FEATURE_PSRAM)
        return true;
#ifndef ASTER_IDF_HOST_TEST
    if (bit == ASTER_FEATURE_GRAPHICS_ACCEL)
        return aster_device_has(ASTER_DEVICE_METHOD_raster_info) &&
               aster_device_has(ASTER_DEVICE_METHOD_raster_render);
    if (bit == ASTER_FEATURE_CLI)
        return true;
    if (bit == ASTER_FEATURE_WIFI)
        return aster_idf_wifi_available();
    if (bit == ASTER_FEATURE_AUDIO_INPUT || bit == ASTER_FEATURE_AUDIO_OUTPUT ||
        bit == ASTER_FEATURE_AUDIO_STREAM || bit == ASTER_FEATURE_AUDIO_EFFECTS ||
        bit == ASTER_FEATURE_AUDIO_EFFECTS_MEMORY)
        return aster_idf_audio_available();
    if (bit == ASTER_FEATURE_RTC || bit == ASTER_FEATURE_NETWORK || bit == ASTER_FEATURE_HTTP ||
        bit == ASTER_FEATURE_TLS || bit == ASTER_FEATURE_MQTT || bit == ASTER_FEATURE_WEBSOCKET)
        return true;
#endif
#endif
    return aster_idf_feature(bit);
}

bool aster_sysinfo_has_feature(uint32_t bit)
{
    return has_feature(NULL, bit) != 0;
}

void aster_sysinfo_get(aster_system_info_t *info)
{
    aster_idf_system_info(info);
    info->size = sizeof(*info);
    info->version = 1;
    info->abi_version = ASTER_ABI_VERSION;
    for (unsigned bit = 0; bit < 32; bit++)
        if (has_feature(NULL, bit))
            info->feature_flags |= UINT64_C(1) << bit;
}

static int32_t system_info(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (size < sizeof(aster_system_info_t) || !off ||
        !wasm_runtime_validate_app_addr(inst, off, sizeof(aster_system_info_t)))
        return ASTER_EINVAL;
    uint32_t header[2];
    memcpy(header, wasm_runtime_addr_app_to_native(inst, off), sizeof(header));
    if (header[0] < sizeof(aster_system_info_t) || header[1] != 1)
        return ASTER_EINVAL;
    aster_system_info_t info;
    aster_sysinfo_get(&info);
    memcpy(wasm_runtime_addr_app_to_native(inst, off), &info, sizeof(info));
    return 0;
}

static void app_exit(wasm_exec_env_t env, int32_t code)
{
    (void)env;
    aster_idf_exit_current(code);
}

static int32_t set_framerate(wasm_exec_env_t env, uint32_t rate)
{
    (void)env;
    fps = !rate ? DEFAULT_FPS : rate > MAX_FPS ? MAX_FPS : rate;
    return ASTER_OK;
}

static void app_log(wasm_exec_env_t env, uint32_t level, uint32_t offset, uint32_t size)
{
    (void)level;
    wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
    if (!wasm_runtime_validate_app_addr(instance, offset, size))
        return;
    fwrite(wasm_runtime_addr_app_to_native(instance, offset), 1, size, stdout);
    fflush(stdout);
}

#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
#define ASTER_APP_EXTENSION_PORT 1
#define APP_PERMITTED(env, bit) ((void)(env), aster_idf_has_permission(bit))
static bool raster_batch_frame;
#define APP_RASTER_BATCH_COMPLETED() (raster_batch_frame = true)
#else
#define ASTER_APP_EXTENSION_PORT 0
#endif
#include "../../../shared/port/app_extensions.inc"

#include "services.h"
#if CONFIG_ASTER_BOARD_OSPTEK_P4 && !defined(ASTER_IDF_HOST_TEST)
#define SVC_PCM 1
static wasm_exec_env_t vm_owner;
#include "pcm_service.inc"
#endif
#ifdef ESP_PLATFORM
#include "permissions.inc"
#endif

typedef int32_t (*service_fn_t)(SVC_PARAMS);
static int32_t runtime_invoke(SVC_PARAMS)
{
    switch (route) {
    SVC_CASE(2, aster_gfx_accel_get_info, n_gfx_accel_info);
    SVC_CASE(2, aster_gfx_accel_render, n_gfx_accel_render);
    SVC_CASE(2, aster_gfx_accel_render_batch, n_gfx_accel_render_batch);
    SVC_CASE(4, aster_cli_exec, n_cli_exec);
    SVC_CASE(0, aster_system_get_abi_version, abi_version);
    SVC_CASE(2, aster_system_get_info, system_info);
    SVC_CASE(1, aster_system_has_feature, has_feature);
    SVC_CASE(1, aster_app_set_framerate, set_framerate);
    default: return ASTER_ENOTSUP;
    }
}

static const service_fn_t services[] = {
    [ASTER_SVC_SYSTEM] = runtime_invoke,
    [ASTER_SVC_CLOCK] = aster_idf_svc_clock,
    [ASTER_SVC_DEVICES] = aster_idf_svc_devices,
    [ASTER_SVC_GRAPHICS] = aster_idf_svc_graphics,
    [ASTER_SVC_TIMERS] = aster_idf_svc_timers,
    [ASTER_SVC_RASTER] = runtime_invoke,
    [ASTER_SVC_INPUT] = aster_idf_svc_graphics,
#ifdef ESP_PLATFORM
    [ASTER_SVC_APPS] = aster_idf_svc_apps,
    [ASTER_SVC_LAUNCH] = aster_idf_svc_apps,
    [ASTER_SVC_IME] = aster_idf_svc_apps,
    [ASTER_SVC_FILES] = aster_idf_svc_files,
    [ASTER_SVC_IMAGES] = aster_idf_svc_images,
#ifndef ASTER_IDF_HOST_TEST
    [ASTER_SVC_AUDIO] = aster_idf_svc_audio,
    [ASTER_SVC_NETWORK] = aster_idf_svc_network,
    [ASTER_SVC_WIFI] = aster_idf_svc_wifi,
#endif
#endif
};

static uint32_t idf_operations(uint32_t sid)
{
#ifndef ESP_PLATFORM
    if (sid == ASTER_SVC_GRAPHICS)
        return 0x1fc0; /* Host runner has surfaces but no font renderer. */
#endif
    if (sid <= ASTER_SVC_PCM)
        return UINT32_MAX;
    return sid < sizeof(services) / sizeof(services[0]) && services[sid] ? UINT32_MAX : 0;
}

static int32_t service_invoke(SVC_PARAMS)
{
    uint32_t sid = route >> 16;
#if CONFIG_ASTER_P4_BENCHMARK_ROWS && defined(SVC_PCM)
    /* The optional graphics helper can still be drawing when the main VM
     * reaches a safe point. Keep permission-bearing resources on the owner. */
    if (env != vm_owner && (sid == ASTER_SVC_FILES || sid == ASTER_SVC_IMAGES ||
        sid == ASTER_SVC_NETWORK || sid == ASTER_SVC_WIFI || sid == ASTER_SVC_AUDIO ||
        sid == ASTER_SVC_APPS || sid == ASTER_SVC_LAUNCH || sid == ASTER_SVC_IME ||
        route == ASTER_OP_aster_cli_exec || route == ASTER_OP_aster_cam_read))
        return ASTER_EPERM;
#endif
    return services[sid](SVC_ARGS);
}

#define SVC_PORT_MASK idf_operations
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
#define SVC_PERMISSION(env, bit) aster_idf_has_permission(bit)
#endif
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
#define SVC_BENCH aster_bench_dispatch
#endif
#define SVC_TIME now_ms
#define SVC_LOG app_log
#define SVC_EXIT app_exit
#include "../../../shared/port/service_dispatch.inc"

static NativeSymbol symbols[] = {
    ASTER_DOMAIN_MAP(NATIVE_GATE)
};

static bool begin_callback(void)
{
#ifndef CONFIG_ASTER_APP_WATCHDOG_MS
#define CONFIG_ASTER_APP_WATCHDOG_MS 2000
#endif
    instance_lock();
#ifdef ESP_PLATFORM
    permissions_sync_locked();
#endif
    if (atomic_load(&stop_requested)) {
        instance_unlock();
        return false;
    }
    image_work_left = IMAGE_WORK_BUDGET_MS;
    callback_deadline_us = esp_timer_get_time() + CONFIG_ASTER_APP_WATCHDOG_MS * 1000LL;
    instance_unlock();
    return true;
}

static bool end_callback(const char *name)
{
    int64_t returned_us = esp_timer_get_time();
    instance_lock();
    /* A callback can finish after its deadline between two monitor polls.
     * Use the final deadline, including verified decoder progress. */
    if (callback_deadline_us && returned_us >= callback_deadline_us)
        stop_locked(ASTER_ETIMEDOUT, false);
    callback_deadline_us = 0;
    bool stopped = atomic_load(&stop_requested);
    instance_unlock();
    if (stopped && atomic_load(&stop_reason) == ASTER_ETIMEDOUT)
        fprintf(stderr, "%s: callback timed out\n", name);
    return !stopped;
}

enum hook {
    HOOK_INIT, HOOK_START, HOOK_EVENT, HOOK_PAUSE, HOOK_RESUME, HOOK_STOP, HOOK_DESTROY, HOOK_COUNT
};
static const char *const hook_names[HOOK_COUNT] = {
    [HOOK_INIT] = "aster_app_init", [HOOK_START] = "aster_app_start", [HOOK_EVENT] = "aster_app_event",
    [HOOK_PAUSE] = "aster_app_pause", [HOOK_RESUME] = "aster_app_resume",
    [HOOK_STOP] = "aster_app_stop", [HOOK_DESTROY] = "aster_app_destroy"
};

typedef struct {
    wasm_module_inst_t instance;
    wasm_exec_env_t env;
    wasm_function_inst_t functions[HOOK_COUNT];
} guest_hooks_t;

/* Look up each export once per instance, including the hot event callback. */
static bool bind_hooks(guest_hooks_t *guest)
{
    for (unsigned i = 0; i < HOOK_COUNT; i++) {
        guest->functions[i] = wasm_runtime_lookup_function(guest->instance, hook_names[i]);
        if (!guest->functions[i] && (i == HOOK_INIT || i == HOOK_EVENT)) {
            fprintf(stderr, "missing lifecycle export: %s\n", hook_names[i]);
            return false;
        }
    }
    return true;
}

static bool call(const guest_hooks_t *guest, enum hook hook, uint32_t *args)
{
    wasm_function_inst_t function = guest->functions[hook];
    if (!function)
        return true;
    if (!begin_callback())
        return false;
    const char *name = hook_names[hook];
    bool success = wasm_runtime_call_wasm(guest->env, function, hook == HOOK_EVENT, args);
    if (!end_callback(name))
        return false;
    if (!success) {
        const char *exception = wasm_runtime_get_exception(guest->instance);
        fprintf(stderr, "%s: %s\n", name, exception ? exception : "guest call failed");
    }
    return success;
}

/* Bound input and control latency even when the guest requests 1 Hz. An
 * overrun still yields one tick. Only the final slice enables another frame. */
static bool wait_frame_slice(int64_t remaining_us)
{
    TickType_t ticks = remaining_us > 0 ? pdMS_TO_TICKS((uint32_t)(remaining_us / 1000)) : 0;
    const TickType_t slice = pdMS_TO_TICKS(16) ? pdMS_TO_TICKS(16) : 1;
    vTaskDelay(ticks > slice ? slice : ticks ? ticks : 1);
    return ticks > slice;
}

static int run_wasm(const char *path, const aster_launch_transfer_t *request, uint32_t perms, unsigned frame_limit)
{
    const char *id = request ? request->id : NULL;
#ifndef ESP_PLATFORM
    (void)id;
    (void)perms;
#endif
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
    instance_lock();
    if (!atomic_load(&stop_requested))
        aster_idf_audio_cancel_record(false);
    instance_unlock();
#endif
    exited = 0;
    exit_code = 0;
    fps = DEFAULT_FPS;
    FILE *file = fopen(path, "rb");
    if (!file) {
        perror(path);
        return 2;
    }
    if (fseek(file, 0, SEEK_END)) {
        fclose(file);
        return 2;
    }
    long size = ftell(file);
    if (size < 8 || size > 16 * 1024 * 1024) {
        fclose(file);
        return 2;
    }
    rewind(file);
    uint8_t *bytes = heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!bytes || fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        fclose(file);
        free(bytes);
        return 2;
    }
    fclose(file);
#ifdef ESP_PLATFORM
    extern void aster_idf_render_init(void);
    aster_idf_render_init();
#endif
    uint8_t *wasm_bytes = bytes;
    uint32_t wasm_size = (uint32_t)size;
#ifdef ESP_PLATFORM
    char identity[64];
    snprintf(identity, sizeof(identity), "%s", id ? id : "__diagnostic");
    if (size >= 4 && memcmp(bytes, "ASTP", 4) == 0) {
        aster_manifest_t manifest;
        const uint8_t *code = NULL;
        size_t length = 0;
        int status =
            aster_pkg_parse(bytes, (size_t)size, &manifest, &code, &length, NULL, NULL, NULL);
        if (status == ASTER_OK)
            status = aster_sig_check(bytes, (size_t)size);
        if (status == ASTER_OK && !aster_pkg_board_allowed(manifest.supported_boards,
                manifest.supported_boards_n, CONFIG_ASTER_BOARD_ID)) {
            fprintf(stderr, "Cannot start %s: supported_boards excludes %s\n", manifest.id,
                    CONFIG_ASTER_BOARD_ID);
            free(bytes);
            return ASTER_ENOTSUP;
        }
        if (status == ASTER_OK) {
            uint64_t required = aster_pkg_required_mask(manifest.requires, manifest.requires_n);
            const char *missing = aster_pkg_missing_requirement(required, aster_sysinfo_has_feature);
            if (missing) {
                fprintf(stderr, "Cannot start %s: missing required capability %s\n", manifest.id, missing);
                free(bytes);
                return ASTER_ENOTSUP;
            }
        }
        if (status != ASTER_OK) {
            fprintf(stderr, "package rejected: %d\n", status ? status : ASTER_ENOTSUP);
            free(bytes);
            return 2;
        }
        if (id && strcmp(id, manifest.id)) {
            free(bytes);
            return 2;
        }
        snprintf(identity, sizeof(identity), "%s", manifest.id);
        uint32_t declared = aster_perm_mask(manifest.permissions, manifest.permissions_n);
        perms = id ? perms & declared : declared;
        wasm_bytes = (uint8_t *)code;
        wasm_size = (uint32_t)length;
    }
#endif
#ifdef ASTER_REQUIRE_AOT
    if (wasm_size < 4 || memcmp(wasm_bytes, "\0aot", 4)) {
        fprintf(stderr, "runtime: AOT required; portable WASM execution is disabled\n");
        free(bytes);
        return ASTER_EABI;
    }
#endif
    RuntimeInitArgs init = {0};
    init.mem_alloc_type = Alloc_With_Allocator;
    init.mem_alloc_option.allocator.malloc_func = vm_malloc;
    init.mem_alloc_option.allocator.realloc_func = vm_realloc;
    init.mem_alloc_option.allocator.free_func = free;
    init.native_module_name = "env";
    init.native_symbols = symbols;
    init.n_native_symbols = sizeof(symbols) / sizeof(symbols[0]);
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
    const bool bench_rows = id && strcmp(id, "local.soft3droom") == 0;
    if (bench_rows)
        init.max_thread_num = 1;
#endif
    if (!wasm_runtime_full_init(&init)) {
        free(bytes);
        return 2;
    }
#ifdef ESP_PLATFORM
    aster_idf_begin_launch(request);
#endif
    char error[256] = {0};
    bool aot_image = wasm_size >= 4 && !memcmp(wasm_bytes, "\0aot", 4);
    int result = aot_image ? ASTER_EABI : 1;
    InstantiationArgs options = {.default_stack_size = 65536,
                                 .host_managed_heap_size = 1024 * 1024};
#ifdef ESP_PLATFORM
    uint32_t requested_initial = 0, requested_maximum = 0;
    aster_app_rec_t record;
    if (id && aster_app_mgr_find_snapshot(id, &record)) {
        if (record.mem_stack)
            options.default_stack_size =
                record.mem_stack > 512 * 1024 ? 512 * 1024 : record.mem_stack;
        /* An ordinary 480x480 RGB565 surface alone needs 450 KiB. The
         * optional panel-canvas hint can fall back to guest memory, so reserve
         * up to 1 MiB even for packages using the old 256 KiB heap default.
         * The package's total linear-memory ceiling still wins below. */
        if (record.mem_heap > 1024 * 1024)
            options.host_managed_heap_size =
                record.mem_heap > 2 * 1024 * 1024 ? 2 * 1024 * 1024 : record.mem_heap;
        requested_initial = record.mem_initial;
        requested_maximum = record.mem_max;
    }
#endif
    uint32_t module_initial = 0, module_maximum = 0;
    bool shared = false;
    extern bool aster_idf_aot_interruptible(const uint8_t *, size_t, uint32_t *, uint32_t *, bool *);
    bool profile_ok = !aot_image || aster_idf_aot_interruptible(wasm_bytes, wasm_size,
                                                               &module_initial, &module_maximum, &shared);
    if (!profile_ok)
        snprintf(error, sizeof(error),
                 "AOT requires the bounded interruptible profile; rebuild with tools/p4_aot.py");
    LoadArgs load_args = {0};
#ifdef ESP_PLATFORM
    load_args.wasm_binary_freeable = profile_ok && aot_image &&
                                    !wasm_runtime_is_xip_file(wasm_bytes, wasm_size);
#endif
    wasm_module_t module = profile_ok
        ? wasm_runtime_load_ex(wasm_bytes, wasm_size, &load_args, error, sizeof(error)) : NULL;
#if CONFIG_ASTER_APP_PROFILE
    app_profile_sample(); /* Original AOT bytes plus the mapped code region. */
#endif
    wasm_module_inst_t instance = NULL;
    wasm_exec_env_t env = NULL;
#ifdef ASTER_REQUIRE_AOT
    extern bool aster_idf_aot_has_start(wasm_module_t);
    if (module && aster_idf_aot_has_start(module)) {
        fprintf(stderr, "AOT module has an implicit start function\n");
        result = ASTER_EABI;
        goto cleanup;
    }
#endif
    if (module && !aster_guest_admit(module)) {
        fprintf(stderr, "runtime: unresolved import or implicit initializer\n");
        result = ASTER_EABI;
        goto cleanup;
    }
#ifdef ESP_PLATFORM
    if (module && load_args.wasm_binary_freeable &&
        wasm_runtime_is_underlying_binary_freeable(module)) {
        free(bytes);
        bytes = NULL;
    }
    size_t psram_before = 0;
    if (module) {
        const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        psram_before = heap_caps_get_free_size(caps);
        uint32_t budget = aster_app_memory_budget(heap_caps_get_largest_free_block(caps),
                                                  requested_maximum);
        uint32_t initial = requested_initial > module_initial ? requested_initial : module_initial;
        if (budget < ASTER_WASM_PAGE_SIZE || initial > budget) {
            fprintf(stderr, "APP PSRAM insufficient: initial=%u largest=%u\n",
                    (unsigned)initial, (unsigned)budget);
            result = ASTER_ENOMEM;
            goto cleanup;
        }
        /* WAMR can append its managed heap to the module memory. On a growable
         * memory it may use an extra page to align the heap base. */
        uint32_t available_for_heap = budget - initial;
        uint32_t heap_alignment = module_initial == module_maximum ? 0 : ASTER_WASM_PAGE_SIZE;
        available_for_heap = available_for_heap > heap_alignment
                            ? available_for_heap - heap_alignment : 0;
        if (options.host_managed_heap_size > available_for_heap)
            options.host_managed_heap_size = available_for_heap;
        /* Fixed AOT memory can be folded into a single non-64-KiB page.
         * Its full size and the appended heap were checked above; applying
         * a 64-KiB page override would request a larger maximum than exists. */
        uint32_t ceiling = shared ? budget : requested_maximum;
        if (!aot_image || module_initial != module_maximum)
            options.max_memory_pages = ceiling / ASTER_WASM_PAGE_SIZE;
        if (options.max_memory_pages && heap_alignment && options.host_managed_heap_size)
            options.max_memory_pages -= 1 + (options.host_managed_heap_size +
                                   ASTER_WASM_PAGE_SIZE - 1) / ASTER_WASM_PAGE_SIZE;
        printf("APP PSRAM: mode=%s initial=%u available=%u max_pages=%u host_heap=%u\n",
               shared ? "shared" : "on-demand", (unsigned)initial,
               (unsigned)budget, (unsigned)options.max_memory_pages,
               (unsigned)options.host_managed_heap_size);
    }
#endif
    instance = module ? wasm_runtime_instantiate_ex(module, &options, error, sizeof(error)) : NULL;
#ifdef ESP_PLATFORM
    if (instance)
        printf("APP PSRAM instantiate: free_before=%u free_after=%u\n",
               (unsigned)psram_before,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#endif
    env = instance ? wasm_runtime_create_exec_env(instance, 65536) : NULL;
#if CONFIG_ASTER_APP_PROFILE
    app_profile_sample();
#endif
    if (!env) {
        fprintf(stderr, "runtime: %s\n", error);
        goto cleanup;
    }
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
    /* WAMR's split keeps the two auxiliary stacks disjoint for this app. */
    if (bench_rows)
        aster_bench_rows_set_owner(env);
    else
#endif
    if (!aster_idf_bind_main_aux_stack(env)) {
        fprintf(stderr, "runtime: invalid main auxiliary stack region\n");
        goto cleanup;
    }
    guest_hooks_t guest = {.instance = instance, .env = env};
    if (!bind_hooks(&guest))
        goto cleanup;
    printf("runtime: %s ready: %s\n", aot_image ? "AOT" : "WASM", path);
    result = 1; /* Guest entry below: failures must not restart through fallback. */
    instance_lock();
    active_instance = instance;
#ifdef ESP_PLATFORM
    permissions_start_locked(identity, id != NULL, perms);
#endif
#ifdef SVC_PCM
    vm_owner = env;
#endif
    instance_unlock();
    if (atomic_load(&stop_requested))
        goto cleanup;
    uint32_t args[1] = {0};
    if (!call(&guest, HOOK_INIT, args))
        goto cleanup;
#if CONFIG_ASTER_APP_PROFILE
    app_profile_sample();
#endif
    if (args[0] != ASTER_OK) {
        fprintf(stderr, "aster_app_init rejected launch: %d\n", (int)(int32_t)args[0]);
        result = 1; /* An earlier handoff cannot turn a failed init into success. */
        goto cleanup;
    }
    if (exited)
        goto guest_stop;
    if (!call(&guest, HOOK_START, args))
        goto cleanup;
    if (exited)
        goto guest_stop;
    /* module_malloc may invoke an application-provided allocator. */
    if (!begin_callback())
        goto cleanup;
    uint32_t event_offset = aster_guest_event_slot(instance);
    if (!end_callback("event storage"))
        goto cleanup;
    if (!event_offset) {
        fprintf(stderr, "runtime: no valid event storage\n");
        result = ASTER_ENOMEM;
        goto cleanup;
    }
    bool paused = false, waiting = false;
    frame_pacer_t pace = frame_pacer_start(esp_timer_get_time(), fps);
    for (unsigned frame = 0;
         (!frame_limit || frame < frame_limit) && !exited && !atomic_load(&stop_requested);) {
        bool want_pause = atomic_load(&pause_requested);
        if (want_pause != paused) {
            if (!call(&guest, want_pause ? HOOK_PAUSE : HOOK_RESUME, args))
                goto cleanup;
            if (exited)
                break;
            paused = want_pause;
            waiting = false;
            if (!paused)
                pace = frame_pacer_start(esp_timer_get_time(), fps);
            aster_idf_graphics_abort_frame();
            aster_idf_graphics_reset_touch();
#ifdef ESP_PLATFORM
            if (id)
                aster_app_mgr_set_state(
                    id, paused ? ASTER_APP_STATE_PAUSED : ASTER_APP_STATE_RUNNING, 0);
#endif
        }
#ifdef ESP_PLATFORM
        if (paused || waiting) {
            instance_lock();
            permissions_sync_locked();
            instance_unlock();
            if (atomic_load(&stop_requested))
                break;
        }
#endif
        if (paused) {
            aster_event_t input;
            if (aster_idf_touch_event(&input) && ui_hooks.touch)
                ui_hooks.touch(&input);
            if (ui_hooks.tick)
                ui_hooks.tick();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        aster_event_t *event = wasm_runtime_addr_app_to_native(instance, event_offset);
        memset(event, 0, sizeof(*event));
        event->size = sizeof(*event);
        event->version = 1;
        for (unsigned input_count = 0; input_count < ASTER_IDF_MAX_TOUCH; input_count++) {
            bool injected;
            if (!aster_idf_app_touch_event(event, &injected))
                break;
            event->timestamp_ms = (uint64_t)esp_timer_get_time() / 1000;
            args[0] = event_offset;
            /* Injected points are already in app coordinates. Never offer
             * them to system gestures, power handling or overlay controls. */
            bool consumed = !injected && ui_hooks.touch && ui_hooks.touch(event);
            if (!injected && !consumed)
                aster_idf_map_touch(event);
            if (!consumed && !call(&guest, HOOK_EVENT, args))
                goto cleanup;
            if (exited)
                break;
            /* Guest code may have grown/replaced its linear memory. */
            event = wasm_runtime_addr_app_to_native(instance, event_offset);
            memset(event, 0, sizeof(*event));
            event->size = sizeof(*event);
            event->version = 1;
            if (!aster_idf_touch_pending())
                break;
        }
        if (ui_hooks.tick)
            ui_hooks.tick();
        if (exited || atomic_load(&stop_requested))
            break;
        if (waiting) {
            int64_t left = pace.next_us - esp_timer_get_time();
            if (left >= 1000 && pace.fps == fps) {
                waiting = wait_frame_slice(left);
                continue;
            }
            waiting = false;
        }
        aster_event_t timer_event;
        unsigned timer_cursor = 0;
        const uint64_t timer_now_ms = (uint64_t)esp_timer_get_time() / 1000;
        while (!exited && aster_idf_next_timer(&timer_event, &timer_cursor, timer_now_ms)) {
            event = wasm_runtime_addr_app_to_native(instance, event_offset);
            memcpy(event, &timer_event, sizeof(timer_event));
            args[0] = event_offset;
            if (!call(&guest, HOOK_EVENT, args))
                goto cleanup;
        }
        if (exited)
            break;
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
        extern bool aster_idf_network_event(aster_event_t *);
        for (unsigned due = 0; due < 8 && !exited; due++) {
            aster_event_t next;
            if (!aster_idf_has_permission(ASTER_PERM_NET) || !aster_idf_network_event(&next))
                break;
            event = wasm_runtime_addr_app_to_native(instance, event_offset);
            memcpy(event, &next, sizeof(next));
            args[0] = event_offset;
            if (!call(&guest, HOOK_EVENT, args))
                goto cleanup;
        }
        if (exited)
            break;
#endif
        event = wasm_runtime_addr_app_to_native(instance, event_offset);
        memset(event, 0, sizeof(*event));
        event->size = sizeof(*event);
        event->version = 1;
        event->type = ASTER_EVENT_FRAME;
        uint64_t frame_start = esp_timer_get_time();
        event->timestamp_ms = frame_start / 1000;
        event->u.frame.frame = frame;
#if ASTER_APP_EXTENSION_PORT
        raster_batch_frame = false;
#endif
        args[0] = event_offset;
        if (!call(&guest, HOOK_EVENT, args))
            goto cleanup;
        frame++;
        /* Include events, guest drawing and synchronous DMA in the period. */
        int64_t now = esp_timer_get_time();
#if CONFIG_ASTER_APP_PROFILE
        app_profile_frame((uint64_t)now - frame_start, fps);
#endif
        if (exited || atomic_load(&stop_requested) || (frame_limit && frame >= frame_limit))
            break;
        int64_t remaining = frame_pacer_wait(&pace, now, fps);
        /* Always yield for watchdog/stop handling, including overloaded APPs. */
#if ASTER_APP_EXTENSION_PORT
        /* Synchronous tile pairs already yield while joining the worker.
         * Keep a periodic idle slot for short joins and watchdog service. */
        if (raster_batch_frame && remaining <= 0 && frame % 8 != 0) {
            taskYIELD();
            continue;
        }
#endif
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
        /* The dual-lane benchmark already blocks on joins. When overrun,
         * avoid a full extra tick after most frames while retaining a
         * periodic idle slot even if the helper finishes first every time. */
        if (bench_rows && remaining <= 0 && aster_bench_fast_frame_pacing() && frame % 8 != 0) {
            taskYIELD();
            continue;
        }
#endif
        waiting = wait_frame_slice(remaining);
    }
guest_stop:
    if (!call(&guest, HOOK_STOP, args))
        goto cleanup;
    if (!call(&guest, HOOK_DESTROY, args))
        goto cleanup;
    result = exited ? exit_code : atomic_load(&stop_requested) ? 0 : 124;
cleanup:
#if CONFIG_ASTER_APP_PROFILE
    app_profile_sample();
#endif
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
    if (bench_rows)
        aster_bench_rows_cleanup();
#endif
    instance_lock();
    active_instance = NULL;
    /* Stop can cancel a pending handoff. Pause belongs to the old instance. */
    atomic_store(&pause_requested, false);
#ifdef ESP_PLATFORM
    permissions_end_locked();
#endif
    instance_unlock();
#ifdef SVC_PCM
    vm_owner = NULL;
    pcm_release();
#endif
    aster_idf_timers_cleanup();
    if (atomic_load(&stop_requested))
        result = atomic_load(&stop_reason);
#ifdef ESP_PLATFORM
#ifndef ASTER_IDF_HOST_TEST
    aster_device_raster_release();
    aster_idf_network_cleanup();
    extern void aster_idf_audio_cleanup(void);
    aster_idf_audio_cleanup();
#endif
    aster_idf_files_revoke(ASTER_PERM_FS);
#endif
    if (instance)
        aster_idf_graphics_cleanup();
    if (env)
        wasm_runtime_destroy_exec_env(env);
    if (instance)
        wasm_runtime_deinstantiate(instance);
    if (module)
        wasm_runtime_unload(module);
    wasm_runtime_destroy();
    free(bytes);
    return result;
}

int aster_idf_run_wasm(const char *path)
{
    aster_idf_clear_stop();
    return run_wasm(path, NULL, 0, 600);
}

int aster_idf_run_queued_diagnostic(const char *path)
{
    return run_wasm(path, NULL, 0, 600);
}

int aster_idf_run_installed(const char *path, const aster_launch_transfer_t *request, uint32_t permissions)
{
    if (!request || !request->id[0] || !memchr(request->id, 0, sizeof(request->id)))
        return ASTER_EINVAL;
#if CONFIG_ASTER_APP_PROFILE
    app_profile_begin();
#endif
    int result = run_wasm(path, request, permissions, 0);
#if CONFIG_ASTER_APP_PROFILE
    app_profile_end(result);
#endif
#ifdef ESP_PLATFORM
    if (result || aster_idf_stop_is_requested())
        aster_idf_begin_launch(NULL);
#endif
    return result;
}
