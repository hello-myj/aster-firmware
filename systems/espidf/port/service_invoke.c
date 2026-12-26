/* SPDX-License-Identifier: MIT
 * RV32 AOT bridge. WAMR resolves and checks the native signature at load time.
 * Only our six scalar gates share this exact address. In particular, an
 * unrelated host function with an identical signature still uses WAMR's
 * normal calling convention and attachment/argument processing.
 */
#include "sdkconfig.h"
#include "../aot/aot_runtime.h"

/* Startup functions run during instantiation, before an instance exists
 * for the application watchdog to interrupt. */
bool aster_idf_aot_has_start(wasm_module_t module)
{
    return ((const AOTModule *)module)->start_function != NULL;
}

#ifdef CONFIG_IDF_TARGET_ESP32P4
const char aster_idf_gate_signature[] = "(iiiiii)i";
typedef int32_t (*gate_fn)(WASMExecEnv *, uint32_t, uint32_t, uint32_t,
                           uint32_t, uint32_t, uint32_t);

extern __typeof__(wasm_runtime_invoke_native) __real_wasm_runtime_invoke_native;

bool __wrap_wasm_runtime_invoke_native(WASMExecEnv *env, void *fn, const WASMFuncType *type,
                                       const char *signature, void *attachment,
                                       uint32 *args, uint32 argc, uint32 *result)
{
    if (signature != aster_idf_gate_signature || attachment)
        return __real_wasm_runtime_invoke_native(env, fn, type, signature, attachment,
                                                  args, argc, result);
    if (argc != 6 || type->param_count != 6 || type->result_count != 1) {
        wasm_runtime_set_exception(env->module_inst, "Invalid Aster service signature");
        return false;
    }
    /* No native pointer, float, reference, secondary return or attachment.
     * Preserve WAMR's synchronized post-call trap/termination check. */
    env->attachment = NULL;
    result[0] = (uint32)((gate_fn)fn)(env, args[0], args[1], args[2], args[3], args[4], args[5]);
    return !wasm_copy_exception((WASMModuleInstance *)env->module_inst, NULL);
}
#endif
