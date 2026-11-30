"""Exercise the optional raster kernel and APP CLI with native fixtures."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AppExtensions(unittest.TestCase):
    def run_fixture(self, compiler, flags, source, *implementation):
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "fixture"
            includes = ["contract/include", "common/graphics", "common/port",
                        "systems/zephyr/services"]
            subprocess.run([compiler, *flags, "-Wall", "-Wextra", "-Werror",
                            *["-I" + str(ROOT / path) for path in includes],
                            str(ROOT / "tests/fixtures" / source),
                            *[str(ROOT / path) for path in implementation],
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_rgb565_clipping_formats_and_atomic_output(self):
        self.run_fixture("c++", ["-std=c++17", "-O2", "-fsanitize=undefined"],
                         "raster565.cpp", "common/graphics/aster_raster565.cpp")

    def test_cli_commands_and_permission_boundaries(self):
        self.run_fixture("cc", ["-std=c11"], "app_cli.c", "common/port/aster_cli.c")
