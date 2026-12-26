/* SPDX-License-Identifier: MIT */
#pragma once
#include <aster/aster.h>
#include <wasm_export.h>
#include <string.h>

/* Reject malformed spans without setting a WAMR exception. Offsets may be
 * unaligned. Each handler validates nested buffers against its own schema. */
static inline void *svc_span(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    uint64_t end;
    if (!off || !len || !wasm_runtime_get_app_addr_range(inst, off, NULL, &end) ||
        (uint64_t)off + len > end)
        return NULL;
    return wasm_runtime_addr_app_to_native(inst, off);
}

#define SVC_PARAMS wasm_exec_env_t env, uint32_t route, uint32_t a, uint32_t b, \
                   uint32_t c, uint32_t d, uint32_t e
#define SVC_ARGS env, route, a, b, c, d, e
#define SVC_CALL_0(fn) fn(env)
#define SVC_CALL_1(fn) fn(env, a)
#define SVC_CALL_2(fn) fn(env, a, b)
#define SVC_CALL_3(fn) fn(env, a, b, c)
#define SVC_CALL_4(fn) fn(env, a, b, c, d)
#define SVC_CASE(n, api, fn)                                                        \
    case ASTER_OP_##api:                                                            \
        _Static_assert(ASTER_ARGC_##api == n, "service signature mismatch");         \
        if (e || (n < 4 && d) || (n < 3 && c) || (n < 2 && b) || (n < 1 && a))     \
            return ASTER_EINVAL;                                                    \
        return SVC_CALL_##n(fn)
#define SVC_DRAW_7(fn) fn(env, v[0], v[1], v[2], v[3], v[4], v[5], v[6])
#define SVC_DRAW_9(fn) fn(env, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8])
#define SVC_DRAW(n, api, fn)                                                        \
    case ASTER_OP_##api: {                                                          \
        _Static_assert(ASTER_ARGC_##api == n, "service signature mismatch");         \
        uint32_t v[n];                                                              \
        if (a || c != sizeof(v) || d || e)                                          \
            return ASTER_EINVAL;                                                    \
        const void *src = svc_span(env, b, c);                                      \
        if (!src)                                                                   \
            return ASTER_EINVAL;                                                    \
        memcpy(v, src, sizeof(v));                                                  \
        return SVC_DRAW_##n(fn);                                                    \
    }
