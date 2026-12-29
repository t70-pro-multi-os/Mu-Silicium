#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Create the removable boot Data seed on macOS without opening a physical disk."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import uuid

sys.dont_write_bytecode = True
PROJECT = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(PROJECT / "xnu-sources/DarwinBoot/Test"))
import packed_ramdisk

BUILD = "21H461"
OS_UUID = "04769D26-2CA0-4825-B443-E2E5F88300F2"
OS_DMG = "044-76040-038.dmg"
DMG_HASH = "3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d"
LAUNCHD_HASH = "8cec9a3c44a443b08e977ccc5d577850316ad428c575dc01f09b018dbd5b6a25"
SIZE = 1 << 30


def check(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as src:
        return hashlib.file_digest(src, "sha256").hexdigest()


@contextmanager
def mount(image, folder, readonly):
    folder.mkdir()
    args = ["hdiutil", "attach", "-nobrowse", "-owners", "off", "-plist", "-mountpoint", folder]
    if readonly:
        args.append("-readonly")
    entities = plistlib.loads(subprocess.check_output([*args, image]))["system-entities"]
    device = entities[0]["dev-entry"]
    try:
        matches = [item for item in entities if "mount-point" in item and
                   Path(item["mount-point"]).resolve() == folder.resolve()]
        check(len(matches) == 1, "Unexpected disk image mount")
        info = plistlib.loads(subprocess.check_output(
            ["diskutil", "info", "-plist", matches[0]["dev-entry"]]))
        check(info["FilesystemType"] == "apfs" and
              bool(os.statvfs(folder).f_flag & os.ST_RDONLY) == readonly, "Unexpected APFS mode")
        yield str(uuid.UUID(info["VolumeUUID"])).upper()
    finally:
        subprocess.run(["hdiutil", "detach", device], check=True)


def populate(source, dest):
    # Never follow symlinks from the restore image into the host.
    count = 0
    def failed(error):
        raise error
    for current, dirs, files in os.walk(source, followlinks=False, onerror=failed):
        base = dest / Path(current).relative_to(source)
        base.mkdir(exist_ok=True)
        base.chmod(stat.S_IMODE(Path(current).stat().st_mode))
        if Path(current) == source:
            dirs[:] = [name for name in dirs if name != "staged_system_apps"]
        for name in list(dirs) + files:
            src = Path(current) / name
            target = base / name
            if src.is_symlink():
                target.symlink_to(os.readlink(src))
                if name in dirs:
                    dirs.remove(name)
            elif src.is_file():
                shutil.copy2(src, target)
                check(digest(src) == digest(target), "Data readback failed")
                count += 1
    for name in ("keybags", "mobile/tmp", "tmp", "run", "db/timezone", "preferences/FeatureFlags",
                 "containers/Bundle", "containers/Data/System", "containers/Shared/SystemGroup",
                 "containers/Temp", "log/com.apple.xpc.launchd"):
        path = dest
        for part in Path(name).parts:
            path = path / part
            check(not path.is_symlink(), "Unexpected Data directory link")
            path.mkdir(exist_ok=True)
    (dest / "tmp").chmod(0o1777)
    check(count > 0, "Missing initial Data files")
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=Path, required=True, help="Builder's ~/out/t70pro-xnu")
    root = parser.parse_args().output_root.resolve(strict=True)
    ipsw = root / "tools/xnu-os-ios/ipsw" / BUILD / OS_DMG
    out = root / "data" / BUILD
    check(root.parent.name == "out" and root.name == "t70pro-xnu" and not out.parent.is_symlink(),
          "Use the existing XNU output root")
    check(not out.exists() and not out.is_symlink(), "Preserve the existing Data UUID and seed")
    check(ipsw.is_file() and digest(ipsw) == DMG_HASH, "IPSW OS input changed")
    out.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="apfs-seed-") as td, \
            tempfile.TemporaryDirectory(dir=out.parent) as staging:
        work = Path(td)
        system = work / "system"
        data = work / "data"
        raw = work / "Data.cdr"
        with mount(ipsw, system, True) as volume:
            check(volume == OS_UUID and digest(system / "sbin/launchd") == LAUNCHD_HASH,
                  "Unexpected OS or launchd")
            subprocess.run(["hdiutil", "create", "-size", "1g", "-layout", "NONE", "-fs", "Case-sensitive APFS",
                            "-volname", "Data", "-type", "UDTO", raw], check=True)
            with mount(raw, data, False) as data_uuid:
                check(data_uuid != volume, "Data cannot share the OS UUID")
                count = populate(system / "private/var", data)
        with mount(raw, work / "readback", True) as again:
            check(again == data_uuid and (work / "readback/db/timezone").is_dir(),
                  "Data readback changed its UUID or contents")
        check(raw.stat().st_size == SIZE, "Unexpected Data capacity")
        report = dict(build=BUILD, os_uuid=volume, source_sha256=DMG_HASH, volume_uuid=data_uuid,
                      regular_files=count, persistent=False, user_setup_modified=False)
        ready = Path(staging) / "ready"
        ready.mkdir()
        dest = ready / "data.dbr"
        report.update(packed_ramdisk.pack(raw, dest))
        check(report["packed"] and report["bytes"] == SIZE and report["encoded_bytes"] <= 32 << 20
              and report["sha256"] == digest(raw), "Bad Data image or EFI size limit exceeded")
        (ready / "seed.json").write_text(json.dumps(report, indent=2) + "\n")
        ready.rename(out)
        print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
