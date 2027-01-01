#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Replay only verified graphical runs. APFS success and PID 1 are separate."""
import argparse
from pathlib import Path
import json
import re
import runpy
import sys

sys.dont_write_bytecode = True
XNU = Path(__file__).resolve().parents[1] / "Xnu"
sys.path.insert(0, str(XNU))
import data_seed
import macos_volume as mac
import installed_system
import volume_handoff as volume
from xnu_paths import OUT

board = runpy.run_path(str(XNU / "qemu-board-check.py"))


def reject(callback):
    try:
        callback()
    except ValueError:
        return
    raise AssertionError("An invalid volume input was accepted")


def check_run(path, medium, media, payload, proof, trust, counts, current, saved):
    state = json.loads(path.read_text())
    installed = state["installed_volume"]
    seed = data_seed.verified_seed(OUT / "data" / mac.BUILD, installed["volume_uuid"], mac.BUILD)
    assert state["medium"] == medium and state["kernel_abi"] == "ios" and state["volume_build"] == mac.BUILD
    assert state["display_backend"] == "cocoa" and not state["physical_device"] and state["mount_test_only"]
    assert state["backing_identity_unchanged"] and state["efi_source"] == "image+SystemVolume"
    assert state["esp_source_sha256"] == media["image_sha256"]
    assert state["qemu_sha256"] == board["digest"](OUT / "tools/t70-board/build/qemu-system-aarch64-cocoa")
    assert state["firmware_sha256"] == board["digest"](OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img")
    assert all(state["system_volume_input"][k] == v for k, v in proof.items())
    assert state["boot_files"]["xnu/kernel.macho"] == state["test_kernel_sha256"]
    if current:
        assert state["test_kernel_sha256"] == board["test_kernel"]()[1]
    if saved:
        assert state["local_image_sha256"] == saved["sha256"] and state["system_store_inherited"]
        assert state["local_backing_required"] and state["local_image_bytes"] == saved["bytes"]
        assert saved["binding"]["installed_volume"] == installed
        assert saved["binding"]["test_kernel_sha256"] == state["test_kernel_sha256"]
        assert saved["evidence"]["boot_files"] == state["boot_files"]
        assert state["compression_start"] == 0 and "AppleFSCompressionTypeZlib load succeeded" in state["dmesg"]
        assert state["exec_cpu"] == {"cputype": 0x100000c, "cpusubtype": 1}
        assert state["launchd_attempted"] and "unregistered type 8" not in state["dmesg"]
        if state["launchd_errno"] == 86:
            assert "arm64" not in installed["slices"]["sbin/launchd"]
            assert "arm64e" in installed["slices"]["sbin/launchd"]
    original = (OUT / mac.PACKAGE / "boot-files/xnu/kernel.macho.adt").read_bytes()
    changed = volume.prepare_adt(original, mac.BUILD, payload, installed, True, seed)
    assert volume.sha(original) == media["boot_files"]["xnu/kernel.macho.adt"]
    assert volume.sha(changed) == state["boot_files"]["xnu/kernel.macho.adt"]
    assert volume.sha(trust) == state["boot_files"]["xnu/kernel.macho.trustcache"]
    assert state["trust_cache_entries"] == counts and state["trust_caches_loaded"]
    assert state["data_seed"] == seed and state["boot_files"]["xnu/data.dbr"] == seed["encoded_sha256"]
    assert state["data_ready"] and state["ram_disk"]["seed_sha256"] == seed["sha256"]
    assert not state["ram_disk"]["failures"] and state["ram_disk"]["ready"] == 1
    assert state["status"] in ("panic", "observation_ended") and not state.get("error")
    replay = dict(state)
    board["observe_storage"](replay)
    assert replay["storage_match"] and replay["mount_observed"] and board["verified_snapshot"](replay)
    assert state["snapshot_verified"] and not state["volume_errors"]
    info = installed["identity"]
    layout = mac.cryptex_layout(info["store_offset"] + info["store_bytes"], info["image_bytes"])
    for label, region in layout.items():
        actual = state["cryptexes"][label]
        assert actual["readback_verified"] and all(actual[k] == v for k, v in region.items())
    log = state["dmesg"]
    for flag, uid, target, event in (
        ("preboot_mounted", installed["preboot_uuid"], "/System/Volumes/Preboot", "Preboot: read-only mount verified"),
        ("systemos_mounted", layout["SystemOS"]["volume_uuid"], "/System/Volumes/Preboot/Cryptexes/OS",
         "SystemOS: read-only cryptex authenticated"),
        ("appos_mounted", layout["App"]["volume_uuid"], "/System/Volumes/Preboot/Cryptexes/App",
         "AppOS: read-only cryptex authenticated"),
        ("data_mounted", seed["volume_uuid"], "/System/Volumes/Data", "Data: /System/Volumes/Data mounted read-write on RAM"),
    ):
        dev = re.search(rf"\b(disk\d+s\d+) vol-uuid: {uid}\b", log)
        assert state[flag] and dev, target
        for item in (f"{dev[1]} mount-complete volume ", f"{target} on /dev/{dev[1]} verification errno 0",
                     "APFS " + event):
            _, found, log = log.partition(item)
            assert found, item
    assert "load_init_program: attempting to load /sbin/launchd" in log
    # A different snapshot or log must not inherit this result.
    assert not board["verified_snapshot"](dict(state, installed_volume=dict(installed, xid=installed["xid"]+1)))
    assert not board["verified_snapshot"](dict(state, dmesg=state["dmesg"].replace("successfully validated", "missing")))
    assert not board["verified_snapshot"](dict(state, root_auth_errno=80))
    reject(lambda: volume.prepare_adt(original, mac.BUILD, payload, dict(installed, snapshot="missing"), True, seed))
    reject(lambda: volume.prepare_adt(original, mac.BUILD, payload, dict(installed, sealed=False), True, seed))
    reject(lambda: volume.prepare_adt(original, mac.BUILD, payload, installed, True, dict(seed, build="21H461")))
    err = re.search(r"failed loading /sbin/launchd: errno (\d+)", log)
    print(medium, "APFS System/Preboot/SystemOS/App/Data verified, launchd errno",
          err[1] if err else "not reported", "full boot", state["status"], state.get("panic"))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--macos-ipsw", required=True, type=Path)
    p.add_argument("--medium", choices=("usb", "sd", "both"), default="both")
    p.add_argument("--current-kernel", action="store_true", help="Also require the latest prelink")
    p.add_argument("--local-image", action="store_true", help="Check the saved delta and executable evidence")
    args = p.parse_args()
    if not __debug__:
        p.error("Use Python with assertions enabled")
    media = json.loads((OUT / mac.PACKAGE / "boot-media.json").read_text())
    mac.verify_media(media)
    entities = [{"dev-entry": "/dev/disk9s2"}, {"dev-entry": "/dev/disk12"},
                {"dev-entry": "/dev/disk9", "content-hint": "GUID_partition_scheme"}]
    assert installed_system.image_parent(entities) == "/dev/disk9"
    reject(lambda: installed_system.image_parent(entities[:2]))
    reject(lambda: installed_system.image_parent(entities + entities))
    saved = None
    if args.local_image:
        parent = OUT / mac.PACKAGE / "installed"
        saved = json.loads((parent / "image.json").read_text())
        image = parent / "t70pro-23G93.qcow2"
        assert image.stat().st_size == saved["bytes"] and board["digest"](image) == saved["sha256"]
        assert saved["requires_original_vm"] and not saved["physical_device"]
        assert saved["binding"]["esp_source_sha256"] == media["image_sha256"]
        print("Verified local qcow2", saved["sha256"], flush=True)
    payload, evidence = volume.load_payload(OUT, mac.BUILD, args.macos_ipsw)
    trust, counts = volume.original_trust_caches(args.macos_ipsw)
    reject(lambda: mac.cryptex_layout(1024 << 20, 2048 << 20))
    reject(lambda: volume.verified_payload("21H461", b"", b""))
    for medium in ("usb", "sd") if args.medium == "both" else [args.medium]:
        record = OUT / "analysis" / f"t70-native-{medium}-touch-g3d1-macos-23G93-sealed-system-volume-cryptexes-data"
        check_run(record / "state.json", medium, media, payload, evidence, trust, counts, args.current_kernel, saved)


if __name__ == "__main__":
    main()
