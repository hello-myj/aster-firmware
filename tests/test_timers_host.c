/* SPDX-License-Identifier: MIT */
/* Mock time and VM memory. Use the IDF timer service or the Zephyr timer
 * handlers and dispatch loop, including changes made during a callback. */
#include <assert.h>
#include "guest_timers.h"
#include "services.h"

static uint8_t ram[32];
static uint64_t now, frame_at;
static unsigned hits[ASTER_TIMER_MAX], work_ms;
static uint32_t handles[ASTER_TIMER_MAX];
static void deliver(const aster_event_t *event);

wasm_module_inst_t wasm_runtime_get_module_inst(wasm_exec_env_t env)
{
    return (wasm_module_inst_t)env;
}

bool wasm_runtime_get_app_addr_range(wasm_module_inst_t inst, uint64_t off, uint64_t *lo,
                                     uint64_t *hi)
{
    (void)inst;
    if (lo) *lo = 0;
    if (hi) *hi = sizeof(ram);
    return off < sizeof(ram);
}

void *wasm_runtime_addr_app_to_native(wasm_module_inst_t inst, uint64_t off)
{
    (void)inst;
    assert(off < sizeof(ram));
    return ram + off;
}

#ifdef TEST_IDF
#include "timers.h"
int64_t esp_timer_get_time(void) { return (int64_t)now * 1000; }

static int create(uint32_t ms, uint32_t repeat, uint32_t user, uint32_t out)
{
    return aster_idf_svc_timers(NULL, ASTER_OP_aster_timer_create, ms, repeat, user, out, 0);
}
static int cancel(uint32_t id)
{
    return aster_idf_svc_timers(NULL, ASTER_OP_aster_timer_destroy, id, 0, 0, 0, 0);
}
static void clear_timers(void) { aster_idf_timers_cleanup(); }
static void dispatch(void)
{
    unsigned cursor = 0;
    aster_event_t event;
    while (aster_idf_next_timer(&event, &cursor, frame_at))
        deliver(&event);
}
#else
typedef struct { aster_guest_timers_t timers; bool quit; } aster_app_ctx_t;
static aster_app_ctx_t app;
#define k_uptime_get() now
#define ctx_of(env) ((aster_app_ctx_t *)(env))
#include "zephyr_services.inc"

static int create(uint32_t ms, uint32_t repeat, uint32_t user, uint32_t out)
{
    return n_timer_create((wasm_exec_env_t)&app, ms, repeat, user, out);
}
static int cancel(uint32_t id)
{
    return n_timer_destroy((wasm_exec_env_t)&app, id);
}
static void clear_timers(void) { memset(&app, 0, sizeof(app)); }
static void deliver_event(aster_app_ctx_t *ctx, const aster_event_t *ev)
{
    assert(ctx == &app);
    deliver(ev);
}
static void dispatch(void)
{
    aster_app_ctx_t *ctx = &app;
#include "zephyr_events.inc"
}
#endif

static void add(unsigned user, unsigned ms, unsigned repeat)
{
    /* Packed guest memory need not be 32-bit aligned. */
    assert(create(ms, repeat, user, 1) == ASTER_OK);
    memcpy(&handles[user], ram + 1, 4);
    assert((handles[user] & 0xff000000u) == ASTER_HTYPE_TIMER);
}

static int replace;

static void deliver(const aster_event_t *event)
{
    unsigned user = event->u.timer.user;
    assert(event->size == sizeof(*event) && event->version == 1);
    assert(event->timestamp_ms == frame_at && event->type == ASTER_EVENT_TIMER);
    assert(user < ASTER_TIMER_MAX && event->u.timer.id == handles[user]);
    ++hits[user];
    if (user == 0 && replace >= 0) {
        /* Either reuse the dispatching slot or cancel a not-yet-delivered
         * sibling. A later callback can advance time beyond the new due date. */
        uint32_t stale = handles[replace];
        assert(cancel(stale) == ASTER_OK);
        add(2, 1, 0);
        assert(handles[2] != stale && cancel(stale) == ASTER_EBADF);
        replace = -1;
    }
    now += work_ms;
}

static void frame(uint64_t ms)
{
    frame_at = now = ms;
    dispatch();
}

static void start(void)
{
    clear_timers();
    memset(hits, 0, sizeof(hits));
    now = work_ms = 0;
    replace = -1;
}

int main(void)
{
    start();
    assert(create(0, 0, 0, 4) == ASTER_EINVAL);
    assert(create(86400001, 0, 0, 4) == ASTER_EINVAL);
    assert(create(1, 2, 0, 4) == ASTER_EINVAL);
    assert(create(1, 0, 0, 0) == ASTER_EINVAL);
    assert(create(1, 0, 0, sizeof(ram) - 3) == ASTER_EINVAL);
    assert(create(1, 0, 0, UINT32_MAX) == ASTER_EINVAL);
    assert(cancel(0) == ASTER_EBADF);
    assert(create(86400000, 0, 0, sizeof(ram) - 4) == ASTER_OK);
    uint32_t previous;
    memcpy(&previous, ram + sizeof(ram) - 4, 4);

    for (unsigned cost = 0; cost <= 1; ++cost) {
        start();
        work_ms = cost;
        for (unsigned i = 0; i < ASTER_TIMER_MAX; ++i)
            add(i, 1, i == 0);
        assert(cancel(previous) == ASTER_EBADF);
        assert(cancel(ASTER_HTYPE_FILE | 1) == ASTER_EBADF);
        for (unsigned i = 0; i < 10; ++i)
            frame(1 + i * 16);
        assert(hits[0] == 10);
        for (unsigned i = 1; i < ASTER_TIMER_MAX; ++i)
            assert(hits[i] == 1);
        assert(create(1, 0, 0, 4) == ASTER_ENOSPC);
        assert(cancel(handles[1]) == ASTER_OK && cancel(handles[1]) == ASTER_EBADF);
        add(1, 1, 0);
        frame(161);
        assert(hits[1] == 2);
    }

    for (int victim = 0; victim <= 1; ++victim) {
        start();
        add(0, 1, 0);
        add(1, 1, 0);
        replace = victim;
        work_ms = 2;
        frame(1);
        assert(hits[0] == 1 && hits[1] == (unsigned)!victim && !hits[2]);
        frame(17);
        frame(33);
        assert(hits[2] == 1 && cancel(handles[2]) == ASTER_OK);
    }

    start();
    add(0, 10, 1);
    frame(45);
    frame(49);
    assert(hits[0] == 1);
    frame(50);
    frame(5000000001ULL);
    frame(5000000009ULL);
    assert(hits[0] == 3);
    frame(5000000010ULL);
    assert(hits[0] == 4);

    /* Exercise the 24-bit boundary without a multi-million-iteration test. */
    aster_guest_timers_t bank = {0};
    uint32_t serial = ASTER_TIMER_SERIAL_MAX - 1, a, b;
    assert(!aster_guest_timer_create(&bank, &serial, 1, 1, 0, 0, &a));
    assert(!aster_guest_timer_create(&bank, &serial, 1, 1, 0, 0, &b));
    assert(a != b && b == (ASTER_HTYPE_TIMER | 1));
    bank.issued = ASTER_TIMER_SERIAL_MAX;
    assert(aster_guest_timer_create(&bank, &serial, 1, 1, 0, 0, &b) == ASTER_ENOSPC);
    return 0;
}
