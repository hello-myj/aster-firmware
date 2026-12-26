/* SPDX-License-Identifier: MIT
 * Runs inside WAMR. Both packages use this guest; the host checks each
 * transition against the newly scanned registry and the expected receiver.
 */
#include <aster/aster.h>

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static const char path[] = "/sd/文件/demo.NES";
static const unsigned char payload[] = {0, 1, 0, 255};

int aster_app_init(void)
{
    aster_launch_t in;
    int rc = aster_launch_read(&in, sizeof(in));
    if (rc == ASTER_ENOENT) {
        aster_handler_t out;
        if (aster_file_handler(path, sizeof(path) - 1, 0, &out) || !same(out.id, "test.next"))
            return 1;
        rc = aster_file_open(path, sizeof(path) - 1, NULL, 0);
#ifdef REJECT_INIT
        return rc ? 2 : 7;
#else
        return rc;
#endif
    }
    if (rc || aster_launch_read(&in, sizeof(in)) != ASTER_ENOENT)
        return 3;
    switch (in.kind) {
    case ASTER_LAUNCH_FILE:
        if (!same(in.path, path) || !same(in.sender, "test.services"))
            return 4;
        return aster_ipc_send("test.services", 13, payload, sizeof(payload));
    case ASTER_LAUNCH_MESSAGE: {
        if (in.length != sizeof(payload) || !same(in.sender, "test.next"))
            return 5;
        for (unsigned i = 0; i < sizeof(payload); i++)
            if (in.data[i] != payload[i]) return 6;
        aster_handler_t ime;
        if (aster_ime_list(0, &ime) || !same(ime.id, "test.next"))
            return 7;
        return aster_ime_request(ime.id, 9, 0xf1234567, 6);
    }
    case ASTER_LAUNCH_IME_REQUEST:
        if (in.token != 0xf1234567 || in.length || in.limit != 6 || !same(in.sender, "test.services"))
            return 8;
        return aster_ime_commit("你好", 6);
    case ASTER_LAUNCH_IME_RESULT:
        if (in.token != 0xf1234567 || in.length != 6 || !same(in.sender, "test.next") ||
            !same(in.text, "你好"))
            return 9;
        aster_app_exit(0);
        return 0;
    default: return 10;
    }
}

/* A handoff or self-exit in init must not enter start or the event loop. */
void aster_app_start(void) { aster_app_exit(11); }
void aster_app_event(const aster_event_t *ev) { (void)ev; aster_app_exit(12); }
void aster_app_stop(void) {}
void aster_app_destroy(void) {}
