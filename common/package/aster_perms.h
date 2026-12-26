/* SPDX-License-Identifier: MIT
 * Shared package and runtime permission bits. SDK metadata is generated
 * from these definitions. Reject unknown or repeated names on install.
 */
#ifndef ASTER_PERMS_H
#define ASTER_PERMS_H

#include <stdint.h>
#include <string.h>

#define ASTER_PERM_FS      (1u << 0)
#define ASTER_PERM_KV      (1u << 1)
#define ASTER_PERM_APPMGR  (1u << 2)
#define ASTER_PERM_SD      (1u << 3) /* /sd → /SD: (no ABI bump) */
#define ASTER_PERM_WIFI    (1u << 4)
#define ASTER_PERM_NET     (1u << 5)
#define ASTER_PERM_CLI     (1u << 6)
#define ASTER_PERM_PCM     (1u << 7)
#define ASTER_PERM_MIC     (1u << 8)
#define ASTER_PERM_CAMERA  (1u << 9)
#define ASTER_PERM_IPC     (1u << 10)
#define ASTER_PERM_IME     (1u << 11)

/* Map a permission token to its bit (0 if unknown). */
static inline uint32_t aster_perm_bit(const char *name)
{
	if (!strcmp(name, "fs")) {
		return ASTER_PERM_FS;
	}
	if (!strcmp(name, "kv")) {
		return ASTER_PERM_KV;
	}
	if (!strcmp(name, "appmgr")) {
		return ASTER_PERM_APPMGR;
	}
	if (!strcmp(name, "sd")) {
		return ASTER_PERM_SD;
	}
	if (!strcmp(name, "wifi")) {
		return ASTER_PERM_WIFI;
	}
	if (!strcmp(name, "net")) return ASTER_PERM_NET;
	if (!strcmp(name, "cli")) return ASTER_PERM_CLI;
	if (!strcmp(name, "pcm")) return ASTER_PERM_PCM;
	if (!strcmp(name, "mic")) return ASTER_PERM_MIC;
	if (!strcmp(name, "camera")) return ASTER_PERM_CAMERA;
	if (!strcmp(name, "ipc")) return ASTER_PERM_IPC;
	if (!strcmp(name, "ime")) return ASTER_PERM_IME;
	return 0;
}

/* Pack a permissions[] array into a mask. */
static inline uint32_t aster_perm_mask(const char arr[][24], uint32_t n)
{
	uint32_t m = 0;
	for (uint32_t i = 0; i < n; i++) {
		m |= aster_perm_bit(arr[i]);
	}
	return m;
}

#endif /* ASTER_PERMS_H */
