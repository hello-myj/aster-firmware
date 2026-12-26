/* SPDX-License-Identifier: MIT */
#include "app_profile.h"
#include "esp_heap_caps.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

static int64_t now;
static unsigned used;

int64_t esp_timer_get_time(void) { return now; }
size_t heap_caps_get_free_size(unsigned mask)
{
    assert(mask == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) ||
           mask == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return ((mask & MALLOC_CAP_INTERNAL) ? 1000 : 2000) - used;
}
size_t heap_caps_get_minimum_free_size(unsigned mask)
{
    return (mask & MALLOC_CAP_INTERNAL) ? 500 : 1400;
}
void aster_idf_graphics_perf_reset(void) {}
void aster_idf_graphics_perf_report(void) {}
int aster_pcm_status(uint32_t words[8])
{
    const uint32_t status[] = {2, 2400, 25, 400, 375, 1, 48000, (uint32_t)-7};
    memcpy(words, status, sizeof(status));
    return 0;
}

int main(void)
{
    const unsigned counts[] = {0, 1, 31, 32, 33, 64};
    for (unsigned test = 0; test < sizeof(counts) / sizeof(counts[0]); ++test) {
        unsigned n = counts[test];
        app_profile_begin();
        for (unsigned i = 1; i <= n; ++i) {
            used = i;
            if (n == 31)
                now += 268025;
            else if (n == 32)
                now += 512000;
            else if (n == 33 && i == n)
                now += 820000;
            else
                now += 16667;
            app_profile_present((uint64_t)now - 200);
            app_profile_frame(7300, 60);
        }
        if (n == 1) {
            app_profile_pcm();
            app_profile_pcm();
        }
        used = 300;
        app_profile_sample(); /* Teardown can change the low, never the live sample. */
        used = 0;
        app_profile_end(n ? 0 : -2);
        app_profile_frame(10000, 60);
        app_profile_pcm();
    }
    return 0;
}
