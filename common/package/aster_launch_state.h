/* SPDX-License-Identifier: MIT
 * Single-foreground delivery. The scheduler carries a copy across teardown.
 * All data is inline; no guest pointers, handles or borrowed registry entries.
 */
#pragma once
#include <aster/launch.h>
#include "aster_perms.h"
#include <stdbool.h>

typedef struct {
    char id[64];
    uint32_t generation; /* Reject a new registration of the same app ID. */
    aster_launch_t message;
} aster_launch_transfer_t;

typedef struct {
    aster_launch_transfer_t transfer;
    bool consumed, pending, installed;
} aster_launch_state_t;

static inline uint32_t aster_launch_permissions(uint32_t kind)
{
    switch (kind) {
    case ASTER_LAUNCH_FILE: return ASTER_PERM_FS | ASTER_PERM_SD;
    case ASTER_LAUNCH_MESSAGE: return ASTER_PERM_IPC;
    case ASTER_LAUNCH_IME_REQUEST:
    case ASTER_LAUNCH_IME_RESULT: return ASTER_PERM_IME;
    default: return ASTER_PERM_APPMGR;
    }
}
