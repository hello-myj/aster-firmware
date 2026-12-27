/* SPDX-License-Identifier: MIT
 * Firmware settings retain their legacy flat names. Guest storage uses
 * the application's private directory and never falls back to those names.
 */
#ifndef ASTER_KV_H
#define ASTER_KV_H

#include <stddef.h>
#include <stdint.h>

int aster_kv_set(const char *id, const char *key, const void *val, size_t len);
int aster_kv_get(const char *id, const char *key, void *dst, size_t max, size_t *out_len);
int aster_kv_delete(const char *id, const char *key);

#define ASTER_APP_KV_KEY_MAX 48
#define ASTER_APP_KV_VALUE_MAX 65536
int aster_app_kv_set(const char *id, const char *key, const void *val, size_t len);
int aster_app_kv_get(const char *id, const char *key, void *dst, size_t max, size_t *out_len);
int aster_app_kv_delete(const char *id, const char *key);

#endif
