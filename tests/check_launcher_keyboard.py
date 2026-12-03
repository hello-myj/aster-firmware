#!/usr/bin/env python3
"""Exercise the launcher keyboard against real LVGL without firmware or an SDK."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    ui = ROOT / "systems/zephyr/ui"
    lvgl = ROOT / "third_party/lvgl"
    excluded = {"libs", "uefi", "rtthread", "micropython"}
    sources = [path for path in (lvgl / "src").rglob("*.c")
               if not excluded.intersection(path.relative_to(lvgl / "src").parts)]
    sources += [lvgl / "src/libs/bin_decoder/lv_bin_decoder.c", lvgl / "src/libs/rle/lv_rle.c"]
    with tempfile.TemporaryDirectory(prefix="aster-launcher-keyboard-") as tmp:
        program = Path(tmp) / "keyboard"
        subprocess.run([
            "cc", "-std=gnu11", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
            "-DASTER_KEYBOARD_STANDALONE", "-DCONFIG_ASTER_LVGL_MEM_KB=256",
            "-DLV_LVGL_H_INCLUDE_SIMPLE", f'-DLV_CONF_PATH="{ui}/lv_conf.h"',
            *[f"-I{path}" for path in (lvgl, ui, ui / "launcher", ROOT / "systems/zephyr/core")],
            str(ROOT / "tests/launcher_keyboard_host.c"), str(ui / "launcher/keyboard.c"),
            *map(str, sources), "-lm", "-o", str(program),
        ], check=True)
        subprocess.run([str(program)], check=True, timeout=5)


if __name__ == "__main__":
    main()
