#!/usr/bin/env python3
"""Check public board metadata against an ESP-IDF or Zephyr build."""
import argparse
import json
import re
import shlex
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FEATURES = {"display": "DISPLAY", "touch": "TOUCH", "mouse": "MOUSE", "keyboard": "KEYS",
            "camera": "CAMERA", "audio-in": "AUDIO_IN", "audio-out": "AUDIO_OUT",
            "wifi": "WIFI", "bluetooth": "BT", "accelerometer": "ACCEL", "gyroscope": "GYRO",
            "filesystem": "FILESYSTEM", "storage.app": "FILESYSTEM", "rtc": "RTC",
            "psram": "PSRAM", "framebuffer": "FRAMEBUFFER"}
AOT_IDS = {"xtensa": 1, "riscv32": 2, "thumbv7": 3, "thumbv8": 4, "x86_64": 5}


def check_idf(target, build):
    """Read the actual target config and runtime translation unit, never run build commands."""
    config = json.loads((build / "config/sdkconfig.json").read_bytes())
    for key, expected in (("ASTER_BOARD_ID", target["board_id"]), ("IDF_TARGET", target["soc"]),
                          ("IDF_TARGET_ARCH", target["cpu"])):
        if config.get(key) != expected:
            raise ValueError(f"hardware identity drift: expected {key}={expected}")
    for edge in ("width", "height"):
        if config.get("ASTER_DISPLAY_" + edge.upper()) != target["display"][edge]:
            raise ValueError("display geometry differs from published target: " + edge)
    # Several IDF features are CMake definitions and have no sdkconfig entry.
    commands = json.loads((build / "compile_commands.json").read_bytes())
    runtime = [c for c in commands if c["file"].replace("\\", "/").endswith(
               "/aster_runtime/runtime.c")]
    if len(runtime) != 1:
        raise ValueError("expected one IDF runtime compilation entry")
    args = runtime[0].get("arguments") or shlex.split(runtime[0]["command"])
    defines = dict(arg[2:].split("=", 1) for arg in args if arg.startswith("-D") and "=" in arg)
    if defines.get("CONFIG_ASTER_TARGET_ID", "").strip('"') != target["cpu"]:
        raise ValueError("firmware platform id differs from CPU arch")
    if (not config.get("WAMR_ENABLE_AOT") or defines.get("ASTER_REQUIRE_AOT") != "1" or
            defines.get("CONFIG_ASTER_AOT_TARGET_ID") != str(AOT_IDS[target["aot_target"]])):
        raise ValueError("AOT configuration differs from published target")
    advertised = set(target["capabilities"])
    actual = {name for name, key in (("network", "CONFIG_ASTER_NET"),
              ("http", "CONFIG_ASTER_HTTP"), ("tls", "CONFIG_ASTER_HTTP_TLS"),
              ("mqtt", "CONFIG_ASTER_MQTT"), ("websocket", "CONFIG_ASTER_WEBSOCKET"),
              ("media-player", "ASTER_IDF_MEDIA_PLAYER")) if defines.get(key) == "1"}
    if config.get("SPIRAM"):
        actual.add("psram")
    if actual - advertised:
        raise ValueError(f"capability drift: unlisted {sorted(actual - advertised)}")


def check(target_id, build=None):
    record = json.loads((ROOT / "hardware" / f"{target_id}.json").read_bytes())
    target = record["public"]
    build = build or ROOT / "build/firmware"
    if target["system"] == "esp-idf":
        check_idf(target, build)
        print("PASS target contract:", target_id)
        return
    text = (build / "zephyr/.config").read_text(encoding="utf-8")
    config = dict(re.findall(r'^CONFIG_(\w+)=(.*)$', text, re.M))
    selected_symbol = record["build"]["kconfig"]
    if config.get(selected_symbol) != "y":
        raise ValueError(f"hardware identity drift: expected CONFIG_{selected_symbol}=y for {target_id}")
    actual = {name for name, key in FEATURES.items() if config.get("ASTER_HAS_" + key) == "y"}
    if not actual <= set(target["capabilities"]):
        raise ValueError(f"capability drift: configured={sorted(actual)} published={target['capabilities']}")
    platform_ids = {"xtensa": "xtensa", "riscv32": "riscv", "riscv64": "riscv",
                    "arm": "arm", "x86_64": "x86"}
    if config.get("ASTER_TARGET_ID") != json.dumps(platform_ids[target["cpu"]]):
        raise ValueError("firmware platform id differs from CPU arch")
    cpu_symbols = {"xtensa": "XTENSA", "riscv32": "RISCV", "riscv64": "RISCV",
                   "arm": "ARM", "x86_64": "X86"}
    if config.get("ASTER_CPU_ARCH_" + cpu_symbols[target["cpu"]]) != "y":
        raise ValueError("CPU differs from published target")
    if int(config["ASTER_AOT_TARGET_ID"]) != AOT_IDS[target["aot_target"]]:
        raise ValueError("reference target AOT ID mismatch")
    if "display" in actual:
        # Read the selected display node, not arbitrary width values from other peripherals.
        dts = (build / "zephyr/zephyr.dts").read_text(encoding="utf-8")
        chosen = re.search(r'zephyr,display\s*=\s*&([^;]+);', dts)
        if not chosen:
            raise ValueError("missing chosen display")
        node = re.search(r'\b' + re.escape(chosen[1].strip()) + r':\s*[^\{]+\{([^}]+)', dts)
        if not node:
            raise ValueError("cannot resolve chosen display node")
        for edge in ("width", "height"):
            value = re.search(r'\b' + edge + r'\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s*>', node[1])
            if not value or int(value[1], 0) != target["display"][edge]:
                raise ValueError("display geometry differs from published target: " + edge)
    print("PASS target contract:", target_id)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--hardware", choices=sorted(p.stem for p in (ROOT / "hardware").glob("*.json")))
    args = parser.parse_args()
    if not args.hardware:
        from firmware import hardware
        args.hardware = hardware()["public"]["id"]
    check(args.hardware, args.build_dir)
