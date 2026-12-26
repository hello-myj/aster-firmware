/* SPDX-License-Identifier: MIT */
/* I/O boundary tests only. The signed receiver is exercised separately with
 * live cryptography callbacks by test_ota.py. No hardware or socket is used. */
#include "aster_update.h"
#include "aster_idf_update.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t address, size; } esp_partition_t;
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
typedef struct { uint32_t image_len; } esp_image_metadata_t;
typedef int esp_ota_handle_t;
typedef int psa_key_id_t;
typedef void *esp_http_client_handle_t;
enum { ESP_OK, SIZE = 1024, BODY = SIZE - ASTER_UPDATE_PREFIX };
enum stage { NORMAL, WAIT_LOCK, OPEN, ERASE, FINAL_READ, BODY_WRITE, LAST_BYTE,
             BEFORE_HEADER, HEADER_WRITE, IMAGE_CHECK, METADATA, BEFORE_SELECT };
enum reason { TIMEOUT, CLOSING, PENDING, FORMAT };
static enum stage stage;
static enum reason reason;
static bool locked, opened, busy, closing, pending, slot_selected;
static int64_t now;
static int writes, locks, closes, aborts;
static const esp_partition_t slot = {0x620000, 0x600000};

static void block(enum stage point)
{
    assert(locked);
    if (stage == point) {
        if (reason == TIMEOUT)
            now += 300000000LL;
        else if (reason == CLOSING)
            closing = true;
        else if (reason == PENDING)
            pending = true;
        else
            busy = true;
    }
}

static int64_t esp_timer_get_time(void) { return now; }
static bool aster_power_activity_closing(void) { return closing; }
static bool aster_power_pending(void) { return pending; }
static bool apps_busy(void) { return busy; }
static void lock(void) { assert(!locked); locked = true; locks++; block(WAIT_LOCK); }
static void unlock(void) { assert(locked && !opened); locked = false; }
static aster_idf_update_guard_t guard = {apps_busy, lock, unlock};

/* SESSION */

static FILE *open_card(const char *path, const char *mode)
{
    assert(!strcmp(path, "/SD/aster-update.aota") && !strcmp(mode, "rb"));
    assert(locked && !opened);
    opened = true;
    block(OPEN);
    return stdin; /* Sentinel only. Stubbed I/O below never reads it. */
}
static int close_card(FILE *file)
{
    assert(file == stdin && opened && locked);
    opened = false;
    closes++;
    return 0;
}
static int read_data(void *handle, void *dst, size_t n)
{
    assert(handle && opened && locked && n == BODY);
    memset(dst, 0, n);
    block(FINAL_READ);
    return (int)n;
}
static int eof_check(void *file) { assert(file && opened); block(LAST_BYTE); return EOF; }
#define fopen open_card
#define fclose close_card
#define fread(dst, size, count, file) read_data(file, dst, (size) * (count))
#define fgetc eof_check
#define feof(file) 1
#define ferror(file) 0
#define esp_http_client_read read_data
#define esp_http_client_is_complete_data_received(client) (eof_check(client) == EOF)
#define esp_http_client_cleanup(client) close_card(client)
static int esp_ota_begin(const esp_partition_t *part, uint32_t n, esp_ota_handle_t *out)
{
    assert(part == &slot && n == SIZE);
    *out = 3;
    block(ERASE);
    return ESP_OK;
}
static void esp_ota_abort(int handle) { assert(handle == 3); aborts++; }
static int esp_ota_write_with_offset(int handle, const void *data, size_t n, uint32_t offset)
{
    assert(handle == 3 && data && n == BODY);
    assert(offset == (writes ? 0 : ASTER_UPDATE_PREFIX));
    writes++;
    block(offset ? BODY_WRITE : HEADER_WRITE);
    return ESP_OK;
}
static int esp_ota_end(int handle) { assert(handle == 3); block(IMAGE_CHECK); return ESP_OK; }
static int esp_image_get_metadata(const esp_partition_pos_t *pos, esp_image_metadata_t *out)
{
    assert(pos->offset == slot.address && pos->size == SIZE);
    out->image_len = SIZE;
    block(METADATA);
    return ESP_OK;
}
static int esp_ota_set_boot_partition(const esp_partition_t *part)
{
    assert(part == &slot && locked);
    slot_selected = true;
    return ESP_OK;
}

/* SOURCE */
/* FLASH */

static bool identify(session_t *s, aster_update_target_t *target, uint8_t *scratch)
{
    assert(target && scratch && locked);
    s->slot = &slot;
    return true;
}
static bool import_key(psa_key_id_t *key) { *key = 7; return true; }
static void psa_destroy_key(psa_key_id_t key) { assert(key == 7); }

/* Probe only the adapter's blocking I/O. No synthetic image is authorized. */
static aster_update_result_t probe(const aster_update_target_t *target,
                                  const aster_update_ops_t *ops, void *ctx, uint8_t *buf)
{
    assert(target && opened && locked);
    if (!ops->begin(ctx, SIZE))
        return ASTER_UPDATE_FLASH;
    if (ops->read(ctx, buf, BODY) != BODY ||
        !ops->write(ctx, ASTER_UPDATE_PREFIX, buf, BODY) || !ops->finish(ctx))
        goto abort;
    block(BEFORE_HEADER);
    if (!ops->write(ctx, 0, buf, ASTER_UPDATE_PREFIX))
        goto abort;
    if (!ops->validate(ctx, SIZE))
        return ASTER_UPDATE_IMAGE;
    block(BEFORE_SELECT);
    return ops->select(ctx) ? ASTER_UPDATE_OK : ASTER_UPDATE_SELECT;
abort:
    ops->abort(ctx);
    return ASTER_UPDATE_INPUT;
}
#define aster_update_receive probe
#define verify NULL
#define verify_staged NULL
/* INSTALL */

int main(void)
{
    busy = true;
    assert(install(false) == ASTER_UPDATE_STATE && !locks && !opened);
    for (reason = TIMEOUT; reason <= FORMAT; reason++) {
        for (stage = NORMAL; stage <= BEFORE_SELECT; stage++) {
            busy = closing = pending = slot_selected = false;
            locks = closes = aborts = writes = 0;
            now = 123456789000LL;
            int rc = install(false);
            assert(!locked && !opened && locks == 1);
            assert(closes == (stage != WAIT_LOCK));
            assert(slot_selected == (stage == NORMAL));
            assert(rc == (stage == NORMAL ? ASTER_UPDATE_OK : ASTER_UPDATE_CANCELLED));
            assert(aborts == (stage >= ERASE && stage <= HEADER_WRITE));
            assert(writes == (stage == NORMAL || stage >= HEADER_WRITE ? 2 :
                              stage >= BODY_WRITE ? 1 : 0));
        }
        /* Exercise the HTTP read boundary without connecting a client. */
        busy = closing = pending = false;
        stage = FINAL_READ;
        lock();
        opened = true;
        uint8_t buf[BODY];
        session_t http = {.client = stdin, .http_left = BODY, .deadline = now + 300000000LL};
        assert(read_source(&http, buf, BODY) < 0 && http.cancelled);
        opened = false;
        unlock();
    }
    return 0;
}
