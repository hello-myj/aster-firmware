"""Compile the production AOTA receiver and provide a two-slot flash adapter."""
import ctypes as c
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
try:
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    from tools.ota import package
except ModuleNotFoundError as exc:
    if exc.name != "cryptography":
        raise
    raise unittest.SkipTest("Run OTA tests with IDF 6 Python (cryptography required)") from exc

OK, STATE, INPUT, SIGNATURE, TARGET, VERSION, SIZE, FLASH, DIGEST, IMAGE, SELECT = range(11)
Ptr, Bool, Size, U32, U16, Byte = c.c_void_p, c.c_bool, c.c_size_t, c.c_uint32, c.c_uint16, c.c_uint8
Confirm, Rollback = c.CFUNCTYPE(Bool), c.CFUNCTYPE(None)


class Descriptor(c.Structure):
    _fields_ = [("magic", c.c_char * 8), ("version", U32),
                ("board", c.c_char * 32), ("public", c.c_char * 132)]


class Target(c.Structure):
    _fields_ = [("identity", c.POINTER(Descriptor)), ("running", Byte), ("boot", Byte),
                ("next", Byte), ("valid", Bool), ("capacity", U32), ("secure_version", U32),
                ("chip", U16), ("revision", U16), ("loader", Byte * 32)]


class Ops(c.Structure):
    _fields_ = [("read", c.CFUNCTYPE(c.c_int, Ptr, Ptr, Size)),
                ("finish", c.CFUNCTYPE(Bool, Ptr)),
                ("verify", c.CFUNCTYPE(Bool, Ptr, Ptr, Ptr)),
                ("begin", c.CFUNCTYPE(Bool, Ptr, U32)),
                ("write", c.CFUNCTYPE(Bool, Ptr, U32, Ptr, Size)),
                ("verify_staged", c.CFUNCTYPE(Bool, Ptr, Ptr, U32, Ptr, Ptr)),
                ("abort", c.CFUNCTYPE(None, Ptr)),
                ("validate", c.CFUNCTYPE(Bool, Ptr, U32)),
                ("select", c.CFUNCTYPE(Bool, Ptr))]


def compile_receiver(directory):
    core = ROOT / "common/update"
    lib = Path(directory) / "update.so"
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-shared",
                    "-fPIC", str(core / "update.c"), "-o", str(lib)], check=True)
    receiver = c.CDLL(str(lib))
    receiver.aster_update_receive.argtypes = [c.POINTER(Target), c.POINTER(Ops), Ptr, Ptr]
    receiver.aster_update_receive.restype = c.c_int
    receiver.aster_update_trial.argtypes = [Bool, Confirm, Rollback]
    receiver.aster_update_trial.restype = Bool
    return receiver


def run_idf_fixture(name, fragments, *flags):
    """Build the selected production callbacks with local IDF fault injectors."""
    harness = (ROOT / f"tests/ota_{name}.c").read_text()
    for key, code in fragments.items():
        harness = harness.replace(f"/* {key} */", code)
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / f"{name}.c"
        path.write_text(harness)
        core = ROOT / "common/update"
        ports = ROOT / "systems/espidf/components"
        exe = Path(tmp) / name
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", str(core), "-I", str(ports / "aster_update"),
                        "-I", str(ports / "aster_connectivity"), str(path),
                        str(core / "update.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


def public_hex(public):
    return public.public_bytes(serialization.Encoding.X962,
                               serialization.PublicFormat.UncompressedPoint).hex().encode()


class Device:
    def __init__(self, receiver, public, loader):
        self.receiver, self.public = receiver, public
        self.descriptor = Descriptor(package.MAGIC, 1, package.BOARD, public_hex(public))
        self.target = Target(c.pointer(self.descriptor), 0, 0, 1, True, 0x600000, 0,
                             package.CHIP_P4, 302, (Byte * 32).from_buffer_copy(
                                 hashlib.sha256(loader).digest()))
        self.slots = [b"working-1", b"unused"]
        self.trial = False
        self.events = []

    def receive(self, data, fault=""):
        self.data, self.cursor, self.fault = data, 0, fault
        ops = Ops(*(callback(getattr(self, name)) for name, callback in Ops._fields_))
        return self.receiver.aster_update_receive(self.target, ops, None, c.create_string_buffer(4096))

    def read(self, _, dst, length):
        payload = self.data[self.cursor:self.cursor + min(length, 317)]
        c.memmove(dst, payload, len(payload))
        self.cursor += len(payload)
        return len(payload)

    def finish(self, _):
        return self.cursor == len(self.data)

    def verify(self, _, raw, signature):
        sig = c.string_at(signature, 64)
        der = utils.encode_dss_signature(int.from_bytes(sig[:32], "big"),
                                         int.from_bytes(sig[32:], "big"))
        try:
            self.public.verify(der, c.string_at(raw, 120), ec.ECDSA(hashes.SHA256()))
            return True
        except InvalidSignature:
            return False

    def begin(self, _, size):
        self.events.append("begin")
        if self.fault == "erase":
            return False
        self.slots[self.target.next] = bytearray(b"\xff" * size)
        return True

    def write(self, _, offset, data, length):
        self.events.append(offset)
        slot = self.slots[self.target.next]
        if self.fault == "write" and offset > 512 or self.fault == "prefix" and not offset:
            return False
        slot[offset:offset + length] = c.string_at(data, length)
        if self.fault == "flash-bit" and offset == 512:
            slot[offset] ^= 1
        return True

    def verify_staged(self, _, prefix, size, digest, scratch):
        self.events.append("hash")
        slot = self.slots[self.target.next]
        actual = hashlib.sha256(c.string_at(prefix, 512) + slot[512:size]).digest()
        return actual == c.string_at(digest, 32) and slot[:512] == b"\xff" * 512

    def abort(self, _):
        self.events.append("abort")

    def validate(self, _, size):
        self.events.append("validate")
        slot = self.slots[self.target.next]
        return (self.fault != "image" and len(slot) == size and
                hashlib.sha256(slot[:-32]).digest() == slot[-32:])

    def select(self, _):
        self.events.append("select")
        if self.fault == "select":
            return False
        self.target.boot = self.target.next
        return True

    def reboot(self):
        # Model IDF NEW -> PENDING_VERIFY and reset before confirmation.
        if self.trial:
            self.rollback()
        if self.target.running != self.target.boot:
            self.target.running = self.target.boot
            self.target.next = 1 - self.target.running
            self.trial = True
            self.target.valid = False

    def rollback(self):
        self.events.append("rollback")
        self.target.running = self.target.boot = self.target.next
        self.target.next = 1 - self.target.running
        self.trial = False
        self.target.valid = True

    def check(self, healthy, confirmation=True):
        def confirm():
            self.events.append("confirm")
            if confirmation:
                self.trial = False
                self.target.valid = True
                self.descriptor.version = struct.unpack_from("<I", self.slots[self.target.boot], 296)[0]
            return confirmation

        return self.receiver.aster_update_trial(healthy, Confirm(confirm), Rollback(self.rollback))


def check_real_image(data, public, loader):
    with TemporaryDirectory() as directory:
        device = Device(compile_receiver(directory), public, loader)
        result = device.receive(data)
        if result != OK or device.slots[1] != data[184:] or device.slots[0] != b"working-1":
            raise RuntimeError(f"signed IDF image rejected or miswritten, status={result}")
        device.reboot()
        if not device.trial or not device.check(True) or device.receive(data) != VERSION:
            raise RuntimeError("trial confirmation or replay rejection failed")


def fake_image(key, version=2, loader=False):
    data = bytearray(10240)
    data[0], data[1], data[23] = 0xE9, 1, 1
    struct.pack_into("<HBHH", data, 12, package.CHIP_P4, 0, 300, 399)
    struct.pack_into("<II", data, 28, len(data) - 80, 0x50 if loader else 0xABCD5432)
    if not loader:
        package.DESCRIPTOR.pack_into(data, 288, package.MAGIC, version, package.BOARD,
                                     public_hex(key.public_key()))
    data[-32:] = hashlib.sha256(data[:-32]).digest()
    return bytes(data)


@unittest.skipUnless(shutil.which("cc"), "C11 host compiler required")
class TestOTA(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.receiver = compile_receiver(tmp.name)
        cls.key = ec.generate_private_key(ec.SECP256R1())
        cls.boot = Path(tmp.name) / "bootloader.bin"
        cls.boot.write_bytes(fake_image(cls.key, loader=True))
        (cls.boot.parent / "config").mkdir()
        (cls.boot.parent / "config/sdkconfig.h").write_text(
            "#define CONFIG_IDF_TARGET_ESP32P4 1\n#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1\n")
        cls.image = fake_image(cls.key)
        cls.good = package.build_package(cls.image, cls.boot, cls.key)

    def device(self):
        return Device(self.receiver, self.key.public_key(), self.boot.read_bytes())

    def test_two_upgrades_switch_slots_only_after_hash_and_validation(self):
        d = self.device()
        self.assertEqual(d.receive(self.good), OK)
        self.assertEqual(d.slots, [b"working-1", self.image])
        self.assertEqual(d.events, ["begin", 512, 4608, 8704, "hash", 0, "validate", "select"])
        self.assertEqual(d.receive(self.good), STATE)
        d.reboot()
        self.assertEqual(d.receive(self.good), STATE)
        self.assertTrue(d.check(True))
        self.assertEqual(d.receive(self.good), VERSION)
        image3 = fake_image(self.key, 3)
        self.assertEqual(d.receive(package.build_package(image3, self.boot, self.key)), OK)
        d.reboot()
        self.assertTrue(d.check(True))
        self.assertEqual((d.target.running, d.descriptor.version), (0, 3))
        self.assertEqual(d.slots, [image3, self.image])

    def test_malformed_wrong_signer_or_missing_key(self):
        for at in (0, 8, 56, 88, 120, 183):
            with self.subTest(offset=at):
                bad = bytearray(self.good)
                bad[at] ^= 1
                d = self.device()
                self.assertEqual(d.receive(bytes(bad)), SIGNATURE)
                self.assertFalse(d.events)
        d = self.device()
        d.public = ec.generate_private_key(ec.SECP256R1()).public_key()
        self.assertEqual(d.receive(self.good), SIGNATURE)
        d.descriptor.public = b""
        self.assertEqual(d.receive(self.good), STATE)
        self.assertFalse(d.events)

    def test_wrong_board_chip_revision_loader_size_or_state(self):
        for field, value, code in (("chip", 9, TARGET), ("revision", 299, TARGET),
                                   ("revision", 400, TARGET), ("capacity", 10239, SIZE),
                                   ("valid", False, STATE), ("next", 0, STATE),
                                   ("next", 2, STATE), ("boot", 1, STATE), ("secure_version", 1, IMAGE)):
            with self.subTest(field=field, value=value):
                d = self.device()
                setattr(d.target, field, value)
                self.assertEqual(d.receive(self.good), code)
                self.assertFalse(d.events)
        d = self.device()
        d.descriptor.board = b"other"
        self.assertEqual(d.receive(self.good), TARGET)
        d = self.device()
        d.target.loader[6] ^= 1
        self.assertEqual(d.receive(self.good), TARGET)
        self.assertFalse(d.events)

    def test_embedded_metadata_must_match_manifest(self):
        for offset in (0, 12, 15, 17, 23, 28, 32, 288, 296, 300, 332):
            with self.subTest(offset=offset):
                bad = bytearray(self.good)
                bad[184 + offset] ^= 0xff
                d = self.device()
                self.assertEqual(d.receive(bytes(bad)), IMAGE)
                self.assertFalse(d.events)

    def test_reject_downgrade_and_replay_before_erase(self):
        for version in (2, 3):
            d = self.device()
            d.descriptor.version = version
            self.assertEqual(d.receive(self.good), VERSION)
            self.assertFalse(d.events)

    def test_cut_stream_and_trailing_data_leave_running_slot_intact(self):
        for end in (0, 119, 150, 184, 695, 696, 4096, 5000, len(self.good) - 1, len(self.good) + 1):
            with self.subTest(end=end):
                d = self.device()
                self.assertEqual(d.receive((self.good + b"!")[:end]), INPUT)
                self.assertNotIn(0, d.events)
                self.assertNotIn("select", d.events)
                d.reboot()
                self.assertEqual(d.slots[d.target.running], b"working-1")

    def test_corrupted_transfer_and_readback_do_not_publish_esp_header(self):
        bad = bytearray(self.good)
        bad[-80] ^= 1
        for data, fault in ((bytes(bad), ""), (self.good, "flash-bit")):
            d = self.device()
            self.assertEqual(d.receive(data, fault), DIGEST)
            self.assertEqual(d.events[-1], "abort")
            self.assertEqual(d.slots[1][0], 0xff)
            self.assertEqual(d.target.boot, 0)

    def test_erase_write_validation_or_selection_errors(self):
        for fault, code in (("erase", FLASH), ("write", FLASH), ("prefix", FLASH),
                            ("image", IMAGE), ("select", SELECT)):
            with self.subTest(fault=fault):
                d = self.device()
                self.assertEqual(d.receive(self.good, fault), code)
                d.reboot()
                self.assertEqual(d.slots[d.target.running], b"working-1")
                self.assertEqual(d.events.count("abort"), int(fault in ("write", "prefix")))

    def test_trial_crash_self_test_or_commit_failure_roll_back(self):
        for fault in ("reset", "self-test", "commit"):
            with self.subTest(fault=fault):
                d = self.device()
                self.assertEqual(d.receive(self.good), OK)
                d.reboot()
                self.assertTrue(d.trial)
                if fault == "reset":
                    d.reboot()
                else:
                    self.assertFalse(d.check(fault != "self-test", False))
                self.assertEqual(d.slots[d.target.running], b"working-1")
                self.assertEqual(d.events[-1], "rollback")
                self.assertEqual("confirm" in d.events, fault == "commit")

    def test_idf_trial_only_confirms_a_trusted_healthy_boot_before_timeout(self):
        # Compile the actual board-facing trial callbacks with deterministic
        # substitutes for the IDF timer, boot-state and reboot primitives.
        source = (ROOT / "systems/espidf/components/aster_update/update.c").read_text()
        trial = source[source.index("static bool confirm(void)"):source.rindex("#endif")]
        run_idf_fixture("trial", {"TRIAL": trial})

    def test_network_and_repl_failures_block_the_p4_boot_check(self):
        source = (ROOT / "systems/espidf/components/aster_connectivity/wifi.c").read_text()
        board = (ROOT / "boards/osptek_p4/idf/main/main.c").read_text()
        fragments = {"NETWORK": source[source.index("int aster_idf_network_start(void)"):],
                     "BOARD": board[board.index("int network = aster_idf_network_start();"):
                                    board.rindex("}")]}
        for usb in (0, 1):
            with self.subTest(usb=usb):
                run_idf_fixture("network", fragments, f"-DCONFIG_ESP_CONSOLE_USB_SERIAL_JTAG={usb}")

    def test_idf_guard_refuses_format_and_rechecks_each_blocking_call(self):
        source = (ROOT / "systems/espidf/components/aster_update/update.c").read_text()

        def fragment(start, end):
            return source[source.index(start):source.index(end)]

        run_idf_fixture("io", {
            "SESSION": fragment("typedef struct {", "static bool import_key("),
            "SOURCE": fragment("static bool open_source(", "static bool hash_partition("),
            "FLASH": fragment("static void abort_write(", "static bool identify("),
            "INSTALL": fragment("static aster_update_result_t install(", "static int command("),
        })

    def test_signer_rejects_mismatched_keys_wrong_loader_and_invalid_image(self):
        for other_key in (ec.generate_private_key(ec.SECP256R1()),
                          ec.generate_private_key(ec.SECP384R1())):
            with self.assertRaises(ValueError):
                package.build_package(self.image, self.boot, other_key)
        for image in (b"", self.image[:-1], self.image[:-32] + bytes(32),
                      self.boot.read_bytes(), fake_image(self.key, 0)):
            with self.assertRaises(ValueError):
                package.build_package(image, self.boot, self.key)
        with TemporaryDirectory() as location:
            path = Path(location) / "bootloader.bin"
            path.write_bytes(self.boot.read_bytes())
            (path.parent / "config").mkdir()
            (path.parent / "config/sdkconfig.h").write_text("#define CONFIG_IDF_TARGET_ESP32P4 1\n")
            with self.assertRaises(ValueError):
                package.build_package(self.image, path, self.key)


if __name__ == "__main__":
    unittest.main()
