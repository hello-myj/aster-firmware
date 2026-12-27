/* SPDX-License-Identifier: MIT */
#ifndef ASTER_TIME_SERVICE_H
#define ASTER_TIME_SERVICE_H

#include <aster/time.h>

/* Internal firmware read; SNTP control remains private to this service. */
int aster_time_read(aster_time_info_t *out);

#if defined(__ZEPHYR__) && defined(CONFIG_SNTP)
/* Called only by the shared HTTPS, WSS and MQTTS worker. */
int aster_time_wait_for_sync(int64_t *deadline_ms);
#endif

#endif /* ASTER_TIME_SERVICE_H */
