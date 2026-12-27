/* SPDX-License-Identifier: MIT */
#include "aster_idf_apps.h"
#include "aster_idf_runtime.h"
#include "aster_idf_ui.h"
#if CONFIG_ASTER_AUDIO && !defined(ASTER_IDF_HOST_TEST)
#include "aster_idf_audio.h"
#endif
#include "aster_app_mgr.h"
#include "aster_storage.h"
#include "aster_pkg.h"
#include "aster_setup.h"
#include "aster_device.h"
#include "aster_power.h"
#include "aster_os.h"
#include "aster_deploy.h"
#include "aster_port_check.h"
#include "launcher.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#if CONFIG_ASTER_TOUCH_INJECTION
#include "graphics.h"
#endif
static QueueHandle_t queue;
static SemaphoreHandle_t state_lock;
static bool busy;

static void watchdog(void *unused)
{
    (void)unused;
    for (;;) {
        aster_idf_check_watchdog();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

typedef struct {
    aster_launch_transfer_t request;
    bool diagnostic;
} job_t;

static void worker(void *registry_ready)
{
    /* FAT directory traversal and manifest parsing share the VM worker stack.
     * Complete the scan before the launcher or console can look up an APP. */
    if (aster_storage_mounted())
        aster_app_mgr_init();
    xSemaphoreGive((SemaphoreHandle_t)registry_ready);
    job_t job;
    int ui = aster_idf_ui_init(aster_idf_apps_launch);
    if (ui)
        ESP_LOGW("aster_apps", "Desktop unavailable: %d", ui);
    for (;;) {
        aster_power_poll();
#if CONFIG_ASTER_AUDIO && !defined(ASTER_IDF_HOST_TEST)
        aster_idf_audio_reap();
#endif
        if (xQueueReceive(queue, &job, pdMS_TO_TICKS(aster_launcher_idle_wait_ms())) != pdTRUE) {
            aster_idf_ui_idle();
            continue;
        }
        aster_idf_ui_before_app();
        int result = ASTER_ENOENT;
        if (job.diagnostic) {
            FILE *aot = fopen("/SD/app.aot", "rb");
            if (aot) {
                fclose(aot);
                result = aster_idf_run_queued_diagnostic("/SD/app.aot");
            }
#ifndef ASTER_REQUIRE_AOT
            if (!aot || (result == ASTER_EABI && !aster_idf_stop_is_requested()))
                result = aster_idf_run_queued_diagnostic("/SD/app.wasm");
#else
            if (!aot)
                ESP_LOGE("aster_apps", "AOT diagnostic required: /SD/app.aot");
#endif
        } else {
            aster_app_mgr_files_lock();
            aster_app_rec_t rec;
            char path[256], dir[192];
            bool have = aster_app_mgr_find_snapshot(job.request.id, &rec);
            if (have)
                result = job.request.generation && job.request.generation != rec.generation
                             ? ASTER_ESTATE : aster_app_mgr_check_launch(&rec);
            if (!result && aster_storage_app_code_dir(dir, sizeof(dir), job.request.id) == 0 &&
                snprintf(path, sizeof(path), "%s/%s", dir, rec.has_aot ? "app.aot" : "app.wasm") <
                    (int)sizeof(path)) {
                /* Reserve the record before dropping files_lock; installation
                 * and uninstall cannot mutate this code generation while live. */
                aster_app_mgr_set_state(job.request.id, ASTER_APP_STATE_RUNNING, 0);
                aster_app_mgr_note_start(job.request.id, esp_timer_get_time() / 1000);
                aster_app_mgr_files_unlock();
                /* Map the service's Zephyr-style volume path to IDF VFS. */
                char actual[256];
                snprintf(actual, sizeof(actual), "/SD%s", path + 4);
                result = aster_idf_run_installed(actual, &job.request, rec.perm_mask);
#ifndef ASTER_REQUIRE_AOT
                if (rec.has_aot && result == ASTER_EABI && !aster_idf_stop_is_requested()) {
                    /* AOT failure before guest entry (including SRAM pressure)
                     * can fall back; never rerun an app after a guest failure. */
                    snprintf(actual, sizeof(actual), "/SD%s/app.wasm", dir + 4);
                    ESP_LOGW("aster_apps", "AOT unavailable for %s; retry portable WASM", job.request.id);
                    result = aster_idf_run_installed(actual, &job.request, rec.perm_mask);
                }
#else
                if (result == ASTER_EABI)
                    ESP_LOGE("aster_apps", "AOT required for %s; WASM fallback disabled", job.request.id);
#endif
                aster_app_mgr_set_state(
                    job.request.id, result ? ASTER_APP_STATE_CRASHED : ASTER_APP_STATE_STOPPED, result);
            } else {
                if (!result)
                    result = ASTER_ENOENT;
                aster_app_mgr_files_unlock();
            }
        }
        ESP_LOGI("aster_apps", "APP %s finished, result=%d", job.diagnostic ? "diagnostic" : job.request.id,
                 result);
        bool installed = aster_app_mgr_finish_install_progress(
            job.request.id, !result && !aster_idf_stop_is_requested(), aster_idf_ui_install_progress, NULL);
        aster_idf_ui_install_end();
        aster_idf_ui_after_app(job.diagnostic || aster_power_pending() ? ASTER_OK : result);
        if (installed && !aster_power_pending() && !result && !aster_idf_stop_is_requested()) {
            memset(&job.request.message, 0, sizeof(job.request.message));
            job.request.generation = 0;
            if (xQueueSend(queue, &job, 0) == pdTRUE)
                continue;
        }
        if (!aster_power_pending() && !result && !aster_idf_stop_is_requested() &&
            aster_idf_take_handoff(&job.request)) {
            /* Retain the single-worker reservation until the successor starts. */
            job.diagnostic = false;
            /* A stop request during handoff applies to the successor too.
             * Only an idle-to-busy launch may clear the cancellation flag. */
            if (xQueueSend(queue, &job, 0) == pdTRUE)
                continue;
        }
        aster_idf_begin_launch(NULL);
        memset(&job, 0, sizeof(job));
        xSemaphoreTake(state_lock, portMAX_DELAY);
        busy = false;
        xSemaphoreGive(state_lock);
    }
}

static int launch(const char *id, bool diagnostic)
{
    if (!queue || !state_lock)
        return ASTER_ESTATE;
    if (!diagnostic && (!id || !*id || strlen(id) >= 64))
        return ASTER_EINVAL;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (busy || aster_power_pending()) {
        xSemaphoreGive(state_lock);
        return ASTER_EBUSY;
    }
    if (!diagnostic) {
        aster_app_rec_t record;
        int err = aster_app_mgr_find_snapshot(id, &record) ? aster_app_mgr_check_launch(&record)
                                                           : ASTER_ENOENT;
        if (err) {
            xSemaphoreGive(state_lock);
            return err;
        }
    }
    job_t job = {.diagnostic = diagnostic};
    if (id)
        strcpy(job.request.id, id);
    aster_idf_clear_stop();
    busy = true;
    bool sent = xQueueSend(queue, &job, 0) == pdTRUE;
    if (!sent)
        busy = false;
    xSemaphoreGive(state_lock);
    return sent ? 0 : ASTER_EBUSY;
}

int aster_idf_apps_launch(const char *id)
{
    return launch(id, false);
}

int aster_idf_apps_start(void)
{
    if (queue)
        return 0;
    int deploy_error = aster_deploy_init();
    if (deploy_error)
        return deploy_error;
    state_lock = xSemaphoreCreateMutex();
    queue = xQueueCreate(1, sizeof(job_t));
    if (!state_lock || !queue) {
        if (queue)
            vQueueDelete(queue);
        if (state_lock)
            vSemaphoreDelete(state_lock);
        queue = NULL;
        state_lock = NULL;
        return ASTER_ENOMEM;
    }
    TaskHandle_t monitor = NULL;
    if (xTaskCreate(watchdog, "aster_vm_guard", 3072, NULL, 5, &monitor) != pdPASS) {
        vQueueDelete(queue);
        vSemaphoreDelete(state_lock);
        queue = NULL;
        state_lock = NULL;
        return ASTER_ENOMEM;
    }
    StaticSemaphore_t startup_event;
    SemaphoreHandle_t ready = xSemaphoreCreateBinaryStatic(&startup_event);
#if CONFIG_ASTER_P4_DUAL_CORE_RENDER
    if (xTaskCreatePinnedToCore(worker, "aster_vm", 24576, ready, 4, NULL, 1) != pdPASS) {
#else
    if (xTaskCreate(worker, "aster_vm", 24576, ready, 4, NULL) != pdPASS) {
#endif
        vTaskDelete(monitor);
        vQueueDelete(queue);
        vSemaphoreDelete(state_lock);
        queue = NULL;
        state_lock = NULL;
        return ASTER_ENOMEM;
    }
    xSemaphoreTake(ready, portMAX_DELAY);
    vSemaphoreDelete(ready);
#if CONFIG_ASTER_P4_AUTORUN_DIAGNOSTIC
    FILE *file = fopen("/SD/app.aot", "rb");
#ifndef ASTER_REQUIRE_AOT
    if (!file)
        file = fopen("/SD/app.wasm", "rb");
#endif
    if (file) {
        fclose(file);
        return launch(NULL, true);
    }
#endif
    return 0;
}

int aster_idf_apps_command(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "power")) {
        if (!strcmp(argv[2], "status")) {
            printf("POWER pending=%d result=%d active=%u closing=%d\n", aster_power_pending(),
                   aster_power_last_result(), aster_power_activity_count(),
                   aster_power_activity_closing());
            return 0;
        }
        aster_power_request_t request = {.size = sizeof(request),
                                         .version = ASTER_POWER_API_VERSION};
        if (!strcmp(argv[2], "restart") && argc == 3)
            request.mode = ASTER_POWER_RESTART;
        else if (!strcmp(argv[2], "off") && argc == 3)
            request.mode = ASTER_POWER_SHUTDOWN;
        else if (!strcmp(argv[2], "usb") && argc == 3)
            request.mode = ASTER_POWER_USB_STORAGE;
        else if (!strcmp(argv[2], "sleep") && (argc == 3 || argc == 4)) {
            aster_power_caps_t caps;
            if (aster_power_caps(&caps))
                return ASTER_ENOTSUP;
            request.mode = ASTER_POWER_LIGHT_SLEEP;
            if (argc == 4) {
                char *end;
                unsigned long seconds = strtoul(argv[3], &end, 10);
                if (*end || seconds < 1 || seconds > 3600)
                    return ASTER_EINVAL;
                request.wake_sources = ASTER_WAKE_TIMER;
                request.timer_ms = seconds * 1000;
            } else
                request.wake_sources = caps.light_wake & (ASTER_WAKE_TOUCH | ASTER_WAKE_KEY);
        } else
            return ASTER_EINVAL;
        int result = aster_power_schedule(&request);
        printf("POWER queued mode=%u result=%d\n", (unsigned)request.mode, result);
        return result;
    }
    if (argc == 3 && !strcmp(argv[1], "port") && !strcmp(argv[2], "selftest")) {
        if (aster_idf_is_running())
            return ASTER_EBUSY;
        aster_port_check_t result;
        int error = aster_port_check(&result);
        printf("PORT device=%s os=%s passed=0x%lx stage=%s error=%d\n", aster_device_ops()->name,
               aster_os_ops()->name, (unsigned long)result.passed, result.stage, error);
        return error;
    }
    if (argc >= 2 && !strcmp(argv[1], "sd")) {
        if (argc == 4 && !strcmp(argv[2], "format") && !strcmp(argv[3], "--confirm")) {
            if (!state_lock)
                return ASTER_ESTATE;
            xSemaphoreTake(state_lock, portMAX_DELAY);
            int rc = busy || aster_power_pending() ? ASTER_EBUSY : aster_setup_request_format();
            if (!rc)
                busy = true; /* Reserve the UI/VM owner until the reset. */
            xSemaphoreGive(state_lock);
            if (!rc)
                puts("SD format queued: all card contents will be erased; device will reboot.");
            return rc;
        }
        puts("Erase the mounted SD card: aster sd format --confirm (stop all APPs first)");
        return ASTER_EINVAL;
    }
    if (argc >= 3 && (!strcmp(argv[1], "sys") || !strcmp(argv[1], "ui"))) {
        if (argc == 3 && !strcmp(argv[2], "setup-status")) {
            aster_setup_snapshot s;
            aster_setup_get(&s);
            printf("SETUP phase=%u error=%d hotspot=%u ssid=%s bytes=%llu/%llu\n",
                   (unsigned)s.state.phase, s.state.error, s.hotspot, s.ssid,
                   (unsigned long long)s.state.bytes, (unsigned long long)s.state.total);
            return 0;
        }
        if (argc == 3 && !strcmp(argv[2], "setup"))
            return aster_setup_repair();
        if (argc == 4 && !strcmp(argv[2], "setup-source"))
            return aster_setup_repair_source(argv[3]);
        if (!strcmp(argv[1], "ui"))
            return aster_idf_ui_command(argc, argv);
    }
    if (argc < 3 || strcmp(argv[1], "app"))
        return ASTER_EINVAL;
#if CONFIG_ASTER_BOARD_OSPTEK_P4
    if (!strcmp(argv[2], "permissions") || !strcmp(argv[2], "revoke") || !strcmp(argv[2], "grant"))
        return aster_idf_permissions_command(argc - 2, argv + 2);
#endif
#if CONFIG_ASTER_TOUCH_INJECTION
    if (!strcmp(argv[2], "touch"))
        return aster_idf_touch_command(argc - 3, argv + 3);
#endif
    if (argc == 3 && !strcmp(argv[2], "diagnostic"))
        return launch(NULL, true);
    if (!strcmp(argv[2], "list") && argc == 3) {
        aster_app_rec_t rec;
        for (int i = 0; aster_app_mgr_snapshot(i, &rec); i++)
            printf("%s | %s | state=%u | %s\n", rec.id, rec.name, (unsigned)rec.state, rec.version);
        return 0;
    }
    if (!strcmp(argv[2], "stop") && argc == 3) {
        if (!state_lock)
            return ASTER_ESTATE;
        xSemaphoreTake(state_lock, portMAX_DELAY);
        aster_idf_request_stop();
        xSemaphoreGive(state_lock);
        return 0;
    }
    if (argc == 3 && (!strcmp(argv[2], "pause") || !strcmp(argv[2], "resume")))
        return aster_idf_request_pause(!strcmp(argv[2], "pause"));
    if (!strcmp(argv[2], "uninstall")) {
        if (argc != 4 && !(argc == 5 && !strcmp(argv[4], "--purge-data")))
            return ASTER_EINVAL;
        return aster_app_mgr_uninstall_ex(argv[3], argc == 5, 0);
    }
    if (argc != 4)
        return ASTER_EINVAL;
    if (!strcmp(argv[2], "clear-data")) {
        int result = aster_app_mgr_clear_data(argv[3], 0);
        if (!result)
            puts("private data cleared, app kept");
        return result;
    }
    if (!strcmp(argv[2], "info")) {
        aster_app_rec_t rec;
        if (!aster_app_mgr_find_snapshot(argv[3], &rec))
            return ASTER_ENOENT;
        /* Listing an installed package does not establish that it can run. */
        int check = aster_app_mgr_check_launch(&rec);
        printf("APP info id=%s version=%s slot=%d abi_compatible=%u aot=%u state=%u "
               "permissions=0x%x launch_check=%d\n",
               rec.id, rec.version, rec.code_slot, (unsigned)rec.abi_compatible,
               (unsigned)rec.has_aot, (unsigned)rec.state, (unsigned)rec.perm_mask, check);
        return 0;
    }
    if (!strcmp(argv[2], "run") || !strcmp(argv[2], "start")) {
        int result = aster_idf_apps_launch(argv[3]);
        if (!result)
            printf("started %s\n", argv[3]);
        return result;
    }
#ifdef ASTER_SERIAL_REUSE
    if (!strcmp(argv[2], "reuse")) {
        const char *digest = argv[3];
        if (strlen(digest) != 64 || strspn(digest, "0123456789abcdef") != 64)
            return ASTER_EINVAL;
        uint64_t missing;
        int result = aster_app_mgr_install_reuse(digest, &missing);
        if (missing)
            printf("reuse %.24s need %016llx\n", digest, (unsigned long long)missing);
        else if (result)
            printf("reuse %.24s failed %d\n", digest, result);
        else
            printf("reuse %.24s ok\ninstalled OK\n", digest);
        return result;
    }
#endif
    if (!strcmp(argv[2], "install")) {
        int result = aster_app_mgr_install_serial(argv[3]);
        if (result)
            printf("install failed: %d\n", result);
        else
            puts("installed OK");
        return result;
    }
    return ASTER_EINVAL;
}

bool aster_idf_apps_busy(void)
{
    if (!state_lock)
        return true;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    bool result = busy;
    xSemaphoreGive(state_lock);
    return result;
}
