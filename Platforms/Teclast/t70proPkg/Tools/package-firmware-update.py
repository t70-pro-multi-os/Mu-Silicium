#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the ARM64 Windows launcher and bundle a validated T70 firmware image."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import runpy
import struct
import tempfile
from zipfile import ZipFile, ZIP_DEFLATED

PKG = Path(__file__).resolve().parents[1]
REPO = PKG.parents[2]
APP = PKG / "Applications/FirmwareUpdate"


def sha256(text):
    if not re.fullmatch("[0-9a-f]{64}", text):
        raise argparse.ArgumentTypeError("expected a lowercase SHA-256 digest")
    return text


def require_arm64(path, subsystem):
    data = path.read_bytes()
    if data[:2] != b"MZ" or len(data) < 128:
        raise ValueError(f"{path.name}: expected a PE executable")
    pe = struct.unpack_from("<I", data, 60)[0]
    if (data[pe:pe + 4] != b"PE\0\0" or pe + 94 > len(data) or
            struct.unpack_from("<H", data, pe + 4)[0] != 0xAA64 or
            struct.unpack_from("<H", data, pe + 92)[0] != subsystem):
        raise ValueError(f"{path.name}: wrong PE machine or subsystem")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--efi", type=Path, required=True)
    p.add_argument("--image", type=Path, required=True)
    p.add_argument("--previous-sha256", type=sha256, required=True)
    p.add_argument("--image-sha256", type=sha256, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()

    image = args.image.read_bytes()
    partition_bytes = 64 * 1024 * 1024
    if (image[:8] != b"ANDROID!" or not 12288 <= len(image) <= partition_bytes or
            len(image) % 4096 or struct.unpack_from("<I", image, 40)[0] != 4 or
            hashlib.sha256(image).hexdigest() != args.image_sha256):
        p.error("the ARM64 Android v4 boot image or its SHA-256 is incorrect")
    if len(image) == partition_bytes:
        boot_pack = runpy.run_path(str(PKG / "Tools/package-boot.py"))
        try:
            meta = boot_pack["metadata"](image)
            boot_pack["verify_hash"](image, meta)
            if any(meta[name] != 0 for name in
                   ("algorithm", "flags", "rollback_index", "rollback_index_location")):
                raise ValueError("unexpected T70 development image profile")
            boot_pack["uefi_payload"](image[:meta["original_bytes"]])
        except ValueError as error:
            p.error(str(error))
    elif image[-64:-60] == b"AVBf":
        p.error("an image with an AVB footer must cover the full 64 MiB partition")
    require_arm64(args.efi, 10)
    tool = REPO / "Windows/Tools/build-checks.py"
    checks = runpy.run_path(str(tool))
    source = str(APP / "Install-T70Firmware.c")
    checks["LIBS"][source] = ("bcrypt", "shell32")
    out = args.out.resolve()
    if out.exists():
        p.error("output exists")
    with tempfile.TemporaryDirectory(prefix="firmware-update-", dir=out.parent) as temp:
        temp = Path(temp)
        checks["build"](temp, [source], "arm64")
        exe = temp / "Install-T70Firmware.exe"
        require_arm64(exe, 3)
        archive = temp / out.name
        with ZipFile(archive, "x", compression=ZIP_DEFLATED) as bundle:
            bundle.write(exe, exe.name)
            bundle.write(args.efi, "T70FirmwareUpdate.efi")
            bundle.writestr("boot_b.img", image)
            bundle.writestr("BootB.sha256", f"{args.previous_sha256}\n{args.image_sha256}\n")
            bundle.write(APP / "README.md", "README.md")
        with ZipFile(archive) as bundle:
            assert bundle.testzip() is None
            assert hashlib.sha256(bundle.read("boot_b.img")).hexdigest() == args.image_sha256
        os.link(archive, out)
        print(out.name, hashlib.sha256(out.read_bytes()).hexdigest())


if __name__ == "__main__":
    main()
