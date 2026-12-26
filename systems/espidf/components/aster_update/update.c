/* SPDX-License-Identifier: MIT */
#include "sdkconfig.h"
#if CONFIG_ASTER_SYSTEM_OTA
#include "aster_idf_update.h"
#include "aster_update.h"
#include "aster_power.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "psa/crypto.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const aster_update_descriptor_t aster_update_descriptor
    __attribute__((section(".rodata_custom_desc"), used)) = {
        "ASTOTA1", CONFIG_ASTER_OTA_VERSION, CONFIG_ASTER_BOARD_ID, CONFIG_ASTER_OTA_PUBKEY};

_Static_assert(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) +
               sizeof(esp_app_desc_t) == ASTER_UPDATE_DESCRIPTOR_OFFSET, "IDF image layout");
_Static_assert(sizeof(CONFIG_ASTER_BOARD_ID) <= 32, "Board ID too long");
_Static_assert(sizeof(CONFIG_ASTER_OTA_PUBKEY) <= 132, "System public key too long");

static const char *TAG = "aster_ota";
static esp_timer_handle_t trial_timer;
static int64_t trial_deadline;
static aster_idf_update_guard_t guard;
static atomic_bool ready;
static atomic_flag installing = ATOMIC_FLAG_INIT;

typedef struct {
    FILE *file;
    esp_http_client_handle_t client;
    int64_t deadline;
    bool cancelled;
    int64_t http_left;
    const esp_partition_t *slot;
    esp_ota_handle_t handle;
    psa_key_id_t key;
} session_t;

/* Cooperative cancellation. A blocking IDF call cannot be interrupted here.
 * Recheck after it returns and immediately before each new mutation. */
static bool active(session_t *s)
{
    if (s->cancelled || guard.apps_busy() || aster_power_pending() ||
        aster_power_activity_closing() || esp_timer_get_time() >= s->deadline)
        s->cancelled = true;
    return !s->cancelled;
}

static bool import_key(psa_key_id_t *key)
{
    const char *hex = aster_update_descriptor.public_key;
    if (strlen(hex) != 130 || strncmp(hex, "04", 2) || psa_crypto_init() != PSA_SUCCESS)
        return false;
    uint8_t encoded[65] = {0};
    for (unsigned i = 0; i < 130; i++) {
        static const char digits[] = "0123456789abcdef";
        const char *digit = strchr(digits, hex[i]);
        if (!digit)
            return false;
        encoded[i / 2] = (encoded[i / 2] << 4) | (digit - digits);
    }
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_VERIFY_MESSAGE);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256);
    psa_status_t result = psa_import_key(&attributes, encoded, sizeof(encoded), key);
    psa_reset_key_attributes(&attributes);
    return result == PSA_SUCCESS;
}

static bool verify(void *ctx, const uint8_t *manifest, const uint8_t *signature)
{
    session_t *s = ctx;
    return psa_verify_message(s->key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), manifest,
                               ASTER_UPDATE_MANIFEST, signature,
                               ASTER_UPDATE_SIGNATURE) == PSA_SUCCESS;
}

static bool open_source(session_t *s, bool fetch)
{
    if (!active(s))
        return false;
    if (!fetch) {
        s->file = fopen("/SD/aster-update.aota", "rb");
        return active(s) && s->file != NULL;
    }
#if defined(CONFIG_ASTER_OTA_URL) && !CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY
    const char *url = CONFIG_ASTER_OTA_URL;
    if (strncmp(url, "https://", 8) || !url[8] || strchr(url, '@'))
        return false;
    esp_http_client_config_t config = {.url = url,
                                       .transport_type = HTTP_TRANSPORT_OVER_SSL,
                                       .crt_bundle_attach = esp_crt_bundle_attach,
                                       .disable_auto_redirect = true,
                                       .timeout_ms = 10000};
    s->client = esp_http_client_init(&config);
    if (!s->client || !active(s) || esp_http_client_open(s->client, 0) != ESP_OK || !active(s))
        return false;
    s->http_left = esp_http_client_fetch_headers(s->client);
    return active(s) && esp_http_client_get_status_code(s->client) == 200 &&
           !esp_http_client_is_chunked_response(s->client) && s->http_left > 0 &&
           s->http_left <= s->slot->size + ASTER_UPDATE_MANIFEST + ASTER_UPDATE_SIGNATURE;
#else
    return false;
#endif
}

static int read_source(void *ctx, uint8_t *dst, size_t length)
{
    session_t *s = ctx;
    if (!active(s))
        return -1;
    int got;
    if (s->file) {
        got = (int)fread(dst, 1, length, s->file);
    } else {
        if (s->http_left < (int64_t)length)
            return -1;
        got = esp_http_client_read(s->client, (char *)dst, length);
        if (got > 0)
            s->http_left -= got;
    }
    return active(s) ? got : -1;
}

static bool finish_source(void *ctx)
{
    session_t *s = ctx;
    if (!active(s))
        return false;
    bool complete = s->file ? fgetc(s->file) == EOF && feof(s->file) && !ferror(s->file)
                            : !s->http_left && esp_http_client_is_complete_data_received(s->client);
    return active(s) && complete;
}

static bool begin(void *ctx, uint32_t size)
{
    session_t *s = ctx;
    if (!active(s) || (s->client && s->http_left != size - ASTER_UPDATE_PREFIX))
        return false;
    if (esp_ota_begin(s->slot, size, &s->handle) == ESP_OK && active(s))
        return true;
    if (s->handle)
        esp_ota_abort(s->handle);
    return false;
}

static bool write_at(void *ctx, uint32_t offset, const uint8_t *data, size_t length)
{
    session_t *s = ctx;
    return active(s) && esp_ota_write_with_offset(s->handle, data, length, offset) == ESP_OK &&
           active(s);
}

static bool hash_partition(session_t *s, const esp_partition_t *part, const uint8_t *prefix,
                           uint32_t size, uint8_t digest[32], uint8_t *scratch)
{
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    size_t bytes = 0;
    bool ok = false;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS)
        goto done;
    if (prefix && psa_hash_update(&op, prefix, ASTER_UPDATE_PREFIX) != PSA_SUCCESS)
        goto done;
    for (uint32_t offset = prefix ? ASTER_UPDATE_PREFIX : 0; offset < size;) {
        size_t n = size - offset;
        if (n > ASTER_UPDATE_CHUNK)
            n = ASTER_UPDATE_CHUNK;
        if (!active(s) || esp_partition_read(part, offset, scratch, n) != ESP_OK || !active(s) ||
            psa_hash_update(&op, scratch, n) != PSA_SUCCESS)
            goto done;
        offset += n;
    }
    ok = psa_hash_finish(&op, digest, 32, &bytes) == PSA_SUCCESS && bytes == 32;
done:
    psa_hash_abort(&op);
    return active(s) && ok;
}

static bool verify_staged(void *ctx, const uint8_t *prefix, uint32_t size,
                          const uint8_t *digest, uint8_t *scratch)
{
    session_t *s = ctx;
    uint8_t actual[32];
    return hash_partition(s, s->slot, prefix, size, actual, scratch) && !memcmp(digest, actual, 32);
}

static void abort_write(void *ctx)
{
    esp_ota_abort(((session_t *)ctx)->handle);
}

static bool validate(void *ctx, uint32_t size)
{
    session_t *s = ctx;
    const esp_partition_pos_t pos = {.offset = s->slot->address, .size = size};
    esp_image_metadata_t meta;
    if (!active(s)) {
        abort_write(s);
        return false;
    }
    return esp_ota_end(s->handle) == ESP_OK && active(s) &&
           esp_image_get_metadata(&pos, &meta) == ESP_OK && active(s) && meta.image_len == size;
}

static bool select_slot(void *ctx)
{
    session_t *s = ctx;
    return active(s) && esp_ota_set_boot_partition(s->slot) == ESP_OK;
}

static bool identify(session_t *s, aster_update_target_t *target, uint8_t *scratch)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *data = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    esp_ota_img_states_t state;
    s->slot = esp_ota_get_next_update_partition(NULL);
    if (!running || !boot || !s->slot || !data || data->size != 0x2000 ||
        esp_ota_get_app_partition_count() != 2 || boot->address != running->address ||
        s->slot->address == running->address ||
        esp_ota_get_state_partition(running, &state) != ESP_OK || state != ESP_OTA_IMG_VALID)
        return false;
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    if (chip.model != CHIP_ESP32P4)
        return false;
    *target = (aster_update_target_t){
        .identity = &aster_update_descriptor,
        .running = running->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0,
        .boot = boot->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0,
        .next = s->slot->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0,
        .valid = true,
        .capacity = s->slot->size,
        .secure_version = esp_app_get_description()->secure_version,
        .chip_id = ESP_CHIP_ID_ESP32P4,
        .revision = chip.revision,
    };
    /* Do not erase the other slot if the fallback image has deteriorated. */
    esp_image_metadata_t metadata;
    const esp_partition_pos_t current = {.offset = running->address, .size = running->size};
    if (!active(s) || esp_image_verify(ESP_IMAGE_VERIFY, &current, &metadata) != ESP_OK || !active(s) ||
        !metadata.image.hash_appended)
        return false;
    /* IDF can skip checking the bootloader's appended hash. Hash the actual
     * bytes and compare with the release authority's approved bootloader. */
    if (esp_image_verify_bootloader_data(&metadata) != ESP_OK || !metadata.image_len ||
        metadata.start_addr != CONFIG_BOOTLOADER_OFFSET_IN_FLASH ||
        metadata.image_len > CONFIG_PARTITION_TABLE_OFFSET - CONFIG_BOOTLOADER_OFFSET_IN_FLASH)
        return false;
    const esp_partition_t loader = {.flash_chip = running->flash_chip,
                                    .address = metadata.start_addr,
                                    .size = metadata.image_len,
                                    .encrypted = running->encrypted};
    return hash_partition(s, &loader, NULL, loader.size, target->bootloader_digest, scratch);
}

static aster_update_result_t install(bool fetch)
{
    static const aster_update_ops_t ops = {
        read_source, finish_source, verify, begin, write_at, verify_staged,
        abort_write, validate, select_slot};
    session_t s = {.deadline = esp_timer_get_time() + 300000000LL};
    aster_update_target_t target;
    aster_update_result_t result = ASTER_UPDATE_STATE;
    /* Formatting sets busy when queued and takes this same lock before
     * touching the volume. Recheck after waiting and retain it through close. */
    if (!active(&s))
        return result;
    guard.files_lock();
    uint8_t *scratch = malloc(ASTER_UPDATE_CHUNK);
    if (active(&s) && scratch && import_key(&s.key)) {
        if (identify(&s, &target, scratch)) {
            result = open_source(&s, fetch) ? aster_update_receive(&target, &ops, &s, scratch)
                                             : ASTER_UPDATE_INPUT;
        }
        psa_destroy_key(s.key);
    }
    free(scratch);
    if (s.file)
        fclose(s.file);
    if (s.client)
        esp_http_client_cleanup(s.client);
    guard.files_unlock();
    return s.cancelled ? ASTER_UPDATE_CANCELLED : result;
}

static int command(int argc, char **argv)
{
    if (argc != 2)
        return 1;
    if (!strcmp(argv[1], "status")) {
        const esp_partition_t *running = esp_ota_get_running_partition();
        const esp_partition_t *boot = esp_ota_get_boot_partition();
        esp_ota_img_states_t state;
        const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();
        printf("OTA board=%s version=%d running=%s boot=%s state=%d ready=%d invalid=%s\n",
               CONFIG_ASTER_BOARD_ID, CONFIG_ASTER_OTA_VERSION,
               running ? running->label : "?", boot ? boot->label : "?",
               esp_ota_get_state_partition(running, &state) == ESP_OK ? (int)state : -1,
               atomic_load(&ready) && boot == running, invalid ? invalid->label : "none");
        return 0;
    }
    bool fetch = !strcmp(argv[1], "fetch");
    if ((!fetch && strcmp(argv[1], "install")) || !atomic_load(&ready) ||
        atomic_flag_test_and_set(&installing))
        return 1;
    aster_update_result_t result = ASTER_UPDATE_STATE;
    if (!aster_power_activity_begin()) {
        result = install(fetch);
        aster_power_activity_end();
    }
    atomic_flag_clear(&installing);
    printf("OTA result=%d%s\n", result, result == ASTER_UPDATE_OK ? " restart required" : "");
    return result == ASTER_UPDATE_OK ? 0 : 1;
}

int aster_idf_update_register(const aster_idf_update_guard_t *callbacks)
{
    if (!callbacks || !callbacks->apps_busy || !callbacks->files_lock || !callbacks->files_unlock)
        return ESP_ERR_INVALID_ARG;
    guard = *callbacks;
    const esp_console_cmd_t cmd = {
        .command = "aster-ota", .help = "Signed system update: status|install|fetch", .func = command};
    return esp_console_cmd_register(&cmd);
}

static bool confirm(void)
{
    /* The timer task may be late even when stopping the timer succeeds. */
    return esp_timer_get_time() < trial_deadline &&
           esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}

static void rollback(void)
{
    ESP_LOGE(TAG, "Trial boot failed, requesting rollback");
    esp_err_t error = esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "Rollback returned %s, resetting pending image", esp_err_to_name(error));
    esp_restart();
}

static void trial_timeout(void *arg)
{
    (void)arg;
    /* Leave PENDING_VERIFY untouched. The bootloader owns crash recovery. */
    esp_restart();
}

void aster_idf_update_boot_begin(void)
{
    int64_t started = esp_timer_get_time();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (!running || running != esp_ota_get_boot_partition() ||
        esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY)
        return;
    const esp_timer_create_args_t timer = {.callback = trial_timeout, .name = "ota_trial"};
    trial_deadline = started + 60000000LL;
    if (esp_timer_create(&timer, &trial_timer) != ESP_OK) {
        rollback();
        return;
    }
    int64_t remaining = trial_deadline - esp_timer_get_time();
    if (remaining <= 0 || esp_timer_start_once(trial_timer, remaining) != ESP_OK)
        rollback();
}

void aster_idf_update_boot_check(bool healthy)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (!running || running != esp_ota_get_boot_partition() ||
        esp_ota_get_state_partition(running, &state) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot establish running OTA state, updates disabled");
        return;
    }
    psa_key_id_t key;
    bool trusted = import_key(&key);
    if (trusted)
        psa_destroy_key(key);
    if (state == ESP_OTA_IMG_PENDING_VERIFY) {
        bool in_time = trial_timer && esp_timer_stop(trial_timer) == ESP_OK;
        if (!aster_update_trial(healthy && trusted && in_time, confirm, rollback))
            return;
        esp_timer_delete(trial_timer);
        trial_timer = NULL;
        ESP_LOGI(TAG, "Trial boot confirmed");
    } else if (state != ESP_OTA_IMG_VALID) {
        ESP_LOGE(TAG, "Unexpected boot state %d, updates disabled", state);
        return;
    }
    atomic_store(&ready, trusted && healthy);
}
#endif
