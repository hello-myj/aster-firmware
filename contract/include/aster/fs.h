/* SPDX-License-Identifier: MIT */
#ifndef ASTER_FS_H
#define ASTER_FS_H

#include "services.h"

/* Open flags (subset of POSIX) */
#define ASTER_FS_O_RDONLY 0x01u
#define ASTER_FS_O_WRONLY 0x02u
#define ASTER_FS_O_RDWR   0x03u
#define ASTER_FS_O_CREAT  0x10u
#define ASTER_FS_O_TRUNC  0x20u
#define ASTER_FS_O_APPEND 0x40u

/* Seek whence */
#define ASTER_FS_SEEK_SET 0
#define ASTER_FS_SEEK_CUR 1
#define ASTER_FS_SEEK_END 2

typedef struct {
	uint32_t size;    /* sizeof(aster_stat_t) */
	uint32_t version; /* 1 */
	uint64_t filesize;
	uint32_t mode;    /* bit0 = dir */
	uint32_t reserved;
} aster_stat_t;

#define ASTER_STAT_DIR 1u

/* Paths are app-absolute inside the sandbox:
 *   /data /cache /assets  → /SD:/aster/apps/<id>/…
 *   /music                → /SD:/music  (shared library, read-only)
 *   /sd                   → /SD:        (requires permissions=["fs", "sd"])
 * The Runtime maps them (design doc sec.40). */
ASTER_API(8, 1, 4, int32_t, aster_fs_open,
	  (const char *path, uint32_t path_len, uint32_t flags, aster_handle_t *out), (path, path_len, flags, out));
ASTER_API(8, 2, 3, int32_t, aster_fs_read,
	  (aster_handle_t file, void *dst, uint32_t len), (file, dst, len));
ASTER_API(8, 3, 3, int32_t, aster_fs_write,
	  (aster_handle_t file, const void *src, uint32_t len), (file, src, len));
ASTER_API(8, 4, 3, int32_t, aster_fs_seek,
	  (aster_handle_t file, int32_t ofs, uint32_t whence), (file, ofs, whence));
ASTER_API(8, 5, 1, int32_t, aster_fs_close, (aster_handle_t file), (file));
ASTER_API(8, 6, 2, int32_t, aster_fs_mkdir, (const char *path, uint32_t path_len), (path, path_len));
ASTER_API(8, 7, 2, int32_t, aster_fs_unlink,
	  (const char *path, uint32_t path_len), (path, path_len));
ASTER_API(8, 8, 4, int32_t, aster_fs_stat,
	  (const char *path, uint32_t path_len, aster_stat_t *st, uint32_t st_size), (path, path_len, st, st_size));
/* Opaque dir entry cursor: call repeatedly; returns entry name length or 0 = end, <0 err. */
ASTER_API(8, 10, 4, int32_t, aster_fs_dir_next,
	  (aster_handle_t dir, char *name, uint32_t name_max, uint32_t *is_dir), (dir, name, name_max, is_dir));
ASTER_API(8, 9, 3, int32_t, aster_fs_opendir,
	  (const char *path, uint32_t path_len, aster_handle_t *out), (path, path_len, out));
ASTER_API(8, 11, 1, int32_t, aster_fs_closedir, (aster_handle_t dir), (dir));

#endif /* ASTER_FS_H */
