# SPDX-License-Identifier: MIT
"""Exercise the actual frame clock without sleeping or a hardware timer."""
import unittest
from test_waveshare import ROOT, run_c


class FramePacing(unittest.TestCase):
    def test_phase_debt_and_resets(self):
        header = ROOT / 'systems/espidf/components/aster_runtime/frame_pacing.h'
        run_c('#include "' + header.as_posix() + '"\n' + r'''
#include <assert.h>

int main(void)
{
    const int64_t start = (int64_t)UINT32_MAX * 1000 - 1000;
    for (unsigned fps = 1; fps <= 120; ++fps) {
        frame_pacer_t clock = frame_pacer_start(start, fps);
        for (unsigned frame = 1; frame <= 10 * fps; ++frame) {
            int64_t now = clock.next_us + 4000;
            int64_t wait = frame_pacer_wait(&clock, now, fps);
            assert(wait > 0 && wait <= 1000000);
            assert(now + wait == start + (int64_t)frame * 1000000 / fps);
        }
        assert(clock.fraction == 0);
    }

    /* One slow callback every second, plus the mandatory one-tick yield.
     * The following light callback should be back on schedule. */
    frame_pacer_t clock = frame_pacer_start(start, 60);
    int64_t now = start;
    for (unsigned i = 0; i < 36000; ++i) {
        now += (i % 60 == 30) ? 24500 : 6300;
        int64_t wait = frame_pacer_wait(&clock, now, 60);
        now += wait > 1000 ? wait : 1000;
        if (i % 60 == 59)
            assert(now == start + (int64_t)(i + 1) * 1000000 / 60);
    }

    /* A stall must not trigger a burst of unscheduled catch-up work. */
    now += 500000;
    assert(frame_pacer_wait(&clock, now, 60) < 0);
    assert(clock.next_us == now && !clock.fraction);
    assert(frame_pacer_wait(&clock, now + 5000, 60) == 11666);
    assert(frame_pacer_wait(&clock, now + 17000, 30) == 33333);
    assert(frame_pacer_wait(&clock, now + 21000, 120) == 8333);
    clock = frame_pacer_start(now + 3000000, 60); /* resume */
    assert(frame_pacer_wait(&clock, now + 3006000, 60) == 10666);
    return 0;
}
''')
