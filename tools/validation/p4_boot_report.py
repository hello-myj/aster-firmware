#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Summarize existing ESP32-P4 boot captures offline. Never print raw log lines."""
import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import sys


def address(value):
    return None if value is None else f"0x{value:08x}"


@dataclass(frozen=True)
class Segment:
    base: int
    data: bytes
    executable: bool = False
    padding: int = 0

    def contains(self, addr, size=1):
        return self.base <= addr and addr + size <= self.base + len(self.data)

    def code(self, addr, size=1):
        return self.executable and self.contains(addr, size + self.padding)


def bin_segments(blob):
    """Validate the project's flat, hash-appended P4 bootloader format."""
    if (len(blob) < 64 or len(blob) % 16 or blob[0] != 0xe9 or
            not 1 <= blob[1] <= 16 or blob[12:14] != b"\x12\x00" or blob[23] != 1):
        raise ValueError("unsupported P4 image header")
    if sha256(blob[:-32]).digest() != blob[-32:]:
        raise ValueError("invalid image SHA-256 trailer")
    segments = []
    pos, checksum = 24, 0xef
    for _ in range(blob[1]):
        if pos + 8 > len(blob) - 33:
            raise ValueError("missing image segment header")
        base, length = struct.unpack_from("<II", blob, pos)
        pos += 8
        if (not length or length % 4 or pos + length > len(blob) - 33 or
                base + length > 2**32 or any(base < s.base + len(s.data) and
                                             s.base < base + length for s in segments)):
            raise ValueError("invalid or overlapping image segment")
        data = blob[pos:pos + length]
        segments.append(Segment(base, data))
        for byte in data:
            checksum ^= byte
        pos += length
    if len(blob) - pos - 33 >= 16 or any(blob[pos:-33]) or blob[-33] != checksum:
        raise ValueError("invalid image checksum or padding")
    return struct.unpack_from("<I", blob, 4)[0], segments


def elf_segments(elf, entry, segments):
    """Match each image payload to one RV32 PT_LOAD, excluding ELF-only prefixes."""
    header = struct.Struct("<16sHHIIIIIHHHHHH")
    ph = struct.Struct("<8I")
    if len(elf) < header.size:
        raise ValueError("truncated ELF header")
    h = header.unpack_from(elf)
    offset, count = h[5], h[10]
    if (h[0][:7] != b"\x7fELF\x01\x01\x01" or h[1:5] != (2, 243, 1, entry) or
            h[8:10] != (header.size, ph.size) or offset < header.size or count > 128 or
            offset + count * ph.size > len(elf)):
        raise ValueError("invalid RV32 ELF header or entry mismatch")
    loads = []
    for i in range(count):
        kind, pos, va, pa, size, mem, flags, _ = ph.unpack_from(elf, offset + i * ph.size)
        if kind != 1 or not size:
            continue
        if (va != pa or pos + size > len(elf) or size > mem or va + mem > 2**32 or
                any(va < s.base + len(s.data) and s.base < va + size for s in loads)):
            raise ValueError("unsupported or overlapping ELF load range")
        loads.append(Segment(va, elf[pos:pos + size], bool(flags & 1)))
    verified = []
    for part in segments:
        load = next((s for s in loads if s.contains(part.base)), None)
        if load is None:
            raise ValueError("image segment not in ELF")
        loads.remove(load)
        data = load.data[part.base - load.base:]
        padding = -len(data) % 4
        if data + bytes(padding) != part.data:
            raise ValueError("ELF and image segment contents differ")
        verified.append(Segment(part.base, part.data, load.executable, padding))
    if loads or not any(s.code(entry, 2) for s in verified):
        raise ValueError("unmatched ELF load or non-executable entry")
    return verified


@dataclass
class Loader:
    entry: int
    segments: list
    digest: bytes

    @classmethod
    def verify(cls, blob, elf):
        entry, segments = bin_segments(blob)
        return cls(entry, elf_segments(elf, entry, segments), blob[-32:])

    def describe(self):
        return {
            "image_trailer_sha256": self.digest.hex(),
            "entry": address(self.entry),
            "segments": [
                {"start": address(s.base), "end_exclusive": address(s.base + len(s.data)),
                 "executable": s.executable, "padding_bytes": s.padding} for s in self.segments
            ],
        }

    def inspect(self, pc, ra):
        # RA-4 is a candidate direct call site only. Do not round PC to a
        # nearby function or treat the decoded destination as the fault PC.
        site = ra - 4
        call = None
        code = next((s for s in self.segments if s.code(site, 4)), None)
        if code and site % 2 == 0:
            word = struct.unpack_from("<I", code.data, site - code.base)[0]
            if word & 0xfff == 0xef:  # jal x1, signed J-immediate
                delta = (((word >> 21) & 0x3ff) << 1 | ((word >> 20) & 1) << 11 |
                         ((word >> 12) & 0xff) << 12) - ((word >> 31) << 20)
                target = (site + delta) & 0xffffffff
                call = {"site": address(site), "target": address(target),
                        "target_in_executable_bytes": any(s.code(target) for s in self.segments),
                        "target_equals_pc": target == pc}
        return {"pc_in_loaded_segments": any(s.contains(pc) for s in self.segments),
                "pc_in_executable_bytes": any(s.code(pc) for s in self.segments),
                "ra_minus_4_jal": call}


ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
ROM = re.compile(r"\bESP-ROM:\s*esp32p4\b", re.I)
RESET = re.compile(r"\brst:\s*0x([0-9a-f]{1,8})\b(?:\s*\(([A-Z0-9_]{1,48})\))?", re.I)
LOAD = re.compile(r"\bload:\s*(0x[\da-f]{1,8}),\s*len:\s*(0x[\da-f]{1,8})\b", re.I)
ENTRY = re.compile(r"\bentry\s+(0x[\da-f]{1,8})\b", re.I)
BANNER = re.compile(r"\bboot:\s+ESP-IDF\b.*\b2nd stage bootloader\b", re.I)
APP = re.compile(r"\bboot:\s+Loaded app from partition at offset\s+(0x[\da-f]{1,8})\b", re.I)
MAIN = re.compile(r"\bmain_task:\s+Calling app_main\(\)", re.I)
PANIC = re.compile(r"\bGuru Meditation Error:|\bpanic'ed\b|\bLoad access fault\b", re.I)
REGISTERS = re.compile(r"^\s*(?:M?PC)\s*:\s*(0x[\da-f]{1,8})\s+RA\s*:\s*(0x[\da-f]{1,8})\b", re.I)
ROW = re.compile(r"^\s*(?:0x)?([\da-f]{8}):((?:\s+0x[\da-f]{8}){1,16})\s*$", re.I)
REASONS = {1: "POWERON", 7: "HP_SYS_HP_WDT_RESET", 12: "SW_CPU_RESET"}


def stack_offset(lines, digest):
    """Only contiguous little-endian rows in this panic's stack dump count."""
    start = next((i for i, s in enumerate(lines) if s.strip() == "Stack memory:"), None)
    if start is None:
        return None
    data = bytearray()
    base = None
    for line in lines[start + 1:]:
        match = ROW.fullmatch(line)
        if not match:
            break
        addr = int(match[1], 16)
        if base is None:
            base = addr
        if addr != base + len(data):
            break
        for word in match[2].split():
            data.extend(struct.pack("<I", int(word, 16)))
        # A digest can span several short rows. Search only new windows.
        for pos in range(max(0, addr - base - 28), len(data) - 31, 4):
            if data[pos:pos + 32] == digest:
                return pos
    return None


def fault_evidence(lines, loader):
    # A second panic in a truncated capture must not supply the first
    # panic's registers or missing stack bytes.
    stop = next((i for i, line in enumerate(lines[1:], 1) if PANIC.search(line)), len(lines))
    lines = lines[:stop]
    result = {"kind": "load_access_fault" if "load access fault" in lines[0].lower()
              else "panic"}
    registers = next((m for line in lines if (m := REGISTERS.search(line))), None)
    if registers:
        pc, ra = (int(word, 16) for word in registers.groups())
        result.update(pc=address(pc), ra=address(ra))
    if loader is None:
        return result
    offset = stack_offset(lines, loader.digest)
    if offset is None:
        result["binding"] = "missing_or_unmatched_stack_digest"
    elif not registers:
        result["binding"] = "missing_registers"
    else:
        result.update(binding="matched", stack_digest_offset=offset, **loader.inspect(pc, ra))
    return result


def attempt(lines, start, end, loader):
    marks = {}
    loads = []
    reason, code, entry, app, fault = "UNKNOWN", None, None, None, None
    for i in range(start, end):
        line = lines[i]
        if ROM.search(line):
            marks["rom"] = i + 1
        if m := RESET.search(line):
            marks["reset"] = i + 1
            code = int(m[1], 16)
            # Never echo arbitrary strings supplied as a reset reason.
            tag = (m[2] or "").upper()
            if tag == REASONS.get(code):
                reason = tag
            elif "WDT" in tag:
                reason = "OTHER_WATCHDOG"
        if m := LOAD.search(line):
            loads.append(tuple(int(word, 16) for word in m.groups()))
        if m := ENTRY.search(line):
            marks["entry"] = i + 1
            entry = int(m[1], 16)
        if BANNER.search(line):
            marks["second_stage_banner"] = i + 1
        if m := APP.search(line):
            marks["app_loaded"] = i + 1
            app = int(m[1], 16)
        if MAIN.search(line):
            marks["app_main"] = i + 1
        if "CPU has been reset by WDT" in line:
            marks["watchdog_warning"] = i + 1
        if PANIC.search(line) and fault is None:
            marks["panic"] = i + 1
            after_app = app is not None or "app_main" in marks
            stage = ("after_app_load" if after_app else "after_banner" if
                     "second_stage_banner" in marks else "before_banner_observed")
            prefix_matches = loader and entry == loader.entry and loads == [
                (s.base, len(s.data)) for s in loader.segments]
            fault = fault_evidence(lines[i:end], loader if prefix_matches and not after_app else None)
            fault["stage"] = stage
            if loader and not after_app and not prefix_matches:
                fault["binding"] = "missing_or_unmatched_rom_loads"
    stages = ("rom", "reset", "entry", "second_stage_banner", "app_loaded", "app_main")
    order = [marks.get(key, 0) for key in stages]
    complete = bool(order[0]) and all(a < b for a, b in zip(order, order[1:]))
    return {
        "first_line": start + 1, "last_line": end, "markers": marks,
        "reset_code": code, "reset_reason": reason,
        "watchdog": code == 7 or reason == "OTHER_WATCHDOG" or "watchdog_warning" in marks,
        "entry": address(entry), "second_stage_banner_seen": "second_stage_banner" in marks,
        "app_partition_offset": address(app), "app_loaded_seen": app is not None,
        "app_main_seen": "app_main" in marks, "ordered_boot_markers": complete, "fault": fault,
    }


def parse_capture(raw, loader=None):
    lines = ANSI.sub("", raw.decode("utf-8", errors="replace")).splitlines()
    starts = []
    awaiting_reset = False
    for i, line in enumerate(lines):
        if ROM.search(line):
            starts.append(i)
            awaiting_reset = True
        if RESET.search(line):
            if not awaiting_reset:
                starts.append(i)
            awaiting_reset = False
        elif (awaiting_reset or not starts) and any(
                p.search(line) for p in (LOAD, ENTRY, BANNER, APP, MAIN, PANIC)):
            if not starts:
                starts.append(i)  # preserve a truncated first attempt
            awaiting_reset = False
    runs = [attempt(lines, a, b, loader) for a, b in zip(starts, starts[1:] + [len(lines)])]
    final = runs[-1] if runs else None
    completed = bool(final and final["ordered_boot_markers"] and not final["fault"])
    clean = (len(runs) == 1 and completed and not final["watchdog"] and
             final["reset_reason"] in ("POWERON", "SW_CPU_RESET"))
    return {"clean": clean, "recovered": len(runs) > 1 and completed, "attempts": runs}


def report(files, loader=None):
    unique = {}
    for i, path in enumerate(files, 1):
        raw = path.read_bytes()
        digest = sha256(raw).hexdigest()
        if digest not in unique:
            unique[digest] = {"sha256": digest, "inputs": [], **parse_capture(raw, loader)}
        unique[digest]["inputs"].append(i)
    if not unique:
        raise ValueError("no boot captures found")
    captures = list(unique.values())
    runs = [run for c in captures for run in c["attempts"]]
    superseded = [run for c in captures for run in c["attempts"][:-1]]
    faults = [run["fault"] for run in runs if run["fault"]]
    summary = {
        "input_logs": len(files), "unique_logs": len(captures),
        "duplicate_logs": len(files) - len(captures),
        "clean_logs": sum(c["clean"] for c in captures),
        "nonclean_logs": sum(not c["clean"] for c in captures),
        "multiple_boot_logs": sum(len(c["attempts"]) > 1 for c in captures),
        "recovered_logs": sum(c["recovered"] for c in captures),
        "restarts_without_banner_seen": sum(not r["second_stage_banner_seen"] for r in superseded),
        "restarts_without_app_load_seen": sum(not r["app_loaded_seen"] for r in superseded),
        "attempts": len(runs), "reset_markers": sum(r["reset_code"] is not None for r in runs),
        "power_on": sum(r["reset_reason"] == "POWERON" for r in runs),
        "software_reset": sum(r["reset_reason"] == "SW_CPU_RESET" for r in runs),
        "watchdog": sum(r["watchdog"] for r in runs), "panics": len(faults),
        "before_banner_panics": sum(f["stage"] == "before_banner_observed" for f in faults),
        "matched_faults": sum(f.get("binding") == "matched" for f in faults),
        "unverified_boot_faults": sum("binding" in f and f["binding"] != "matched" for f in faults),
    }
    return {"schema": 1, "summary": summary, "loader": loader.describe() if loader else None,
            "captures": captures}


def inputs(paths):
    files = []
    for path in paths:
        if path.is_dir():
            files.extend(sorted(path.glob("boot-*.log")))
            software = path / "software-restart.log"
            if software.is_file():
                files.append(software)
        else:
            files.append(path)
    return files


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+",
                        help="files or directories with boot-*.log and software-restart.log")
    parser.add_argument("--bin", type=Path, help="P4 bootloader image paired with --elf")
    parser.add_argument("--elf", type=Path, help="corresponding RV32 bootloader ELF")
    parser.add_argument("--json", action="store_true", help="print full JSON on stdout")
    parser.add_argument("--output", type=Path, help="save the report as a .json file")
    parser.add_argument("--require-clean", action="store_true",
                        help="exit 1 unless each capture contains exactly one clean boot")
    args = parser.parse_args(argv)
    if bool(args.bin) != bool(args.elf):
        parser.error("--bin and --elf must be provided together")
    try:
        files = inputs(args.logs)
        loader = Loader.verify(args.bin.read_bytes(), args.elf.read_bytes()) if args.bin else None
        result = report(files, loader)
        data = json.dumps(result, indent=2) + "\n"
        if args.output:
            if args.output.suffix.lower() != ".json" or any(
                    p and p.resolve() == args.output.resolve() for p in [*files, args.bin, args.elf]):
                raise ValueError("output must be a separate .json file")
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(data, encoding="utf-8")
    except OSError:
        parser.error("unable to read an input or write the report")
    except ValueError as exc:
        parser.error(str(exc))
    stats = result["summary"]
    if args.json:
        print(data, end="")
    else:
        print(" ".join(f"{key}={value}" for key, value in stats.items()))
        for capture in result["captures"]:
            status = "clean" if capture["clean"] else "recovered" if capture["recovered"] else "check"
            reasons = " -> ".join(run["reset_reason"] for run in capture["attempts"])
            print(capture["sha256"][:12], status, reasons or "no reset markers")
    if stats["unverified_boot_faults"]:
        print("Bootloader evidence mismatch. Address interpretation withheld.", file=sys.stderr)
        return 2
    return int(args.require_clean and stats["clean_logs"] != stats["unique_logs"])


if __name__ == "__main__":
    raise SystemExit(main())
