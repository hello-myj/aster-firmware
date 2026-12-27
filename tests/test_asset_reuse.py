"""Exercise the serial reconstruction, ASTP decoder, real installer and slot commits on host."""
from pathlib import Path
import hashlib
import json
import os
import struct
import subprocess
import tempfile
import unittest

import test_install_io
from test_waveshare import ROOT

SERVICES = ROOT / 'systems/zephyr/services'
BOARD = 'osptek-p4-st7102'


def compile_runner(directory):
    """Use the existing fault-injected filesystem with real ASTP bytes and OpenSSL SHA256."""
    mock = test_install_io.InstallIO().program()
    package = (SERVICES / 'aster_pkg.c').read_text()
    slots = (SERVICES / 'aster_versions.c').read_text()
    program = mock[:mock.index('#define ASTER_OK')] + r'''
#define CONFIG_ASTER_TARGET_ID "riscv"
#define CONFIG_ASTER_AOT_TARGET_ID 2
#define CONFIG_ASTER_BOARD_ID "osptek-p4-st7102"
#define ASTER_SERIAL_REUSE 1
#define ASTER_SYSTEM_ESP_IDF 1
#define ASTER_REQUIRE_AOT 1
#define ASTER_INSTALL_DIR "."
#include "aster_pkg.h"
#include "aster_versions.h"
#include <openssl/sha.h>
''' + mock[mock.index('#define FS_O_WRITE'):mock.index('static int load_file(')] + r'''
#define k_malloc malloc
#define k_free free
#define ASTER_ABI_VERSION 0x50000
static int aster_icon_parse(const void *data, size_t n, void *out) {
 (void)data; (void)n; (void)out; return 0;
}
static unsigned checked;
static int aster_sig_check(const uint8_t *data,size_t size) {
 assert(size>64 && !memcmp(data,"ASTP",4)); checked++;
 return getenv("REJECT_SIGNATURE") ? ASTER_ESIGN : 0;
}
static int reuse_sha256(const uint8_t *data,size_t size,uint8_t hash[32]) {
 return SHA256(data,size,hash) ? 0 : ASTER_EIO;
}
''' + slots[slots.index('static uint32_t version_crc_update'):] + package[
        package.index('static void package_diagnostic('):package.index('/* append "key"')] + (
        package[package.index('static int json_string_field('):package.index('#include "aster_crypto.h"')]
        + package[package.index('#include "aster_asset_reuse.inc"'):]) + r'''
int main(int argc,char **argv) {
 assert(argc==4);
 (void)package_id; (void)revision;
 strcpy(root,"apps");
 pinned_slot=atoi(argv[3]); busy=getenv("BUSY")!=NULL;
 uint64_t missing=0;
 fail_path=getenv("FAIL_PATH");fail_op=getenv("FAIL_OP");
 if(getenv("CRASH")) crash_at=strtoul(getenv("CRASH"),NULL,10);
 int r = !strcmp(argv[1],"install") ? aster_pkg_install_file(argv[2])
                                    : aster_pkg_install_reuse_progress(argv[2],&missing,NULL);
 assert(!lock_depth && opens==closes && allocated==freed);
 printf("%d %llu %u %u\n",r,(unsigned long long)missing,checked,operation_count);
 return 0;
}
'''
    exe = directory / 'reuse'
    includes = [ROOT / 'tests', ROOT / 'common/include', ROOT / 'common/package',
                ROOT / 'contract/include', SERVICES]
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-no-pie',
                    *['-I'+str(path) for path in includes], '-x', 'c', '-',
                    ROOT / 'common/package/aster_pkg_decode.c',
                    '-lcrypto', '-o', exe], input=program, text=True, check=True)
    return exe


def pad(data):
    return data + bytes(-len(data) % 4)


def image(files, version='1', board=BOARD, app_id='test.app', abi='5.0.0', permissions=('fs',)):
    # Independent fixture. Include an opaque signature trailer to test its preservation.
    manifest = json.dumps(dict(id=app_id, version=version, name='Demo', product='aster',
                               target_id='riscv', supported_boards=[board], permissions=permissions,
                               abi=dict(min='5.0', target=abi))).encode()
    wasm, aot = b'\0asm\1\0\0\0', b'\0aot\6\0\0\0'
    names = b''.join(name.encode()+b'\0' for name, _ in files)
    name_pos = 16 + len(files)*12
    data_pos = name_pos + len(pad(names))
    table = struct.pack('<4sHH8x', b'ASTR', 1, len(files))
    for name, data in files:
        table += struct.pack('<III', name_pos, data_pos, len(data))
        name_pos += len(name.encode())+1
        data_pos += len(pad(data))
    w = 72 + len(pad(manifest))
    header = struct.pack('<4sHHI7I24xII', b'ASTP', 1, 72, 5, 72, len(manifest), w, 8, w+8, 8,
                         2, w+16, data_pos)
    return (header + pad(manifest) + wasm + aot + table + pad(names)
            + b''.join(pad(data) for _, data in files) + bytes(range(64)))


def delta(ast, files, mask=0):
    prefix = len(ast)-64-sum(len(pad(b)) for _, b in files)
    return (struct.pack('<4sIIIQ32s40s', b'ARD1', len(ast), prefix, len(files), mask,
                        hashlib.sha256(ast).digest(), BOARD.encode())
            + b''.join(hashlib.sha256(b).digest() for _, b in files)
            + ast[:prefix] + b''.join(pad(b) for i, (_, b) in enumerate(files) if mask & (1 << i))
            + ast[-64:])


class Reuse(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = compile_runner(Path(tmp.name))

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.base = self.work / 'apps/test.app'
        self.active = self.base / '.v0'
        self.files = [('images/a.bin', b'a'*4097), ('b.dat', b'12345'), ('zero', b'')]
        self.old = image(self.files)
        (self.work/'old.ast').write_bytes(self.old)
        self.assertEqual(self.run_host('old.ast', install=True)[0], 0)
        (self.base/'data/save').write_bytes(b'untouched')
        self.new = image(self.files, '2')
        self.packet = delta(self.new, self.files)

    def run_host(self, arg, slot=0, install=False, **env):
        if isinstance(arg, bytes):
            digest = hashlib.sha256(arg).hexdigest()
            (self.work/(digest[:24]+'.ast')).write_bytes(arg)
            arg = digest
        p = subprocess.run([self.exe, 'install' if install else 'reuse', arg, str(slot)],
                           env={**os.environ, **env}, cwd=self.work, capture_output=True,
                           text=True, timeout=10)
        if 'CRASH' in env:
            return p.returncode
        self.assertEqual(p.returncode, 0, p.stderr)
        return tuple(map(int, p.stdout.split()))

    def intact(self):
        self.assertEqual((self.active/'package.ast').read_bytes(), self.old)
        self.assertEqual((self.base/'data/save').read_bytes(), b'untouched')
        self.assertFalse((self.base/'.active1').exists())

    def test_full_match(self):
        self.assertEqual(self.run_host(self.packet)[:3], (0, 0, 1))
        self.assertEqual((self.base/'.v1/package.ast').read_bytes(), self.new)
        self.assertEqual((self.active/'package.ast').read_bytes(), self.old)
        self.assertEqual((self.base/'data/save').read_bytes(), b'untouched')

    def test_changed_and_missing(self):
        previous = self.active/'assets/b.dat'
        for data in (b'1234', b'12346', None):
            if data is None:
                previous.unlink()
            else:
                previous.write_bytes(data)
            self.assertEqual(self.run_host(self.packet)[:3], (-15, 2, 0))
            self.intact()
        self.assertEqual(self.run_host(delta(self.new, self.files, 2))[:3], (0, 0, 1))
        self.assertEqual((self.base/'.v1/package.ast').read_bytes(), self.new)
        self.assertEqual((self.base/'.v1/assets/b.dat').read_bytes(), b'12345')

    def test_last_mask_bit_and_no_unrelated_copies(self):
        files = [self.files[0]] + [(f'item{i}', b'xyz') for i in range(1, 64)]
        target = image(files, '3')
        mask = (1 << 64) - 2
        self.assertEqual(self.run_host(delta(target, files))[:3], (-15, mask, 0))
        self.assertEqual(self.run_host(delta(target, files, mask))[:3], (0, 0, 1))
        self.assertEqual((self.base/'.v1/package.ast').read_bytes(), target)
        self.assertFalse((self.base/'.v1/assets/b.dat').exists())
        self.assertEqual((self.active/'assets/b.dat').read_bytes(), b'12345')

    def test_upload_binding_and_malformed_table(self):
        token = hashlib.sha256(self.packet).hexdigest()
        changed = bytearray(self.packet)
        changed[-1] ^= 1
        (self.work/(token[:24]+'.ast')).write_bytes(changed)
        self.assertEqual(self.run_host(token)[:3], (-14, 0, 0))
        self.assertNotEqual(self.run_host('../old.ast')[0], 0)
        table = self.packet.index(b'ASTR')
        # A corrupt length, a repeated name offset and out-of-range file extents.
        for offset in (table+6, table+16, table+20, table+24, table+28):
            changed = bytearray(self.packet)
            struct.pack_into('<I', changed, offset, 0xffffffff)
            self.assertEqual(self.run_host(bytes(changed))[:3], (-14, 0, 0))
            self.intact()
        self.assertTrue(self.run_host(self.packet[:-1])[0])
        self.intact()

    def test_rejections(self):
        for kw in (dict(board='unknown'), dict(abi='4.7.0'), dict(app_id='bad..id'),
                   dict(app_id='other.app'), dict(permissions=['unknown'])):
            self.assertNotEqual(self.run_host(delta(image(self.files, **kw), self.files))[0], 0)
            self.intact()
        for name in ('../data/save', '/data/save', 'a//b', 'a/./b', 'images/A.BIN', 'IMAGES', 'a./b'):
            files = [self.files[0], (name, b'xyz')]
            self.assertNotEqual(self.run_host(delta(image(files), files))[0], 0)
            self.intact()
        for offset in (0, 4, 8, 12, 16, 24, 56, -1):
            packet = bytearray(self.packet)
            packet[offset] ^= 1
            self.assertNotEqual(self.run_host(bytes(packet))[0], 0)
            self.intact()
        self.assertEqual(self.run_host(self.packet, slot=-1)[:3], (-15, 7, 0))
        self.assertNotEqual(self.run_host(self.packet, slot=1)[0], 0)
        self.assertNotEqual(self.run_host(self.packet, BUSY='1')[0], 0)
        rc, need, checked, _ = self.run_host(self.packet, REJECT_SIGNATURE='1')
        self.assertTrue(rc and not need and checked == 1)
        self.intact()

    def test_interruption_before_commit(self):
        # Crash inside the inactive generation write, then retry from the same active slot.
        rc, need, checked, calls = self.run_host(self.packet, FAIL_OP='write', FAIL_PATH='.v1/package.ast')
        self.assertTrue(rc and not need and checked == 1)
        self.intact()
        self.assertEqual(self.run_host(self.packet, CRASH=str(calls-1)), 77)
        self.assertTrue((self.base/'.v1/.installing').exists())
        self.intact()
        self.assertEqual(self.run_host(self.packet)[0], 0)
        self.assertEqual((self.base/'.v1/package.ast').read_bytes(), self.new)


if __name__ == '__main__':
    unittest.main()
