#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read only the staged whole-disk image and validate the 21H461 inputs."""
import hashlib
import json
import os
import runpy
import struct
import sys
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
from data_seed import verified_seed
from restore_inputs import build_layout, check, original_inputs, restore_layout
from xnu_paths import OUT

HERE = Path(__file__).resolve().parent
OS = "04769D26-2CA0-4825-B443-E2E5F88300F2"
SYSTEM = "8846FE78-2910-4297-AF97-D59BB6F8FC16"


def checksum(page):
    # APFS Fletcher-64 over the object body, excluding its o_cksum.
    x = y = 0
    for (word,) in struct.iter_unpack("<I", page[8:]):
        x += word
        y += x
    modulo = 0xffffffff
    lo = modulo - ((x + y) % modulo)
    hi = modulo - ((x + lo) % modulo)
    return struct.unpack_from("<Q", page)[0] == lo + (hi << 32)


def disk_info(image, win, volume, skip):
    image.seek(win["offset"])
    digest = hashlib.sha256()
    found = []
    remaining = win["bytes"]
    while remaining:
        count = min(remaining, 4 << 20)
        chunk = image.read(count)
        check(len(chunk) == count, "Truncated image")
        digest.update(chunk)
        pos = chunk.find(b"APSB")
        while pos >= 0:
            base = win["bytes"] - remaining + pos - 32
            if base >= skip and (base - skip) % 4096 == 0 and base + 4096 <= win["bytes"]:
                page = os.pread(image.fileno(), 4096, win["offset"] + base)
                if page[240:256] == uuid.UUID(volume).bytes and checksum(page):
                    found.append(dict(xid=struct.unpack_from("<Q", page, 16)[0],
                                      sealed=bool(struct.unpack_from("<Q", page, 56)[0] & 0x20),
                                      snapshots=struct.unpack_from("<Q", page, 216)[0]))
            pos = chunk.find(b"APSB", pos + 4)
        remaining -= count
    check(digest.hexdigest() == win["sha256"], "Wrong restore disk hash")
    check(found, "Volume UUID absent from checksummed APFS superblocks: " + volume)
    return dict(volume_uuid=volume, valid_superblocks=len(found), newest=max(found, key=lambda s: s["xid"]),
                sha256=digest.hexdigest())


def main():
    package = OUT / "external-restore"
    media = json.loads((package / "boot-media.json").read_text())
    check(media["root_volume_uuid"] == OS and [p["name"] for p in media["partitions"]] == ["EFI", "userdata"],
          "Missing standalone SHNGROOT partition")
    data = verified_seed(OUT / "data/21H461", OS)
    bundle, report = original_inputs(OUT)
    check(media["data_seed"] == data and
          (package / "boot-files/xnu/kernel.macho.trustcache").read_bytes() == bundle,
          "Media and install inputs differ")
    stage = runpy.run_path(str(HERE / "stage-external-boot.py"))
    writer = runpy.run_path(str(HERE / "write-external-usb.py"))
    writer["verify_boot_files"](package / "boot-files", media["boot_files"])
    part = media["partitions"][1]
    win = media["restore"]["windows"]
    with (package / "t70pro-usb.img").open("rb") as image:
        check(stage["read_at"](image, part["offset"], 4096) == build_layout(), "Unexpected SHNGROOT header")
        plan = restore_layout(None, part["offset"], {k: v["bytes"] for k, v in win.items()})
        check(plan["windows"] == win and plan["bytes"] == part["bytes"], "Wrong restore window")
        at, length = stage["os_apfs"](image, win["OS"]["offset"], win["OS"]["bytes"])
        check(length == 6077546496, "Wrong APFS container extent")
        report["OS"] = disk_info(image, win["OS"], OS, at - win["OS"]["offset"])
        report["SystemOS"] = disk_info(image, win["SystemOS"], SYSTEM, 0)
        report["layouts"] = []
        for layout in sorted(package.glob("layout-*")):
            size = int(layout.name.split("-")[1])
            parts, _, _, _ = writer["load_plan"](package, image, size)
            check(parts == media["partitions"], "Target layout changed the partition map")
            report["layouts"].append(size)
    report.update(data_uuid=data["volume_uuid"], data_bytes=data["bytes"], physical_media_accessed=False,
                  boot_verified=False, configuration="SHNGROOT OS + SystemOS, RAM Data, original static trust caches")
    output = OUT / "analysis/mt6789-restore-inputs.json"
    output.write_text(json.dumps(report, indent=2) + "\n")
    for key in ("OS", "SystemOS"):
        print(key, report[key], flush=True)
    print("Verified storage and cache inputs only. Runtime root authentication is separate.", output)


if __name__ == "__main__":
    main()
