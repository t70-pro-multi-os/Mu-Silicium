#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Inspect a local, powered-off macOS VM image. Print System metadata to stdout."""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

sys.dont_write_bytecode = True
import macos_volume


def require(ok, message):
    if not ok:
        raise ValueError(message)


def identity(image):
    """Bind the host inspection to a regular disk image and its System store."""
    require(image.is_file() and image.suffix == ".img", "Expected a local raw VM image file")
    stat = image.stat()
    with image.open("rb") as f:
        gpt = f.read(34 * 512)
        require(len(gpt) == 34 * 512 and gpt[512:520] == b"EFI PART", "Expected 512-byte GPT sectors")
        table, count, stride, crc = struct.unpack_from("<QIII", gpt, 512 + 72)
        require(table == 2 and count == 128 and stride == 128 and zlib.crc32(gpt[1024:]) == crc,
                "Invalid VM GPT entries")
        part = gpt[1152:1280]
        start, end = struct.unpack_from("<QQ", part, 32)
        require(str(uuid.UUID(bytes_le=part[:16])) == "7c3457ef-0000-11aa-aa11-00306543ecac" and
                34 <= start <= end < stat.st_size // 512 - 33, "Expected VM System APFS store at s2")
        f.seek(start * 512)
        page = f.read(4096)
        require(len(page) == 4096 and page[32:36] == b"NXSB", "Missing APFS store")
    return dict(image_bytes=stat.st_size, mtime_ns=stat.st_mtime_ns, gpt_sha256=hashlib.sha256(gpt).hexdigest(),
                store_offset=start * 512, store_bytes=(end - start + 1) * 512,
                container_header_sha256=hashlib.sha256(page).hexdigest())


def plist(*args):
    return plistlib.loads(subprocess.check_output(args))


def image_parent(entities):
    # The APFS synthesised disks and partitions can precede the image device.
    parents = [entry.get("dev-entry", "") for entry in entities
               if entry.get("content-hint") == "GUID_partition_scheme"]
    require(len(parents) == 1 and re.fullmatch(r"/dev/disk\d+", parents[0]),
            "Expected one GPT parent for the VM disk image")
    return parents[0]


def matching_images(hdi, image):
    return [row for row in plist(hdi, "info", "-plist")["images"]
            if row.get("image-path") and Path(row["image-path"]).resolve() == image]


def inspect(image, *, include_volume_group=False):
    image = image.resolve(strict=True)
    original = identity(image)
    hdi = "/usr/bin/hdiutil"
    disk = "/usr/sbin/diskutil"
    require(not matching_images(hdi, image), "This VM disk is already attached")
    attached = plist(hdi, "attach", "-readonly", "-nomount", "-nobrowse", "-plist", str(image))
    try:
        entries = matching_images(hdi, image)
        require(len(entries) == 1 and entries[0].get("writeable") is False,
                "Expected exactly one read-only attachment of the selected image")
        devices = entries[0]["system-entities"]
        parent = image_parent(devices)
        require(parent in {d.get("dev-entry") for d in attached["system-entities"]},
                "Image attachment and disk registry disagree")
        disk_ids = {d["dev-entry"] for d in devices if "dev-entry" in d}
        require(parent + "s2" in disk_ids and not any(d.get("mount-point") for d in devices),
                "An unexpected VM volume was mounted")
        store = plist(disk, "info", "-plist", parent + "s2")
        require(store["Writable"] is False and store["TotalSize"] == original["store_bytes"],
                "Expected the read-only System store")
        containers = plist(disk, "apfs", "list", "-plist")["Containers"]
        stores = [c for c in containers if [p["DeviceIdentifier"] for p in c["PhysicalStores"]] ==
                  [Path(parent).name + "s2"]]
        require(len(stores) == 1, "Expected exactly one VM System container")
        preboots = [v for v in stores[0]["Volumes"] if v["Roles"] == ["Preboot"]]
        require(len(preboots) == 1 and not preboots[0].get("MountPoint"), "Expected one unmounted Preboot")
        preboot_uuid = str(uuid.UUID(preboots[0]["APFSVolumeUUID"])).upper()
        volumes = [v for v in stores[0]["Volumes"] if v["Roles"] == ["System"]]
        require(len(volumes) == 1 and not volumes[0].get("MountPoint"), "Expected one unmounted System volume")
        device = volumes[0]["DeviceIdentifier"]
        require("/dev/" + device in disk_ids, "System device does not belong to this VM")
        with tempfile.TemporaryDirectory(prefix="t70-system-") as folder:
            subprocess.run([disk, "mount", "readOnly", "-mountPoint", folder, device],
                           stdout=sys.stderr, check=True)
            try:
                meta = plist(disk, "info", "-plist", device)
                require(Path(meta["MountPoint"]).resolve() == Path(folder).resolve() and
                        meta["Writable"] is False and meta["WritableMedia"] is False and
                        meta["WritableVolume"] is False and meta["Sealed"] == "Yes" and
                        meta["VolumeUUID"] == volumes[0]["APFSVolumeUUID"], "Expected a sealed read-only System")
                version = Path(folder) / "System/Library/CoreServices/SystemVersion.plist"
                require(version.resolve().is_relative_to(Path(folder).resolve()), "Invalid SystemVersion path")
                os_info = plistlib.loads(version.read_bytes())
                require(os_info["ProductBuildVersion"] == macos_volume.BUILD and
                        os_info["ProductVersion"] == macos_volume.VERSION, "Unexpected macOS build")
                slices = {}
                for name in ("sbin/launchd", "usr/lib/dyld"):
                    binary = Path(folder) / name
                    if name == "usr/lib/dyld" and (not binary.is_file() or
                            not binary.resolve().is_relative_to(Path(folder).resolve())):
                        continue
                    require(binary.resolve().is_relative_to(Path(folder).resolve()) and binary.is_file(),
                            "Missing 23G93 system executable: " + name)
                    slices[name] = subprocess.check_output(
                        ["/usr/bin/xcrun", "lipo", "-archs", binary], text=True).split()
                snaps = plist(disk, "apfs", "listSnapshots", "-plist", device)["Snapshots"]
                require(len(snaps) == 1 and snaps[0]["SnapshotXID"] > 0, "Expected one system snapshot")
                result = dict(image=str(image), identity=original, volume_uuid=meta["VolumeUUID"],
                              build=macos_volume.BUILD, sealed=True, snapshot=snaps[0]["SnapshotName"],
                              xid=snaps[0]["SnapshotXID"], preboot_uuid=preboot_uuid, slices=slices)
                if include_volume_group:
                    result.update(read_volume_group(disk, stores[0], device, meta["VolumeUUID"]))
            finally:
                subprocess.run([disk, "unmount", device], stdout=sys.stderr, check=True)
    finally:
        # Resolve our own attachment again even after an inspection error.
        entries = matching_images(hdi, image)
        if entries:
            require(len(entries) == 1 and entries[0].get("writeable") is False,
                    "Cannot uniquely identify the temporary read-only VM disk")
            parent = image_parent(entries[0]["system-entities"])
            subprocess.run([hdi, "detach", parent], stdout=sys.stderr, check=True)
    require(original == identity(image), "VM image changed during inspection")
    return result


def read_volume_group(disk, store, device, system_uuid):
    containers = plist(disk, "apfs", "listVolumeGroups", "-plist", store["ContainerReference"])["Containers"]
    require(len(containers) == 1 and containers[0]["APFSContainerUUID"] == store["APFSContainerUUID"],
            "The volume group belongs to a different APFS container")
    groups = [group for group in containers[0]["VolumeGroups"] if any(
        v["Role"] == "System" and v["DeviceIdentifier"] == device and v["DiskUUID"] == system_uuid
        for v in group["Volumes"]
    )]
    require(len(groups) == 1, "Expected one boot volume group for the sealed System")
    data = [v for v in groups[0]["Volumes"] if v["Role"] == "Data"]
    require(len(data) == 1 and any(
        v["Roles"] == ["Data"] and v["DeviceIdentifier"] == data[0]["DeviceIdentifier"] and
        v["APFSVolumeUUID"] == data[0]["DiskUUID"] for v in store["Volumes"]
    ), "Expected one Data volume in the boot volume group")
    return dict(volume_group_uuid=str(uuid.UUID(groups[0]["APFSVolumeGroupUUID"])).upper(),
                data_uuid=str(uuid.UUID(data[0]["DiskUUID"])).upper())


def validate_source(record):
    """Validate the inspection again inside the builder before opening the VM disk."""
    image = Path(record["image"]).resolve(strict=True)
    actual = identity(image)
    require(actual == record["identity"] and record["build"] == macos_volume.BUILD and
            record["sealed"] is True and int(record["xid"]) > 0 and
            actual["image_bytes"] == 64 << 30 and "," not in str(image),
            "Expected the unchanged, inspected 64 GiB 23G93 VM")
    return image

def installed_overlay(tmp, record, media, partition, cryptexes=None):
    """Build an ephemeral GPT over a read-only VM backing. Keep only the APFS store."""
    from xnu_paths import disk_tool
    image = validate_source(record)
    first, size = partition
    if (first, size) != (record["identity"]["store_offset"], record["identity"]["store_bytes"]):
        raise ValueError("VM APFS store and System inspection disagree")
    total = image.stat().st_size
    esp = media["partitions"][0]
    if (not image.is_file() or total % 512 or first % 512 or size % 512 or
            first < esp["offset"] + esp["bytes"] or first + size > total - 34 * 512):
        raise ValueError("The installed APFS store cannot coexist with the removable ESP")
    disk = tmp / "installed.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-o", "cluster_size=4096",
                    "-F", "raw", "-b", image, disk], check=True)
    # The QEMU guest must not see the VM boot and recovery partitions.
    for start, n in ((0, first), (first + size, total - first - size)):
        while n:
            count = min(n, 256 << 20)
            subprocess.run(["qemu-io", "-f", "qcow2", "-c", f"write -q -z {start} {count}", disk], check=True)
            n -= count
            start += count
    gpt = tmp / "geometry.img"
    with gpt.open("xb") as f:
        f.truncate(total)
    recipe = "label: gpt\nunit: sectors\n\n"
    apfs = media["partitions"][1]["type"]
    entries = [("EFI", esp["offset"], esp["bytes"], esp["type"]), ("OS", first, size, apfs)]
    if cryptexes:
        require(cryptexes == macos_volume.cryptex_layout(first + size, total), "Unexpected cryptex map")
        entries.extend((k, v["offset"], v["bytes"], apfs) for k, v in cryptexes.items())
    for name, start, length, guid in entries:
        recipe += f"start={start // 512}, size={length // 512}, type={guid}, name={name}\n"
    subprocess.run(disk_tool("sfdisk", "--no-reread", "--no-tell-kernel", "--quiet", gpt),
                   input=recipe, text=True, check=True)
    subprocess.run(disk_tool("sfdisk", "--verify", gpt), check=True)
    with gpt.open("rb") as f:
        for name, at, length in (("start", 0, 34 * 512), ("end", total - 33 * 512, 33 * 512)):
            f.seek(at)
            block = f.read(length)
            if name == "start":
                table = block[1024:]
                for i, (label, offset, count, guid) in enumerate(entries):
                    row = table[i * 128:(i + 1) * 128]
                    require(row[:16] == uuid.UUID(guid).bytes_le and
                            row[56:].decode("utf-16-le").rstrip("\0") == label, "Wrong VM GPT identity")
                    low, high = struct.unpack_from("<QQ", table, i * 128 + 32)
                    if low * 512 != offset or (high + 1 - low) * 512 != count:
                        raise ValueError("GPT tool changed a partition extent")
            path = tmp / f"gpt-{name}.bin"
            path.write_bytes(block)
            request = f"write -q -s {path} {at} {length}"
            subprocess.run(["qemu-io", "-f", "qcow2", "-c", request, disk], check=True)
    return disk


def check_overlay(disk, source):
    """Confirm the VM APFS store is served entirely from its read-only backing."""
    require(disk.is_file() and not disk.is_symlink(), "Invalid local image")
    base = validate_source(source)
    info = json.loads(subprocess.check_output(["qemu-img", "info", "--output=json", "-f", "qcow2", disk]))
    require(info["format"] == "qcow2" and info["backing-filename-format"] == "raw" and
            info["virtual-size"] == source["identity"]["image_bytes"] and
            Path(info["backing-filename"]).resolve() == base, "Wrong VM backing file")
    subprocess.run(["qemu-img", "check", "-q", "-f", "qcow2", disk], check=True)
    spans = json.loads(subprocess.check_output(["qemu-img", "map", "--output=json", "-f", "qcow2", disk]))
    start = source["identity"]["store_offset"]
    end = start + source["identity"]["store_bytes"]
    for span in spans:
        if span["start"] < end and span["start"] + span["length"] > start:
            require(span["depth"] == 1, "The local overlay shadows part of the VM APFS store")


def local_image(tmp, package, source, report, build):
    """Keep one verified image locally. Each guest gets a fresh writable top layer."""
    import shutil
    from volume_handoff import sha

    def digest(path):
        with path.open("rb") as f:
            return hashlib.file_digest(f, "sha256").hexdigest()

    name = "t70pro-23G93.qcow2"
    folder = package / "installed"
    image = folder / name
    require(not folder.is_symlink(), "Unexpected installed package link")
    binding = {key: report[key] for key in ("installed_volume", "test_kernel_sha256", "esp_source_sha256",
                                            "data_seed", "volume_build", "medium_bytes")}
    binding["recipe"] = {p.name: sha(p.read_bytes()) for p in
                         (Path(__file__), Path(macos_volume.__file__), Path(__file__).with_name("volume_handoff.py"))}
    if not folder.exists():
        built = build()
        check_overlay(built, source)
        with tempfile.TemporaryDirectory(prefix="prepare-installed-", dir=package) as staging:
            ready = Path(staging) / "ready"
            ready.mkdir(mode=0o700)
            target = ready / name
            checksum = digest(built)
            shutil.copyfile(built, target)
            target.chmod(0o400)
            require(digest(target) == checksum, "The local qcow2 readback differs")
            evidence = {key: report[key] for key in ("boot_files", "system_volume_input", "efi_source",
                                                     "cryptexes", "trust_cache_entries")}
            meta = dict(image=name, sha256=checksum, bytes=target.stat().st_size, binding=binding,
                        evidence=evidence, requires_original_vm=True, physical_device=False)
            (ready / "image.json").write_text(json.dumps(meta, indent=2) + "\n")
            ready.rename(folder)
    else:
        meta = json.loads((folder / "image.json").read_text())
        require(meta["binding"] == binding and meta["image"] == name and meta["requires_original_vm"] and
                image.stat().st_size == meta["bytes"] and digest(image) == meta["sha256"],
                "Saved image or build inputs changed; preserving the existing result")
        check_overlay(image, source)
        for key in ("boot_files", "system_volume_input", "efi_source", "cryptexes", "trust_cache_entries"):
            report[key] = meta["evidence"][key]
    report["local_image_sha256"] = meta["sha256"]
    report["local_image_bytes"] = meta["bytes"]
    report["local_backing_required"] = True
    report["system_store_inherited"] = True
    print("Verified local image", image, meta["sha256"], flush=True)
    run = tmp / "run.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2", "-b", image, run], check=True)
    return run


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    print(json.dumps(inspect(parser.parse_args().image)))
