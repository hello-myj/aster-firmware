#!/usr/bin/env python3
"""Publish an immutable ABI/target bundle. Never writes into an SDK tree."""
import argparse
import hashlib
import json
import re
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def abi_version():
    """The ABI triple, read from the header that defines it. Derived rather
    than restated: the bundle's api.json, lock.json and the default output
    filename all have to agree with system.h, and a second spelling of the
    number is a second thing to forget."""
    version = (ROOT / "contract/include/aster/system.h").read_text(encoding="utf-8")
    return ".".join(re.search(r'#define\s+ASTER_ABI_' + key + r'\s+(\d+)', version)[1]
                    for key in ("MAJOR", "MINOR", "PATCH"))


def service_contract(files):
    header = files["include/aster/services.h"].decode()
    domains = {name: [] for name in re.findall(r"^\s*X\((aster_\w+_call)\)", header, re.M)}
    signatures = {name: "(iiiiii)i" for name in domains}
    masks = {}
    for sid, gate, mask in re.findall(r"X\((\d+), \w+, (aster_\w+_call), (0x\w+)u\)", header):
        if gate not in domains or int(sid) in masks:
            raise ValueError(f"invalid service binding: {gate} {sid}")
        masks[int(sid)] = int(mask, 16)
        domains[gate].append(int(sid))
    if not domains or not all(domains.values()):
        raise ValueError("empty import domain")

    operations = {}
    routes = set()
    for path, data in sorted(files.items()):
        for sid, op, argc, name in re.findall(
                r"^ASTER_API\((\d+), (\d+), (\d+), \w+, (aster_\w+),", data.decode(), re.M):
            route = int(sid) << 16 | 1 << 8 | int(op)
            if (not 3 <= int(sid) <= 65535 or not 1 <= int(op) <= 31
                    or name in operations or route in routes):
                raise ValueError(f"invalid or duplicate service route: {path} {name}")
            routes.add(route)
            operations[name] = {"route": route, "argc": int(argc)}
    actual = {}
    for route in routes:
        sid, op = route >> 16, route & 255
        actual[sid] = actual.get(sid, 0) | (1 << op)
    if actual != {sid: mask for sid, mask in masks.items() if sid > 2}:
        raise ValueError("service masks do not match public operations")
    return signatures, domains, operations


def permission_bits(root=ROOT):
    header = (root / "systems/zephyr/services/aster_perms.h").read_text(encoding="utf-8")
    bits = {name.lower(): 1 << int(bit) for name, bit in
            re.findall(r"#define\s+ASTER_PERM_(\w+)\s+\(1u << (\d+)\)", header)}
    if len(set(bits.values())) != len(bits) or not bits or max(bits.values()) >= 1 << 32:
        raise ValueError("permissions must have unique bits in a 32-bit mask")
    return bits


def bundle_files():
    files = {p.relative_to(ROOT / "contract").as_posix(): p.read_bytes().replace(b"\r\n", b"\n")
             for p in (ROOT / "contract/include").rglob("*.h")}
    signatures, domains, operations = service_contract(files)
    libc = (ROOT / "modules/wamr/core/iwasm/libraries/libc-builtin/libc_builtin_wrapper.c").read_text(encoding="utf-8")
    table = libc.split("native_symbols_libc_builtin[] = {", 1)[1].split("};", 1)[0]
    names = set(re.findall(r'REG_NATIVE_FUNC\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*,', table))
    names.update(re.findall(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,', table))
    version = (ROOT / "contract/include/aster/system.h").read_text(encoding="utf-8")
    abi = abi_version()
    api = {"schema": 1, "product": "aster", "abi": abi,
           "imports": {"env": sorted(names | signatures.keys())},
           "signatures": signatures, "domains": domains, "operations": operations, "package_format": "ASTP",
           "runtime": {"name": "wamr", "version": "2.4.3"},
           "aot_backends": {"xtensa": "xtensa-esp32s3", "riscv32": "riscv",
                            "thumbv7": "thumb-v7", "thumbv8": "cortex-m", "x86_64": "x86-64"}}
    feature_names = {"GRAPHICS_ACCEL": "graphics-accel", "MEDIA_PLAYER": "media-player", "AUDIO_INPUT": "audio-in", "AUDIO_OUTPUT": "audio-out", "AUDIO_STREAM": "audio-stream", "AUDIO_EFFECTS": "audio-effects", "AUDIO_EFFECTS_MEMORY": "audio-effects-memory"}
    api["feature_bits"] = {feature_names.get(name, name.lower()): int(bit)
                           for name, bit in re.findall(r"#define\s+ASTER_FEATURE_(\w+)\s+(\d+)u", version)}
    api["feature_bits"]["storage.app"] = api["feature_bits"]["filesystem"]
    api["permissions"] = permission_bits()
    files["contract/api.json"] = (json.dumps(api, indent=2) + "\n").encode()
    for path in (ROOT / "hardware").glob("*.json"):
        public = json.loads(path.read_text(encoding="utf-8"))["public"]
        files[f"targets/{path.name}"] = (json.dumps(public, indent=2) + "\n").encode()
    lock = {"schema": 1, "product": "aster", "abi": abi,
            "sha256": {name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())}}
    files["contract/lock.json"] = (json.dumps(lock, indent=2) + "\n").encode()
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path,
                        default=ROOT / f"dist/aster-contract-{abi_version()}.zip")
    args = parser.parse_args()
    from check_docs import check
    check(ROOT)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(bundle_files().items()):
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            archive.writestr(info, data)
    print(args.output)


if __name__ == "__main__":
    main()
