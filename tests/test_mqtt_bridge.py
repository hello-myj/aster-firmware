"""Actual bounded MQTT/HTTP/TCP service with real loopback and wire faults."""
import pathlib
import subprocess
import tempfile
import unittest
ROOT = pathlib.Path(__file__).resolve().parents[1]
class MqttBridgeTests(unittest.TestCase):
    def run_transport(self, tls=False):
        with tempfile.TemporaryDirectory() as folder:
            binary = str(pathlib.Path(folder) / 'mqtt-service')
            build = subprocess.run(['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L',
                '-Wall', '-Wextra', '-Werror', '-no-pie', '-g', '-fsanitize=address,undefined',
                *(['-DASTER_MQTT_TLS_TEST=1'] if tls else []),
                '-I' + str(ROOT / 'tests'), '-I' + str(ROOT / 'contract/include'),
                '-I' + str(ROOT / 'systems/zephyr/core'),
                '-I' + str(ROOT / 'systems/zephyr/services'), '-I'+str(ROOT/'common/include'), '-I'+str(ROOT/'common/package'), '-I'+str(ROOT/'common/net'),
                str(ROOT / 'tests/mqtt_bridge_host.c'),
                str(ROOT / 'common/net/aster_http_codec.c'),
                str(ROOT / 'common/net/aster_mqtt_codec.c'),
                '-o', binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([binary], capture_output=True, text=True, timeout=45)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('exit cleanup OK', result.stdout)

    def test_guest_boundaries_and_lifecycle(self):
        self.run_transport()

    def test_guest_boundaries_with_tls(self):
        self.run_transport(tls=True)
