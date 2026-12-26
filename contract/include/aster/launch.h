/* SPDX-License-Identifier: MIT
 * Single-foreground launches. Handoff succeeds only after clean teardown.
 * No pointer, file descriptor or capability crosses a VM boundary.
 */
#ifndef ASTER_LAUNCH_H
#define ASTER_LAUNCH_H

#include "services.h"

enum {
	ASTER_LAUNCH_FILE = 1,
	ASTER_LAUNCH_MESSAGE = 2,
	ASTER_LAUNCH_IME_REQUEST = 3,
	ASTER_LAUNCH_IME_RESULT = 4,
	ASTER_LAUNCH_BYTES = 256,
	ASTER_LAUNCH_PATH = 160 /* file-port limit, including NUL */
};

typedef struct {
	uint32_t kind, length, token, limit;
	char sender[64]; /* Supplied by the runtime. Never take sender from data. */
	union {
		char path[ASTER_LAUNCH_PATH]; /* NUL-terminated /sd/ path */
		uint8_t data[ASTER_LAUNCH_BYTES]; /* IPC may contain zero bytes */
		char text[ASTER_LAUNCH_BYTES]; /* UTF-8; empty result means cancel */
	};
} aster_launch_t;

typedef struct {
	char id[64], name[40];
} aster_handler_t;

/* One read per launch. No pending request or already read: ASTER_ENOENT. */
ASTER_API(16, 1, 2, int32_t, aster_launch_read, (aster_launch_t *out, uint32_t bytes), (out, bytes));

/* Both sides require fs + sd. Enumerate matching file_types by index until
 * ASTER_ENOENT. For open, (NULL, 0) selects a unique handler; multiple
 * handlers require an explicit ID. Paths and IDs exclude the terminator. */
ASTER_API(16, 2, 4, int32_t, aster_file_handler,
	  (const char *path, uint32_t len, uint32_t index, aster_handler_t *out), (path, len, index, out));
ASTER_API(16, 3, 4, int32_t, aster_file_open,
	  (const char *path, uint32_t len, const char *id, uint32_t id_len), (path, len, id, id_len));

/* Both apps opt in with permission ipc. One binary payload of 1..256 bytes. */
ASTER_API(16, 4, 4, int32_t, aster_ipc_send,
	  (const char *id, uint32_t id_len, const void *data, uint32_t bytes), (id, id_len, data, bytes));

/* Both sides require ime. Only packages declaring input_method=true are
 * listed. The request passes a caller token and a 1..255 byte UTF-8 limit.
 * The provider may return only to that caller, once. No prior text is sent. */
ASTER_API(18, 1, 2, int32_t, aster_ime_list, (uint32_t index, aster_handler_t *out), (index, out));
ASTER_API(18, 2, 4, int32_t, aster_ime_request,
	  (const char *id, uint32_t id_len, uint32_t token, uint32_t limit), (id, id_len, token, limit));
ASTER_API(18, 3, 2, int32_t, aster_ime_commit, (const char *text, uint32_t bytes), (text, bytes));

#endif
