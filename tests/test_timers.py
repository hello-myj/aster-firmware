# SPDX-License-Identifier: MIT
"""Run identical guest-facing timer cases against both firmware ports."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
IDF = ROOT / 'systems/espidf/components/aster_runtime'
ZEPHYR = ROOT / 'systems/zephyr/runtime'


def part(source, first, stop):
    text = (ZEPHYR / source).read_text(encoding='utf-8')
    start = text.index(first)
    return text[start:text.index(stop, start)]


class Timers(unittest.TestCase):
    def test_guest_timer_ports(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out / 'esp_timer.h').write_text('#include <stdint.h>\nint64_t esp_timer_get_time(void);\n')
            (out / 'zephyr_services.inc').write_text(
                part('aster_native.c', '/* ============ timer', '/* ============ display'))
            (out / 'zephyr_events.inc').write_text(
                part('aster_runtime.c', '/* 2) timers */', '/* 2b)'))
            include = [out, IDF, ROOT / 'contract/include', ROOT / 'systems/shared/port',
                       ROOT / 'modules/wamr/core/iwasm/include']
            for port in ('idf', 'zephyr'):
                with self.subTest(port=port):
                    exe = out / port
                    files = [ROOT / 'tests/test_timers_host.c']
                    if port == 'idf':
                        files.append(IDF / 'timers.c')
                    subprocess.run([
                        'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-no-pie',
                        '-DTEST_' + port.upper(), *['-I' + str(p) for p in include],
                        *files, '-o', exe,
                    ], check=True)
                    subprocess.run([exe], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
