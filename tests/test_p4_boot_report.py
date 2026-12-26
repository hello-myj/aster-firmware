# SPDX-License-Identifier: MIT
"""Synthetic boot records and RV32 metadata. No serial port or build tree needed."""
from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from io import StringIO
import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/validation"))
import p4_boot_report as boot


def fixture(word=0x004000ef):
    # Single segment, two tail bytes of zero padding in the image only.
    code = struct.pack("<IIH", 0x13, word, 1)
    image = bytearray(24)
    image[:2] = b"\xe9\x01"
    struct.pack_into("<I", image, 4, 0x1000)
    image[12], image[23] = 0x12, 1
    image.extend(struct.pack("<II", 0x1000, 12) + code + bytes(2))
    checksum = 0xef
    for value in code:
        checksum ^= value
    image.extend(bytes(3) + bytes([checksum]))
    image.extend(sha256(image).digest())
    elf = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 243, 1, 0x1000,
                      52, 0, 0, 52, 32, 1, 40, 0, 0)
    elf += struct.pack("<8I", 1, 84, 0x1000, 0x1000, 10, 10, 5, 4) + code
    return bytes(image), elf


def panic(digest):
    words = [f"0x{n:08x}" for n in struct.unpack("<8I", digest)]
    return ("Guru Meditation Error: Core 0 panic'ed (Load access fault)\n"
            "PC : 0x00002000  RA : 0x00001008\nStack memory:\n"
            "00003000: 0x11223344 " + " ".join(words[:3]) + "\n"
            "00003010: " + " ".join(words[3:]) + "\n")


ROM = "ESP-ROM:esp32p4-test\n"
POWER = "rst:0x1 (POWERON),boot:0x0\n"
WDT = "rst:0x7 (HP_SYS_HP_WDT_RESET),boot:0x0\n"
SW = "rst:0xc (SW_CPU_RESET),boot:0x0\nCore0 Saved PC:0x12345678\n"
LOAD = "load:0x1000,len:0xc\nentry 0x1000\n"
BANNER = "\x1b[32mI (31) boot: ESP-IDF test 2nd stage bootloader\x1b[0m\n"
APP = "I (373) boot: Loaded app from partition at offset 0x30000\n"
MAIN = "I (721) main_task: Calling app_main()\n"
COMPLETE = LOAD + BANNER + APP + MAIN


def cli(files, *args):
    output, errors = StringIO(), StringIO()
    with patch.object(Path, "read_bytes", autospec=True, side_effect=lambda p: files[p.name]), \
            redirect_stdout(output), redirect_stderr(errors):
        try:
            status = boot.main(list(args))
        except SystemExit as exc:
            status = exc.code
    return status, output.getvalue(), errors.getvalue()


class BootReport(unittest.TestCase):
    def setUp(self):
        self.image, self.elf = fixture()
        self.loader = boot.Loader.verify(self.image, self.elf)
        self.first = ROM + POWER + LOAD + panic(self.image[-32:])
        self.recovery = ROM + WDT + COMPLETE

    def test_counts_each_attempt_and_recovery_stays_nonclean(self):
        raw = (self.first + self.recovery).replace("\n", "\r\n").encode()
        result = boot.parse_capture(raw, self.loader)
        self.assertFalse(result["clean"])
        self.assertTrue(result["recovered"])
        early, recovered = result["attempts"]
        self.assertEqual(early["reset_reason"], "POWERON")
        self.assertFalse(early["second_stage_banner_seen"])
        self.assertFalse(early["app_loaded_seen"])
        self.assertEqual(early["last_line"] + 1, recovered["first_line"])
        self.assertTrue(recovered["watchdog"])
        self.assertTrue(recovered["ordered_boot_markers"])
        self.assertEqual(recovered["app_partition_offset"], "0x00030000")
        self.assertIsNone(recovered["fault"])
        fault = early["fault"]
        self.assertEqual(fault["stage"], "before_banner_observed")
        self.assertEqual(fault["stack_digest_offset"], 4)
        self.assertFalse(fault["pc_in_loaded_segments"])
        self.assertFalse(fault["pc_in_executable_bytes"])
        self.assertEqual(fault["ra_minus_4_jal"]["target"], "0x00001008")
        self.assertFalse(fault["ra_minus_4_jal"]["target_equals_pc"])

    def test_truncation_missing_rom_and_out_of_order_markers(self):
        clean = ROM + SW + COMPLETE
        self.assertTrue(boot.parse_capture(clean.encode())["clean"])
        for text in ("", ROM, ROM + POWER + LOAD, POWER + COMPLETE, self.recovery,
                     ROM + POWER + LOAD + APP + BANNER + MAIN, clean + ROM,
                     self.first + WDT + COMPLETE, panic(self.image[-32:]) + clean,
                     clean + "Guru Meditation Error: access fault\n"):
            with self.subTest(text=text[:32]):
                self.assertFalse(boot.parse_capture(text.encode())["clean"])
        third = boot.parse_capture((self.first + WDT + LOAD + clean).encode())["attempts"]
        self.assertEqual(len(third), 3)
        self.assertFalse(third[1]["app_loaded_seen"])

    def test_mismatching_stack_or_rom_loads_never_decode_a_call(self):
        for text in (self.first.replace("00003010:", "00003014:"),
                     self.first.replace("len:0xc", "len:0x8"),
                     self.first.replace("entry 0x1000", "entry 0x1002"),
                     self.first.replace("Stack memory:", "irrelevant text"),
                     self.first.split("Stack memory:")[0] + self.recovery + panic(self.image[-32:]),
                     self.first.split("Stack memory:")[0] + panic(self.image[-32:]),
                     ROM + POWER + LOAD + panic(sha256(self.image).digest())):
            fault = boot.parse_capture(text.encode(), self.loader)["attempts"][0]["fault"]
            self.assertNotEqual(fault["binding"], "matched")
            self.assertNotIn("ra_minus_4_jal", fault)
            self.assertNotIn("pc_in_loaded_segments", fault)
        after = boot.parse_capture((ROM + POWER + COMPLETE +
                                    panic(self.image[-32:])).encode(), self.loader)
        fault = after["attempts"][0]["fault"]
        self.assertEqual(fault["stage"], "after_app_load")
        self.assertNotIn("binding", fault)

    def test_reject_corrupt_artifacts(self):
        for index in (0, 1, 12, 23, 28, 44, 47):
            edited = bytearray(self.image[:-32])
            edited[index] ^= 1
            with self.assertRaises(ValueError):
                boot.Loader.verify(edited + sha256(edited).digest(), self.elf)
        for index in (0, 5, 18, 24, 28, 44, 56, 60, 68, 76, 84):
            edited = bytearray(self.elf)
            edited[index] ^= 1
            with self.assertRaises(ValueError):
                boot.Loader.verify(self.image, edited)
        with self.assertRaises(ValueError):
            boot.Loader.verify(self.image[:-32] + bytes(32), self.elf)
        for end in range(len(self.elf)):
            with self.assertRaises(ValueError):
                boot.Loader.verify(self.image, self.elf[:end])

    def test_jal_direction_and_executable_bounds(self):
        inspection = boot.Loader.verify(*fixture(0xffdff0ef)).inspect(0x1000, 0x1008)
        self.assertTrue(inspection["ra_minus_4_jal"]["target_equals_pc"])
        self.assertTrue(inspection["pc_in_executable_bytes"])
        for pc in (0x0fff, 0x100a, 0x100c):
            self.assertFalse(self.loader.inspect(pc, 0x1008)["pc_in_executable_bytes"])
        for ra in (0, 0x1004, 0x1007, 0x100c):
            self.assertIsNone(self.loader.inspect(0x2000, ra)["ra_minus_4_jal"])

    def test_cli_deduplication_sanitization_and_exit_status(self):
        secret = "PASSWORD_EXAMPLE"
        text = self.first + self.recovery + "wifi " + secret + " C:/private/root\n"
        files = {"private.log": text.encode(), "copy.log": text.encode(),
                 "good.log": (ROM + SW + COMPLETE).encode(), "image": self.image, "elf": self.elf}
        args = ("--json", "--require-clean", "--bin", "image", "--elf", "elf")
        status, output, errors = cli(files, "private.log", "copy.log", "good.log", *args)
        self.assertEqual(status, 1)
        self.assertEqual(errors, "")
        for hidden in (secret, "private", "11223344", "Saved PC", "12345678"):
            self.assertNotIn(hidden, output)
        data = json.loads(output)
        self.assertEqual(data["captures"][0]["inputs"], [1, 2])
        for key, value in {"input_logs": 3, "unique_logs": 2, "duplicate_logs": 1,
                           "attempts": 3, "recovered_logs": 1, "clean_logs": 1, "watchdog": 1,
                           "restarts_without_banner_seen": 1, "matched_faults": 1}.items():
            self.assertEqual(data["summary"][key], value)
        self.assertEqual(cli(files, "good.log", *args)[0], 0)
        self.assertEqual(cli(files, "private.log")[0], 0)
        files["private.log"] = self.first.replace("00003010:", "00003014:").encode()
        self.assertEqual(cli(files, "private.log", *args)[0], 2)
        files["elf"] = b"invalid"
        rc, out, errors = cli(files, "private.log", *args)
        self.assertEqual((rc, out), (2, ""))
        self.assertNotIn("private", errors)


if __name__ == "__main__":
    unittest.main()
