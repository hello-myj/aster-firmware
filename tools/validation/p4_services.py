#!/usr/bin/env python3
"""Exercise ABI 5 on an idle P4C5. Only temporary test IDs are installed."""
import argparse
import hashlib
import re
import secrets
import sys
import time
import zlib
from pathlib import Path

from serial.tools.list_ports import comports

ROOT = Path(__file__).resolve().parents[2]
BOARD = "osptek-p4-st7102"
CASES = ("core", "deny", "mono", "stereo", "spin", "trap", "policy")


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=ROOT.parent / "aster-sdk")
    parser.add_argument("--usb-serial", required=True, help="Serial number of the CH343 bridge")
    parser.add_argument("--cycles", type=int, default=3)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    require(1 <= args.cycles <= 100, "choose 1..100 cycles")
    sdk = args.sdk.resolve()
    sys.path.insert(0, str(sdk / "tools"))
    from aster_send import _probe, open_serial, send_file
    import aster_board
    from deploy import shell_command
    from target_checks import validate_device
    from verify_ast import check

    target = aster_board.get("riscv")
    packages = {}
    for case in CASES:
        ident = "aster.svc." + case
        package = sdk / "build/services/dist/riscv" / (ident + ".ast")
        manifest = check(package, board="riscv")
        require(manifest["id"] == ident and manifest["supported_boards"] == [BOARD]
                and manifest["abi"]["target"] == "5.0.0", "wrong probe package")
        packages[ident] = package
    matches = [p for p in comports() if (p.vid, p.pid, p.serial_number) ==
               (0x1a86, 0x55d3, args.usb_serial)]
    require(len(matches) == 1, "expected one matching CH343 bridge")
    port = matches[0].device
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", encoding="utf-8") as log, \
            open_serial(port, timeout=0.1, write_timeout=5) as link:
        def record(text):
            print(text.strip(), file=log, flush=True)

        def identify():
            pong = _probe(link) or ""
            if not pong:
                time.sleep(4)
                pong = _probe(link) or ""
            validate_device(pong, target)
            require("board=" + BOARD in pong.split() and "abi=5.0" in pong.split()
                    and "drop=crc32" in pong.split(), pong)
            record(pong)

        def shell(cmd):
            reply = shell_command(port, cmd, 20, connection=link)
            record(reply)
            return reply

        def listing():
            reply = shell("aster app list")
            require("APP command result=0" in reply, reply)
            require(not re.search(r"\bstate=[12]\b", reply), "device busy")
            return set(re.findall(r"(?m)^([\w.-]+) \| ", reply))

        def run(case):
            ident = "aster.svc." + case
            start = time.monotonic()
            reply = shell("aster app start " + ident)
            require("started " + ident in reply, reply)
            marker = "APP " + ident + " finished, result="
            while marker not in reply and time.monotonic() - start < 12:
                data = link.read(4096).decode(errors="replace")
                if data:
                    record(data)
                    reply += data
            expected = {"spin": -8, "trap": 1}.get(case, 0)
            ok = "ARMED" if expected else "PASS"
            require("runtime: AOT ready:" in reply and f"svc {case} {ok}" in reply and
                    re.search(re.escape(marker) + str(expected) + r"\b", reply) and
                    not re.search(r"Guru Meditation|Rebooting|ESP-ROM:|svc \w+ FAIL", reply), reply)
            print(f"{case} returned {expected} after {time.monotonic() - start:.2f}s", flush=True)
            time.sleep(0.35)
            identify()

        def permissions():
            ident = "aster.svc.policy"

            def expect(cmd, token):
                reply = shell("aster app " + cmd)
                deadline = time.monotonic() + 5
                while token not in reply and time.monotonic() < deadline:
                    data = link.read(4096).decode(errors="replace")
                    if data:
                        record(data)
                        reply += data
                require(token in reply and "policy FAIL" not in reply, reply)
                return reply

            expect("start " + ident, "policy READY")
            expect("permissions " + ident, "declared=0x81 effective=0x81")
            expect("grant " + ident + " mic", "APP command result=-4")
            expect("revoke " + ident + " pcm", "policy PCM_DENIED")
            expect("permissions " + ident, "effective=0x01 pending=0x00")
            expect("grant " + ident + " pcm", "policy PCM_REOPENED")
            expect("revoke " + ident + " fs", "policy FILE_DENIED")
            reply = expect("grant " + ident + " fs", "APP " + ident + " finished, result=0")
            require("policy PASS" in reply, reply)
            time.sleep(0.35)
            expect("permissions " + ident, "APP command result=-12")
            print("session permissions and stale handles passed", flush=True)

        identify()
        baseline = listing()
        require(not baseline.intersection(packages), "existing probe IDs would be overwritten")
        attempted = set()
        uploads = {}
        try:
            for ident, package in packages.items():
                identify()
                payload = package.read_bytes()
                digest = hashlib.sha256(payload).hexdigest()
                record(f"{ident} sha256={digest}")
                remote = "/SD:/aster/install/" + secrets.token_hex(12) + ".ast"
                record(f"staging {remote} bytes={len(payload)} crc={zlib.crc32(payload):08x}")
                require(send_file(port, package, remote, target=target, connection=link) == "OK",
                        "transfer failed")
                uploads[remote] = (len(payload), zlib.crc32(payload))
                attempted.add(ident)
                reply = shell("aster app install " + remote)
                require("installed OK" in reply, reply)
            require(listing() == baseline.union(packages), "unexpected registry change")
            run("core")
            run("deny")
            permissions()
            run("mono")
            run("stereo")
            shell("mem-dump")
            for cycle in range(args.cycles):
                record(f"Cycle {cycle + 1}")
                for case in ("spin", "mono", "trap", "stereo"):
                    run(case)
                shell("mem-dump")
            run("core")
        finally:
            identify()
            # Only stop our own probes, never an unrelated foreground app.
            snapshot = shell("aster app list")
            active = re.findall(r"(?m)^([\w.-]+) \| .* \| state=[12] \| ", snapshot)
            if len(active) == 1 and active[0] in attempted - baseline:
                shell("aster app stop")
                time.sleep(0.6)
            current = listing()
            for ident in sorted((current - baseline) & attempted):
                reply = shell("aster app uninstall " + ident)
                require("APP command result=0" in reply, reply)
            for remote, (length, crc) in uploads.items():
                reply = shell(f"ASTERDROP {remote} {length} {crc:08x}")
                require(re.search(r"(?m)^DROP 0\s*$", reply), reply)
            require(listing() == baseline, "registry differs after cleanup")
            shell("mem-dump")
        record("PASS P4C5 ABI 5")


if __name__ == "__main__":
    main()
