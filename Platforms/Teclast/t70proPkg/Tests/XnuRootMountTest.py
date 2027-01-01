#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check T70 APFS root observations without starting a VM or opening a device."""
import json
from pathlib import Path
import runpy
import sys

sys.dont_write_bytecode = True
XNU = Path(__file__).resolve().parents[1] / "Xnu"
sys.path.insert(0, str(XNU))
import macos_volume

board = runpy.run_path(str(XNU / "qemu-board-check.py"))
observe = board["observe_storage"]

UUID = "04769D26-2CA0-4825-B443-E2E5F88300F2"


def check(medium, whole):
    usb = medium == "usb"
    sectors = 18853888 if usb else 33554432
    driver, host = ("usb0@5200000", "MT6789 MUSB") if usb else ("msdc1@5240000", "MT6789 MSDC1")
    child = "OS/" if whole else ""
    device = "disk5s1" if usb else "disk2s1"
    lines = [
        f"{host}: matched UEFI sector 2048, {sectors} sectors of 512 bytes",
        f"Got boot device = IOService:/ArmDTPlatform/{driver}/{host}/{child}IOBlockStorageDriver/"
        "Media/AppleAPFSContainer/UpdateOS@1",
        f"BSD root: {device}, major 1, minor 4",
        "apfs_vfsop_mountroot:2965: apfs: mountroot called!",
        f"handle_mount:817: {device} vol-uuid: {UUID} block size: 4096",
        f"apfs_log_op_with_proc:3091: {device} mount-complete volume UpdateOS, requested by: kernel_task (pid 0)",
        "APFS root authentication returned errno 80",
    ]
    log = "\n".join(f"[{i}]: {line}" for i, line in enumerate(lines))

    def replay(text):
        result = dict(medium=medium, whole_disks=whole, esp_lba=2048, medium_bytes=sectors * 512,
                      root_volume_uuid=UUID, dmesg=text, root_authenticated=False, status="panic")
        observe(result)
        assert not result["root_authenticated"] and result["status"] == "panic"
        return result

    good = replay(log)
    assert good["mount_observed"] and good["storage_match"] and good["root_device"] == device
    for old, new in (
        ("sector 2048,", "sector 4096,"),
        (f"{sectors} sectors", "42 sectors"),
        (driver, "ufs@0"),
        (f"/{host}/", "/other/"),
        (f"/{child}IOBlockStorageDriver/", "/SystemOS/IOBlockStorageDriver/"),
        (f"BSD root: {device},", "BSD root: disk4s1,"),
        ("apfs: mountroot called!", "apfs: unrelated mount"),
        (UUID, UUID[:-1] + "1"),
        (f"{device} vol-uuid:", "disk4s1 vol-uuid:"),
        (f"{device} mount-complete", "disk4s1 mount-complete"),
        ("mount-complete volume UpdateOS,", "mount-complete volume Data,"),
        ("mount-complete", "mounting"),
    ):
        assert old in log and not replay(log.replace(old, new))["mount_observed"], old
    for first in range(5):
        reordered = lines.copy()
        reordered[first], reordered[first + 1] = reordered[first + 1], reordered[first]
        assert not replay("\n".join(reordered))["mount_observed"], first
    assert not replay(log + "\nBSD root: disk8s1, major 1, minor 8")["mount_observed"]
    assert not replay("")["mount_observed"]
    assert not replay(log + "\n" + log)["mount_observed"]


def check_recorded():
    """Recheck the four on-disk ESP runs against the current images and firmware."""
    out = board["OUT"]
    digest = board["digest"]
    firmware = digest(out.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img")
    for package, build, suffix in (("external-restore", "21H461", "restore-image"),
                                   (macos_volume.PACKAGE, macos_volume.BUILD, "macos-23G93-image")):
        media = json.loads((out / package / "boot-media.json").read_text())
        if build == macos_volume.BUILD:
            macos_volume.verify_media(media)
        else:
            assert media["root_volume_uuid"] == UUID and media["restore"]
        image = out / package / "t70pro-usb.img"
        assert image.stat().st_size == media["image_bytes"] and digest(image) == media["image_sha256"], image
        for medium in ("usb", "sd"):
            path = out / "analysis" / f"t70-native-{medium}-touch-g3d1-{suffix}" / "state.json"
            state = json.loads(path.read_text())
            binary = ("qemu-system-aarch64-cocoa" if state.get("display_backend") == "cocoa"
                      else "qemu-system-aarch64")
            qemu = digest(out / "tools/t70-board/build" / binary)
            expected = dict(medium=medium, volume_build=build, kernel_abi="ios", efi_source="image",
                            image_sha256=media["image_sha256"], image_bytes=media["image_bytes"],
                            medium_bytes=board["SD_BYTES"] if medium == "sd" else media["image_bytes"],
                            esp_lba=media["partitions"][0]["offset"] // 512, boot_files=media["boot_files"],
                            root_volume_uuid=media["root_volume_uuid"], firmware_sha256=firmware,
                            qemu_sha256=qemu, whole_disks=build == "21H461", boot_bundle=False,
                            physical_device=False, storage_match=True, mount_observed=True)
            assert state["status"] in ("panic", "observation_ended") and not state.get("error"), path
            for key, value in expected.items():
                assert state.get(key) == value, (path, key)
            replay = dict(state)
            observe(replay)
            for key in ("storage_match", "mount_observed", "root_device", "root_path"):
                assert state[key] == replay[key], (path, key)
            if state["whole_disks"]:
                windows = media["restore"]["windows"]
                assert replay["restore_disks"] == [(name, str(windows[name]["offset"] // 512),
                                                     str(windows[name]["bytes"] // 512))
                                                    for name in ("OS", "SystemOS")], path
            print(build, medium, state["root_device"], "APFS mounted", "status", state["status"],
                  "root authenticated", state["root_authenticated"], "errno", state["root_auth_errno"], flush=True)


if __name__ == "__main__":
    if not __debug__ or sys.argv[1:] not in ([], ["--recorded"]):
        sys.exit("Use python3 -B XnuRootMountTest.py [--recorded] with assertions enabled")
    for medium in ("usb", "sd"):
        for whole in (False, True):
            check(medium, whole)
    print("PASS: USB and SD root selection, UUID, volume, event order and post-mount failure")
    if "--recorded" in sys.argv:
        check_recorded()
