/* SPDX-License-Identifier: MIT */
#pragma once
#include <aster/event.h>
#include <wasm_export.h>
#include <string.h>

/* WAMR may otherwise resolve missing functions lazily or execute a guest
 * initializer before the app worker can arm its first callback deadline. */
static inline bool aster_guest_admit(wasm_module_t module)
{
    int32_t imports = wasm_runtime_get_import_count(module);
    for (int32_t i = 0; i < imports; ++i) {
        wasm_import_t entry;
        wasm_runtime_get_import_type(module, i, &entry);
        if (entry.kind != WASM_IMPORT_EXPORT_KIND_FUNC || !entry.linked ||
            strcmp(entry.module_name, "env"))
            return false;
    }
    int32_t exports = wasm_runtime_get_export_count(module);
    for (int32_t i = 0; i < exports; ++i) {
        wasm_export_t entry;
        wasm_runtime_get_export_type(module, i, &entry);
        if (entry.kind == WASM_IMPORT_EXPORT_KIND_FUNC &&
            (!strcmp(entry.name, "__post_instantiate") || !strcmp(entry.name, "__wasm_call_ctors")))
            return false;
    }
    return imports >= 0 && exports >= 0;
}

/* A fixed-memory module can have no room for a WAMR-managed heap. A
 * linker-reserved slot and a single allocation both live until teardown.
 * Keep only the offset: memory.grow may relocate a guest between events. */
static inline uint32_t aster_guest_event_slot(wasm_module_inst_t instance)
{
    wasm_global_inst_t global;
    uint32_t off;
    if (wasm_runtime_get_export_global_inst(instance, "__aster_event_slot", &global)) {
        if (!global.global_data || global.kind != WASM_I32 || global.is_mutable)
            return 0;
        memcpy(&off, global.global_data, sizeof(off));
    } else {
        off = (uint32_t)wasm_runtime_module_malloc(instance, sizeof(aster_event_t), NULL);
    }
    if (!off || off % _Alignof(aster_event_t) ||
        !wasm_runtime_validate_app_addr(instance, off, sizeof(aster_event_t)))
        return 0;
    return off;
}
