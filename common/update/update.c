/* SPDX-License-Identifier: MIT */
#include "aster_update.h"
#include <string.h>

_Static_assert(sizeof(aster_update_descriptor_t) == 176, "AOTA descriptor layout");

static uint16_t get16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static bool read_exact(const aster_update_ops_t *ops, void *ctx, uint8_t *dst, size_t n)
{
    while (n) {
        int got = ops->read(ctx, dst, n);
        if (got <= 0 || (size_t)got > n)
            return false;
        dst += got;
        n -= got;
    }
    return true;
}

static bool matches_image(const uint8_t *image, const uint8_t *manifest,
                          const aster_update_target_t *target)
{
    const uint8_t *desc = image + ASTER_UPDATE_DESCRIPTOR_OFFSET;
    /* ESP image header, first segment, esp_app_desc_t and Aster descriptor. */
    return image[0] == 0xe9 && image[1] && image[1] <= 16 && image[23] == 1 &&
           get16(image + 12) == get16(manifest + 16) &&
           get16(image + 15) == get16(manifest + 18) &&
           get16(image + 17) == get16(manifest + 20) &&
           get32(image + 28) % 4 == 0 && get32(image + 28) >= 256 + sizeof(aster_update_descriptor_t) &&
           get32(image + 28) <= get32(manifest + 8) - 32 &&
           get32(image + 32) == 0xabcd5432 && get32(image + 36) >= target->secure_version &&
           !memcmp(desc, "ASTOTA1", 8) && get32(desc + 8) == get32(manifest + 12) &&
           !memcmp(desc + 12, target->identity->board, 32) &&
           !memcmp(desc + 44, target->identity->public_key, 132);
}

aster_update_result_t aster_update_receive(const aster_update_target_t *target,
                                         const aster_update_ops_t *ops, void *ctx,
                                         uint8_t scratch[ASTER_UPDATE_CHUNK])
{
    if (!target || !target->identity || !ops || !scratch || !target->valid ||
        target->running > 1 || target->boot != target->running ||
        target->next != 1 - target->running || !target->identity->version ||
        !target->identity->public_key[0])
        return ASTER_UPDATE_STATE;

    uint8_t header[ASTER_UPDATE_MANIFEST + ASTER_UPDATE_SIGNATURE];
    if (!read_exact(ops, ctx, header, sizeof(header)))
        return ASTER_UPDATE_INPUT;
    if (!ops->verify(ctx, header, header + ASTER_UPDATE_MANIFEST))
        return ASTER_UPDATE_SIGNATURE_ERROR;
    if (memcmp(header, "ASTOTA1", 8) || get16(header + 22) ||
        get16(header + 16) != target->chip_id ||
        get16(header + 18) > target->revision || get16(header + 20) < target->revision ||
        memcmp(header + 24, target->identity->board, 32) ||
        memcmp(header + 56, target->bootloader_digest, 32))
        return ASTER_UPDATE_TARGET;
    uint32_t version = get32(header + 12);
    if (version <= target->identity->version || version > INT32_MAX)
        return ASTER_UPDATE_VERSION;
    uint32_t size = get32(header + 8);
    if (size < ASTER_UPDATE_PREFIX || size > target->capacity || size % 16)
        return ASTER_UPDATE_SIZE;

    uint8_t prefix[ASTER_UPDATE_PREFIX];
    if (!read_exact(ops, ctx, prefix, sizeof(prefix)))
        return ASTER_UPDATE_INPUT;
    if (!matches_image(prefix, header, target))
        return ASTER_UPDATE_IMAGE;
    if (!ops->begin(ctx, size))
        return ASTER_UPDATE_FLASH;

    /* Leave the ESP magic erased until the complete read-back is authenticated.
     * A truncated or corrupt stream must not leave a bootable image. */
    aster_update_result_t result = ASTER_UPDATE_INPUT;
    for (uint32_t offset = sizeof(prefix); offset < size;) {
        size_t n = size - offset;
        if (n > ASTER_UPDATE_CHUNK)
            n = ASTER_UPDATE_CHUNK;
        if (!read_exact(ops, ctx, scratch, n))
            goto abort;
        if (!ops->write(ctx, offset, scratch, n)) {
            result = ASTER_UPDATE_FLASH;
            goto abort;
        }
        offset += n;
    }
    if (!ops->finish(ctx))
        goto abort;
    if (!ops->verify_staged(ctx, prefix, size, header + 88, scratch)) {
        result = ASTER_UPDATE_DIGEST;
        goto abort;
    }
    if (!ops->write(ctx, 0, prefix, sizeof(prefix))) {
        result = ASTER_UPDATE_FLASH;
        goto abort;
    }
    if (!ops->validate(ctx, size))
        return ASTER_UPDATE_IMAGE;
    return ops->select(ctx) ? ASTER_UPDATE_OK : ASTER_UPDATE_SELECT;
abort:
    ops->abort(ctx);
    return result;
}

bool aster_update_trial(bool healthy, bool (*confirm)(void), void (*rollback)(void))
{
    if (healthy && confirm())
        return true;
    rollback();
    return false;
}
