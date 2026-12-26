/* SPDX-License-Identifier: MIT
 * Run the real lifecycle smoke guest. Move its clock at callback boundaries
 * so the checks are independent of host scheduling and the monitor thread.
 */
#include "aster_idf_runtime.h"
#include <aster/error.h>
#include <wasm_export.h>
#include <assert.h>
#include <stdio.h>
#include <time.h>

enum scenario { EARLY, EXACT, LATE, POLLED, MANUAL, PROGRESS, EXHAUSTED };
static enum scenario scenario;
static unsigned inject_at, callbacks, interrupts;
static int64_t clock_us;
enum { LIMIT_US = 2000000 };

int __real_clock_gettime(clockid_t id, struct timespec *ts);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    if (id != CLOCK_MONOTONIC)
        return __real_clock_gettime(id, ts);
    ts->tv_sec = clock_us / 1000000;
    ts->tv_nsec = clock_us % 1000000 * 1000;
    return 0;
}

/* Leave the callback pending to simulate slow native unwinding. The separate
 * stop runner tests actual WAMR interruption of a non-returning loop. */
void __wrap_wasm_runtime_terminate(wasm_module_inst_t instance)
{
    assert(instance);
    interrupts++;
}

bool __real_wasm_runtime_call_wasm(wasm_exec_env_t, wasm_function_inst_t, uint32_t, uint32_t *);
bool __wrap_wasm_runtime_call_wasm(wasm_exec_env_t env, wasm_function_inst_t function,
                                  uint32_t count, uint32_t *args)
{
    bool ok = __real_wasm_runtime_call_wasm(env, function, count, args);
    if (++callbacks != inject_at)
        return ok;
    assert(ok);
    uint32_t previous = (uint32_t)(clock_us / 1000);
    if (scenario == PROGRESS || scenario == EXHAUSTED) {
        for (int i = 0; i < 8; i++) {
            clock_us += 1250000;
            assert(aster_idf_image_progress(&previous));
            aster_idf_check_watchdog();
            assert(!aster_idf_stop_is_requested());
        }
        clock_us += 1000;
        assert(!aster_idf_image_progress(&previous));
        clock_us += LIMIT_US - 1000 - (scenario == PROGRESS);
    } else {
        if (scenario == MANUAL)
            aster_idf_request_stop();
        clock_us += LIMIT_US + (scenario == LATE ? 1000 : scenario == EARLY ? -1 : 0);
        if (scenario == POLLED || scenario == MANUAL) {
            aster_idf_check_watchdog();
            aster_idf_check_watchdog();
            aster_idf_request_stop();
            assert(aster_idf_stop_is_requested());
            assert(!aster_idf_image_progress(&previous));
        }
    }
    return ok;
}

static void run(const char *path, enum scenario test, unsigned stage, int expected)
{
    scenario = test;
    inject_at = stage;
    callbacks = interrupts = 0;
    /* The unextended deadline is exactly the 32-bit millisecond wrap. */
    clock_us = (INT64_C(1) << 32) * 1000 - LIMIT_US;
    int result = aster_idf_run_wasm(path);
    assert(result == expected);
    assert(!aster_idf_is_running());
    bool stopped = expected == ASTER_ETIMEDOUT || test == MANUAL;
    assert(aster_idf_stop_is_requested() == stopped);
    assert(callbacks == (stopped ? stage : 5));
    clock_us += LIMIT_US;
    aster_idf_check_watchdog();
    assert(interrupts == (test == POLLED || test == MANUAL));
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    /* init, start, one frame which requests exit, stop, destroy */
    for (unsigned stage = 1; stage <= 5; stage++)
        run(argv[1], EXACT, stage, ASTER_ETIMEDOUT);
    run(argv[1], LATE, 3, ASTER_ETIMEDOUT);
    run(argv[1], MANUAL, 3, ASTER_OK);
    run(argv[1], POLLED, 3, ASTER_ETIMEDOUT);
    run(argv[1], PROGRESS, 3, ASTER_OK);
    run(argv[1], EXHAUSTED, 3, ASTER_ETIMEDOUT);
    run(argv[1], EARLY, 3, ASTER_OK);
    puts("PASS callback deadlines, clock wrap, stop ordering, decoder budget and VM reuse");
    return 0;
}
