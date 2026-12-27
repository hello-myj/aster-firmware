/* SPDX-License-Identifier: MIT */
/* Exercise the real worker loop. Check requested sleep lengths independently
 * of host scheduling and only intercept delays made by the VM owner. */
#include "aster_idf_runtime.h"
#include <aster/error.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

static pthread_t owner;
static unsigned ui_ticks, sleeps;
static bool ask_pause, stop_in_wait, polling;

int __real_nanosleep(const struct timespec *, struct timespec *);
int __wrap_nanosleep(const struct timespec *delay, struct timespec *left)
{
    if (!pthread_equal(owner, pthread_self()) || !polling)
        return __real_nanosleep(delay, left);
    assert(stop_in_wait && delay->tv_sec == 0 && delay->tv_nsec > 0 &&
           delay->tv_nsec <= 16000000);
    if (++sleeps == 2)
        aster_idf_request_stop();
    return 0;
}

static void tick(void)
{
    polling = true;
    ++ui_ticks;
    if (ask_pause) {
        assert(!aster_idf_request_pause(true));
        ask_pause = false;
    }
    /* A stale pause should fail the test instead of hanging it. */
    assert(ui_ticks <= 2);
}

static void run(const char *path, const char *id)
{
    aster_launch_transfer_t request = {0};
    snprintf(request.id, sizeof(request.id), "%s", id);
    ui_ticks = sleeps = 0;
    polling = false;
    int status = aster_idf_run_installed(path, &request, 0);
    polling = false;
    assert(status == 0 && !aster_idf_is_running());
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    owner = pthread_self();
    aster_launch_transfer_t request = {.id = "test.errors"};
    aster_idf_clear_stop();
    assert(aster_idf_run_installed("missing/test.errors", &request, 0) == ASTER_ENOENT);
    assert(aster_idf_run_installed(argv[3], &request, 0) == ASTER_ENOMEM);
    assert(aster_idf_run_installed(argv[4], &request, 0) == ASTER_ECORRUPT);
    assert(!aster_idf_is_running() && !aster_idf_stop_is_requested());
    aster_idf_ui_hooks_t hooks = {.tick = tick};
    aster_idf_set_ui_hooks(&hooks);
    aster_idf_clear_stop();
    /* Pause arrives just before the outgoing guest exits in its first event.
     * A handoff does not clear the queue-level stop request between jobs. */
    ask_pause = true;
    run(argv[1], "test.outgoing");
    assert(ui_ticks == 1 && !sleeps);
    run(argv[1], "test.incoming");
    assert(ui_ticks == 1 && !sleeps);
    stop_in_wait = true;
    run(argv[2], "test.slow");
    assert(ui_ticks == 2 && sleeps == 2 && aster_idf_stop_is_requested());
    puts("PASS optional lifecycle, handoff pause isolation and 1 Hz control latency");
    return 0;
}
