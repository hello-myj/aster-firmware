/* SPDX-License-Identifier: MIT */
#ifndef ASTER_PCM_H
#define ASTER_PCM_H
#include <stdint.h>

/* Firmware-internal, single producer. The service owns the guest handle.
 * All errors are ASTER_* values. Input is interleaved S16LE. */
int aster_pcm_open(uint32_t rate, uint32_t channels, uint32_t capacity_frames,
                   uint32_t prefill_frames);
/* Copies whole frames and returns bytes accepted, or ASTER_EAGAIN if busy. */
int aster_pcm_write(const void *data, uint32_t bytes);
/* State, capacity, queued, accepted, consumed, underruns, output Hz, error.
 * Frame counts are in input frames. Cumulative counters wrap at 2^32. */
int aster_pcm_status(uint32_t out[8]);
/* Drain queued PCM and finite mixed cues. Loops and suspended voices stop
 * at PCM EOF. No new cues are admitted after finish. */
int aster_pcm_finish(void);
/* Cancel immediately, releasing the ring and mixed voices. The player
 * finishes hardware shutdown asynchronously and can serve a new open. */
int aster_pcm_close(void);
#endif
