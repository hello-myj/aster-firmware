# SPDX-License-Identifier: MIT
"""Check the optional app profiler against controlled IDF clock and heap data."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'systems/espidf/components/aster_runtime'


class AppProfile(unittest.TestCase):
    def test_samples_and_percentiles(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td)
            (out / 'esp_timer.h').write_text('#include <stdint.h>\nint64_t esp_timer_get_time(void);\n')
            (out / 'esp_heap_caps.h').write_text('''#include <stddef.h>
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_SPIRAM = 2, MALLOC_CAP_8BIT = 4 };
size_t heap_caps_get_free_size(unsigned mask);
size_t heap_caps_get_minimum_free_size(unsigned mask);
''')
            exe = out / 'profile'
            includes = [out, RUNTIME, ROOT / 'contract/include', ROOT / 'common/package',
                        ROOT / 'common/audio', ROOT / 'modules/wamr/core/iwasm/include']
            subprocess.run([
                'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                '-fno-sanitize-recover=all', '-no-pie', '-DCONFIG_ASTER_APP_PROFILE=1',
                *['-I' + str(p) for p in includes], ROOT / 'tests/app_profile_host.c',
                RUNTIME / 'app_profile.c', '-o', exe
            ], check=True)
            lines = subprocess.check_output([exe], text=True, timeout=10).splitlines()

        def rows(key):
            return [{k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', line)}
                    for line in lines if line.startswith('PERF ' + key)]

        frames, heaps, pcm = rows('frames='), rows('heap '), rows('pcm ')
        self.assertEqual([f['frames'] for f in frames], [0, 1, 31, 32, 33, 64])
        self.assertEqual([h['live_frame'] for h in heaps], [0, 1, 1, 32, 32, 32])
        self.assertEqual(len(pcm), len(heaps))
        for f, h in zip(frames, heaps):
            live = h['live_frame']
            self.assertEqual(h['sampled'], int(bool(live)))
            self.assertEqual(h['int_live'], 1000 - live if live else 0)
            self.assertEqual(h['ext_live'], 2000 - live if live else 0)
            self.assertEqual(h['int_low'], 700)
            self.assertEqual(h['ext_after'], h['ext_before'])
            self.assertEqual(h['int_after'], h['int_before'])
            self.assertEqual(f['rc'], 0 if live else -2)
        self.assertEqual(frames[0]['p99_ms'], 0)
        self.assertEqual(frames[1]['p99_ms'], 0)
        self.assertEqual(frames[2]['p95_ms'], 269)
        self.assertEqual(frames[2]['p99_ms'], 269)
        self.assertEqual(frames[3]['p99_ms'], 512)
        self.assertEqual(frames[3]['over_512_ms'], 0)
        self.assertEqual(frames[4]['p99_ms'], 513)
        self.assertEqual(frames[4]['over_512_ms'], 1)
        self.assertEqual(frames[4]['max_gap_us'], 820000)
        self.assertEqual(frames[5]['p99_ms'], 17)
        self.assertEqual(pcm[0]['accepted'], 0)
        self.assertEqual(pcm[1], dict(accepted=800, consumed=750, queued_at_close=50,
                                      underruns=2, error=-7))
        self.assertEqual(pcm[2]['accepted'], 0)
