/* SPDX-License-Identifier: MIT
 * Shared handlers for single-foreground handoff. The VM thread owns the
 * launch state. The worker publishes its copy only after a clean exit.
 */
#include "aster_launch_state.h"
#include "aster_shared_path.h"

_Static_assert(sizeof(aster_launch_t) == 336 && sizeof(aster_handler_t) == 104,
               "launch layout differs from wasm32");

static int launch_id(wasm_exec_env_t env, uint32_t off, uint32_t len, char id[64])
{
    const char *p = svc_span(env, off, len);
    if (!p || !len || len >= 64 || memchr(p, 0, len))
        return ASTER_EINVAL;
    memcpy(id, p, len);
    id[len] = 0;
    return aster_pkg_id_valid(id) ? ASTER_OK : ASTER_EINVAL;
}

static bool launch_extension(const char *path, char ext[13])
{
    if (strncmp(path, "/sd/", 4) || !aster_sd_relative(path + 4))
        return false;
    const char *segment = strrchr(path, '/') + 1;
    const char *dot = strrchr(segment, '.');
    if (!dot || dot == segment)
        return false;
    size_t n = strlen(dot + 1);
    if (!n || n > 12)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = aster_path_lower(dot[i + 1]);
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9'))
            return false;
        ext[i] = c;
    }
    ext[n] = 0;
    return true;
}

static bool launch_accepts(const aster_app_rec_t *r, uint32_t kind, const char *ext)
{
    if (!kind)
        return true; /* Ordinary appmgr start, no payload. */
    uint32_t need = aster_launch_permissions(kind);
    if ((r->perm_mask & need) != need)
        return false;
    if (kind == ASTER_LAUNCH_FILE) {
        for (unsigned i = 0; i < r->handlers.count; i++)
            if (!strcmp(ext, r->handlers.file_types[i]))
                return true;
        return false;
    }
    if (kind == ASTER_LAUNCH_IME_REQUEST)
        return r->handlers.input_method;
    return kind == ASTER_LAUNCH_MESSAGE || kind == ASTER_LAUNCH_IME_RESULT;
}

/* Pass a NULL destination only to require one unambiguous file handler. */
static int32_t launch_find(wasm_exec_env_t env, uint32_t kind, const char *ext, uint32_t index,
                           void *dst, char *unique)
{
    if (index > INT32_MAX)
        return ASTER_EINVAL;
    bool found = false;
    for (int i = 0; i < ASTER_APP_MAX_RECS; i++) {
        aster_app_rec_t r;
        if (!aster_app_mgr_snapshot(i, &r))
            break;
        if (!strcmp(r.id, LAUNCH_ID(env)) || !launch_accepts(&r, kind, ext) ||
            aster_app_mgr_check_launch(&r))
            continue;
        if (unique) {
            if (found)
                return ASTER_EBUSY;
            strcpy(unique, r.id);
            found = true;
        } else if (!index--) {
            aster_handler_t out = {0};
            memcpy(out.id, r.id, sizeof(out.id));
            memcpy(out.name, r.name, sizeof(out.name));
            memcpy(dst, &out, sizeof(out));
            return ASTER_OK;
        }
    }
    return found ? ASTER_OK : ASTER_ENOENT;
}

static int32_t launch_send(wasm_exec_env_t env, const char *id, aster_launch_t *value,
                           const char *ext)
{
    aster_launch_state_t *s = LAUNCH_STATE(env);
    if (!s || !s->installed)
        return ASTER_EPERM;
    if (s->pending || LAUNCH_BUSY(env))
        return ASTER_EBUSY;
    if (!strcmp(id, LAUNCH_ID(env)))
        return ASTER_EINVAL;
    aster_app_rec_t r;
    if (!aster_app_mgr_find_snapshot(id, &r))
        return ASTER_ENOENT;
    if (!launch_accepts(&r, value->kind, ext))
        return ASTER_EPERM;
    if (value->kind == ASTER_LAUNCH_IME_RESULT && r.generation != s->transfer.generation)
        return ASTER_ESTATE;
    if (r.state == ASTER_APP_STATE_RUNNING || r.state == ASTER_APP_STATE_PAUSED)
        return ASTER_EBUSY;
    int rc = aster_app_mgr_check_launch(&r);
    if (rc)
        return rc;
    if (value->kind)
        strcpy(value->sender, LAUNCH_ID(env));
    /* id can refer to the previous message's sender. Use the snapshot. */
    strcpy(s->transfer.id, r.id);
    s->transfer.generation = r.generation;
    s->transfer.message = *value;
    s->pending = true;
    LAUNCH_EXIT(env);
    return ASTER_OK;
}

static int32_t n_launch_app(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_APPMGR))
        return ASTER_EPERM;
    char id[64];
    int rc = launch_id(env, off, len, id);
    aster_launch_t empty = {0};
    return rc ? rc : launch_send(env, id, &empty, NULL);
}

static int32_t n_launch_read(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
    void *dst = svc_span(env, off, sizeof(aster_launch_t));
    if (!dst || size < sizeof(aster_launch_t))
        return ASTER_EINVAL;
    aster_launch_state_t *s = LAUNCH_STATE(env);
    if (!s || !s->installed || s->consumed || s->pending || !s->transfer.message.kind ||
        strcmp(s->transfer.id, LAUNCH_ID(env)))
        return ASTER_ENOENT;
    if (!LAUNCH_CAN(env, aster_launch_permissions(s->transfer.message.kind)))
        return ASTER_EPERM;
    memcpy(dst, &s->transfer.message, sizeof(aster_launch_t));
    s->consumed = true;
    return ASTER_OK;
}

static int32_t launch_file(wasm_exec_env_t env, uint32_t p, uint32_t n, uint32_t a, uint32_t b,
                           bool open)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_FS | ASTER_PERM_SD))
        return ASTER_EPERM;
    const char *path = svc_span(env, p, n);
    if (!path || n >= ASTER_LAUNCH_PATH || memchr(path, 0, n))
        return ASTER_EINVAL;
    aster_launch_t value = {.kind = ASTER_LAUNCH_FILE, .length = n};
    memcpy(value.path, path, n);
    char ext[13], id[64];
    if (!launch_extension(value.path, ext))
        return ASTER_EINVAL;
    if (!open) {
        void *dst = svc_span(env, b, sizeof(aster_handler_t));
        if (!dst || ((uint64_t)p + n > b && (uint64_t)b + sizeof(aster_handler_t) > p))
            return ASTER_EINVAL;
        return launch_find(env, value.kind, ext, a, dst, NULL);
    }
    int rc = (a || b) ? launch_id(env, a, b, id) : launch_find(env, value.kind, ext, 0, NULL, id);
    return rc ? rc : launch_send(env, id, &value, ext);
}

static int32_t n_file_handler(wasm_exec_env_t env, uint32_t p, uint32_t n, uint32_t index, uint32_t out)
{
    return launch_file(env, p, n, index, out, false);
}

static int32_t n_file_open(wasm_exec_env_t env, uint32_t p, uint32_t n, uint32_t id, uint32_t len)
{
    return launch_file(env, p, n, id, len, true);
}

static int32_t n_ipc_send(wasm_exec_env_t env, uint32_t off, uint32_t len, uint32_t p, uint32_t n)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_IPC))
        return ASTER_EPERM;
    char id[64];
    const void *data = svc_span(env, p, n);
    if (!data || n > ASTER_LAUNCH_BYTES || launch_id(env, off, len, id))
        return ASTER_EINVAL;
    aster_launch_t value = {.kind = ASTER_LAUNCH_MESSAGE, .length = n};
    memcpy(value.data, data, n);
    return launch_send(env, id, &value, NULL);
}

static int32_t n_ime_list(wasm_exec_env_t env, uint32_t index, uint32_t out)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_IME))
        return ASTER_EPERM;
    void *dst = svc_span(env, out, sizeof(aster_handler_t));
    return dst ? launch_find(env, ASTER_LAUNCH_IME_REQUEST, NULL, index, dst, NULL) : ASTER_EINVAL;
}

static int32_t n_ime_request(wasm_exec_env_t env, uint32_t off, uint32_t len, uint32_t token,
                             uint32_t limit)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_IME))
        return ASTER_EPERM;
    char id[64];
    if (!limit || limit >= ASTER_LAUNCH_BYTES || launch_id(env, off, len, id))
        return ASTER_EINVAL;
    aster_launch_t value = {.kind = ASTER_LAUNCH_IME_REQUEST, .token = token, .limit = limit};
    return launch_send(env, id, &value, NULL);
}

static int32_t n_ime_commit(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
    if (!LAUNCH_CAN(env, ASTER_PERM_IME))
        return ASTER_EPERM;
    aster_launch_state_t *s = LAUNCH_STATE(env);
    if (!s || !s->consumed || s->pending || s->transfer.message.kind != ASTER_LAUNCH_IME_REQUEST)
        return ASTER_ESTATE;
    const aster_launch_t *request = &s->transfer.message;
    const char *text = svc_span(env, off, len);
    if (len > request->limit || (!len && off) ||
        (len && (!text || memchr(text, 0, len) || !aster_utf8_valid(text, len))))
        return ASTER_EINVAL;
    aster_launch_t value = {.kind = ASTER_LAUNCH_IME_RESULT, .length = len,
                            .token = request->token, .limit = request->limit};
    if (len)
        memcpy(value.text, text, len);
    return launch_send(env, request->sender, &value, NULL);
}

#define LAUNCH_CASES() \
    SVC_CASE(2, aster_appmgr_start, n_launch_app); \
    SVC_CASE(2, aster_launch_read, n_launch_read); \
    SVC_CASE(4, aster_file_handler, n_file_handler); \
    SVC_CASE(4, aster_file_open, n_file_open); \
    SVC_CASE(4, aster_ipc_send, n_ipc_send); \
    SVC_CASE(2, aster_ime_list, n_ime_list); \
    SVC_CASE(4, aster_ime_request, n_ime_request); \
    SVC_CASE(2, aster_ime_commit, n_ime_commit)
