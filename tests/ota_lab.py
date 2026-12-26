"""Offline IDF 6 build and end-to-end host check. No flash or serial operations."""
import os
from pathlib import Path
import subprocess
import sys

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / "boards/osptek_p4/idf"
BUILD = ROOT / "build/p2-ota-lab"


def main():
    if not (PROJECT / "managed_components").is_dir() or not os.environ.get("IDF_PATH"):
        raise SystemExit("Activate IDF 6 and provide the locked components locally first")
    BUILD.mkdir(parents=True, exist_ok=True)
    key = ec.generate_private_key(ec.SECP256R1())
    public = key.public_key().public_bytes(
        serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    # This file is exclusive to the lab. The private key never leaves memory.
    config = BUILD / "lab.config"
    settings = "\n".join((PROJECT / f"sdkconfig.{name}").read_text()
                         for name in ("defaults", "v3", "ota"))
    config.write_text(settings.replace("CONFIG_ASTER_OTA_VERSION=1", "CONFIG_ASTER_OTA_VERSION=2") +
                      f'\nCONFIG_ASTER_OTA_PUBKEY="{public.hex()}"\n'
                      'CONFIG_ASTER_OTA_URL="https://updates.invalid/aster-update.aota"\n')
    env = dict(os.environ, IDF_COMPONENT_CHECK_NEW_VERSION="0",
               IDF_COMPONENT_REGISTRY_URL="http://127.0.0.1:1",
               HTTPS_PROXY="http://127.0.0.1:1", HTTP_PROXY="http://127.0.0.1:1", NO_PROXY="")
    subprocess.run(["idf.py", "-C", str(PROJECT), "-B", str(BUILD),
                    f"-DSDKCONFIG={config}", "-DPROJECT_VER=p2-ota-lab", "build"],
                   env=env, check=True)
    sys.path.insert(0, str(ROOT))
    from tools.ota.package import build_package
    from test_ota import check_real_image

    image = (BUILD / "aster_osptek_p4_bringup.bin").read_bytes()
    boot = BUILD / "bootloader/bootloader.bin"
    package = build_package(image, boot, key)
    check_real_image(package, key.public_key(), boot.read_bytes())
    print(f"Offline OTA lab passed ({len(image)} bytes), ephemeral key discarded")


if __name__ == "__main__":
    main()
