/* SPDX-License-Identifier: MIT */
#ifndef ASTER_APP_H
#define ASTER_APP_H

#include "services.h"
#include "event.h"

/*
 * App lifecycle exports (design doc sec.6). All optional except init+event:
 * the Runtime calls whichever exist.
 *
 *   int  aster_app_init(void)         -> 0 == ASTER_OK to accept launch
 *   void aster_app_start(void)
 *   void aster_app_pause(void)
 *   void aster_app_resume(void)
 *   void aster_app_stop(void)
 *   void aster_app_destroy(void)
 *   void aster_app_event(const aster_event_t *)
 *
 * Implemented in C by the app; exported from the module. Use ASTER_APP_EXPORT
 * (build.py requires init and event, and exports the other hooks if defined).
 */

#if defined(__wasm__)
#define ASTER_APP_EXPORT __attribute__((visibility("default")))
#else
#define ASTER_APP_EXPORT
#endif

/* Ask the Runtime to tear the app down (returns nothing; app is stopped). */
#if defined(__wasm32__)
static inline void aster_app_exit(int32_t code) { (void)aster_svc_exit(code); }
#else
void aster_app_exit(int32_t code);
#endif

/* Frame events default to 30 Hz. Zero restores 30, higher than 60 clamps to 60. */
ASTER_API(3, 5, 1, int32_t, aster_app_set_framerate, (uint32_t fps), (fps));

/* Monotonic milliseconds, modulo 2^32. */
#if defined(__wasm32__)
static inline uint32_t aster_time_now_ms(void)
{
	return (uint32_t)aster_sys_call(ASTER_ROUTE(ASTER_SVC_CORE, ASTER_SVC_NOW_MS), 0, 0, 0, 0, 0);
}
#else
uint32_t aster_time_now_ms(void);
#endif

/* Log: level = aster_log_level_t, msg = utf-8 bytes (no NUL needed). */
#if defined(__wasm32__)
static inline void aster_log(uint32_t level, const char *msg, uint32_t len)
{
	while (len) {
		uint32_t n = len > 256 ? 256 : len;
		if (ASTER_BUFFER(aster_sys_call, ASTER_SVC_CORE, ASTER_SVC_LOG, level, msg, n, 0, 0) < 0)
			break;
		msg += n;
		len -= n;
	}
}
#else
void aster_log(uint32_t level, const char *msg, uint32_t len);
#endif

#endif /* ASTER_APP_H */
