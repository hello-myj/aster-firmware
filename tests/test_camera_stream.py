"""Offline camera tests. No video device, board, or embedded OS required."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CameraStream(unittest.TestCase):
    def run_fixture(self, name, sources, headers):
        output = ROOT / "build/p2-camera"
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=output) as temp:
            for header in headers:
                path = Path(temp) / header
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            exe = Path(temp) / name
            command = [
                os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                *shlex.split(os.environ.get("CAMERA_TEST_CFLAGS", "")),
                "-I" + temp, "-Icontract/include", "-Icommon/port", "-Icommon/camera",
                "tests/" + name + ".c", *sources, "-o", str(exe),
            ]
            subprocess.run(command, cwd=ROOT, check=True)
            subprocess.run([str(exe)], cwd=ROOT, check=True, timeout=15)

    def test_guest_bridge(self):
        self.run_fixture("camera_stream_host", [
            "common/camera/aster_camera_stream.c",
            "common/port/aster_device.c", "common/port/aster_os.c",
        ], ["wasm_export.h"])

    def test_s3_producer(self):
        self.run_fixture("camera_driver_host", ["-pthread"], [
            "aster_mem.h", "aster_storage.h", "zephyr/cache.h", "zephyr/device.h",
            "zephyr/drivers/gpio.h", "zephyr/drivers/video.h", "zephyr/fs/fs.h",
            "zephyr/kernel.h", "zephyr/logging/log.h", "zephyr/sys/atomic.h",
        ])


if __name__ == "__main__":
    unittest.main()
