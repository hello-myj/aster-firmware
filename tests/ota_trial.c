/* SPDX-License-Identifier: MIT */
#include "aster_update.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>

typedef int esp_partition_t;
typedef int esp_err_t;
typedef int psa_key_id_t;
typedef int esp_ota_img_states_t;
typedef void (*esp_timer_handle_t)(void *);
typedef struct {
    esp_timer_handle_t callback;
    const char *name;
} esp_timer_create_args_t;

enum { ESP_OK, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID };
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(tag, ...) ((void)snprintf(NULL, 0, __VA_ARGS__))
static const char *esp_err_to_name(int error) { assert(error == -1); return "failure"; }

static atomic_bool ready;
static esp_timer_handle_t trial_timer;
static int64_t trial_deadline, now, stop_delay;
static int state, slot, other, confirmations, rollbacks, resets;
static bool wrong_slot, trusted = true, expired, fail_commit;
static int64_t esp_timer_get_time(void) { return now; }

static const esp_partition_t *esp_ota_get_running_partition(void) { return &slot; }
static const esp_partition_t *esp_ota_get_boot_partition(void) { return wrong_slot ? &other : &slot; }
static int esp_ota_get_state_partition(const esp_partition_t *p, int *out)
{
    assert(p == &slot);
    *out = state;
    return ESP_OK;
}

static int esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    *out = args->callback;
    return ESP_OK;
}
static int esp_timer_start_once(esp_timer_handle_t timer, uint64_t us)
{
    assert(timer && us == 60000000);
    return ESP_OK;
}
static int esp_timer_stop(esp_timer_handle_t timer)
{
    assert(timer);
    now += stop_delay;
    return expired;
}
static void esp_timer_delete(esp_timer_handle_t timer) { assert(timer); }
static void esp_restart(void) { resets++; }
static bool import_key(psa_key_id_t *key) { *key = 1; return trusted; }
static void psa_destroy_key(psa_key_id_t key) { assert(key == 1); }
static int esp_ota_mark_app_valid_cancel_rollback(void) { confirmations++; return fail_commit; }
static int esp_ota_mark_app_invalid_rollback_and_reboot(void) { rollbacks++; return -1; }

/* TRIAL */

int main(void)
{
    state = ESP_OTA_IMG_VALID;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(ready && !trial_timer && !confirmations && !resets);
    ready = false;
    state = ESP_OTA_IMG_PENDING_VERIFY;
    wrong_slot = true;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(!ready && !trial_timer && !confirmations && !resets);
    wrong_slot = false;
    aster_idf_update_boot_begin();
    assert(trial_timer);
    trial_timer(NULL);
    assert(resets == 1 && !confirmations);
    expired = true;
    aster_idf_update_boot_check(true);
    assert(!ready && !confirmations && rollbacks == 1 && resets == 2);
    expired = false;
    trusted = false;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(!ready && !confirmations && rollbacks == 2);
    trusted = true;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(false);
    assert(!ready && !confirmations && rollbacks == 3);
    fail_commit = true;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(!ready && confirmations == 1 && rollbacks == 4);
    fail_commit = false;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(ready && !trial_timer && confirmations == 2 && rollbacks == 4);
    /* A starved timer task can leave the timer stoppable at the deadline. */
    ready = false;
    now = 70000000;
    stop_delay = 60000000;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(!ready && confirmations == 2 && rollbacks == 5);
    stop_delay = 60000001;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(!ready && confirmations == 2 && rollbacks == 6);
    stop_delay = 59999999;
    aster_idf_update_boot_begin();
    aster_idf_update_boot_check(true);
    assert(ready && confirmations == 3 && rollbacks == 6);
    return 0;
}
