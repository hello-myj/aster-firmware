"""Exercise both ABI 5 guest bridges and the actual KV service on a temporary SD volume."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
IDF = ROOT / 'systems/espidf/components'
ZEPHYR = ROOT / 'systems/zephyr'


def section(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start)]


class ApplicationKV(unittest.TestCase):
    def test_namespaces_and_bridges(self):
        idf = (IDF / 'aster_runtime/files.c').read_text()
        zephyr = (ZEPHYR / 'runtime/aster_native.c').read_text()
        storage = (ZEPHYR / 'services/aster_storage.c').read_text()
        with tempfile.TemporaryDirectory() as folder:
            temp = Path(folder)
            sd = temp / 'sd'
            sd.mkdir()
            (temp / 'esp_log.h').write_text('#define ESP_LOG_INFO 3\n')
            (temp / 'esp_heap_caps.h').write_text('#define heap_caps_malloc(n, caps) malloc(n)\n')
            (temp / 'lvgl.h').write_text('static inline void lv_init(void) {}\n')
            (temp / 'mkdir.inc').write_text(section(storage, 'static int ensure_one(',
                                                    'static int ensure_dirs('))
            ports = {
                'zephyr': section(zephyr, 'static uint8_t *buf(', '#include "aster_network_bridge.inc"')
                          + section(zephyr, '/* ============ kv ', '/* ============ appmgr '),
                'idf': section(idf, 'static void *guest(', 'uint32_t aster_idf_path_permissions(')
                       + section(idf, 'static int key(', '#include "services.h"'),
            }
            for port, source in ports.items():
                with self.subTest(port=port):
                    (temp / 'bridge.inc').write_text(source)
                    exe = temp / port
                    subprocess.run([
                        'cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-no-pie',
                        '-DASTER_IDF_HOST_TEST=1', f'-DIDF_BRIDGE={int(port == "idf")}',
                        '-I', temp, '-I', IDF / 'aster_render/compat', '-I', ZEPHYR / 'services',
                        '-I', ZEPHYR / 'core', '-I', ROOT / 'common/package',
                        '-I', ROOT / 'contract/include', ROOT / 'tests/test_app_kv_host.c',
                        ZEPHYR / 'services/aster_kv.c', IDF / 'aster_render/port.c',
                        '-Wl,--wrap=fs_close,--wrap=aster_fs_read_safe,--wrap=aster_fs_write_safe',
                        '-o', exe,
                    ], check=True)
                    subprocess.run([exe], env=dict(os.environ, ASTER_TEST_SD_ROOT=str(sd)),
                                   check=True, timeout=10)
            apps = sd / 'aster/apps'
            self.assertFalse((apps / 'absent').exists())
            self.assertFalse((apps / '__other').exists())
            # Compare case-folded paths as FAT would, even on a case-sensitive host.
            keys = list(apps.glob('*/kv/*'))
            self.assertEqual(len(keys), len({f.relative_to(apps).as_posix().casefold() for f in keys}))
            self.assertEqual(max(len('/SD:/' + f.relative_to(sd).as_posix()) for f in keys), 197)
            for key in keys:
                self.assertRegex(key.name, r'^k[0-9a-f]{1,16}-(?:[0-9a-f]{2}){1,48}$')
            self.assertEqual({p.name for p in (sd / 'aster/system/kv').iterdir()},
                             {'aster.setup.pending', 'aster.goldminer.party.save', 'aster.store.store.url'})


if __name__ == '__main__':
    unittest.main()
