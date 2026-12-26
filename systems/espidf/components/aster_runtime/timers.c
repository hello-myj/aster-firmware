/* SPDX-License-Identifier: MIT */
#include "timers.h"
#include "services.h"
#include "../../../shared/port/guest_timers.h"
#include "esp_timer.h"

static aster_guest_timers_t timers;
static uint32_t serial;

static int32_t create(wasm_exec_env_t env, uint32_t ms, uint32_t repeat, uint32_t user,
                      uint32_t out)
{
    return aster_guest_timer_create(&timers, &serial, (uint64_t)esp_timer_get_time() / 1000,
                                    ms, repeat, user, svc_span(env, out, sizeof(uint32_t)));
}

static int32_t destroy(wasm_exec_env_t env, uint32_t handle)
{
    (void)env;
    return aster_guest_timer_destroy(&timers, handle);
}

bool aster_idf_next_timer(aster_event_t *event, unsigned *cursor, uint64_t now_ms)
{
    return aster_guest_timer_next(&timers, cursor, now_ms, event);
}

void aster_idf_timers_cleanup(void)
{
    memset(&timers, 0, sizeof(timers));
}

int32_t aster_idf_svc_timers(SVC_PARAMS)
{
    switch (route) {
    SVC_CASE(4, aster_timer_create, create);
    SVC_CASE(1, aster_timer_destroy, destroy);
    default: return ASTER_ENOTSUP;
    }
}
