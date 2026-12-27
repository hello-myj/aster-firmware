/* SPDX-License-Identifier: MIT */
#include "aster_kv.h"
#include "aster_identity.h"
#include "aster_storage.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(aster_kv, LOG_LEVEL_INF);

#define KV_KEY_MAX 48

static int kv_path(char *out, size_t n, const char *id, const char *key)
{
	if (strlen(key) > KV_KEY_MAX) {
		return -1;
	}
	/* sanitize: no path separators */
	for (const char *p = key; *p; p++) {
		if (*p == '/' || *p == ':' || *p == '\\') {
			return -1;
		}
	}
	int w = snprintf(out, n, "%s/%s.%s", ASTER_KV_DIR, id, key);
	return (w < 0 || (size_t)w >= n) ? -1 : 0;
}

int aster_kv_set(const char *id, const char *key, const void *val, size_t len)
{
	char path[160];
	if (kv_path(path, sizeof(path), id, key)) {
		return -EINVAL;
	}
	struct fs_file_t f;
	fs_file_t_init(&f);
	int err = fs_open(&f, path, FS_O_WRITE | FS_O_CREATE | FS_O_TRUNC);
	if (err) {
		return err;
	}
	err = aster_fs_write_safe(&f, val, len);
	fs_close(&f);
	return err < 0 ? err : (size_t)err == len ? 0 : -EIO;
}

int aster_kv_get(const char *id, const char *key, void *dst, size_t max, size_t *out_len)
{
	char path[160];
	if (kv_path(path, sizeof(path), id, key)) {
		return -ENOENT;
	}
	/* a missing key is normal (first read); fs_open would log it at <err> */
	struct fs_dirent stat;
	if (fs_stat(path, &stat) != 0) {
		return -ENOENT;
	}
	struct fs_file_t f;
	fs_file_t_init(&f);
	int err = fs_open(&f, path, FS_O_READ);
	if (err) {
		return err;
	}
	err = aster_fs_read_safe(&f, dst, max);
	fs_close(&f);
	if (err < 0) {
		return err;
	}
	if (out_len) {
		*out_len = stat.size;
	}
	return 0;
}

int aster_kv_delete(const char *id, const char *key)
{
	char path[160];
	if (kv_path(path, sizeof(path), id, key)) {
		return -EINVAL;
	}
	int err = fs_unlink(path);
	return (err == -ENOENT) ? 0 : err;
}

/* FAT folds case and recognizes short aliases. A 63-byte ASCII ID requires
 * at most 16 hex digits for its uppercase mask. Include that mask in the
 * filename so two IDs differing only in case cannot read one another's KV.
 * Keys are encoded byte-for-byte, including punctuation and case. */
#define APP_KV_DIR_SIZE (sizeof(ASTER_APPS_DIR "//kv") + 63)
#define APP_KV_PATH_SIZE (APP_KV_DIR_SIZE + 3 + 16 + 2 * ASTER_APP_KV_KEY_MAX)

static int app_kv_path(char *path, const char *id, const char *key, bool create)
{
	static const char hex[] = "0123456789abcdef";
	bool diagnostic = id && !strcmp(id, "__diagnostic");
	if ((!diagnostic && !aster_pkg_id_valid(id)) || !key || !*key ||
	    strlen(key) > ASTER_APP_KV_KEY_MAX || strpbrk(key, "/\\:") ||
	    !strcmp(key, ".") || strstr(key, ".."))
		return -EINVAL;
	size_t length = strlen(id);
	if (id[length - 1] == '.')
		return -EINVAL;
	int n = snprintf(path, APP_KV_DIR_SIZE, "%s/%s/kv", ASTER_APPS_DIR, id);
	if (n < 0 || (size_t)n >= APP_KV_DIR_SIZE)
		return -ENAMETOOLONG;
	if (create) {
		/* Only the built-in diagnostic runs without an installed app root. */
		int err = diagnostic ? aster_storage_mkdir_p(path) : fs_mkdir(path);
		if (err && err != -EEXIST)
			return err;
	}
	path[n++] = '/';
	path[n++] = 'k';
	for (size_t i = 0; i < length; i += 4) {
		unsigned mask = 0;
		for (size_t j = 0; j < 4 && i + j < length; j++)
			if (id[i + j] >= 'A' && id[i + j] <= 'Z')
				mask |= 1u << j;
		path[n++] = hex[mask];
	}
	path[n++] = '-';
	for (const uint8_t *p = (const uint8_t *)key; *p; p++) {
		path[n++] = hex[*p >> 4];
		path[n++] = hex[*p & 15];
	}
	path[n] = 0;
	return 0;
}

int aster_app_kv_set(const char *id, const char *key, const void *val, size_t len)
{
	char path[APP_KV_PATH_SIZE];
	if ((!val && len) || len > ASTER_APP_KV_VALUE_MAX)
		return -EINVAL;
	int err = app_kv_path(path, id, key, true);
	if (err)
		return err;
	struct fs_file_t f;
	fs_file_t_init(&f);
	err = fs_open(&f, path, FS_O_WRITE | FS_O_CREATE | FS_O_TRUNC);
	if (err)
		return err;
	int wrote = len ? aster_fs_write_safe(&f, val, len) : 0;
	int closed = fs_close(&f);
	return wrote < 0 ? wrote : (size_t)wrote != len ? -EIO : closed;
}

int aster_app_kv_get(const char *id, const char *key, void *dst, size_t max, size_t *out_len)
{
	char path[APP_KV_PATH_SIZE];
	if (!dst && max)
		return -EINVAL;
	int err = app_kv_path(path, id, key, false);
	if (err)
		return err;
	struct fs_dirent st;
	err = fs_stat(path, &st);
	if (err)
		return err;
	if (st.type != FS_DIR_ENTRY_FILE || st.size > ASTER_APP_KV_VALUE_MAX)
		return -EIO;
	size_t want = st.size < max ? st.size : max;
	if (want) {
		struct fs_file_t f;
		fs_file_t_init(&f);
		err = fs_open(&f, path, FS_O_READ);
		if (err)
			return err;
		int got = aster_fs_read_safe(&f, dst, want);
		int closed = fs_close(&f);
		if (got < 0 || (size_t)got != want || closed)
			return got < 0 ? got : -EIO;
	}
	if (out_len)
		*out_len = st.size;
	return 0;
}

int aster_app_kv_delete(const char *id, const char *key)
{
	char path[APP_KV_PATH_SIZE];
	int err = app_kv_path(path, id, key, false);
	if (!err)
		err = fs_unlink(path);
	return err == -ENOENT ? 0 : err;
}
