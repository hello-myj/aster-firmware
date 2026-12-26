#!/usr/bin/env python3
"""Sign one Aster P4 application for an approved, installed rollback bootloader."""
import argparse
import getpass
import hashlib
from pathlib import Path
from struct import Struct, unpack_from

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils

MAGIC = b"ASTOTA1\0"
BOARD = b"osptek-p4-st7102".ljust(32, b"\0")
CHIP_P4 = 0x12
DESCRIPTOR = Struct("<8sI32s132s")
MANIFEST = Struct("<8sIIHHHH32s32s32s")


def check_image(data, limit):
    if not 512 <= len(data) <= limit or len(data) % 16:
        raise ValueError("invalid image size")
    chip, _, low, high = unpack_from("<HBHH", data, 12)
    if data[0] != 0xE9 or not 1 <= data[1] <= 16 or chip != CHIP_P4 or low > high:
        raise ValueError("invalid ESP32-P4 image header")
    if data[23] != 1 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise ValueError("missing or invalid IDF image hash")
    return chip, low, high


def approved_bootloader(path):
    # Pin the installed loader, which can be older than the application build.
    config = (path.parent / "config/sdkconfig.h").read_text().splitlines()
    if ("#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1" not in config or
            "#define CONFIG_IDF_TARGET_ESP32P4 1" not in config or
            "#define CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK 1" in config):
        raise ValueError("expected the approved P4 rollback-enabled bootloader build")
    boot = path.read_bytes()
    check_image(boot, 0x6000)
    if path.name != "bootloader.bin" or boot[32] != 0x50:
        raise ValueError("not a P4 bootloader")
    return hashlib.sha256(boot).digest()


def build_package(image, bootloader, key):
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError("expected a P-256 system signing key")
    chip, low, high = check_image(image, 0x600000)
    first_size, app_magic = unpack_from("<II", image, 28)
    magic, release, board, public = DESCRIPTOR.unpack_from(image, 288)
    if (app_magic != 0xABCD5432 or first_size % 4
            or not 256 + DESCRIPTOR.size <= first_size <= len(image) - 32
            or magic != MAGIC or board != BOARD or not 1 <= release <= 0x7fffffff):
        raise ValueError("missing P4 system update descriptor")
    expected = key.public_key().public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    if public != expected.hex().encode().ljust(132, b"\0"):
        raise ValueError("image trust anchor differs from signing key")
    manifest = MANIFEST.pack(MAGIC, len(image), release, chip, low, high, 0, board,
                             approved_bootloader(bootloader), hashlib.sha256(image).digest())
    signature = key.sign(manifest, ec.ECDSA(hashes.SHA256()))
    r, s = utils.decode_dss_signature(signature)
    return manifest + r.to_bytes(32, "big") + s.to_bytes(32, "big") + image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--bootloader", type=Path, required=True,
                        help="installed bootloader.bin with adjacent config/sdkconfig.h")
    parser.add_argument("--key", type=Path, required=True, help="externally managed PEM file")
    parser.add_argument("--ask-passphrase", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        password = getpass.getpass("Key passphrase: ").encode() if args.ask_passphrase else None
        key = serialization.load_pem_private_key(args.key.read_bytes(), password=password)
        package = build_package(args.image.read_bytes(), args.bootloader, key)
        with args.out.open("xb") as output:
            output.write(package)
    except (OSError, TypeError, ValueError) as exc:
        parser.error(str(exc))
    print(f"{args.out}  {len(package)} bytes  sha256={hashlib.sha256(package).hexdigest()}")


if __name__ == "__main__":
    main()
