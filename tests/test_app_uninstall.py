"""Run the app registry, slot selection and uninstall against a fault-injected filesystem."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import test_install_io
from test_waveshare import ROOT

SERVICES = ROOT / 'systems/zephyr/services'


def source():
    mock = test_install_io.InstallIO().program()
    mgr = (SERVICES / 'aster_app_mgr.c').read_text()
    storage = (SERVICES / 'aster_storage.c').read_text()
    header = (SERVICES / 'aster_storage.h').read_text()
    slots = (SERVICES / 'aster_versions.c').read_text()
    return (mock[:mock.index('#define ASTER_OK')] + r'''
#include "aster_app_mgr.h"
#include "aster_perms.h"
#include "aster_versions.h"
#define CONFIG_ASTER_BOARD_ID "osptek-p4-st7102"
#define ASTER_ABI_VERSION 0x50000
#define IS_ENABLED(config) 1
#define LOG_ERR(...)
#define LOG_WRN(...)
#define LOG_INF(...)
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define K_MUTEX_DEFINE(lock) int lock
#define K_FOREVER 0
#define ASTER_DIR "sd/aster"
#define ASTER_APPS_DIR ASTER_DIR "/apps"
static unsigned opens, closes, operation_count, fail_at, crash_at;
static const char *fail_op, *fail_path;
static bool sleeping;
static int leases;
static int aster_power_activity_begin(void) { if (sleeping) return -1; ++leases; return 0; }
static void aster_power_activity_end(void) { assert(leases == 1); --leases; }
static void k_mutex_lock(int *depth, int wait) { (void)wait; ++*depth; }
static void k_mutex_unlock(int *depth) { assert(*depth > 0); --*depth; }
''' + mock[mock.index('#define FS_O_WRITE'):mock.index('static char root')] +
            mock[mock.index('struct fs_file_t'):mock.index('static void aster_storage_app_dir(')] + r'''
static int fs_rename(const char *from, const char *to) {
    if (fault("rename", from)) return result(-EIO);
    return result(rename(from, to) ? -errno : 0);
}
/* Simulate FAT successfully resolving an alias that readdir never returned. */
static int fat_stat(const char *path, struct fs_dirent *st) {
    return fs_stat(!strcmp(path, ASTER_APPS_DIR "/Test.App") ?
                   ASTER_APPS_DIR "/test.app" : path, st);
}
#define fs_stat fat_stat
''' + header[header.index('static inline bool aster_fs_name_valid'):header.index('/* DMA-safe')] +
            slots[slots.index('static uint32_t version_crc_update'):] +
            storage[storage.index('void aster_storage_app_dir('):storage.index('int aster_storage_sandbox(')] +
            mgr[mgr.index('static K_MUTEX_DEFINE(files_lock)'):mgr.index('static int power_guarded_install(')] +
            mgr[mgr.index('static int rmrf('):mgr.index('/* Serial callers')] +
            re.search(r'static struct\s*\{[^{}]*\}\s*pending_install;', mgr).group() + '\n' +
            mgr[mgr.index('int aster_app_mgr_uninstall_ex('):] +
            Path(__file__).with_suffix('.c').read_text())


class AppUninstall(unittest.TestCase):
    def test_registry_and_cleanup(self):
        includes = [ROOT / 'common/include', ROOT / 'common/package', ROOT / 'contract/include', SERVICES]
        program = source()
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / 'uninstall'
            for flags in ([], ['-DASTER_SYSTEM_ESP_IDF']):
                with self.subTest(flags=flags):
                    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                    '-Wno-unused-function', '-fsanitize=address,undefined',
                                    '-fno-sanitize-recover=all', '-no-pie', *flags,
                                    *['-I' + str(path) for path in includes], '-x', 'c', '-',
                                    ROOT / 'common/package/aster_pkg_decode.c', '-o', exe],
                                   input=program, text=True, check=True)
                    subprocess.run([exe], cwd=directory, check=True, timeout=90)


if __name__ == '__main__':
    unittest.main()
