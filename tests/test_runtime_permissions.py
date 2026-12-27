"""Exercise the serial policy and real IDF resource bridges without an IDF build."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RuntimePermissions(unittest.TestCase):
    def test_vm_ownership_and_regrant(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            (out / 'zephyr').mkdir()
            (out / 'zephyr/kernel.h').write_text('''#pragma once
#define IS_ENABLED(x) (x)
#define ARG_UNUSED(x) ((void)(x))
#ifndef K_MSEC
#define K_MSEC(x) (x)
#endif
#define k_sleep(t) ((void)(t))
''')
            storage = (ROOT / 'systems/zephyr/services/aster_storage.c').read_text()
            (out / 'sandbox.inc').write_text(
                storage[storage.index('bool aster_storage_is_music_path('):
                        storage.index('int aster_storage_init(')] +
                storage[storage.index('int aster_storage_sandbox('):])
            includes = ['contract/include', 'common/audio', 'common/port', 'common/graphics',
                        'common/package', 'common/include', 'common/net', 'tests',
                        'systems/zephyr/services', 'systems/zephyr/core',
                        'systems/espidf/components/aster_runtime',
                        'systems/espidf/components/aster_render/compat',
                        'modules/wamr/core/iwasm/include']
            exe = out / 'policy'
            subprocess.run([
                'cc', '-std=c11', '-pthread', '-Wall', '-Wextra', '-Werror', '-g',
                '-DESP_PLATFORM', '-D_POSIX_C_SOURCE=200809L', '-DCONFIG_ASTER_AUDIO=1',
                '-ffunction-sections', '-fdata-sections',
                '-Wl,--gc-sections', '-fsanitize=address,undefined', '-no-pie',
                '-I' + temp, *['-I' + str(ROOT / p) for p in includes],
                str(ROOT / 'tests/test_runtime_permissions.c'),
                str(ROOT / 'tests/test_runtime_permissions_net.c'), '-o', exe,
            ], check=True)
            log = subprocess.check_output([exe], timeout=10, text=True)
            self.assertIn('app=alpha declared=0xff effective=0x7f pending=0x80', log)
            self.assertIn('app=beta declared=0x02 effective=0x02 pending=0x00', log)
            self.assertIn('PASS launch sessions, IPC, IME, generation, file handlers and revocation', log)

    def test_cli_cannot_manage_permissions(self):
        fixture = (ROOT / 'tests/fixtures/app_cli.c').read_text()
        checks = '''
    assert(RUN("aster app permissions alpha", true) == ASTER_EPERM);
    assert(RUN("aster app grant alpha pcm", true) < 0);
    assert(RUN("aster app revoke alpha net", true) < 0);
    assert(RUN("aster app clear-data alpha", true) == ASTER_EPERM);
    assert(RUN("aster app uninstall alpha", true) == ASTER_EPERM);
    /* The guest dispatcher rejects a fifth token before permission dispatch. */
    assert(RUN("aster app uninstall alpha --purge-data", true) == ASTER_EINVAL);
'''
        includes = ['contract/include', 'common/graphics', 'common/port', 'systems/zephyr/services']
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / 'cli'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-',
                            *['-I' + str(ROOT / p) for p in includes],
                            str(ROOT / 'common/port/aster_cli.c'), '-o', exe],
                           input=fixture[:fixture.rindex('}')] + checks + '}\n', text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)
