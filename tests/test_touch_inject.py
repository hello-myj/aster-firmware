"""Run the IDF touch pump and input service without hardware or a WAMR build."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'systems/espidf/components/aster_runtime'


class TouchInjection(unittest.TestCase):
    def test_app_only(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            (out / 'freertos').mkdir()
            (out / 'freertos/FreeRTOS.h').write_text('''#include <pthread.h>
#define portMUX_TYPE pthread_mutex_t
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL(m) pthread_mutex_lock(m)
#define portEXIT_CRITICAL(m) pthread_mutex_unlock(m)
''')
            (out / 'esp_timer.h').write_text('#include <stdint.h>\nint64_t esp_timer_get_time(void);\n')
            # Exercise the real guest dispatch loop, including the system UI gate.
            source = (RUNTIME / 'runtime.c').read_text()
            start = source.index('for (unsigned input_count = 0;')
            (out / 'touch_loop.inc').write_text(source[start:source.index('if (ui_hooks.tick)', start)])
            includes = [out, RUNTIME, ROOT / 'contract/include', ROOT / 'common/package',
                        ROOT / 'modules/wamr/core/iwasm/include']
            cc = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                  *['-I' + str(p) for p in includes], str(RUNTIME / 'graphics.c')]
            exe = out / 'touch'
            subprocess.run([*cc, '-DCONFIG_ASTER_TOUCH_INJECTION=1', '-pthread',
                            '-fsanitize=address,undefined', '-no-pie',
                            str(ROOT / 'tests/test_touch_inject.c'), '-o', exe], check=True)
            log = subprocess.check_output([exe], timeout=10, text=True)
            self.assertIn('active=0x12 pending=0 delivered=3 slot=4 action=2 x=160 y=80', log)
            self.assertIn('ready=0 width=480 height=480 slots=5 active=0x0 pending=0 delivered=0', log)
            # The default build omits both the command and the queue.
            obj = out / 'release.o'
            subprocess.run([*cc, '-c', '-o', obj], check=True)
            self.assertNotRegex(subprocess.check_output(['nm', obj], text=True),
                                r'aster_idf_touch_command|\binjection\b')

    def test_guest_cannot_inject(self):
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / 'cli'
            fixture = (ROOT / 'tests/fixtures/app_cli.c').read_text()
            checks = '''
    assert(RUN("aster app touch state", true) == ASTER_EPERM);
    assert(RUN("aster app touch cancel", true) == ASTER_EPERM);
    assert(RUN("aster app touch tap 1 2", true) < 0);
'''
            includes = ['contract/include', 'common/graphics', 'common/port', 'systems/zephyr/services']
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-',
                            '-DCONFIG_ASTER_TOUCH_INJECTION=1',
                            *['-I' + str(ROOT / p) for p in includes],
                            str(ROOT / 'common/port/aster_cli.c'), '-o', exe],
                           input=fixture[:fixture.rindex('}')] + checks + '}\n', text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)
