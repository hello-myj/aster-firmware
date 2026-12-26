/* SPDX-License-Identifier: MIT */
#ifndef ASTER_SYSTEM_H
#define ASTER_SYSTEM_H

#include "services.h"

#define ASTER_ABI_MAJOR 5
#define ASTER_ABI_MINOR 0
#define ASTER_ABI_PATCH 0

/* Packed into one u32: 0x00MMmmPP */
#define ASTER_ABI_VERSION \
	(((uint32_t)ASTER_ABI_MAJOR << 16) | ((uint32_t)ASTER_ABI_MINOR << 8) | (uint32_t)ASTER_ABI_PATCH)

/* Feature bits (design doc sec.8): query via aster_system_has_feature() */
#define ASTER_FEATURE_DISPLAY      0u
#define ASTER_FEATURE_TOUCH        1u
#define ASTER_FEATURE_MOUSE        2u
#define ASTER_FEATURE_KEYBOARD     3u
#define ASTER_FEATURE_CAMERA       4u
#define ASTER_FEATURE_AUDIO_INPUT  5u
#define ASTER_FEATURE_AUDIO_OUTPUT 6u
#define ASTER_FEATURE_WIFI         7u
#define ASTER_FEATURE_BLUETOOTH    8u
#define ASTER_FEATURE_ACCELEROMETER 9u
#define ASTER_FEATURE_GYROSCOPE    10u
#define ASTER_FEATURE_FILESYSTEM   11u
#define ASTER_FEATURE_RTC          12u
#define ASTER_FEATURE_PSRAM        13u
#define ASTER_FEATURE_FRAMEBUFFER  14u
#define ASTER_FEATURE_NETWORK      15u
#define ASTER_FEATURE_HTTP         16u
#define ASTER_FEATURE_TLS          17u
#define ASTER_FEATURE_MQTT         19u
#define ASTER_FEATURE_AUDIO_STREAM 18u
#define ASTER_FEATURE_WEBSOCKET    20u
#define ASTER_FEATURE_AUDIO_EFFECTS 21u
#define ASTER_FEATURE_AUDIO_EFFECTS_MEMORY 22u
#define ASTER_FEATURE_MEDIA_PLAYER 23u
#define ASTER_FEATURE_GRAPHICS_ACCEL 24u
#define ASTER_FEATURE_CLI          25u

/* CPU arch ids */
#define ASTER_ARCH_XTENSA 1u
#define ASTER_ARCH_ARM    2u
#define ASTER_ARCH_RISCV  3u
#define ASTER_ARCH_X86    4u

typedef struct {
	uint32_t size;    /* set to sizeof(aster_system_info_t) by caller */
	uint32_t version; /* set to 1 by caller */

	uint32_t abi_version; /* ASTER_ABI_VERSION packed */

	char     platform[16]; /* "zephyr", "windows", ... */
	char     board[40];    /* vendor.soc.board style id (board profile) */
	char     soc[24];      /* SoC name as reported by the board profile */

	uint32_t cpu_arch;
	uint32_t cpu_freq_hz;
	uint32_t cpu_count;

	uint32_t ram_internal; /* bytes */
	uint32_t ram_external; /* bytes (PSRAM), 0 if none */
	uint32_t flash_size;   /* bytes */

	uint64_t feature_flags; /* bit = 1<<ASTER_FEATURE_x */
} aster_system_info_t;

ASTER_API(3, 4, 1, int32_t, aster_system_has_feature, (uint32_t feature_bit), (feature_bit));
ASTER_API(3, 2, 0, uint32_t, aster_system_get_abi_version, (void), ());
ASTER_API(3, 3, 2, int32_t, aster_system_get_info,
	  (aster_system_info_t *info, uint32_t size), (info, size));

#endif /* ASTER_SYSTEM_H */
