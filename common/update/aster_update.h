/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* AOTA v1. All integers on disk are little endian. */
#define ASTER_UPDATE_MANIFEST 120u
#define ASTER_UPDATE_SIGNATURE 64u
#define ASTER_UPDATE_PREFIX 512u
#define ASTER_UPDATE_DESCRIPTOR_OFFSET 288u
#define ASTER_UPDATE_CHUNK 4096u

typedef struct {
    char magic[8];
    uint32_t version;
    char board[32];
    char public_key[132];
} aster_update_descriptor_t;

typedef enum {
    ASTER_UPDATE_OK,
    ASTER_UPDATE_STATE,
    ASTER_UPDATE_INPUT,
    ASTER_UPDATE_SIGNATURE_ERROR,
    ASTER_UPDATE_TARGET,
    ASTER_UPDATE_VERSION,
    ASTER_UPDATE_SIZE,
    ASTER_UPDATE_FLASH,
    ASTER_UPDATE_DIGEST,
    ASTER_UPDATE_IMAGE,
    ASTER_UPDATE_SELECT,
    ASTER_UPDATE_CANCELLED,
} aster_update_result_t;

typedef struct {
    const aster_update_descriptor_t *identity;
    uint8_t running, boot, next; /* OTA slot numbers, 0 or 1 */
    bool valid;
    uint32_t capacity, secure_version;
    uint16_t chip_id, revision;
    uint8_t bootloader_digest[32];
} aster_update_target_t;

/* Private native adapter. read() can return short reads. finish() must verify
 * exact EOF. validate() consumes the write handle even on failure. */
typedef struct {
    int (*read)(void *ctx, uint8_t *dst, size_t length);
    bool (*finish)(void *ctx);
    bool (*verify)(void *ctx, const uint8_t *manifest, const uint8_t *signature);
    bool (*begin)(void *ctx, uint32_t size);
    bool (*write)(void *ctx, uint32_t offset, const uint8_t *data, size_t length);
    bool (*verify_staged)(void *ctx, const uint8_t *prefix, uint32_t size,
                          const uint8_t *digest, uint8_t *scratch);
    void (*abort)(void *ctx);
    bool (*validate)(void *ctx, uint32_t size);
    bool (*select)(void *ctx);
} aster_update_ops_t;

aster_update_result_t aster_update_receive(const aster_update_target_t *target,
                                         const aster_update_ops_t *ops, void *ctx,
                                         uint8_t scratch[ASTER_UPDATE_CHUNK]);

/* Called only for PENDING_VERIFY. Confirmation failure also requires rollback. */
bool aster_update_trial(bool healthy, bool (*confirm)(void), void (*rollback)(void));
