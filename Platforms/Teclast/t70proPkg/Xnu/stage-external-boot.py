#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage T70 external EFI files and build a USB image in the builder output directory."""
import argparse
from contextlib import closing
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import uuid
import zlib

sys.dont_write_bytecode = True
import macos_volume
from xnu_adt import read_nodes
from xnu_paths import OUT, RELEASE, disk_tool

HERE = Path(__file__).resolve().parent
MU = HERE.parents[3]
LBA = 512
MIB = 1024 * 1024
ESP_BYTES = 256 * MIB
ESP_TYPE = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
APFS_TYPE = "7C3457EF-0000-11AA-AA11-00306543ECAC"

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def read_at(f, at, length):
    f.seek(at)
    value = f.read(length)
    require(len(value) == length, "Short read from a local disk image")
    return value

def apfs_size(f, offset, limit):
    superblock = read_at(f, offset, 48)
    magic, block, count = struct.unpack_from("<4sIQ", superblock, 32)
    require(magic == b"NXSB" and block in (4096, 8192, 16384) and
            0 < count <= limit // block, "APFS container has invalid geometry")
    return block * count

def os_partition(f, start, size):
    require(size % LBA == 0 and size >= LBA * 34, "OS disk image size is invalid")
    block = read_at(f, start + LBA, LBA)
    magic, _, length, crc, _, this, backup, first, last = struct.unpack_from("<8sIIIIQQQQ", block)
    require(magic == b"EFI PART" and 92 <= length <= LBA and this == 1 and backup == size // LBA - 1
            and 1 < first <= last < backup, "The OS member lacks a valid GPT header")
    require(zlib.crc32(block[:16] + bytes(4) + block[20:length]) == crc, "OS member GPT header checksum")
    entries, count, stride, table_crc = struct.unpack_from("<QIII", block, 72)
    require(0 < count <= 128 and stride == 128 and 2 <= entries and
            entries * LBA + count * stride <= first * LBA, "OS member GPT table is out of bounds")
    table = read_at(f, start + entries * LBA, count * stride)
    require(zlib.crc32(table) == table_crc, "OS member GPT entries checksum")
    apfs_guid = uuid.UUID(APFS_TYPE).bytes_le
    partitions = [table[i:i+stride] for i in range(0, len(table), stride) if table[i:i+16] == apfs_guid]
    require(len(partitions) == 1, "Expected one APFS container in the OS member")
    begin, end = struct.unpack_from("<QQ", partitions[0], 32)
    require(first <= begin <= end <= last, "APFS partition exceeds the OS member")
    return start + begin * LBA, (end - begin + 1) * LBA

def os_apfs(f, start, size):
    offset, limit = os_partition(f, start, size)
    return offset, apfs_size(f, offset, limit)

def copy_blocks(blocks, output, at, size):
    output.seek(at)
    digest = hashlib.sha256()
    remaining = size
    for chunk in blocks:
        require(0 < len(chunk) <= remaining, "Invalid source extent")
        output.write(chunk)
        digest.update(chunk)
        remaining -= len(chunk)
    require(remaining == 0, "Short APFS input")
    return digest.hexdigest()

def file_blocks(f, size):
    f.seek(0)
    while size:
        chunk = f.read(min(4 * MIB, size))
        require(chunk, "Short EFI partition input")
        yield chunk
        size -= len(chunk)

def disk_blocks(image, start, size):
    require(0 <= start <= image.size and 0 < size <= image.size - start, "Invalid disk image extent")
    with closing(image.blocks()) as raw:
        for chunk in raw:
            if start >= len(chunk):
                start -= len(chunk)
                continue
            part = chunk[start:start + size]
            yield part
            size -= len(part)
            if not size:
                return
            start = 0
    raise RuntimeError("Short restore disk image")

def image_inputs(root_uuid, macos_dmg=None):
    common = MU.parent / "xnu-sources/UniXNU"
    tool_bin = MU.parent / "tools/unixnu-linux/bin"
    os.environ["PATH"] = str(tool_bin) + os.pathsep + os.environ["PATH"]
    sys.path.insert(0, str(common / "scripts"))
    from unixnu.udif import Image
    if macos_dmg is not None:
        # 23G93 contains its own 200 MiB ESP before the System partition.
        # Read GPT and NXSB separately so the ESP need not be held in memory.
        image = Image(macos_dmg)
        prefix = io.BytesIO(b"".join(disk_blocks(image, 0, MIB)))
        offset, limit = os_partition(prefix, 0, image.size)
        require((offset, limit) == (macos_volume.APFS_OFFSET, macos_volume.APFS_BYTES),
                "Unexpected 23G93 Apple_APFS partition")
        superblock = io.BytesIO(b"".join(disk_blocks(image, offset, 4096)))
        require(apfs_size(superblock, 0, limit) == limit and root_uuid == macos_volume.OS_UUID,
                "Unexpected 23G93 System container or UUID")
        return {"OS": image}, {macos_volume.MEMBER: macos_volume.MEMBER_SHA256}, offset, limit, 0
    profile = tomllib.loads((common / "profiles/os/ipados-17.7.11-21H461/profile.toml").read_text())
    require(root_uuid == uuid.UUID(profile["root"]["os_volume_uuid"]), "Root volume UUID differs from the pinned OS")
    ipsw = OUT / "tools/xnu-os-ios/ipsw" / profile["ipsw"]["build"]
    images = {}
    hashes = {}
    for name, member in (("OS", "044-76040-038.dmg"), ("SystemOS", "044-76034-038.dmg")):
        path = ipsw / member
        expected = profile["ipsw"]["sha256"][member]
        require(path.is_file() and sha(path) == expected, "Absent or changed pinned IPSW member: " + member)
        hashes[member] = expected
        images[name] = Image(path)

    # Read the pinned OS's primary GPT and APFS superblock from its first MiB.
    prefix = io.BytesIO(b"".join(disk_blocks(images["OS"], 0, MIB)))
    os_start, os_bytes = os_apfs(prefix, 0, images["OS"].size)
    prefix = io.BytesIO(b"".join(disk_blocks(images["SystemOS"], 0, 4096)))
    system_bytes = apfs_size(prefix, 0, images["SystemOS"].size)
    return images, hashes, os_start, os_bytes, system_bytes

def check_source_partitions(package, images, os_start, os_bytes, system_bytes):
    report = json.loads((package / "boot-media.json").read_text())
    extents = {"OS": (os_start, os_bytes)}
    if system_bytes:
        extents["SystemOS"] = (0, system_bytes)
    else:
        macos_volume.verify_media(report)
    parts = report["partitions"]
    require([p["name"] for p in parts] == ["EFI", *extents], "Unexpected APFS partition layout")
    with (package / "t70pro-usb.img").open("rb") as staged:
        for part in parts[1:]:
            name = part["name"]
            start, size = extents[name]
            digest = hashlib.sha256()
            for chunk in disk_blocks(images[name], start, size):
                digest.update(chunk)
            require(part["bytes"] == size and part["sha256"] == digest.hexdigest() and
                    hash_range(staged, part["offset"], size) == digest.hexdigest(),
                    "Staged APFS partition differs from pinned " + name)
    print("PASS: staged APFS partitions match the original IPSW inputs", flush=True)

def hash_range(source, at, size):
    source.seek(at)
    digest = hashlib.sha256()
    while size:
        chunk = source.read(min(4 * MIB, size))
        require(chunk, "Short USB image range")
        digest.update(chunk)
        size -= len(chunk)
    return digest.hexdigest()

def align(value):
    return (value + MIB - 1) // MIB * MIB

def stage_device_layout(package, device_bytes):
    """Relocate GPT in a sparse metadata file; never open a physical device."""
    record = json.loads((package / "boot-media.json").read_text())
    image = package / "t70pro-usb.img"
    image_bytes = record["image_bytes"]
    require(device_bytes % LBA == 0 and image_bytes <= device_bytes <= (1 << 41),
            "Select the exact size of a 512-byte sector USB device that fits the image")
    require(image.is_file() and image.stat().st_size == image_bytes and sha(image) == record["image_sha256"],
            "USB image differs from the build report")
    destination = package / f"layout-{device_bytes}"
    require(not destination.exists() and not destination.is_symlink(), "Existing device layout is preserved")
    with tempfile.TemporaryDirectory(prefix="usb-layout-", dir=OUT) as temporary:
        work = Path(temporary)
        ready = work / "ready"
        ready.mkdir()
        metadata = work / "geometry.img"
        with image.open("rb") as original, metadata.open("xb") as sparse:
            header = read_at(original, LBA, LBA)
            require(header[:8] == b"EFI PART", "USB image lacks a GPT header")
            table_lba, count, stride = struct.unpack_from("<QII", header, 72)
            require(table_lba == 2 and 0 < count <= 128 and stride == 128, "Unexpected USB GPT layout")
            table_bytes = align_sector(count * stride)
            head_bytes, tail_bytes = 2 * LBA + table_bytes, LBA + table_bytes
            sparse.truncate(device_bytes)
            sparse.write(read_at(original, 0, head_bytes))
            sparse.seek(image_bytes - tail_bytes)
            sparse.write(read_at(original, image_bytes - tail_bytes, tail_bytes))
        if device_bytes != image_bytes:
            subprocess.run(disk_tool("sfdisk", "--no-reread", "--no-tell-kernel",
                                     "--relocate", "gpt-bak-std", metadata), check=True)
        subprocess.run(disk_tool("sfdisk", "--verify", metadata), check=True)
        table = json.loads(subprocess.check_output(disk_tool("sfdisk", "--json", metadata)))["partitiontable"]
        require(table["label"] == "gpt" and table["sectorsize"] == LBA and
                len(table["partitions"]) == len(record["partitions"]), "Relocated GPT differs from the image")
        for actual, expected in zip(table["partitions"], record["partitions"], strict=True):
            require(actual["name"] == expected["name"] and actual["type"].upper() == expected["type"] and
                    actual["start"] * LBA == expected["offset"] and actual["size"] * LBA == expected["bytes"],
                    "GPT relocation changed a USB image partition")
        tail_start = device_bytes - tail_bytes
        with metadata.open("rb") as raw:
            head = read_at(raw, 0, head_bytes)
            tail = read_at(raw, tail_start, tail_bytes)
        require(struct.unpack_from("<Q", head, LBA + 32)[0] == device_bytes // LBA - 1 and
                struct.unpack_from("<Q", tail, tail_bytes - LBA + 24)[0] == device_bytes // LBA - 1,
                "Backup GPT is not at the last sector")
        (ready / "gpt-start.bin").write_bytes(head)
        (ready / "gpt-end.bin").write_bytes(tail)
        payload_start = min(p["offset"] for p in record["partitions"])
        payload_end = max(p["offset"] + p["bytes"] for p in record["partitions"])
        plan = dict(device_bytes=device_bytes, sector_bytes=LBA, image_sha256=record["image_sha256"],
                    payload_offset=payload_start, payload_bytes=payload_end - payload_start,
                    gpt_start_sha256=hashlib.sha256(head).hexdigest(),
                    gpt_end_offset=tail_start, gpt_end_sha256=hashlib.sha256(tail).hexdigest())
        (ready / "layout.json").write_text(json.dumps(plan, indent=2) + "\n")
        ready.rename(destination)
    print(f"PASS: GPT verified for {device_bytes} byte USB media. Layout: {destination}", flush=True)

def align_sector(size):
    return (size + LBA - 1) // LBA * LBA

def prepare_external_adt(root_uuid, seed=None, whole=False):
    subprocess.run([sys.executable, "-B", HERE / "prepare-adt.py", "--external-stage",
                    "--root-volume-uuid", str(root_uuid), "--locked", *(["--with-data"] if seed else []),
                    *(["--whole-disks"] if whole else []),
                    *(["--macos-volume"] if root_uuid == macos_volume.OS_UUID else [])], check=True)

def stage_boot_files(boot, kernel, kernel_hash, root_uuid, seed=None, whole=False):
    suffix = "-" + macos_volume.BUILD if root_uuid == macos_volume.OS_UUID else ""
    paths = {
        "EFI/BOOT/BOOTAA64.EFI": RELEASE / "XnuStage/EFI/Teclast/T70XnuBoot.efi",
        "EFI/Teclast/DarwinBoot.efi": RELEASE / "XnuStage/EFI/Teclast/DarwinBoot.efi",
        "xnu/kernel.macho": kernel,
        "xnu/kernel.macho.adt": RELEASE / f"XnuExternalStage{suffix}/xnu/kernel.macho.adt",
    }
    loaders = json.loads((OUT / "analysis/xnu-loader-verification.json").read_text())["images"]
    adt_report = OUT / f"analysis/xnu-adt-external{suffix}-build.json"
    adt = json.loads(adt_report.read_text()) if adt_report.is_file() else {}
    if (adt.get("root_volume_uuid") != str(root_uuid) or
            adt.get("data_seed") != seed or adt.get("whole_disks") != whole or
            adt.get("generator_sha256") != sha(HERE / "prepare-adt.py") or
            adt.get("device_exporter_sha256") != sha(HERE / "t70_devices.py") or
            adt.get("stock_dtb_sha256") != sha(OUT / "stock-fdt/effective.dtb") or
            not paths["xnu/kernel.macho.adt"].is_file()):
        prepare_external_adt(root_uuid, seed, whole)
        adt = json.loads(adt_report.read_text())
    blob = paths["xnu/kernel.macho.adt"].read_bytes()
    nodes = read_nodes(blob)
    require(nodes["/device-tree/arm-io"].get("t70-external-controllers") == struct.pack("<I", 1)
            and all("/device-tree/arm-io/" + name in nodes for name in
                    ("usb0", "msdc1", "scpsys", "gpio", "keypad", "pwrap", "dsi0", "i2c6")),
            "The T70 external driver bundle requires a matching hardware ADT")
    match = nodes["/device-tree/chosen"]["root-matching"]
    match = plistlib.loads(b"<plist>" + match.removesuffix(b"\0") + b"</plist>")
    require(match == {"IOProviderClass": "IOMedia", "IOPropertyMatch": {"UUID": str(root_uuid).upper()}},
            "The external ADT does not select the USB image's APFS root volume")
    expected = {
        "EFI/BOOT/BOOTAA64.EFI": loaders["T70XnuBoot.efi"]["sha256"],
        "EFI/Teclast/DarwinBoot.efi": loaders["DarwinBoot.efi"]["sha256"],
        "xnu/kernel.macho": kernel_hash,
        "xnu/kernel.macho.adt": adt["sha256"],
    }
    chosen = nodes["/device-tree/chosen"]
    require(("unixnu-userdata" in chosen) == whole, "Inconsistent SHNGROOT transport")
    memory_map = nodes["/device-tree/chosen/memory-map"]
    from restore_inputs import IOS_ROOT, system_volume_auth_blob
    volume_auth = None
    if str(root_uuid).upper() == IOS_ROOT:
        volume_auth = system_volume_auth_blob(OUT)
        secure = nodes.get("/device-tree/chosen/secure-boot-hashes", {})
        require(chosen.get("system-volume-auth-blob") == volume_auth and
                secure.get("system-volume-auth-blob") == volume_auth,
                "External ADT lacks the verified original SystemVolume authentication payload")
    if seed:
        from restore_inputs import original_inputs
        trust, evidence = original_inputs(OUT)
        evidence["runtime_volume_auth_blob_supplied"] = volume_auth is not None
        evidence["runtime_volume_auth_blob_sha256"] = hashlib.sha256(volume_auth).hexdigest() if volume_auth else None
        evidence["root_snapshot_name_supplied"] = "root-snapshot-name" in chosen
        require(memory_map.get("PackedRAMDisk") == memory_map.get("TrustCache") == bytes(16) and
                chosen.get("data-volume-uuid") == seed["volume_uuid"].encode() + b"\0" and
                chosen.get("data-seed-sha256") == bytes.fromhex(seed["sha256"]),
                "Data seed differs from the external ADT")
        paths["xnu/data.dbr"] = OUT / "data/21H461/data.dbr"
        expected["xnu/data.dbr"] = seed["encoded_sha256"]
        trust_path = "xnu/kernel.macho.trustcache"
        (boot / "xnu").mkdir(parents=True, exist_ok=True)
        (boot / trust_path).write_bytes(trust)
        expected[trust_path] = evidence["trust_cache_sha256"]
        require(sha(boot / trust_path) == expected[trust_path], "Original trust cache readback failed")
        (OUT / "analysis/xnu-21H461-inputs.json").write_text(json.dumps(evidence, indent=2) + "\n")
    else:
        require("PackedRAMDisk" not in memory_map, "Unexpected Data in diagnostic ADT")
    for name, source in paths.items():
        dest = boot / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        if source == kernel:
            os.link(source, dest)
        else:
            shutil.copyfile(source, dest)
        require(sha(dest) == expected[name], "Boot file differs from its verification report: " + name)
    return expected

def stage_boot_update(package, media, kernel, kernel_hash, root_uuid, seed=None):
    destination = package / "boot-update"
    require(not destination.is_symlink() and (not destination.exists() or destination.is_dir()),
            "The boot update path is not a staging directory")
    with tempfile.TemporaryDirectory(prefix="usb-boot-update-", dir=OUT) as temporary:
        work = Path(temporary)
        ready = work / "ready"
        hashes = stage_boot_files(ready, kernel, kernel_hash, root_uuid, seed, bool(media.get("restore")))
        report = dict(image_sha256=media["image_sha256"], root_volume_uuid=str(root_uuid).upper(),
                      boot_files=hashes, data_seed=seed, data_volume_supplied=bool(seed))
        (ready / "boot-update.json").write_text(json.dumps(report, indent=2) + "\n")
        previous = work / "previous"
        if destination.exists():
            destination.rename(previous)
        try:
            ready.rename(destination)
        except OSError:
            if previous.exists():
                previous.rename(destination)
            raise
    print(f"PASS: EFI files and APFS root {root_uuid} verified. Update: {destination}", flush=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root-volume-uuid", type=uuid.UUID)
    parser.add_argument("--macos-ipsw", type=Path,
                        help="Stage only the local 23G93 System volume for an external APFS mount test")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--check-inputs", action="store_true", help="Recheck packaged APFS hashes from pinned IPSW inputs")
    modes.add_argument("--layout-bytes", type=int,
                       help="Prepare GPT metadata for a larger 512-byte sector USB device")
    modes.add_argument("--boot-update", action="store_true", help="Stage boot files for the existing USB layout")
    parser.add_argument("--whole-disks", action="store_true",
                        help="Retain the complete UniXNU OS and SystemOS windows behind the external GPT")
    parser.add_argument("--with-data", action="store_true", help="Include the local volatile 21H461 Data seed")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not args.locked:
        os.execv(str(MU / "Resources/Scripts/with-build-lock"),
                 ["with-build-lock", "T70Pro", "Stage external XNU boot media", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])

    package = OUT / ("external-restore" if args.whole_disks else "external-usb")
    root_uuid = args.root_volume_uuid
    if args.macos_ipsw:
        if args.whole_disks or args.with_data or args.boot_update or root_uuid is not None:
            parser.error("--macos-ipsw selects its own volume, layout and on-disk EFI")
        package = OUT / macos_volume.PACKAGE
        if args.layout_bytes is None:
            root_uuid = macos_volume.OS_UUID
    if args.layout_bytes is not None:
        if root_uuid:
            parser.error("--layout-bytes only prepares the device GPT")
        stage_device_layout(package, args.layout_bytes)
        return
    if args.boot_update:
        media = json.loads((package / "boot-media.json").read_text())
        image_root_uuid = uuid.UUID(media["root_volume_uuid"])
        require(root_uuid is None or root_uuid == image_root_uuid, "Root volume UUID differs from the USB image")
        root_uuid = image_root_uuid
    if root_uuid is None:
        parser.error("--root-volume-uuid is required to make or check an image")

    report_path = OUT / "analysis/xnu-ios-security-t70-external-apfs-prelink-build.json"
    prelink = json.loads(report_path.read_text())
    kernel = Path(prelink["path"]).resolve()
    require(prelink["status"].startswith("emitted") and
            kernel.is_relative_to(OUT / "tools/xnu-prelink-ios") and sha(kernel) == prelink["sha256"],
            "The verified USB/SD kernel must be built first")
    require("com.apple.filesystems.apfs" in prelink["roots"], "The kernel does not include APFS")
    seed = None
    if args.with_data or args.whole_disks:
        from data_seed import verified_seed
        seed = verified_seed(OUT / "data/21H461", root_uuid)
        metadata = prelink["external_driver_metadata"]
        require("_mt6789_data_volume" in metadata["linked_symbols_checked"] and
                metadata["ram_abi"]["virtual_methods_checked"] == 190,
                "The kernel lacks the audited RAM disk driver")
    if args.whole_disks:
        require("_mt6789_systemos_volume" in prelink["external_driver_metadata"]["linked_symbols_checked"],
                "The external kernel does not include native SystemOS selection")
    if args.boot_update:
        require([p["name"] for p in media["partitions"]] ==
                (["EFI", "userdata"] if args.whole_disks else ["EFI", "OS", "SystemOS"]),
                "Boot update and transport layout do not match")
        stage_boot_update(package, media, kernel, prelink["sha256"], root_uuid, seed)
        return
    if not args.check_inputs:
        require(not package.exists() and not package.is_symlink(), "Existing USB image is preserved")
    if args.macos_ipsw:
        with tempfile.TemporaryDirectory(prefix="macos-os-", dir=OUT) as temporary:
            dmg = macos_volume.extract_os(args.macos_ipsw, Path(temporary))
            stage_image(args, package, root_uuid, kernel, prelink["sha256"], seed, dmg)
    else:
        stage_image(args, package, root_uuid, kernel, prelink["sha256"], seed)

def stage_image(args, package, root_uuid, kernel, kernel_hash, seed, macos_dmg=None):
    images, input_hashes, os_start, os_bytes, system_bytes = image_inputs(root_uuid, macos_dmg)
    if args.check_inputs:
        if args.whole_disks:
            media = json.loads((package / "boot-media.json").read_text())
            with (package / "t70pro-usb.img").open("rb") as staged:
                for name, win in media["restore"]["windows"].items():
                    digest = hashlib.sha256()
                    for chunk in disk_blocks(images[name], 0, images[name].size):
                        digest.update(chunk)
                    require(win["bytes"] == images[name].size and digest.hexdigest() == win["sha256"]
                            and hash_range(staged, win["offset"], win["bytes"]) == win["sha256"],
                            "Restore window differs from source: " + name)
            print("PASS: OS and SystemOS match both original disk images")
        else:
            check_source_partitions(package, images, os_start, os_bytes, system_bytes)
        return

    prepare_external_adt(root_uuid, seed, args.whole_disks)
    with tempfile.TemporaryDirectory(prefix="external-usb-", dir=OUT) as temporary:
        work = Path(temporary)
        result = work / "ready"
        boot = result / "boot-files"
        boot_hashes = stage_boot_files(boot, kernel, kernel_hash, root_uuid, seed, args.whole_disks)

        fat = work / "efi.fat"
        with fat.open("xb") as f:
            f.truncate(ESP_BYTES)
        subprocess.run(["mkfs.fat", "-F", "32", "-n", "T70BOOT", fat], check=True)
        mtools = ["-i", str(fat)]
        for name in ("EFI", "EFI/BOOT", "EFI/Teclast", "xnu"):
            subprocess.run(["mmd", *mtools, "::/" + name], check=True)
        for name, expected in boot_hashes.items():
            target = "::/" + name
            subprocess.run(["mcopy", *mtools, boot / name, target], check=True)
            readback = subprocess.check_output(["mcopy", *mtools, target, "-"])
            require(hashlib.sha256(readback).hexdigest() == expected, "EFI partition file checksum: " + name)

        image = result / "t70pro-usb.img"
        # Publish the original disk pair through SHNGROOT. There are no
        # APFS entries on the outer GPT in this mode.
        restore = None
        os_at = MIB + ESP_BYTES
        slices = [("EFI", ESP_TYPE, MIB, ESP_BYTES, 0)]
        if args.whole_disks:
            from restore_inputs import restore_layout
            source = OUT / "userdata/userdata-root.img"
            sizes = {key: obj.size for key, obj in images.items()}
            if source.exists():
                with source.open("rb") as stream:
                    restore = restore_layout(stream, os_at, sizes)
            else:
                restore = restore_layout(None, os_at, sizes)
            slices.append(("userdata", "0FC63DAF-8483-4772-8E79-3D69D8477DE4",
                           os_at, restore["bytes"], 0))
            total = os_at + restore["bytes"] + MIB
        elif macos_dmg is not None:
            slices.append(("OS", APFS_TYPE, os_at, os_bytes, os_start))
            total = align(os_at + os_bytes + MIB)
        else:
            system_at = align(os_at + os_bytes)
            slices.extend([("OS", APFS_TYPE, os_at, os_bytes, os_start),
                           ("SystemOS", APFS_TYPE, system_at, system_bytes, 0)])
            total = align(system_at + system_bytes + MIB)
        with image.open("xb") as f:
            f.truncate(total)
        recipe = "label: gpt\nunit: sectors\n\n" + "".join(
            f'start={at // LBA}, size={size // LBA}, type={typ}, name="{name}"\n'
            for name, typ, at, size, _ in slices)
        subprocess.run(["sfdisk", "--no-reread", "--no-tell-kernel", "--quiet", image],
                       input=recipe, text=True, check=True)
        subprocess.run(["sfdisk", "--verify", image], check=True)
        table = json.loads(subprocess.check_output(["sfdisk", "--json", image]))["partitiontable"]
        require(table["label"] == "gpt" and table["sectorsize"] == LBA and
                len(table["partitions"]) == len(slices), "USB image GPT differs from plan")
        records = []
        with image.open("r+b") as dst, fat.open("rb") as esp:
            if restore:
                if source.exists():
                    with source.open("rb") as stream:
                        calculated = copy_blocks(file_blocks(stream, restore["bytes"]), dst,
                                                 restore["offset"], restore["bytes"])
                else:
                    from restore_inputs import build_layout
                    dst.seek(restore["offset"])
                    dst.write(build_layout())
                    for name, win in restore["windows"].items():
                        with closing(disk_blocks(images[name], 0, win["bytes"])) as chunks:
                            digest = copy_blocks(chunks, dst, win["offset"], win["bytes"])
                        require(digest == win["sha256"], "Original disk checksum mismatch: " + name)
                    calculated = hash_range(dst, restore["offset"], restore["bytes"])
                require(calculated == "fd43ee7035ce185ce4215ac93fdc006fd784a54b3b7442e21457c226cbe03093",
                        "Unexpected 21H461 userdata input")
                restore["sha256"] = calculated
                for name, win in restore["windows"].items():
                    require(hash_range(dst, win["offset"], win["bytes"]) == win["sha256"],
                            "Restore disk readback differs: " + name)
            for (name, typ, at, size, start), part in zip(slices, table["partitions"], strict=True):
                require(part["name"] == name and part["type"].upper() == typ and
                        part["start"] == at // LBA and part["size"] == size // LBA,
                        "USB image partition differs from plan: " + name)
                if restore and name != "EFI":
                    digest = hash_range(dst, at, size)
                    require(digest == restore["sha256"], "Corrupt SHNGROOT readback")
                else:
                    chunks = file_blocks(esp, size) if name == "EFI" else disk_blocks(images[name], start, size)
                    with closing(chunks):
                        digest = copy_blocks(chunks, dst, at, size)
                    require(hash_range(dst, at, size) == digest, "USB image readback differs: " + name)
                records.append(dict(name=name, offset=at, bytes=size, sha256=digest, type=typ,
                                    partition_uuid=part["uuid"]))
            dst.flush()
            os.fsync(dst.fileno())
        report = dict(status="staged_runtime_unqualified", image=str(package / image.name),
                      image_bytes=total, image_sha256=sha(image), boot_files=boot_hashes,
                      root_volume_uuid=str(root_uuid).upper(), partitions=records,
                      ipsw_member_sha256=input_hashes, usb_block_bytes=LBA, data_volume_supplied=bool(seed),
                      data_seed=seed, restore=restore, physical_boot_verified=False)
        if macos_dmg is not None:
            disk_info = runpy.run_path(str(HERE / "verify-restore-inputs.py"))["disk_info"]
            with image.open("rb") as disk:
                volume = disk_info(disk, records[1], str(root_uuid).upper(), 0)
            report.update(volume_build=macos_volume.BUILD, volume_version=macos_volume.VERSION,
                          manifest_sha256=macos_volume.MANIFEST, system_volume=volume,
                          mount_test_only=True, kernel_abi="ios", userspace_verified=False)
            macos_volume.verify_media(report)
        (result / "boot-media.json").write_text(json.dumps(report, indent=2) + "\n")
        result.rename(package)
    print(f"Staged: {package / 't70pro-usb.img'} ({total} bytes), SHA-256 {report['image_sha256']}", flush=True)

if __name__ == "__main__":
    main()
