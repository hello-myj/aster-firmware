/* SPDX-License-Identifier: MIT
 * Included by graphics.c only for development builds. The console queues
 * panel pixels. Only the VM task advances time and writes the guest snapshot.
 */
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include <stdio.h>

enum { INJECT_STEPS = 32, INJECT_MAX_MS = 5000, INJECT_IDLE_MS = 15000 };

typedef struct {
    uint16_t x, y, at_ms; /* relative to the preceding immediate DOWN */
    uint8_t slot, action;
} inject_step_t;

static portMUX_TYPE injection_guard = portMUX_INITIALIZER_UNLOCKED;
static struct {
    inject_step_t steps[INJECT_STEPS];
    unsigned first, count;
    uint32_t planned, active, delivered, last_slot;
    int64_t started_ms, command_ms;
    aster_touch_point_t points[ASTER_IDF_MAX_TOUCH];
    bool ready;
} injection;
static bool injected_snapshot, injected_more; /* VM only */

static void injection_reset(void)
{
    portENTER_CRITICAL(&injection_guard);
    memset(&injection, 0, sizeof(injection));
    portEXIT_CRITICAL(&injection_guard);
    injected_snapshot = injected_more = false;
}

static void inject_push(inject_step_t step)
{
    injection.steps[(injection.first + injection.count++) % INJECT_STEPS] = step;
}

/* Discard queued downs, but pair every down already seen by the app. */
static void inject_cancel(void)
{
    injection.first = injection.count = injection.planned = 0;
    for (unsigned i = 0; i < ASTER_IDF_MAX_TOUCH; i++)
        if (injection.active & (1u << i))
            inject_push((inject_step_t){.slot = i, .action = ASTER_TOUCH_UP});
}

static int inject_submit(const inject_step_t *steps, unsigned n, int64_t now)
{
    if (!injection.ready || aster_idf_stop_is_requested())
        return ASTER_ESTATE;
    if (n > INJECT_STEPS - injection.count)
        return ASTER_EBUSY;
    /* Validate against the future mask, including commands still in flight. */
    uint32_t bit = 1u << steps[0].slot;
    if (n > 1) {
        if (injection.planned)
            return ASTER_EBUSY;
    } else if (steps[0].action == ASTER_TOUCH_DOWN) {
        if (injection.planned & bit)
            return ASTER_ESTATE;
        injection.planned |= bit;
    } else {
        if (!(injection.planned & bit))
            return ASTER_ESTATE;
        if (steps[0].action == ASTER_TOUCH_UP)
            injection.planned &= ~bit;
    }
    for (unsigned i = 0; i < n; i++)
        inject_push(steps[i]);
    injection.command_ms = now;
    return ASTER_OK;
}

static void inject_state(void)
{
    portENTER_CRITICAL(&injection_guard);
    unsigned ready = injection.ready && !aster_idf_stop_is_requested();
    unsigned active = injection.active, pending = injection.count;
    unsigned delivered = injection.delivered, slot = injection.last_slot;
    aster_touch_point_t p = injection.points[slot];
    portEXIT_CRITICAL(&injection_guard);
    printf("TOUCH ready=%u width=%u height=%u slots=%u active=0x%x pending=%u "
           "delivered=%u slot=%u action=%u x=%u y=%u\n",
           ready, (unsigned)io.width, (unsigned)io.height, (unsigned)touch_capacity(),
           active, pending, delivered, slot, (unsigned)p.action, (unsigned)p.x, (unsigned)p.y);
}

int aster_idf_touch_command(int argc, char **argv)
{
    if (argc < 1 || argc > 6)
        return ASTER_EINVAL;
    const char *cmd = argv[0];
    if (argc == 1 && !strcmp(cmd, "state")) {
        inject_state();
        return ASTER_OK;
    }
    if (argc == 1 && !strcmp(cmd, "cancel")) {
        portENTER_CRITICAL(&injection_guard);
        inject_cancel();
        portEXIT_CRITICAL(&injection_guard);
        return ASTER_OK;
    }
    if (!has_touch())
        return ASTER_ENODEV;
    unsigned v[5] = {0};
    for (int i = 1; i < argc; i++) {
        if (!*argv[i])
            return ASTER_EINVAL;
        for (const char *p = argv[i]; *p; p++) {
            if (*p < '0' || *p > '9')
                return ASTER_EINVAL;
            v[i - 1] = v[i - 1] * 10 + (*p - '0');
            if (v[i - 1] > INJECT_MAX_MS)
                return ASTER_EINVAL;
        }
    }
    inject_step_t steps[INJECT_STEPS];
    unsigned n = 0;
    bool swipe = argc == 6 && !strcmp(cmd, "swipe");
    if (swipe || ((argc == 3 || argc == 4) && !strcmp(cmd, "tap"))) {
        unsigned ms = swipe ? v[4] : (argc == 4 ? v[2] : 60);
        if (!ms || v[0] >= io.width || v[1] >= io.height ||
            (swipe && (v[2] >= io.width || v[3] >= io.height)))
            return ASTER_EINVAL;
        steps[n++] = (inject_step_t){v[0], v[1], 0, 0, ASTER_TOUCH_DOWN};
        if (swipe) {
            unsigned moves = (ms + 15) / 16;
            if (moves > INJECT_STEPS - 2)
                moves = INJECT_STEPS - 2;
            for (unsigned i = 1; i <= moves; i++)
                steps[n++] = (inject_step_t){
                    (v[0] * (moves - i) + v[2] * i) / moves,
                    (v[1] * (moves - i) + v[3] * i) / moves,
                    ms * i / moves, 0, ASTER_TOUCH_MOVE};
        }
        steps[n++] = (inject_step_t){.at_ms = ms, .action = ASTER_TOUCH_UP};
    } else {
        if (v[0] >= touch_capacity() || v[1] >= io.width || v[2] >= io.height)
            return ASTER_EINVAL;
        unsigned action;
        if (argc == 4 && !strcmp(cmd, "down"))
            action = ASTER_TOUCH_DOWN;
        else if (argc == 4 && !strcmp(cmd, "move"))
            action = ASTER_TOUCH_MOVE;
        else if (argc == 2 && !strcmp(cmd, "up"))
            action = ASTER_TOUCH_UP;
        else
            return ASTER_EINVAL;
        steps[n++] = (inject_step_t){v[1], v[2], 0, v[0], action};
    }
    int64_t now = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&injection_guard);
    int result = inject_submit(steps, n, now);
    portEXIT_CRITICAL(&injection_guard);
    return result;
}

static bool inject_due(int64_t now)
{
    return injection.count &&
           now - injection.started_ms >= injection.steps[injection.first].at_ms;
}

static bool injection_next(aster_event_t *event, bool blocked)
{
    int64_t now = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&injection_guard);
    injection.ready = has_touch() && !blocked && !aster_idf_stop_is_requested();
    if (!injection.ready || (injection.active && !injection.count &&
                             now - injection.command_ms >= INJECT_IDLE_MS))
        inject_cancel();
    bool emit = inject_due(now);
    if (emit) {
        inject_step_t s = injection.steps[injection.first];
        injection.first = (injection.first + 1) % INJECT_STEPS;
        injection.count--;
        aster_touch_point_t *p = &injection.points[s.slot];
        *event = (aster_event_t){.size = sizeof(*event), .version = 1, .type = ASTER_EVENT_TOUCH};
        event->u.touch.slot = s.slot;
        event->u.touch.action = s.action;
        if (s.action == ASTER_TOUCH_UP) {
            injection.active &= ~(1u << s.slot);
            event->u.touch.x = p->x;
            event->u.touch.y = p->y;
        } else {
            if (s.action == ASTER_TOUCH_DOWN)
                injection.started_ms = now;
            injection.active |= 1u << s.slot;
            event->u.touch.x = s.x;
            event->u.touch.y = s.y;
            aster_idf_map_touch(event);
        }
        *p = (aster_touch_point_t){event->u.touch.x, event->u.touch.y, s.action};
        injection.last_slot = s.slot;
        injection.delivered++;
    }
    injected_more = inject_due(now);
    injected_snapshot = emit || injection.active;
    portEXIT_CRITICAL(&injection_guard);
    return emit;
}
