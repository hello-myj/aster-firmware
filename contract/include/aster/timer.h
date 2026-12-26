/* SPDX-License-Identifier: MIT */
#ifndef ASTER_TIMER_H
#define ASTER_TIMER_H

#include "services.h"

/* One-shot or repeating timer; fires ASTER_EVENT_TIMER on the app event loop. */
ASTER_API(12, 1, 4, int32_t, aster_timer_create,
	  (uint32_t period_ms, uint32_t repeat, uint32_t user, aster_handle_t *out), (period_ms, repeat, user, out));
ASTER_API(12, 2, 1, int32_t, aster_timer_destroy, (aster_handle_t timer), (timer));

#endif /* ASTER_TIMER_H */
