/* SPDX-License-Identifier: MIT */
#include "aster_touch_cal.h"
#include "aster_os.h"
#include "aster_services.h"
#include <aster/error.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define CAL_SCHEMA 0x54430101u
#define CAL_KV_ID "aster.touch"
typedef struct {
    uint32_t schema, serial, enabled;
    aster_cal_profile_t profile;
    uint32_t checksum;
} Record;

static aster_cal_profile_t current;
static aster_os_mutex_t gate;
static atomic_bool active, sampling;
static bool loaded;
static int slot = -1;
static uint32_t serial;
static char board_key[44];

static uint32_t checksum(const Record *record)
{
    uint32_t hash = 2166136261u;
    const uint8_t *data = (const void *)record;
    for (size_t i = 0; i < offsetof(Record, checksum); ++i)
        hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

static bool key(char out[48], unsigned index)
{
    if (!board_key[0])
        return false;
    int n = snprintf(out, 48, "%s-%u", board_key, index);
    return n > 0 && n < 48;
}

static bool read_record(unsigned index, Record *record)
{
    char name[48];
    size_t length = 0;
    return key(name, index) &&
           !aster_service_kv_get(CAL_KV_ID, name, record, sizeof(*record), &length) &&
           length == sizeof(*record) && record->schema == CAL_SCHEMA && record->enabled <= 1 &&
           record->checksum == checksum(record) &&
           (!record->enabled || aster_cal_valid(&record->profile));
}

void aster_touch_cal_load(void)
{
    if (loaded)
        return;
    aster_system_info_t info = {0};
    if (aster_service_system_info(&info))
        return;
    const char *end = memchr(info.board, '\0', sizeof(info.board));
    if (!end || end == info.board || (size_t)(end - info.board) >= sizeof(board_key) ||
        aster_os_mutex_create(&gate))
        return;
    memcpy(board_key, info.board, (size_t)(end - info.board) + 1);
    loaded = true;
    Record record;
    bool enabled = false;
    for (unsigned i = 0; i < 2; ++i) {
        if (read_record(i, &record) &&
            (slot < 0 || (int32_t)(record.serial - serial) > 0)) {
            current = record.profile;
            serial = record.serial;
            slot = (int)i;
            enabled = record.enabled;
        }
    }
    atomic_store(&active, enabled);
}

static int commit(const aster_cal_profile_t *profile)
{
    if (!loaded)
        return ASTER_EIO;
    if (profile && !aster_cal_valid(profile))
        return ASTER_EINVAL;
    Record record = {0};
    record.schema = CAL_SCHEMA;
    record.serial = serial + 1;
    record.enabled = profile != NULL;
    if (profile)
        record.profile = *profile;
    record.checksum = checksum(&record);
    const unsigned next = slot == 0 ? 1 : 0;
    char name[48];
    if (!key(name, next) || aster_service_kv_set(CAL_KV_ID, name, &record, sizeof(record)))
        return ASTER_EIO;
    Record check;
    if (!read_record(next, &check) || memcmp(&record, &check, sizeof(record)))
        return ASTER_EIO;
    if (aster_os_mutex_lock(&gate, ASTER_OS_WAIT_FOREVER))
        return ASTER_EIO;
    current = record.profile;
    serial = record.serial;
    slot = (int)next;
    atomic_store(&active, record.enabled);
    aster_os_mutex_unlock(&gate);
    return 0;
}

int aster_touch_cal_save(const aster_cal_profile_t *profile)
{
    return profile ? commit(profile) : ASTER_EINVAL;
}

int aster_touch_cal_reset(void)
{
    return commit(NULL);
}

bool aster_touch_cal_enabled(void)
{
    return atomic_load(&active);
}

bool aster_touch_cal_current(aster_cal_profile_t *profile)
{
    if (!aster_touch_cal_enabled() || aster_os_mutex_lock(&gate, ASTER_OS_WAIT_FOREVER))
        return false;
    const bool enabled = aster_touch_cal_enabled();
    if (enabled)
        *profile = current;
    aster_os_mutex_unlock(&gate);
    return enabled;
}

void aster_touch_cal_sampling(bool enabled)
{
    atomic_store(&sampling, enabled);
}

bool aster_touch_cal_active(void)
{
    return atomic_load(&active) && !atomic_load(&sampling);
}

void aster_touch_cal_map(uint32_t width, uint32_t height, uint32_t *x, uint32_t *y, bool inverse)
{
    if (*x >= width || *y >= height || !aster_touch_cal_active() ||
        aster_os_mutex_lock(&gate, ASTER_OS_WAIT_FOREVER))
        return;
    if (width == current.width && height == current.height && aster_touch_cal_active()) {
        const aster_cal_point_t input = {*x, *y};
        const aster_cal_point_t point = inverse ? aster_cal_invert(&current, input) :
                                                 aster_cal_apply(&current, input);
        *x = point.x;
        *y = point.y;
    }
    aster_os_mutex_unlock(&gate);
}
