"""Run the RV32 scalar bridge against WAMR-shaped host callbacks."""
import unittest
from test_waveshare import ROOT, run_c


class ServiceGate(unittest.TestCase):
    def test_identity_signatures_and_trap_propagation(self):
        source = (ROOT / 'systems/espidf/port/service_invoke.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define CONFIG_IDF_TARGET_ESP32P4 1
typedef uint32_t uint32;
typedef struct { int exception; } WASMModuleInstance;
typedef struct { WASMModuleInstance *module_inst; void *attachment; } WASMExecEnv;
typedef struct { int param_count, result_count; } WASMFuncType;
typedef struct { void *start_function; } AOTModule;
typedef AOTModule *wasm_module_t;
static int invoked, fallback;
static void wasm_runtime_set_exception(WASMModuleInstance *i, const char *text) {
    assert(text && *text); i->exception = 1;
}
static bool wasm_copy_exception(WASMModuleInstance *i, char *out) {
    assert(!out); return i->exception;
}
bool wasm_runtime_invoke_native(WASMExecEnv *, void *, const WASMFuncType *,
                                const char *, void *, uint32 *, uint32, uint32 *);
bool __real_wasm_runtime_invoke_native(WASMExecEnv *env, void *fn, const WASMFuncType *t,
       const char *sig, void *attachment, uint32 *a, uint32 n, uint32 *result) {
    (void)env;(void)fn;(void)t;(void)sig;(void)attachment;(void)a;(void)n;
    fallback++; *result=90; return true;
}
static int32_t gate(WASMExecEnv *env, uint32 a, uint32 b, uint32 c,
                    uint32 d, uint32 e, uint32 f) {
    assert(env && !env->attachment && a==1 && b==2 && c==3 && d==4 && e==5 && f==6);
    invoked++;
    return -19;
}
''' + source[source.index('bool aster_idf_aot_has_start('):] + r'''
int main(void) {
    AOTModule mod={0}; assert(!aster_idf_aot_has_start(&mod));
    mod.start_function=(void *)gate; assert(aster_idf_aot_has_start(&mod));
    WASMModuleInstance instance={0};
    WASMExecEnv env={&instance, &instance};
    WASMFuncType type={6,1};
    char similar[]="(iiiiii)i";
    uint32 a[6]={1,2,3,4,5,6};
    uint32 out;
    const char *sig=aster_idf_gate_signature;
    assert(__wrap_wasm_runtime_invoke_native(&env,(void*)gate,&type,similar,NULL,a,6,&out));
    assert(__wrap_wasm_runtime_invoke_native(&env,(void*)gate,&type,sig,&env,a,6,&out));
    assert(out==90 && invoked==0 && fallback==2);
    assert(!__wrap_wasm_runtime_invoke_native(&env,(void*)gate,&type,sig,NULL,a,5,&out));
    assert(invoked==0 && instance.exception);
    assert(!__wrap_wasm_runtime_invoke_native(&env,(void*)gate,&type,sig,NULL,a,6,&out));
    assert(invoked==1 && out==(uint32)-19);
    instance.exception=0;
    assert(__wrap_wasm_runtime_invoke_native(&env,(void*)gate,&type,sig,NULL,a,6,a));
    assert(a[0]==(uint32)-19 && invoked==2 && fallback==2);
    return 0;
}
''')
