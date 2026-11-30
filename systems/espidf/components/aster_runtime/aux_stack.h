/* SPDX-License-Identifier: MIT */
#ifndef ASTER_IDF_AUX_STACK_H
#define ASTER_IDF_AUX_STACK_H
#include "wasm_export.h"

/* Restore the full compiler stack for apps with a single execution context.
 * WAMR partitions the region even when thread management is used solely for
 * asynchronous termination. A multi-context runner must keep its disjoint
 * stack partitions instead of calling this helper. */
#if WASM_ENABLE_THREAD_MGR != 0
extern bool wasm_exec_env_get_aux_stack(wasm_exec_env_t env,
                                      uint64_t *start, uint32_t *size);
extern bool wasm_exec_env_set_aux_stack(wasm_exec_env_t env,
                                      uint64_t start, uint32_t size);
#endif
static inline bool aster_idf_bind_main_aux_stack(wasm_exec_env_t env)
{
#if WASM_ENABLE_THREAD_MGR != 0
    uint64_t start;
    uint32_t size;
    /* Small hand-written modules can legitimately have no compiler C stack. */
    if (wasm_exec_env_get_aux_stack(env, &start, &size))
        return wasm_exec_env_set_aux_stack(env, start, size);
#else
    (void)env;
#endif
    return true;
}
#endif
