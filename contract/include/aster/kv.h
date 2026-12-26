/* SPDX-License-Identifier: MIT */
#ifndef ASTER_SDK_KV_H
#define ASTER_SDK_KV_H

#include "services.h"

/* Per-app key/value store (small persistent config blobs). */
ASTER_API(8, 12, 4, int32_t, aster_kv_set,
	  (const char *key, uint32_t key_len, const void *val, uint32_t val_len), (key, key_len, val, val_len));
/* Returns value length on success; writes min(len, buffer) bytes. */
ASTER_API(8, 13, 4, int32_t, aster_kv_get,
	  (const char *key, uint32_t key_len, void *dst, uint32_t dst_max), (key, key_len, dst, dst_max));
ASTER_API(8, 14, 2, int32_t, aster_kv_delete, (const char *key, uint32_t key_len), (key, key_len));

#endif /* ASTER_SDK_KV_H */
