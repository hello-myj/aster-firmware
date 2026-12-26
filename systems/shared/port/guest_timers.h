/* SPDX-License-Identifier: MIT */
#pragma once
#include <aster/error.h>
#include <aster/event.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define ASTER_TIMER_MAX 8
#define ASTER_TIMER_SERIAL_MAX 0x00ffffffu

/* Only the VM owner accesses this table. A one-shot keeps its handle until
 * destroy or instance cleanup, even after its deadline is disarmed. */
typedef struct {
    uint64_t next_ms;   /* zero when disarmed */
    uint32_t period_ms; /* zero for one-shots */
    uint32_t handle, user;
} aster_timer_t;

typedef struct {
    aster_timer_t slots[ASTER_TIMER_MAX];
    uint32_t issued;
} aster_guest_timers_t;

static inline int32_t aster_guest_timer_create(aster_guest_timers_t *timers, uint32_t *serial,
                                              uint64_t now_ms, uint32_t ms, uint32_t repeat,
                                              uint32_t user, void *out)
{
    if (!ms || ms > 86400000u || repeat > 1 || !out)
        return ASTER_EINVAL;
    /* Advance the serial across launches, but never recycle a handle in
     * the same VM, even if the 24-bit serial crosses zero. */
    if (timers->issued == ASTER_TIMER_SERIAL_MAX)
        return ASTER_ENOSPC;
    for (unsigned i = 0; i < ASTER_TIMER_MAX; ++i) {
        aster_timer_t *t = &timers->slots[i];
        if (t->handle)
            continue;
        *serial = *serial == ASTER_TIMER_SERIAL_MAX ? 1 : *serial + 1;
        ++timers->issued;
        t->handle = ASTER_HTYPE_TIMER | *serial;
        t->user = user;
        t->period_ms = repeat ? ms : 0;
        t->next_ms = now_ms + ms;
        memcpy(out, &t->handle, sizeof(t->handle));
        return ASTER_OK;
    }
    return ASTER_ENOSPC;
}

static inline int32_t aster_guest_timer_destroy(aster_guest_timers_t *timers, uint32_t handle)
{
    for (unsigned i = 0; i < ASTER_TIMER_MAX; ++i) {
        aster_timer_t *t = &timers->slots[i];
        if (handle && t->handle == handle) {
            *t = (aster_timer_t){0};
            return ASTER_OK;
        }
    }
    return ASTER_EBADF;
}

/* One clock sample and one forward pass per frame. Advance before the
 * callback: it may destroy and replace this timer or a later one. */
static inline bool aster_guest_timer_next(aster_guest_timers_t *timers, unsigned *cursor,
                                         uint64_t now_ms, aster_event_t *event)
{
    while (*cursor < ASTER_TIMER_MAX) {
        aster_timer_t *t = &timers->slots[(*cursor)++];
        if (!t->next_ms || now_ms < t->next_ms)
            continue;
        if (t->period_ms) {
            /* Coalesce missed periods without shifting the original phase. */
            uint64_t late = now_ms - t->next_ms;
            if (late >= t->period_ms)
                late %= t->period_ms;
            t->next_ms = now_ms + (t->period_ms - late);
        } else {
            t->next_ms = 0;
        }
        memset(event, 0, sizeof(*event));
        event->size = sizeof(*event);
        event->version = 1;
        event->type = ASTER_EVENT_TIMER;
        event->timestamp_ms = now_ms;
        event->u.timer.id = t->handle;
        event->u.timer.user = t->user;
        return true;
    }
    return false;
}
