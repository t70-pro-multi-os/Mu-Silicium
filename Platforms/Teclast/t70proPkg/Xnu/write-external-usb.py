#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Write a T70 disk image or EFI boot files to a selected external USB disk on macOS."""
import argparse
import fcntl
import hashlib
import json
import mmap
import os
from pathlib import Path
import plistlib
import re
import shutil
import stat
import struct
import subprocess
import sys

CHUNK = 4 * 1024 * 1024
SECTOR = 512
DISKUTIL = "/usr/sbin/diskutil"
DKIOCGETBLOCKSIZE = 0x40046418
DKIOCGETBLOCKCOUNT = 0x40086419
DKIOCSYNCHRONIZECACHE = 0x20006416
BOOT_FILES = ("EFI/Teclast/DarwinBoot.efi", "xnu/kernel.macho.adt", "xnu/kernel.macho",
              "EFI/BOOT/BOOTAA64.EFI")

def check(test, message):
    if not test:
        raise RuntimeError(message)

def diskinfo(device):
    return plistlib.loads(subprocess.check_output([DISKUTIL, "info", "-plist", device]))

def external_disk(disk):
    listing = plistlib.loads(subprocess.check_output([DISKUTIL, "list", "-plist", "external", "physical"]))
    found = [item for item in listing["AllDisksAndPartitions"] if item["DeviceIdentifier"] == disk]
    check(len(found) == 1, "Expected exactly one matching external physical disk")
    return found[0]

def disk_identity(disk, expected_bytes):
    info = diskinfo("/dev/" + disk)
    check(info["DeviceIdentifier"] == disk and info["WholeDisk"] and info["BusProtocol"] == "USB" and
          not info.get("Internal", True) and info["DeviceBlockSize"] == SECTOR and
          external_disk(disk)["Size"] == expected_bytes, "USB identity or geometry changed")
    raw = os.stat("/dev/r" + disk, follow_symlinks=False)
    check(stat.S_ISCHR(raw.st_mode), "The selected raw path is not a disk character device")
    return info.get("DeviceTreePath"), info.get("MediaName"), raw.st_rdev

def digest_file(f):
    total = hashlib.sha256()
    while data := f.read(CHUNK):
        total.update(data)
    return total.hexdigest()

def load_plan(package, image, total_bytes):
    report = json.loads((package / "boot-media.json").read_text())
    layout = package / f"layout-{total_bytes}"
    plan = json.loads((layout / "layout.json").read_text())
    check(plan["device_bytes"] == total_bytes and plan["sector_bytes"] == SECTOR and
          report["usb_block_bytes"] == SECTOR and plan["image_sha256"] == report["image_sha256"],
          "The staged layout is for a different USB disk size or image")
    image_bytes = report["image_bytes"]
    check(image.seek(0, os.SEEK_END) == image_bytes and image_bytes <= total_bytes,
          "The source image size changed")
    image.seek(0)
    check(digest_file(image) == report["image_sha256"], "The source image checksum changed")

    gpt_start = (layout / "gpt-start.bin").read_bytes()
    gpt_end = (layout / "gpt-end.bin").read_bytes()
    end_at = plan["gpt_end_offset"]
    check(len(gpt_start) == 34 * SECTOR and len(gpt_end) == 33 * SECTOR and end_at % SECTOR == 0 and
          end_at + len(gpt_end) == total_bytes and
          hashlib.sha256(gpt_start).hexdigest() == plan["gpt_start_sha256"] and
          hashlib.sha256(gpt_end).hexdigest() == plan["gpt_end_sha256"], "The prepared GPT metadata changed")
    check(gpt_start[SECTOR:SECTOR+8] == b"EFI PART" and gpt_end[-SECTOR:-SECTOR+8] == b"EFI PART" and
          struct.unpack_from("<Q", gpt_start, SECTOR + 32)[0] == total_bytes // SECTOR - 1 and
          struct.unpack_from("<Q", gpt_end, len(gpt_end) - SECTOR + 24)[0] == total_bytes // SECTOR - 1,
          "GPT headers do not point to the actual USB disk ends")

    parts = report["partitions"]
    names = ["EFI", "userdata"] if report.get("restore") else ["EFI", "OS", "SystemOS"]
    check([p["name"] for p in parts] == names, "Unexpected staged USB partition set")
    previous = len(gpt_start)
    for part in parts:
        at, size = part["offset"], part["bytes"]
        check(previous <= at and 0 < size and at % SECTOR == size % SECTOR == 0 and
              at + size <= min(image_bytes, end_at), "Invalid partition range in the USB layout")
        previous = at + size
    if report.get("restore"):
        span = report["restore"]
        check(all(span[key] == parts[1][key] for key in ("offset", "bytes", "sha256")) and
              span["sha256"] == "fd43ee7035ce185ce4215ac93fdc006fd784a54b3b7442e21457c226cbe03093",
              "Invalid complete SHNGROOT disk pair")
    check(parts[0]["offset"] == plan["payload_offset"] and
          previous - parts[0]["offset"] == plan["payload_bytes"], "GPT payload and partitions disagree")
    return parts, gpt_start, gpt_end, end_at

def write_exact(fd, data, at):
    size = os.pwrite(fd, data, at)
    check(size == len(data), f"Short raw write at byte {at}: {size} of {len(data)}")

def write_partition(fd, image, part, page_buffer):
    at, remaining = part["offset"], part["bytes"]
    image.seek(at)
    progress = 0
    while remaining:
        size = min(CHUNK, remaining)
        view = page_buffer[:size]
        try:
            check(image.readinto(view) == size, "Short source partition read")
            write_exact(fd, view, at)
        finally:
            view.release()
        at += size
        remaining -= size
        progress += size
        if progress % (512 * 1024 * 1024) == 0 or remaining == 0:
            print(f"{part['name']}: {progress // (1024 * 1024)} MiB written", flush=True)

def raw_digest(fd, at, remaining):
    digest = hashlib.sha256()
    while remaining:
        size = min(CHUNK, remaining)
        data = os.pread(fd, size, at)
        check(len(data) == size, f"Short readback at byte {at}")
        digest.update(data)
        at += size
        remaining -= size
    return digest.hexdigest()

def boot_paths(hashes):
    # Stage the launcher last, after all the files it may request.
    names = (("xnu/data.dbr", "xnu/kernel.macho.trustcache") if "xnu/data.dbr" in hashes else ()) + BOOT_FILES
    check(set(names) == set(hashes), "Unexpected files in the boot update")
    return names

def verify_boot_files(directory, hashes):
    for name in boot_paths(hashes):
        with (directory / name).open("rb") as source:
            check(digest_file(source) == hashes[name], "Boot file checksum differs: " + name)

def replace_boot_files(source, mount, hashes):
    names = boot_paths(hashes)
    check("xnu/data.dbr" in names or not any((mount / path).exists() for path in
          ("xnu/data.dbr", "xnu/kernel.macho.trustcache")),
          "Refusing to pair a diagnostic ADT with an installed Data seed")
    work = mount / ".t70-efi-update"
    work.mkdir()
    keep_backup = False
    replaced = []
    try:
        changes = []
        for index, name in enumerate(names):
            target = mount / name
            backup = None
            if target.exists():
                with target.open("rb") as current:
                    if digest_file(current) == hashes[name]:
                        continue
                backup = work / f"{index}.old"
                shutil.copyfile(target, backup)
            staged = work / f"{index}.new"
            with (source / name).open("rb") as src, staged.open("xb") as dst:
                shutil.copyfileobj(src, dst, CHUNK)
                dst.flush()
                os.fsync(dst.fileno())
            with staged.open("rb") as copied:
                check(digest_file(copied) == hashes[name], "EFI staging checksum differs: " + name)
            changes.append((staged, target, backup))

        for staged, target, backup in changes:
            target.parent.mkdir(parents=True, exist_ok=True)
            staged.replace(target)
            replaced.append((target, backup))
        verify_boot_files(mount, hashes)
    except (OSError, RuntimeError, KeyboardInterrupt):
        try:
            for target, backup in reversed(replaced):
                if backup is None:
                    target.unlink()
                else:
                    backup.replace(target)
        except OSError as exc:
            keep_backup = True
            raise RuntimeError(f"EFI rollback failed. Remaining backups are in {work}: {exc}") from exc
        raise
    finally:
        if not keep_backup:
            shutil.rmtree(work)

def update_boot_files(package, disk, expected_bytes, write, recover_basic_data_efi=False):
    source = package / "boot-update"
    update = json.loads((source / "boot-update.json").read_text())
    media = json.loads((package / "boot-media.json").read_text())
    hashes = update["boot_files"]
    seed = update.get("data_seed")
    check((seed is None and "xnu/data.dbr" not in hashes) or
          (seed and seed["os_uuid"] == media["root_volume_uuid"] and seed["persistent"] is False and
           seed["encoded_sha256"] == hashes.get("xnu/data.dbr")), "Data belongs to a different installation")
    check(update["image_sha256"] == media["image_sha256"] and
          update["root_volume_uuid"] == media["root_volume_uuid"], "Boot update belongs to a different USB image")
    verify_boot_files(source, hashes)

    identity = disk_identity(disk, expected_bytes)
    table = external_disk(disk)
    parts = table["Partitions"]
    expected_contents = (["EFI", "Linux Filesystem"] if media.get("restore")
                         else ["EFI", "Apple_APFS", "Apple_APFS"])
    actual_contents = [part["Content"] for part in parts]
    recovered_contents = (["Microsoft Basic Data", *expected_contents[1:]]
                          if recover_basic_data_efi and expected_contents[0] == "EFI" else None)
    check(table["Content"] == "GUID_partition_scheme" and
          (actual_contents == expected_contents or actual_contents == recovered_contents) and
          [(part["DiskUUID"].upper(), part["Size"]) for part in parts] ==
          [(part["partition_uuid"].upper(), part["bytes"]) for part in media["partitions"]],
          "The USB partition UUIDs or sizes differ from the staged layout")
    if actual_contents == recovered_contents:
        print("EFI GPT type is Microsoft Basic Data; only the verified FAT32 boot volume will be updated.",
              flush=True)
    efi = "/dev/" + parts[0]["DeviceIdentifier"]
    info = diskinfo(efi)
    check(info["ParentWholeDisk"] == disk and info["DiskUUID"] == parts[0]["DiskUUID"] and
          info["FilesystemType"] == "msdos", "The boot partition is not the selected USB EFI filesystem")
    print(f"Verified EFI target: {efi} ({disk}), APFS root {update['root_volume_uuid']}", flush=True)
    if not write:
        return

    mounted_here = not info.get("MountPoint")
    if mounted_here:
        subprocess.run([DISKUTIL, "mount", efi], check=True)
    try:
        info = diskinfo(efi)
        mount = Path(info["MountPoint"])
        check(disk_identity(disk, expected_bytes) == identity and info["DiskUUID"] == parts[0]["DiskUUID"] and
              mount.parent == Path("/Volumes") and mount.is_mount() and info.get("WritableVolume") is True,
              "The mounted EFI volume is no longer the selected writable USB partition")
        replace_boot_files(source, mount, hashes)
    finally:
        if mounted_here:
            subprocess.run([DISKUTIL, "unmount", efi], check=True)
    print(f"PASS: {len(hashes)} EFI boot files and SHA-256 hashes verified.", flush=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--volume", type=Path, help="Mounted volume for a full disk write")
    parser.add_argument("--disk", required=True, help="Current disk identifier, e.g. disk4")
    parser.add_argument("--bytes", type=int, required=True, help="Exact capacity confirmed in diskutil")
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--boot-update", action="store_true", help="Use the EFI file update for the existing partition layout")
    parser.add_argument("--recover-basic-data-efi", action="store_true",
                        help="Allow a FAT32 EFI partition whose GPT type was changed to Microsoft Basic Data")
    parser.add_argument("--write", action="store_true", help="Apply the selected write operation to the USB device")
    args = parser.parse_args()
    check(sys.platform == "darwin", "Use this writer on the Mac connected to the USB device")
    check(re.fullmatch(r"disk[0-9]+", args.disk), "Use the confirmed USB disk number")
    package = args.package.resolve(strict=True)
    if args.boot_update:
        if args.volume is not None:
            parser.error("--volume applies to full disk writes")
        update_boot_files(package, args.disk, args.bytes, args.write, args.recover_basic_data_efi)
        return
    if args.recover_basic_data_efi:
        parser.error("--recover-basic-data-efi requires --boot-update")
    check(args.volume is not None and args.volume.parent == Path("/Volumes"),
          "Use the USB device's mounted volume for a full disk write")
    check(not args.write or os.geteuid() == 0, "macOS administrator authorization is needed to write")
    device = "/dev/" + args.disk
    raw_path = "/dev/r" + args.disk
    v = diskinfo(args.volume)
    check(v.get("MountPoint") == str(args.volume) and v.get("VolumeName") == args.volume.name and
          v["ParentWholeDisk"] == args.disk and v.get("Writable") is True,
          "The mounted volume is not the selected writable USB disk")
    original_id = disk_identity(args.disk, args.bytes)
    image = package / "t70pro-usb.img"
    with image.open("rb") as src:
        parts, primary, backup, backup_at = load_plan(package, src, args.bytes)
        print(f"Verified source, GPT and target: {args.volume} ({args.disk}), {args.bytes} bytes", flush=True)
        if not args.write:
            return
        check(disk_identity(args.disk, args.bytes) == original_id, "The USB device changed before unmount")
        subprocess.run([DISKUTIL, "unmountDisk", device], check=True)
        started = False
        try:
            check(disk_identity(args.disk, args.bytes) == original_id, "The USB device changed after unmount")
            fd = os.open(raw_path, os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC)
            try:
                check(os.fstat(fd).st_rdev == original_id[-1], "The opened raw disk is not the selected disk")
                size, = struct.unpack("<I", fcntl.ioctl(fd, DKIOCGETBLOCKSIZE, bytes(4)))
                blocks, = struct.unpack("<Q", fcntl.ioctl(fd, DKIOCGETBLOCKCOUNT, bytes(8)))
                check(size == SECTOR and size * blocks == args.bytes, "The opened USB disk changed size")
                with mmap.mmap(-1, CHUNK) as aligned, memoryview(aligned) as page_buffer:
                    for part in parts:
                        started = True
                        write_partition(fd, src, part, page_buffer)
                    for start, data in ((backup_at, backup), (0, primary)):
                        page_buffer[:len(data)] = data
                        with page_buffer[:len(data)] as view:
                            write_exact(fd, view, start)
                fcntl.ioctl(fd, DKIOCSYNCHRONIZECACHE, 0)
                for part in parts:
                    print(f"{part['name']}: reading back and checking SHA-256", flush=True)
                    check(raw_digest(fd, part["offset"], part["bytes"]) == part["sha256"],
                          f"Readback checksum differs for {part['name']}")
                for at, data in ((0, primary), (backup_at, backup)):
                    check(os.pread(fd, len(data), at) == data, "GPT readback differs")
            finally:
                os.close(fd)
        except (OSError, RuntimeError, subprocess.CalledProcessError):
            if started:
                print("USB write or readback stopped after writing began. Keep this disk for a retry.",
                      file=sys.stderr, flush=True)
            else:
                subprocess.run([DISKUTIL, "mountDisk", device], check=False)
            raise
    subprocess.run([DISKUTIL, "eject", device], check=True)
    print("PASS: EFI, OS, SystemOS and both GPT copies verified. USB disk ejected.", flush=True)

if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
