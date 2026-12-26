"""Compile actual native bridge + transport, exercising hostile guest arguments."""
import pathlib
import subprocess
import tempfile
import unittest
ROOT = pathlib.Path(__file__).resolve().parents[1]

class NetworkBridge(unittest.TestCase):
    def build_run(self, source, *flags):
        with tempfile.TemporaryDirectory() as directory:
            exe = str(pathlib.Path(directory) / 'bridge')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-g', '-no-pie', *flags,
                '-I'+str(ROOT/'tests'), '-I'+str(ROOT/'contract/include'),
                '-I'+str(ROOT/'systems/zephyr/core'), '-I'+str(ROOT/'systems/zephyr/services'), '-I'+str(ROOT/'common/include'), '-I'+str(ROOT/'common/package'), '-I'+str(ROOT/'common/net'),
                str(ROOT/'tests'/source), '-o', exe], check=True)
            subprocess.run([exe], check=True, timeout=20)

    def test_native_ownership_bounds_and_cleanup(self):
        self.build_run('net_bridge_host.c')

    def test_network_disabled(self):
        self.build_run('net_unified_bridge_host.c', '-DASTER_TEST_NO_NET=1')
