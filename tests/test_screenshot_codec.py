"""Check RGB565 transfer across padded rows and the raw fallback."""
import base64
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
HARNESS = r"""
#include "aster_screenshot.h"
#include <stdio.h>
#include <stdlib.h>

static int force_raw;

void *aster_psram_alloc(size_t size) { return force_raw ? NULL : malloc(size); }
void aster_psram_free(void *ptr) { free(ptr); }

static void emit(void *context, const char *line)
{
    (void)context;
    puts(line);
}

int main(int argc, char **argv)
{
    (void)argv;
    enum { W = 247, H = 7, STRIDE = 250 };
    uint8_t pixels[H * STRIDE * 2] = {0};
    force_raw = argc > 1;
    for (unsigned y = 0; y < H; y++) {
        for (unsigned x = 0; x < W; x++) {
            uint16_t value = (uint16_t)(0x10a2 + x / 10 + y);
            size_t pos = (y * STRIDE + x) * 2;
            pixels[pos] = value >> 8;
            pixels[pos + 1] = value;
        }
    }
    aster_shot_frame_t frame = {pixels, W, H, STRIDE, true};
    return aster_shot_send(&frame, emit, NULL) ? 0 : 1;
}
"""


@unittest.skipUnless(shutil.which("cc"), "requires a host C compiler")
class ScreenshotCodecTest(unittest.TestCase):
    def test_compressed_and_raw_stream_encode_exact_same_pixels(self):
        expected = b"".join(struct.pack("<H", 0x10a2 + x // 10 + y)
                            for y in range(7) for x in range(247))
        with tempfile.TemporaryDirectory() as directory:
            test = Path(directory)
            source = test / "fixture.c"
            source.write_text(HARNESS, encoding="ascii")
            exe = test / "fixture"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Werror", "-DMINIZ_NO_ARCHIVE_APIS",
                "-DMINIZ_NO_STDIO", "-DMINIZ_NO_TIME",
                "-I", str(ROOT / "common/ui"), "-I", str(ROOT / "systems/zephyr/core"),
                str(source), str(ROOT / "common/ui/aster_screenshot.c"),
                str(ROOT / "modules/imgdec/vendor/miniz.c"), "-o", str(exe),
            ], check=True)
            for codec, args in (("zlib", []), ("raw", ["raw"])):
                with self.subTest(codec=codec):
                    lines = subprocess.check_output([str(exe), *args], text=True).splitlines()
                    kind, header, dimensions, actual, length = lines[0].split()
                    self.assertEqual((kind, header, dimensions, actual), ("SHOT", "hdr", "247x7", codec))
                    payload = b"".join(base64.b64decode(line.split()[3], validate=True)
                                       for line in lines[1:-1])
                    self.assertEqual(len(payload), int(length))
                    self.assertEqual(lines[-1], f"SHOT end {zlib.crc32(payload):08x}")
                    self.assertEqual(payload if args else zlib.decompress(payload), expected)
