#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Assemble the LK v4 boot bundle offline. No device, USB, partition or fastboot access."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

sys.dont_write_bytecode = True
from xnu_paths import OUT
from restore_inputs import COMMON, original_inputs, check
from data_seed import verified_seed
from unixnu import payload, bootimg

HERE = Path(__file__).resolve().parent
MU = HERE.parents[3]
PLATFORM = OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB"
FILES = {"xnu/kernel.macho": "kernel.macho",
         "xnu/kernel.macho.adt": "kernel.macho.adt",
         "xnu/kernel.macho.trustcache": "kernel.macho.trustcache",
         "xnu/data.dbr": "scratch-data.img",
         "EFI/Teclast/DarwinBoot.efi": "DarwinBoot.efi"}
MIB = 1 << 20


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def unpack(path):
    raw = path.read_bytes()
    check(4096 < len(raw) <= 64 * MIB and raw[:8] == b"ANDROID!" and
          struct.unpack_from("<I", raw, 40)[0] == 4, "Expected an MT6789 Android v4 boot image")
    kernel, ramdisk, _, header = struct.unpack_from("<IIII", raw, 8)
    offset = 4096 + ((kernel + 4095) & ~4095)
    check(header == 1584 and kernel and offset + ramdisk <= len(raw), "Invalid kernel or ramdisk length")
    return raw[4096:4096+kernel], raw[offset:offset+ramdisk]


def assemble():
    package = OUT / "external-restore"
    media = json.loads((package / "boot-media.json").read_text())
    check([part["name"] for part in media["partitions"]] == ["EFI", "userdata"], "Wrong root layout")
    files = package / "boot-update"
    if (files / "boot-update.json").is_file():
        update = json.loads((files / "boot-update.json").read_text())
        check(update["image_sha256"] == media["image_sha256"], "Update targets another image")
    else:
        files = package / "boot-files"
        update = media
    check(update["data_seed"] == verified_seed(OUT / "data/21H461", media["root_volume_uuid"]),
          "RAM disk and volume records differ")
    trust, info = original_inputs(OUT)
    check((files / "xnu/kernel.macho.trustcache").read_bytes() == trust, "Trust cache mismatch")
    for name, checksum in update["boot_files"].items():
        check(sha(files / name) == checksum, "Stale EFI input " + name)
    launcher = (files / "EFI/BOOT/BOOTAA64.EFI").read_bytes()
    check("UniXNU FAT initrd".encode("utf-16le") in launcher, "Use the initrd-aware MT6789 EFI application")
    raw = OUT / "userdata/userdata-root.img"
    if raw.exists():
        check(raw.stat().st_size == media["restore"]["bytes"] and sha(raw) == media["restore"]["sha256"],
              "Raw root must match the whole external userdata partition")
    kernel, initial = unpack(PLATFORM / "T70Pro-UEFI-boot.img")
    check(not initial and kernel[:4] == bytes.fromhex("02214c18"), "Expected the clean G3D1 LK kernel")
    expanded = subprocess.run(["lz4", "-dc"], input=kernel, stdout=subprocess.PIPE, check=True).stdout
    fd = PLATFORM / "FV/SILICIUM_UEFI.fd"
    check(expanded == (PLATFORM / "T70Pro-UEFI.Image").read_bytes() and
          fd.stat().st_size == 4 * MIB and expanded.endswith(fd.read_bytes()),
          "BootShim and firmware are not from the same build")
    line = payload.check_args(["-v", "keepsyms=1", "debug=0x14e", "maxcpus=6"])
    config = ('version = 1\n[boot]\ntimeout = 0\ndefault = "xnu"\n[kits]\nautoload = false\n'
              '[[driver]]\npath = "Payloads/DarwinBoot.efi"\n'
              '[[entry]]\nid = "xnu"\ntitle = "MT6789"\ntype = "xnu"\n'
              'path = "Payloads/kernel.macho"\ninitrd = "Payloads/scratch-data.img"\n'
              f'args = "{line}"\n')
    root = OUT / "preflight"
    check(not root.is_symlink(), "Unexpected output link")
    with tempfile.TemporaryDirectory(dir=OUT, prefix="prepare-lk-") as td:
        work = Path(td)
        ready = work / "ready"
        fat, target = ready / "payload/payload.img", ready / "boot/boot.img"
        fat.parent.mkdir(parents=True)
        target.parent.mkdir()
        # On MT6789 the removable ESP application hands off the physical
        # MUSB/MSDC1 disk, then opens the payload supplied by the LK initrd.
        esp = ready / "esp/EFI/BOOT/BOOTAA64.EFI"
        esp.parent.mkdir(parents=True)
        os.link(files / "EFI/BOOT/BOOTAA64.EFI", esp)
        check(sha(esp) == update["boot_files"]["EFI/BOOT/BOOTAA64.EFI"], "Stale external EFI")
        (ready / "userdata").mkdir()
        userdata = ready / "userdata/userdata-root.img"
        span = media["restore"]
        if raw.exists():
            os.link(raw, userdata)
        else:
            with (package / "t70pro-usb.img").open("rb") as src, userdata.open("xb") as dest:
                src.seek(span["offset"])
                remaining = span["bytes"]
                while remaining:
                    chunk = src.read(min(remaining, 4 * MIB))
                    check(chunk, "Truncated userdata")
                    dest.write(chunk)
                    remaining -= len(chunk)
            check(sha(userdata) == span["sha256"], "Reconstructed userdata differs")
        with userdata.open("rb") as f:
            header_hash = hashlib.sha256(f.read(4096)).hexdigest()
        root_info = dict(destination="external userdata only", userdata_bytes=span["bytes"],
                         image_bytes=span["bytes"], image_sha256=span["sha256"],
                         manifest_sha256=header_hash, hardware_tested=False,
                         windows=[dict(name=name, offset=w["offset"] - span["offset"], size=w["bytes"],
                                       sha256=w["sha256"]) for name, w in span["windows"].items()])
        (ready / "userdata/userdata-root.json").write_text(json.dumps(root_info, indent=2) + "\n")
        stage = work / "fat"
        base = stage / "EFI/UniXNU"
        dest = base / "Payloads"
        dest.mkdir(parents=True)
        (base / "unixnu.toml").write_text(config)
        for src, name in FILES.items():
            shutil.copyfile(files / src, dest / name)
        for p in stage.rglob("*"):
            os.utime(p, (payload.EPOCH, payload.EPOCH))
        # mformat stamps FAT metadata with the current time. Reuse the
        # exact verified volume if all requested paths and contents match.
        cached = root / "payload/payload.img"
        manifest = cached.with_suffix(".json")
        previous = json.loads(manifest.read_text()) if manifest.is_file() else {}
        requested = {str(p.relative_to(stage)): sha(p) for p in stage.rglob("*") if p.is_file()}
        if (cached.is_file() and not cached.is_symlink() and previous.get("files") == requested
                and previous.get("payload_sha256") == sha(cached)):
            os.link(cached, fat)
        else:
            payload.write_volume(stage, fat, "UNIXNU", 56)
        with fat.open("rb") as stream:
            bpb = stream.read(512)
            check(bpb[71:82] == b"UNIXNU     " and bpb[82:90] == b"FAT32   " and
                  struct.unpack_from("<I", bpb, 32)[0] * 512 == fat.stat().st_size == 56 * MIB,
                  "Unexpected FAT32 payload geometry")
        hashes = {}
        for p in stage.rglob("*"):
            if not p.is_file():
                continue
            name = str(p.relative_to(stage))
            data = subprocess.check_output(["mcopy", "-i", fat, "::/" + name, "-"])
            hashes[name] = hashlib.sha256(data).hexdigest()
            check(hashes[name] == sha(p), "FAT readback mismatch: " + name)
        record = dict(payload_bytes=fat.stat().st_size, payload_sha256=sha(fat), files=hashes,
                      args=tomllib.loads(config)["entry"][0]["args"], trust_cache_sha256=info["trust_cache_sha256"],
                      data_uuid=update["data_seed"]["volume_uuid"], data_ramdisk_sha256=update["data_seed"]["encoded_sha256"],
                      setup_modified=False, hardware_tested=False)
        (fat.parent / "payload.json").write_text(json.dumps(record, indent=2) + "\n")
        packed = work / "firmware.lz4"
        packed.write_bytes(kernel)
        subprocess.run([sys.executable, MU / "Resources/Scripts/mkbootimg.py", "--header_version", "4",
                        "--kernel", packed, "--ramdisk", fat, "--output", target], check=True)
        # LK supplies the live FDT via x0. G3D1 uses legacy LZ4 in a v4 header.
        check(unpack(target) == (kernel, fat.read_bytes()), "Packed v4 payload differs")
        result = bootimg.verify(target, kernel, b"", fat, {"header_version": 4, "pagesize": 4096}, "lz4")
        result.update(boot_sha256=sha(target), boot_bytes=target.stat().st_size, fd_sha256=sha(fd),
                      compression="lz4-legacy", dtb_source="G3D1 LK x0", payload_sha256=sha(fat),
                      external_boot_files=update["boot_files"], root_uuid=media["root_volume_uuid"],
                      required_esp="esp/EFI/BOOT/BOOTAA64.EFI", userdata_target="external",
                      firmware_reads_initrd_via="MT6789 EFI and UniXNURamDiskDxe BlockIo",
                      signed_volume_verified=False, original_trust_cache_entries=info["trust_cache_entries"],
                      userdata_sha256=root_info["image_sha256"], device_commands_run=False, hardware_tested=False,
                      installation_verified=False, root_authentication_verified=False)
        # The test record is applicable only when every input and the packed
        # image are identical. Never reuse a pass/stop from another build.
        for medium in ("usb", "sd"):
            state = OUT / f"analysis/t70-native-{medium}-touch-g3d1-restore-boot/state.json"
            if state.is_file():
                d = json.loads(state.read_text())
                if (d.get("firmware_sha256") == result["boot_sha256"] and
                        d.get("boot_files") == result["external_boot_files"] and d.get("boot_bundle")):
                    result.setdefault("qemu", {})[medium] = {k: d.get(k) for k in (
                        "status", "restore_disks", "data_ready", "trust_caches_loaded", "mount_observed",
                        "root_auth_errno", "missing_dt_inputs", "systemos_mounted", "data_mounted",
                        "touch_verified", "sensors_verified")}
        (target.parent / "boot.json").write_text(json.dumps(result, indent=2) + "\n")
        old = work / "old"
        if root.exists():
            check((root / "boot/boot.json").is_file(), "Preserving unrelated preflight directory")
            root.rename(old)
        try:
            ready.rename(root)
        except OSError:
            if old.exists():
                old.rename(root)
            raise
        print("Validated Android v4 boot, payload and original external root inputs", json.dumps(result, indent=2))


if __name__ == "__main__":
    if "--locked" not in sys.argv:
        os.execv(str(MU / "Resources/Scripts/with-build-lock"),
                 ["with-build-lock", "T70Pro", "Prepare offline MT6789 boot payload", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), "--locked"])
    assemble()
