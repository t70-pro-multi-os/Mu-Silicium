# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pinned, local macOS 14.6.1 System volume for T70 XNU filesystem tests."""
import hashlib
import plistlib
import uuid
import zipfile

BUILD = "23G93"
VERSION = "14.6.1"
PACKAGE = "external-macos-" + BUILD
MANIFEST = "8e2c67576d768805c47e4bf144ba311becbd47813f5e754ba6b6b229b5f49126"
MEMBER = "090-91706-091.dmg"
MEMBER_BYTES = 8370458286
MEMBER_SHA256 = "35e6543679056282059f61f1e49847b0f064957e3360d9f63c60cdff891d7e0b"
OS_UUID = uuid.UUID("63E8D68F-1310-4609-8FD8-CA9501AAFAD4")
APFS_OFFSET = 209732608
APFS_BYTES = 10687086592
APFS_SHA256 = "19d16edc788f583b5db5e9c9a9a5d67e52e04b8ba1bcb6b5fcc9e419005ee980"


def extract_os(ipsw, work):
    """Stream only the original OS DMG into a disposable builder directory."""
    if not ipsw.is_file():
        raise ValueError("Expected a local macOS 23G93 restore IPSW")
    with zipfile.ZipFile(ipsw) as archive:
        names = archive.namelist()
        if names.count("BuildManifest.plist") != 1 or names.count(MEMBER) != 1:
            raise ValueError("Missing or ambiguous 23G93 restore inputs")
        if (archive.getinfo("BuildManifest.plist").file_size > 32 << 20 or
                archive.getinfo(MEMBER).file_size != MEMBER_BYTES):
            raise ValueError("Unexpected 23G93 restore component size")
        raw = archive.read("BuildManifest.plist")
        if hashlib.sha256(raw).hexdigest() != MANIFEST:
            raise ValueError("Expected the 23G93 UniversalMac manifest")
        manifest = plistlib.loads(raw)
        identities = [item for item in manifest["BuildIdentities"]
                      if item["Info"]["DeviceClass"] == "vma2macosap"]
        if (manifest["ProductVersion"] != VERSION or manifest["ProductBuildVersion"] != BUILD or
                {item["Info"]["RestoreBehavior"] for item in identities} != {"Erase", "Update"}):
            raise ValueError("Missing 23G93 virtual Mac restore identities")
        entries = [item["Manifest"]["OS"] for item in identities]
        path = work / MEMBER
        sha256, sha384 = hashlib.sha256(), hashlib.sha384()
        with archive.open(MEMBER) as source, path.open("xb") as destination:
            while chunk := source.read(4 << 20):
                sha256.update(chunk)
                sha384.update(chunk)
                destination.write(chunk)
        if (sha256.hexdigest() != MEMBER_SHA256 or path.stat().st_size != MEMBER_BYTES or
                not all(item["Info"]["Path"] == MEMBER and item["Info"]["HashMethod"] == "sha2-384" and
                        item["Digest"] == sha384.digest() for item in entries)):
            raise ValueError("OS DMG differs from the pinned 23G93 restore image")
        print("Verified macOS", VERSION, BUILD, MEMBER, sha256.hexdigest(), flush=True)
        return path


def verify_media(media):
    """Keep the filesystem-only run independent of any iPad boot or Data bundle."""
    parts = media["partitions"]
    volume = media["system_volume"]
    if (media.get("volume_build") != BUILD or media.get("volume_version") != VERSION or
            media.get("manifest_sha256") != MANIFEST or media.get("kernel_abi") != "ios" or
            media.get("mount_test_only") is not True or media.get("data_seed") or media.get("restore") or
            media["ipsw_member_sha256"] != {MEMBER: MEMBER_SHA256} or
            [p["name"] for p in parts] != ["EFI", "OS"] or parts[1]["bytes"] != APFS_BYTES or
            parts[1]["sha256"] != APFS_SHA256 or volume["sha256"] != APFS_SHA256 or
            volume["valid_superblocks"] < 1 or media.get("data_volume_supplied") is not False or
            volume["volume_uuid"] != media["root_volume_uuid"] or media["root_volume_uuid"] != str(OS_UUID).upper()):
        raise ValueError("Expected the standalone 23G93 APFS System volume")


# Additional, read-only GPT entries in the disposable VM overlay. The recovery
# space at the end of the original image remains intact in the backing file.
CRYPTEXES = (
    ("SystemOS", "Cryptex1,SystemOS", "090-91768-091.dmg", 5194645504,
     "1af1be08baa606e70084b2b6b12ad6d52791dab466733a999c8755c9c3b146b3",
     "069A2122-A99D-4309-AD13-042E501D4FE5"),
    ("App", "Cryptex1,AppOS", "090-91823-094.dmg", 23068672,
     "76627f144f150928d66ba647221c24554286edd2710540079d095707c64ea3f8",
     "487E9280-3DCA-4095-99B0-B18BCCD685AB"),
)


def cryptex_layout(store_end, capacity):
    result = {}
    for label, key, member, size, digest, volume in CRYPTEXES:
        start = (store_end + 1048575) & ~1048575
        if start + size > capacity - 33 * 512:
            raise ValueError("Insufficient space after the original APFS store")
        result[label] = dict(offset=start, bytes=size, member=member, component=key,
                             volume_uuid=volume, sha256=digest)
        store_end = start + size
    return result


def stage_cryptexes(ipsw, tmp, disk, layout):
    """Stream checked, unmodified cryptex images into the private qcow2 only."""
    import subprocess
    if disk.parent != tmp or disk.name != "installed.qcow2" or disk.is_symlink():
        raise ValueError("Expected the private VM overlay")
    with zipfile.ZipFile(ipsw) as z:
        raw = z.read("BuildManifest.plist")
        if hashlib.sha256(raw).hexdigest() != MANIFEST:
            raise ValueError("Wrong cryptex BuildManifest")
        identities = [i["Manifest"] for i in plistlib.loads(raw)["BuildIdentities"]
                      if i["Info"]["DeviceClass"] == "vma2macosap"]
        for label, key, name, size, pin, volume in CRYPTEXES:
            window = layout[label]
            if (z.namelist().count(name) != 1 or z.getinfo(name).file_size != size or
                    not identities or window["volume_uuid"] != volume or window["bytes"] != size):
                raise ValueError("Wrong 23G93 component " + label)
            source = tmp / "cryptex-block.raw"
            local, apple = hashlib.sha256(), hashlib.sha384()
            count = 0
            with z.open(name) as src:
                while data := src.read(128 << 20):
                    if count + len(data) > size or len(data) % 512:
                        raise ValueError("Incorrect restore block extent")
                    local.update(data)
                    apple.update(data)
                    source.write_bytes(data)
                    offset = window["offset"] + count
                    request = f"write -q -s {source} {offset} {len(data)}"
                    subprocess.run(["qemu-io", "-f", "qcow2", "-c", request, disk], check=True)
                    region = (f"driver=raw,offset={offset},size={len(data)},file.driver=qcow2,"
                              f"file.file.driver=file,file.file.filename={disk}")
                    subprocess.run(["qemu-img", "compare", "-q", "--image-opts",
                                    f"driver=raw,file.driver=file,file.filename={source}", region], check=True)
                    count += len(data)
            source.unlink()
            if (count != size or local.hexdigest() != pin or not all(
                    i[key]["Info"]["Path"] == name and i[key]["Digest"] == apple.digest() for i in identities)):
                raise ValueError("Wrong IPSW or cryptex hash for " + label)
            window.update(sha384=apple.hexdigest(), readback_verified=True)
            print("Verified", label, count, "bytes and all overlay blocks", flush=True)
