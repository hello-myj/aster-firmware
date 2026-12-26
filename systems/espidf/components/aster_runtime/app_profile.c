/* SPDX-License-Identifier: MIT
 * One installed VM, one synchronous display path. Keep all serial output
 * outside the measured interval. Sample the published capability counters
 * without resetting IDF's process-wide heap minima.
 */
#include "app_profile.h"
#include "aster_pcm.h"
#include "graphics.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum { INTERNAL = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
       EXTERNAL = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, OVERFLOW_MS = 513 };
typedef struct {
    unsigned internal, external;
} available_t;

static struct {
    bool active;
    available_t before, live, low, global_min;
    uint64_t first, last, submit_us, callback_us;
    uint32_t frames, live_frame, submits, missed, max_gap_us, max_work_us;
    uint32_t bins[OVERFLOW_MS + 1];
    uint32_t audio_accepted, audio_consumed, audio_pending, underruns;
    int32_t audio_error;
} sample;

static available_t available(void)
{
    return (available_t){heap_caps_get_free_size(INTERNAL), heap_caps_get_free_size(EXTERNAL)};
}

static available_t low_water(void)
{
    return (available_t){heap_caps_get_minimum_free_size(INTERNAL),
                         heap_caps_get_minimum_free_size(EXTERNAL)};
}

void app_profile_begin(void)
{
    memset(&sample, 0, sizeof(sample));
    sample.before = sample.low = available();
    sample.global_min = low_water();
    sample.active = true;
}

static available_t sample_heap(void)
{
    available_t value = available();
    if (value.internal < sample.low.internal)
        sample.low.internal = value.internal;
    if (value.external < sample.low.external)
        sample.low.external = value.external;
    return value;
}

void app_profile_sample(void)
{
    if (sample.active)
        sample_heap();
}

void app_profile_present(uint64_t begin)
{
    if (!sample.active)
        return;
    uint64_t now = esp_timer_get_time();
    sample.submit_us += now - begin;
    if (sample.submits) {
        uint64_t gap = now - sample.last;
        uint64_t bin = (gap + 999) / 1000;
        sample.bins[bin < OVERFLOW_MS ? bin : OVERFLOW_MS]++;
        if (gap > sample.max_gap_us)
            sample.max_gap_us = gap <= UINT32_MAX ? (uint32_t)gap : UINT32_MAX;
    } else {
        sample.first = now;
        aster_idf_graphics_perf_reset();
    }
    sample.last = now;
    sample.submits++;
}

void app_profile_frame(uint64_t us, uint32_t fps)
{
    if (!sample.active)
        return;
    sample.callback_us += us;
    if (us > sample.max_work_us)
        sample.max_work_us = us <= UINT32_MAX ? (uint32_t)us : UINT32_MAX;
    if (fps && us > 1000000u / fps)
        sample.missed++;
    ++sample.frames;
    if (sample.frames == 1 || !(sample.frames % 32)) {
        available_t value = sample_heap();
        /* Keep the first frame for short sessions. Cleanup samples must
         * never overwrite the live reading taken within a frame. */
        if (sample.frames <= 32) {
            sample.live = value;
            sample.live_frame = sample.frames;
        }
    }
}

void app_profile_pcm(void)
{
    uint32_t state[8];
    if (sample.active && !aster_pcm_status(state)) {
        sample.audio_pending += state[2];
        sample.audio_accepted += state[3];
        sample.audio_consumed += state[4];
        sample.underruns += state[5];
        if (!sample.audio_error)
            sample.audio_error = (int32_t)state[7];
    }
}

/* Nearest rank. A result of 513 means >512 ms, not an exact upper edge. */
static unsigned percentile(unsigned pct)
{
    if (sample.submits < 2)
        return 0;
    uint64_t rank = ((uint64_t)(sample.submits - 1) * pct + 99) / 100;
    for (unsigned i = 0; i < OVERFLOW_MS; i++) {
        if (rank <= sample.bins[i])
            return i;
        rank -= sample.bins[i];
    }
    return OVERFLOW_MS;
}

void app_profile_end(int result)
{
    sample.active = false;
    available_t after = available(), low = sample.low, global = low_water();
    if (sample.submits)
        aster_idf_graphics_perf_report();
    printf("PERF frames=%u submits=%u span_us=%llu submit_us=%llu work_us=%llu late=%u "
           "p50_ms=%u p95_ms=%u p99_ms=%u over_512_ms=%u max_gap_us=%u max_work_us=%u rc=%d\n",
           (unsigned)sample.frames, (unsigned)sample.submits,
           (unsigned long long)(sample.last - sample.first), (unsigned long long)sample.submit_us,
           (unsigned long long)sample.callback_us, (unsigned)sample.missed, percentile(50),
           percentile(95), percentile(99), (unsigned)sample.bins[OVERFLOW_MS],
           (unsigned)sample.max_gap_us, (unsigned)sample.max_work_us, result);
    printf("PERF heap sampled=%u live_frame=%u int_before=%u int_live=%u int_low=%u int_after=%u "
           "ext_before=%u ext_live=%u ext_low=%u ext_after=%u\n",
           (unsigned)(sample.live_frame != 0), (unsigned)sample.live_frame,
           sample.before.internal, sample.live.internal, low.internal,
           after.internal, sample.before.external, sample.live.external, low.external, after.external);
    printf("PERF lifetime int_previous=%u int_low=%u ext_previous=%u ext_low=%u\n",
           sample.global_min.internal, global.internal, sample.global_min.external, global.external);
    printf("PERF pcm accepted=%u consumed=%u underruns=%u queued_at_close=%u error=%d\n",
           (unsigned)sample.audio_accepted, (unsigned)sample.audio_consumed,
           (unsigned)sample.underruns, (unsigned)sample.audio_pending, (int)sample.audio_error);
}
