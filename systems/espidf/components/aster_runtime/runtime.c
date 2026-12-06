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
#include "aux_stack.h"
#include "graphics.h"
#include "timers.h"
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

static atomic_bool stop_requested;
static atomic_bool pause_requested;
static atomic_int stop_reason;
static atomic_uint callback_deadline;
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
    atomic_store(&stop_reason, 0);
    atomic_store(&pause_requested, false);
    atomic_store(&stop_requested, false);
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

void aster_idf_check_watchdog(void)
{
    instance_lock();
    uint32_t deadline = atomic_load(&callback_deadline);
    if (active_instance && deadline &&
        (int32_t)((uint32_t)(esp_timer_get_time() / 1000) - deadline) >= 0) {
        atomic_store(&stop_reason, ASTER_ETIMEDOUT);
        atomic_store(&stop_requested, true);
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
        aster_idf_audio_cancel_record(true);
#endif
        wasm_runtime_terminate(active_instance);
    }
    instance_unlock();
}

bool aster_idf_image_progress(void *context)
{
    uint32_t *previous_ms = context;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t elapsed = now - *previous_ms;
    *previous_ms = now;
    instance_lock();
    uint32_t deadline = atomic_load(&callback_deadline);
    bool allowed = deadline && (int32_t)(deadline - now) > 0 &&
                   !atomic_load(&stop_requested) && elapsed <= image_work_left;
    if (allowed) {
        image_work_left -= elapsed;
        deadline += elapsed;
        atomic_store(&callback_deadline, deadline ? deadline : 1);
    }
    instance_unlock();
    return allowed;
}

void aster_idf_request_stop(void)
{
    atomic_store(&stop_requested, true);
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
    aster_idf_audio_cancel_record(true);
#endif
    instance_lock();
    if (active_instance)
        wasm_runtime_terminate(active_instance);
    instance_unlock();
}

static uint32_t fps = 60;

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

static int32_t display_count(wasm_exec_env_t env)
{
    (void)env;
    return aster_idf_display_count();
}

static void app_exit(wasm_exec_env_t env, int32_t code)
{
    (void)env;
    exited = 1;
    exit_code = code;
}

static int32_t set_framerate(wasm_exec_env_t env, uint32_t rate)
{
    (void)env;
    if (rate == 0 || rate > 120)
        return ASTER_EINVAL;
    fps = rate;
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

static NativeSymbol symbols[] = {
    {"aster_gfx_accel_get_info", (void *)n_gfx_accel_info, "(ii)i", NULL},
    {"aster_gfx_accel_render", (void *)n_gfx_accel_render, "(ii)i", NULL},
    {"aster_gfx_accel_render_batch", (void *)n_gfx_accel_render_batch, "(ii)i", NULL},
    {"aster_cli_exec", (void *)n_cli_exec, "(iiii)i", NULL},
    {"aster_system_get_abi_version", (void *)abi_version, "()i", NULL},
    {"aster_system_get_info", (void *)system_info, "(ii)i", NULL},
    {"aster_system_has_feature", (void *)has_feature, "(i)i", NULL},
    {"aster_log", (void *)app_log, "(iii)", NULL},
    {"aster_time_now_ms", (void *)now_ms, "()i", NULL},
    {"aster_app_exit", (void *)app_exit, "(i)", NULL},
    {"aster_app_set_framerate", (void *)set_framerate, "(i)i", NULL},
    {"aster_display_count", (void *)display_count, "()i", NULL},
};

static int call(wasm_module_inst_t instance, wasm_exec_env_t env, const char *name, uint32_t count,
                uint32_t *args)
{
    wasm_function_inst_t function = wasm_runtime_lookup_function(instance, name);
    if (!function) {
        fprintf(stderr, "missing lifecycle export: %s\n", name);
        return 0;
    }
#ifndef CONFIG_ASTER_APP_WATCHDOG_MS
#define CONFIG_ASTER_APP_WATCHDOG_MS 2000
#endif
    uint32_t deadline = (uint32_t)(esp_timer_get_time() / 1000) + CONFIG_ASTER_APP_WATCHDOG_MS;
    image_work_left = IMAGE_WORK_BUDGET_MS;
    atomic_store(&callback_deadline, deadline ? deadline : 1);
    bool success = wasm_runtime_call_wasm(env, function, count, args);
    atomic_store(&callback_deadline, 0);
    if (!success) {
        fprintf(stderr, "%s: %s\n", name, wasm_runtime_get_exception(instance));
        return 0;
    }
    return 1;
}

static int run_wasm(const char *path, const char *id, uint32_t perms, unsigned frame_limit)
{
#ifndef ESP_PLATFORM
    (void)id;
    (void)perms;
#endif
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
    if (!atomic_load(&stop_requested))
        aster_idf_audio_cancel_record(false);
#endif
    exited = 0;
    exit_code = 0;
    fps = 60;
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
        for (const char *p = manifest.id; *p; p++)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.')) {
                free(bytes);
                return 2;
            }
        if (manifest.id[0] == '.' || strstr(manifest.id, "..")) {
            free(bytes);
            return 2;
        }
        snprintf(identity, sizeof(identity), "%s", manifest.id);
        perms = aster_perm_mask(manifest.permissions, manifest.permissions_n);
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
#ifdef ESP_PLATFORM
    aster_idf_files_context(identity, perms);
    extern void aster_idf_reset_handoff(void);
    aster_idf_reset_handoff();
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
    uint32_t extra_count;
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
    if (bench_rows) {
        NativeSymbol *private_imports = aster_bench_rows_symbols(&extra_count);
        if (!wasm_runtime_register_natives("env", private_imports, extra_count)) {
            wasm_runtime_destroy();
            free(bytes);
            return 2;
        }
    }
#endif
    NativeSymbol *extra = aster_idf_graphics_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
#ifdef ESP_PLATFORM
    extra = aster_idf_file_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_app_symbols(uint32_t *);
    extra = aster_idf_app_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_image_symbols(uint32_t *);
    extra = aster_idf_image_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
#ifndef ASTER_IDF_HOST_TEST
    extern NativeSymbol *aster_idf_wifi_symbols(uint32_t *);
    extra = aster_idf_wifi_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_network_symbols(uint32_t *);
    extra = aster_idf_network_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_audio_symbols(uint32_t *);
    extra = aster_idf_audio_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
#endif
#endif
    extra = aster_idf_timer_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_clock_symbols(uint32_t *);
    extra = aster_idf_clock_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
    extern NativeSymbol *aster_idf_device_symbols(uint32_t *);
    extra = aster_idf_device_symbols(&extra_count);
    if (!wasm_runtime_register_natives("env", extra, extra_count)) {
        wasm_runtime_destroy();
        free(bytes);
        return 2;
    }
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
    wasm_module_inst_t instance = NULL;
    wasm_exec_env_t env = NULL;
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
        /* Legacy shared AOT reserves its effective maximum in one operation.
         * Private memory reserves only its initial pages and checks at growth. */
        uint32_t ceiling = shared ? budget : requested_maximum;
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
    printf("runtime: %s ready: %s\n", aot_image ? "AOT" : "WASM", path);
    result = 1; /* Guest entry below: failures must not restart through fallback. */
    instance_lock();
    active_instance = instance;
    instance_unlock();
    if (atomic_load(&stop_requested))
        goto cleanup;
    uint32_t args[1] = {0};
    if (!call(instance, env, "aster_app_init", 0, args))
        goto cleanup;
    if (args[0] != ASTER_OK) {
        fprintf(stderr, "aster_app_init rejected launch: %d\n", (int)(int32_t)args[0]);
        result = exited ? exit_code : 1;
        goto cleanup;
    }
    if (!call(instance, env, "aster_app_start", 0, args))
        goto cleanup;
    void *native = NULL;
    uint32_t event_offset =
        (uint32_t)wasm_runtime_module_malloc(instance, sizeof(aster_event_t), &native);
    if (!event_offset)
        goto cleanup;
    bool paused = false;
    int64_t next_frame_us = esp_timer_get_time();
    uint32_t paced_fps = fps, frame_fraction = 0;
    for (unsigned frame = 0;
         (!frame_limit || frame < frame_limit) && !exited && !atomic_load(&stop_requested);) {
        bool want_pause = atomic_load(&pause_requested);
        if (want_pause != paused) {
            const char *callback = want_pause ? "aster_app_pause" : "aster_app_resume";
            if (wasm_runtime_lookup_function(instance, callback) &&
                !call(instance, env, callback, 0, args))
                goto cleanup;
            paused = want_pause;
            aster_idf_graphics_abort_frame();
            aster_idf_graphics_reset_touch();
#ifdef ESP_PLATFORM
            if (id)
                aster_app_mgr_set_state(
                    id, paused ? ASTER_APP_STATE_PAUSED : ASTER_APP_STATE_RUNNING, 0);
#endif
        }
        if (paused) {
            aster_event_t input;
            if (aster_idf_touch_event(&input) && ui_hooks.touch)
                ui_hooks.touch(&input);
            if (ui_hooks.tick)
                ui_hooks.tick();
            vTaskDelay(pdMS_TO_TICKS(10));
            next_frame_us = esp_timer_get_time();
            frame_fraction = 0;
            continue;
        }
        aster_event_t *event = wasm_runtime_addr_app_to_native(instance, event_offset);
        memset(event, 0, sizeof(*event));
        event->size = sizeof(*event);
        event->version = 1;
        for (unsigned input_count = 0; input_count < ASTER_IDF_MAX_TOUCH; input_count++) {
            if (!aster_idf_touch_event(event))
                break;
            event->timestamp_ms = (uint64_t)esp_timer_get_time() / 1000;
            args[0] = event_offset;
            bool consumed = ui_hooks.touch && ui_hooks.touch(event);
            if (!consumed)
                aster_idf_map_touch(event);
            if (!consumed && !call(instance, env, "aster_app_event", 1, args))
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
        aster_event_t timer_event;
        for (unsigned due = 0; due < 8 && !exited; due++) {
            if (!aster_idf_next_timer(&timer_event))
                break;
            event = wasm_runtime_addr_app_to_native(instance, event_offset);
            memcpy(event, &timer_event, sizeof(timer_event));
            args[0] = event_offset;
            if (!call(instance, env, "aster_app_event", 1, args))
                goto cleanup;
        }
        if (exited)
            break;
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
        extern bool aster_idf_network_event(aster_event_t *);
        for (unsigned due = 0; due < 8 && !exited; due++) {
            aster_event_t next;
            if (!aster_idf_network_event(&next))
                break;
            event = wasm_runtime_addr_app_to_native(instance, event_offset);
            memcpy(event, &next, sizeof(next));
            args[0] = event_offset;
            if (!call(instance, env, "aster_app_event", 1, args))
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
        event->timestamp_ms = (uint64_t)esp_timer_get_time() / 1000;
        event->u.frame.frame = frame;
#if ASTER_APP_EXTENSION_PORT
        raster_batch_frame = false;
#endif
        args[0] = event_offset;
        if (!call(instance, env, "aster_app_event", 1, args))
            goto cleanup;
        frame++;
        /* Pace the entire frame, including guest drawing and DMA submission.
         * Sleeping a full period AFTER drawing caps a 10 ms scene at ~38 FPS
         * despite its requested 60. Carry the fractional microseconds rather
         * than truncating 60 Hz to 16 ms, and drop debt after an overrun. */
        int64_t now = esp_timer_get_time();
        if (paced_fps != fps) {
            paced_fps = fps;
            next_frame_us = now;
            frame_fraction = 0;
        }
        next_frame_us += 1000000 / paced_fps;
        frame_fraction += 1000000 % paced_fps;
        if (frame_fraction >= paced_fps) {
            next_frame_us++;
            frame_fraction -= paced_fps;
        }
        int64_t remaining = next_frame_us - now;
        if (remaining <= 0) {
            next_frame_us = now;
            frame_fraction = 0;
        }
        TickType_t ticks = remaining > 0 ? pdMS_TO_TICKS((uint32_t)(remaining / 1000)) : 0;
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
        vTaskDelay(ticks ? ticks : 1);
    }
    wasm_runtime_module_free(instance, event_offset);
    if (!call(instance, env, "aster_app_stop", 0, args))
        goto cleanup;
    if (!call(instance, env, "aster_app_destroy", 0, args))
        goto cleanup;
    result = exited ? exit_code : atomic_load(&stop_requested) ? 0 : 124;
cleanup:
#if CONFIG_ASTER_P4_BENCHMARK_ROWS
    if (bench_rows)
        aster_bench_rows_cleanup();
#endif
    aster_idf_timers_cleanup();
    instance_lock();
    active_instance = NULL;
    instance_unlock();
    if (atomic_load(&stop_requested))
        result = atomic_load(&stop_reason);
#ifdef ESP_PLATFORM
#ifndef ASTER_IDF_HOST_TEST
    extern void aster_idf_network_cleanup(void);
    aster_device_raster_release();
    aster_idf_network_cleanup();
    extern void aster_idf_audio_cleanup(void);
    aster_idf_audio_cleanup();
#endif
    aster_idf_files_cleanup();
#endif
    if (instance)
        aster_idf_graphics_cleanup(instance);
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

int aster_idf_run_installed(const char *path, const char *id, uint32_t permissions)
{
    return run_wasm(path, id, permissions, 0);
}
