/* SPDX-License-Identifier: MIT */
#include <aster_imports.h>

#define PAGE 65536u
#define REQUIRED_PAGES 257u
#define TARGET_PAGES 320u
#define STEP_PAGES 32u
#define MARKER 0x3a576da9u

static unsigned first, end;

int aster_app_init(void)
{
    first = (unsigned)__builtin_wasm_memory_size(0);
    end = first;
    aster_printf("APP_PSRAM_INITIAL bytes=%u", first * PAGE);
    return 0;
}

void aster_app_event(const aster_event_t *event)
{
    if (event->type != ASTER_EVENT_FRAME)
        return;
    unsigned remaining = TARGET_PAGES - end;
    unsigned step = remaining < STEP_PAGES ? remaining : STEP_PAGES;
    if (step && __builtin_wasm_memory_grow(0, step) != (size_t)-1) {
        unsigned limit = end + step;
        for (; end < limit; ++end) {
            volatile uint32_t *word = (volatile uint32_t *)(uintptr_t)(end * PAGE);
            *word = MARKER ^ end;
        }
        return;
    }
    if (__builtin_wasm_memory_grow(0, 1024) != (size_t)-1 ||
        __builtin_wasm_memory_size(0) != end) {
        aster_printf("APP_PSRAM_OVERSIZE_FAILED");
        aster_app_exit(2);
        return;
    }
    for (unsigned page = first; page < end; ++page) {
        volatile const uint32_t *word = (volatile const uint32_t *)(uintptr_t)(page * PAGE);
        if (*word != (MARKER ^ page)) {
            aster_printf("APP_PSRAM_VERIFY_FAILED page=%u", page);
            aster_app_exit(2);
            return;
        }
    }
    aster_printf("APP_PSRAM_RESULT initial=%u used=%u written=%u", first * PAGE, end * PAGE,
                 (end - first) * PAGE);
    aster_app_exit(end >= REQUIRED_PAGES ? 0 : 3);
}
