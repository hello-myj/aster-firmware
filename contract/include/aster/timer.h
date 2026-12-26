/* SPDX-License-Identifier: MIT */
#ifndef ASTER_TIMER_H
#define ASTER_TIMER_H

#include "services.h"

/* 1..86400000 ms, repeat 0 or 1. At most eight live timers per instance.
 * Missed periods are coalesced. Destroy a one-shot after its event as well:
 * its handle remains reserved until destroy or application teardown. */
ASTER_API(12, 1, 4, int32_t, aster_timer_create,
	  (uint32_t period_ms, uint32_t repeat, uint32_t user, aster_handle_t *out), (period_ms, repeat, user, out));
ASTER_API(12, 2, 1, int32_t, aster_timer_destroy, (aster_handle_t timer), (timer));

#endif /* ASTER_TIMER_H */
