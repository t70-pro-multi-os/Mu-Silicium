#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the real EFI files and storage driver on the T70 QEMU machine."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
import installed_system
import macos_volume
from xnu_paths import HOME, LOGS, MAC, OUT, disk_tool

HERE = Path(__file__).resolve().parent
TESTS = HERE.parent / "Tests/Qemu"
MU = HERE.parents[3]
PROJECT = MU.parent
SD_BYTES = 16 << 30
DISPLAY = "cocoa,zoom-to-fit=on" if MAC else "gtk,zoom-to-fit=on"
BOARD_BINARY = "qemu-system-aarch64-cocoa" if MAC else "qemu-system-aarch64"
SENSOR_PROFILES = {"g3d1": 1, "optical": 2, "bad-list": 3}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def overlay(tmp, medium, package, media, update, files, bundled, installed=None, cryptexes=None):
    image_efi = files is None
    original = package / "t70pro-usb.img"
    if (original.stat().st_size != media["image_bytes"] or media["usb_block_bytes"] != 512 or
            digest(original) != media["image_sha256"] or update["image_sha256"] != media["image_sha256"] or
            media["root_volume_uuid"] != update["root_volume_uuid"]):
        raise ValueError("Boot bundle and external disk do not match")
    if image_efi and (bundled or update is not media):
        raise ValueError("The on-disk ESP cannot be paired with a boot override")
    if installed:
        source = installed_system.validate_source(installed)
        stage = runpy.run_path(str(HERE / "stage-external-boot.py"))
        with source.open("rb") as stream:
            partition = stage["os_apfs"](stream, 0, source.stat().st_size)
        disk = installed_system.installed_overlay(tmp, installed, media, partition, cryptexes)
    else:
        disk = tmp / "disk.qcow2"
        backing = original
        if MAC:
            backing = tmp / "media.raw"
            shutil.copyfile(original, backing)
            backing.chmod(0o400)
            if digest(backing) != media["image_sha256"]:
                raise ValueError("Native disk staging changed the image")
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", backing, disk], check=True)

    def put(source, offset):
        request = f"write -q -s {source} {offset} {source.stat().st_size}"
        subprocess.run(["qemu-io", "-f", "qcow2", "-c", request, disk], check=True)

    if medium == "sd" and not installed:
        # SDHC needs a supported power-of-two geometry and a corresponding GPT.
        directory = package / f"layout-{SD_BYTES}"
        if not directory.exists():
            stage = runpy.run_path(str(HERE / "stage-external-boot.py"))
            stage["stage_device_layout"](package, SD_BYTES)
        plan = json.loads((directory / "layout.json").read_text())
        if (plan["image_sha256"] != media["image_sha256"] or plan["device_bytes"] != SD_BYTES or
                plan["sector_bytes"] != 512 or plan["gpt_end_offset"] != SD_BYTES - 33 * 512 or
                media["image_bytes"] > SD_BYTES):
            raise ValueError("Wrong SDHC layout")
        subprocess.run(["qemu-img", "resize", "-q", disk, str(SD_BYTES)], check=True)
        for side, at, count in (("start", 0, 34), ("end", plan["gpt_end_offset"], 33)):
            source = directory / f"gpt-{side}.bin"
            if source.stat().st_size != count * 512 or digest(source) != plan[f"gpt_{side}_sha256"]:
                raise ValueError("SDHC GPT checksum mismatch")
            put(source, at)

    part = media["partitions"][0]
    if (part["name"] != "EFI" or part["offset"] < 34 * 512 or part["offset"] % 512 or
            part["bytes"] != 256 << 20 or part["offset"] + part["bytes"] > media["image_bytes"] - 33 * 512):
        raise ValueError("Unexpected T70 EFI partition extent")
    esp = tmp / "esp.fat"
    with original.open("rb") as src, esp.open("xb") as dst:
        src.seek(part["offset"])
        for _ in range(part["bytes"] // (1 << 20)):
            dst.write(src.read(1 << 20))
    expected_files = {"EFI/BOOT/BOOTAA64.EFI", "EFI/Teclast/DarwinBoot.efi",
                      "xnu/kernel.macho", "xnu/kernel.macho.adt"}
    if update.get("data_seed"):
        expected_files.update(["xnu/data.dbr", "xnu/kernel.macho.trustcache"])
        if update["data_seed"]["encoded_sha256"] != update["boot_files"].get("xnu/data.dbr"):
            raise ValueError("Different Data image in the EFI payload")
    if digest(esp) != part["sha256"] or update["boot_files"].keys() != expected_files:
        raise ValueError("Unexpected ESP or boot file set")
    for name, expected in update["boot_files"].items():
        target = "::/" + name
        if not image_efi:
            subprocess.run(disk_tool("mcopy", "-o", "-i", esp, files / name, target), check=True)
        data = subprocess.check_output(disk_tool("mcopy", "-i", esp, target, "-"))
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError("EFI readback differs for " + name)
    if bundled:
        # Prove that DarwinBoot, XNU and its sidecars really come from the v4
        # ramdisk. Remove every fallback payload from this disposable ESP.
        for name in sorted(expected_files - {"EFI/BOOT/BOOTAA64.EFI"}):
            subprocess.run(disk_tool("mdel", "-i", esp, "::/" + name), check=True)
    # In image mode the ESP copy is only for readback. Even a byte-identical
    # mcopy would change FAT metadata and conceal a stale or missing launcher.
    if not image_efi:
        put(esp, part["offset"])
    return disk


def supply_volume_input(tmp, disk, report, ipsw, installed=None, kernel=None, arm64e_adt=None):
    """Update the disposable ESP and confirm its original kernel and sidecars."""
    from volume_handoff import load_payload, load_vma2_identity, prepare_adt
    esp = tmp / "esp.fat"
    sidecar = "xnu/kernel.macho.adt"

    def read(name):
        return subprocess.check_output(disk_tool("mcopy", "-i", esp, "::/" + name, "-"))

    payload, provenance = load_payload(OUT, report["volume_build"], ipsw)
    original = read(sidecar)
    seed = report.get("data_seed") if report.get("cryptexes") else None
    base_adt = arm64e_adt.read_bytes() if arm64e_adt else original
    # The installed 23G93 volume carries libignition boot data personalized for
    # the virtual platform this disk came from. Present the identity its real
    # DeviceTree ships so launchd finds the original apticket on the Preboot.
    identity = load_vma2_identity(ipsw) if report.get("macos_userspace") else None
    changed = prepare_adt(base_adt, report["volume_build"], payload, installed,
                          bool(report.get("cryptexes")), seed, select_root=bool(arm64e_adt),
                          writable_store=report.get("macos_userspace", False), identity=identity)
    staged = tmp / "kernel.macho.adt"
    staged.write_bytes(changed)
    subprocess.run(disk_tool("mcopy", "-o", "-i", esp, staged, "::/" + sidecar), check=True)
    hashes = dict(report["boot_files"])
    provenance["original_adt_sha256"] = hashes[sidecar]
    hashes[sidecar] = digest(staged)
    if arm64e_adt:
        from xnu_paths import RELEASE

        loader = RELEASE / "AARCH64/DarwinBoot.efi"
        name = "EFI/Teclast/DarwinBoot.efi"
        subprocess.run(disk_tool("mcopy", "-o", "-i", esp, loader, "::/" + name), check=True)
        hashes[name] = digest(loader)
        provenance["arm64e_adt_sha256"] = digest(arm64e_adt)
    if identity is not None:
        from volume_handoff import VMA2_IDENTITY_SHA256

        provenance["vma2_identity_sha256"] = VMA2_IDENTITY_SHA256
    if seed or report.get("kernel_abi") == "macos-arm64e":
        from volume_handoff import original_trust_caches

        bundle, entries = original_trust_caches(ipsw)
        cache = tmp / "kernel.macho.trustcache"
        cache.write_bytes(bundle)
        sources = [(cache, "xnu/kernel.macho.trustcache", digest(cache))]
        if seed:
            sources.insert(0, (OUT / "data" / macos_volume.BUILD / "data.dbr",
                               "xnu/data.dbr", seed["encoded_sha256"]))
        for source, name, checksum in sources:
            subprocess.run(disk_tool("mcopy", "-o", "-i", esp, source, "::/" + name), check=True)
            hashes[name] = checksum
        report["trust_cache_entries"] = entries
    if kernel:
        target = "xnu/kernel.macho"
        provenance["original_kernel_sha256"] = hashes[target]
        hashes[target] = report["test_kernel_sha256"]
        subprocess.run(disk_tool("mcopy", "-o", "-i", esp, kernel, "::/" + target), check=True)
    for name, expected in hashes.items():
        actual = hashlib.sha256(read(name)).hexdigest()
        if actual != expected:
            raise ValueError(f"Unexpected file in the SystemVolume ESP: {name}; "
                             f"expected {expected}, got {actual}")
    request = f"write -q -s {esp} {report['esp_lba'] * 512} {esp.stat().st_size}"
    subprocess.run(["qemu-io", "-f", "qcow2", "-c", request, disk], check=True)
    report.update(boot_files=hashes, system_volume_input=provenance, efi_source="image+SystemVolume")
    print("Verified original SystemVolume input", provenance["build"], provenance["payload_sha256"], flush=True)


def board_command(tmp, medium, qemu, firmware, disk, bundled, pauth=False, *, writable_usb=False):
    if writable_usb and (not pauth or medium != "usb" or bundled or disk != tmp / "installed.qcow2"
                         or not disk.is_file() or disk.is_symlink()):
        raise ValueError("Writable USB requires a private arm64e VM overlay")
    tablet = runpy.run_path(str(TESTS / "virtual-tablet.py"))
    stock = (OUT / "stock-fdt/effective.dtb").read_bytes()
    lk = (PROJECT / "t70pro-lk/out/stock/00-lk.bin").read_bytes()
    tree, loads = tablet["lk_handoff"](stock, lk, 4 << 30)
    if bundled:
        # The t70-test machine reads the v4 kernel and FDT. Hand it the
        # initrd extracted from that same boot image in a free test range.
        unpack = runpy.run_path(str(HERE / "prepare-boot-bundle.py"))["unpack"]
        _, initrd = unpack(firmware)
        base = 0x60000000
        end = base + len(initrd)
        if len(initrd) != 56 << 20 or any(a < end and a + n > base for a, n, _ in tablet["RESERVED"]) or any(
                a < end and a + len(data) > base for a, data in loads):
            raise ValueError("Invalid modeled LK initrd range")
        root, reserve = tablet["fdt_read"](tree)
        chosen = tablet["find"](root, "/chosen")[1]
        chosen["linux,initrd-start"] = tablet["cells"](base)
        chosen["linux,initrd-end"] = tablet["cells"](end)
        tree = tablet["fdt_write"](root, reserve)
        loads = [*loads, (base, initrd)]
    machine = "t70-test,virtualization=on"
    if pauth:
        root, reserve = tablet["fdt_read"](tree)
        chosen = tablet["find"](root, "/chosen")[1]
        chosen["t70,qemu-pauth"] = tablet["cells"](1)
        tree = tablet["fdt_write"](root, reserve)
        machine += ",pauth=on"
    dtb = tmp / "lk.dtb"
    dtb.write_bytes(tree)
    command = [qemu, "-M", machine, "-accel", "tcg,thread=multi",
               "-smp", "8", "-m", "4G", "-kernel", firmware, "-dtb", dtb, "-display", DISPLAY,
               "-name", "T70 Pro XNU - " + medium.upper(),
               "-nodefaults", "-nic", "none", "-no-reboot", "-no-shutdown", "-S",
               "-qmp", f"unix:{tmp / 'qmp'},server=on,wait=off"]
    for address, data in loads:
        path = tmp / f"lk-{address:x}.bin"
        path.write_bytes(data)
        command += ["-device", f"loader,file={path},addr={address:#x},force-raw=on"]
    for word, address in tablet["EFUSE"].items():
        command += ["-device", f"loader,addr={address:#x},data={tablet['DEVINFO'][word]:#x},data-len=4"]
    # QEMU's SD model requires a writable backend. Only the disposable overlay is writable.
    drive = f"if=none,id=medium,file={disk},format=qcow2"
    if medium == "usb":
        command += ["-drive", drive if writable_usb else drive + ",readonly=on",
                    "-device", "usb-storage,drive=medium,bus=usb-bus.0,port=1"]
    else:
        command += ["-drive", drive, "-device", "sd-card,drive=medium,bus=sd-bus"]
    return command


def test_kernel():
    prelink = json.loads((OUT / "analysis/xnu-ios-security-t70-external-apfs-prelink-build.json").read_text())
    path = Path(prelink["path"])
    if MAC:
        path = HOME / path.relative_to("/home/builder")
    if (not prelink["status"].startswith("emitted") or
            not path.resolve().is_relative_to(OUT / "tools/xnu-prelink-ios") or
            not {"_mt6789_macos_profile", "_mt6789_macos_volume"}.issubset(
                prelink["external_driver_metadata"]["linked_symbols_checked"]) or
            digest(path) != prelink["sha256"]):
        raise ValueError("Build the 23G93-aware T70 kernel and verify its prelink first")
    return path, prelink["sha256"]


def kernel_symbols(native, expected):
    # The selected prelinked file retains the message buffer and panic symbols.
    # Its symbols must remain usable after a later candidate has been built.
    if digest(native) != expected:
        raise ValueError("Symbols do not match the selected boot kernel")
    nm = ["xcrun", "llvm-nm"] if MAC else [PROJECT / "tools/unixnu-linux/CommandLineTools/usr/bin/nm"]
    listing = subprocess.check_output([*nm, "-n", native], text=True)
    return {fields[2]: int(fields[0], 16) for line in listing.splitlines()
            if len(fields := line.split()) == 3 and (fields[2] in ("_msgbuf", "_msgbufp", "_debugger_panic_str")
            or fields[2].startswith("_native_ram_block_"))}


def read_kernel(monitor, tmp, symbols):
    def read(address, count):
        data = bytearray()
        while len(data) < count:
            size = min(4096, count - len(data))
            words = (size + 7) // 8
            output = monitor.hmp(f"x/{words}gx {address + len(data):#x}")
            values = []
            for line in output.splitlines():
                if ":" not in line:
                    continue
                values.extend(int(value, 16) for value in
                              re.findall(r"0x([0-9a-fA-F]{1,16})", line.split(":", 1)[1]))
            if len(values) != words:
                raise ValueError(f"Cannot read kernel memory at {address + len(data):#x}")
            data.extend(b"".join(value.to_bytes(8, "little") for value in values)[:size])
        return bytes(data[:count])

    pointer_dump = monitor.hmp(f"x/1gx {symbols["_msgbufp"]:#x}")
    pointer_words = re.findall(r"0x([0-9a-fA-F]+)", pointer_dump)
    if not pointer_words:
        raise ValueError(f"Cannot read XNU message-buffer pointer; HMP={pointer_dump!r}")
    pointer = int(pointer_words[-1], 16)
    try:
        magic, size, pos, _, buffer = struct.unpack("<4IQ", read(pointer, 24))
    except (OSError, ValueError, struct.error) as error:
        raise ValueError(f"Cannot read XNU message buffer at {pointer:#x}; HMP={pointer_dump!r}") from error
    if magic != 0x63061 or not 0 <= pos < size <= 1048576:
        raise ValueError(f"Unreadable XNU message buffer: magic={magic:#x} size={size} pos={pos} buffer={buffer:#x}; "
                         f"msgbufp HMP={pointer_dump!r}")
    raw = read(buffer, size)
    log = (raw[pos:] + raw[:pos]).replace(b"\0", b"").decode("utf8", "replace")
    panic, = struct.unpack("<Q", read(symbols["_debugger_panic_str"], 8))
    reason = read(panic, 255).split(b"\0")[0].decode("utf8", "replace") if panic else None
    ram = {}
    for key, width in (("ready", 4), ("bytes", 8), ("reads", 8), ("writes", 8),
                       ("failures", 8), ("sparse", 4), ("resident_bytes", 8), ("seed_sha256", 32)):
        address = symbols.get("_native_ram_block_" + key)
        if address:
            raw = read(address, width)
            ram[key] = raw.hex() if width == 32 else int.from_bytes(raw, "little")
    return log, reason, ram


def touch_sequence(monitor, tmp, report):
    # Wait for the production ExitBootServices record before driving the
    # simulated panel. Never inject into the firmware or XNU input stack.
    def words(address, count):
        path = tmp / "gpio.bin"
        monitor.command("pmemsave", val=address, size=count * 4, filename=str(path))
        return struct.unpack(f"<{count}I", path.read_bytes())

    # The GPIO and I2C records are written by separate ExitBootServices
    # callbacks. Version may become visible before the last ready store.
    deadline = time.monotonic() + 48
    previous = None
    while time.monotonic() < deadline:
        current = words(0x43f7f080, 12)
        if current == previous and current[3] == current[7] == current[11] == 1:
            report["i2c_handoff"] = list(current[:4])
            report["gpio_handoff"] = list(current[4:8])
            report["touch_handoff"] = list(current[8:])
            break
        previous = current
        time.sleep(0.02)
    if (report.get("touch_handoff") != [1, 0x48, 9, 1] or
            report["gpio_handoff"] != [1, 188, 126, 1] or not report["i2c_handoff"][0] & 1):
        return
    report["touch_frames_read"] = 0
    for slot, point in ((0, (350, 560)), (1, (1050, 1680)), (0, None), (1, None)):
        value = (1 << 24) | (point[0] << 12) | point[1] if point else 0
        monitor.command("qom-set", path="/machine", property=f"himax-contact{slot}", value=value)
        deadline = time.monotonic() + 3
        while not (words(0x10005200, 1)[0] & (1 << 9)):
            if time.monotonic() >= deadline:
                return
            time.sleep(0.002)
        report["touch_frames_read"] += 1


def check_sensors(report):
    log = report.get("dmesg", "")
    profile = report["sensor_profile"]
    sensors = sorted(int(s) for s in re.findall(r"MT6789 SCP: sensor (\d+) ", log))
    samples = {int(kind): [int(n) for n in values.split(",")] for kind, values in
               re.findall(r"MT6789 SCP: first sample (\d+) = ([0-9,-]+) micro-units", log)}
    temperatures = dict(re.findall(r"MT6789 AUXADC: (board|LTE) NTC (-?\d+) mC", log))
    lids = re.findall(r"MH248: cover (open|closed)", log)
    report.update(sensor_types=sensors, sensor_samples=samples, thermistors=temperatures, cover=lids)
    expected = [1, 2, 3, 4, 9, 10, 11, 14, 15, 16, 17, 18, 19, 20, 22, 23, 27, 35]
    values = {1: [80000, -53000, 9800000], 2: [19220000, 4140000, -36950000],
              4: [5000, -12000, 40000], 9: [0, 0, 9807000], 11: [0, 0, 0],
              19: [1234000000, 0, 0], 27: [2000000, 0, 0]}
    if profile == "optical":
        expected = sorted(expected + [5, 8])
        values.update({5: [423000000, 0, 0], 8: [1000000, 0, 0]})
    if profile == "bad-list":
        valid = not sensors and not samples and "sensor session unavailable" in log
    else:
        valid = sensors == expected and samples == values
    report["sensors_verified"] = (valid and temperatures == {"board": "30000", "LTE": "30000"}
                                  and lids == (["closed"] if profile == "optical" else ["open"]))
    print("Sensor profile", profile, sensors, "samples", sorted(samples), temperatures, lids, flush=True)



def encode_frame(path):
    # This minimal QEMU build emits binary PPM. Keep every RGB sample intact.
    import zlib
    with path.open("rb") as image:
        if image.readline() != b"P6\n":
            raise ValueError("No P6 framebuffer")
        w, h = map(int, image.readline().split())
        if not (0 < w <= 4096 and 0 < h <= 4096) or image.readline() != b"255\n":
            raise ValueError("Unexpected framebuffer size or channels")
        pixels = image.read(3 * w * h + 1)
        if len(pixels) != 3 * w * h:
            raise ValueError("Incomplete framebuffer")

    def chunk(kind, payload):
        data = kind + payload
        return struct.pack(">I", len(payload)) + data + struct.pack(">I", zlib.crc32(data))

    rows = b"".join(b"\0" + pixels[i:i + w * 3] for i in range(0, len(pixels), w * 3))
    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows, 2)) + chunk(b"IEND", b"")


def display(view, report, final=False):
    """Use the current run only. An earlier panic must not appear in the new run."""
    if view is None:
        return
    panic = report.get("panic") or ""
    main = "부팅 시험 중"
    if final:
        main = "관측 종료"
        if report.get("error"):
            main = "시험 오류"
        elif panic:
            main = "커널 패닉"
            if report.get("launchd_errno") is not None:
                main = "launchd 실행 실패 · 커널 패닉"
            elif "iPadOS root authentication failed" in panic:
                main = "루트 볼륨 인증 실패 · 커널 패닉"
            elif "APFS Data mount failed" in panic:
                main = "Data 마운트 실패 · 커널 패닉"
            elif "APFS SystemOS mount or authentication failed" in panic:
                main = "SystemOS 연결 또는 인증 실패 · 커널 패닉"
    detail = []
    if report.get("root_auth_errno") is not None:
        detail.append("APFS errno " + str(report["root_auth_errno"]))
    if report.get("system_volume_input"):
        detail.append("복원 원본 SystemVolume 입력")
    if report.get("efi_source") == "image":
        detail.append("원본 이미지 EFI")
    if report.get("boot_bundle") and report.get("dmesg"):
        detail.append("Android v4 FAT initrd")
    if report.get("restore_disks"):
        detail.append("SHNGROOT 디스크 2개" if len(report["restore_disks"]) == 2 else "디스크 구성 미확인")
    if report.get("mount_observed"):
        detail.append(f"APFS 루트 {report['root_device']} 마운트 확인")
    if report.get("snapshot_verified"):
        detail.append("System 스냅샷 및 루트 해시 검증 완료")
    if report.get("root_authenticated"):
        detail.append("APFS 루트 인증 통과")
    if report.get("preboot_mounted"):
        detail.append("Preboot 마운트 확인")
    if report.get("systemos_mounted"):
        detail.append("SystemOS 인증 통과")
    if report.get("appos_mounted"):
        detail.append("AppOS 인증 통과")
    if report.get("data_ready"):
        detail.append("RAM Data 해시 일치")
    if report.get("data_mounted"):
        detail.append("설치본 Data 마운트 확인" if report.get("macos_userspace") else "RAM Data 읽기·쓰기 마운트 확인")
    if report.get("compression_start") == 0:
        detail.append("AppleFSCompression 로드")
    if report.get("launchd_errno") is not None:
        detail.append("launchd 실행 오류 " + str(report["launchd_errno"]))
        if report["launchd_errno"] == 86:
            archs = report.get("installed_volume", {}).get("slices", {}).get("sbin/launchd", [])
            detail.append("CPU 형식 불일치" + (" · launchd " + ", ".join(archs) if archs else ""))
    elif report.get("launchd_executed"):
        detail.append("launchd 실행 확인")
    elif report.get("launchd_attempted"):
        detail.append("launchd 실행 요청")
    if report.get("trust_caches_loaded"):
        detail.append("원본 신뢰 캐시 로드")
    if report.get("touch_verified"):
        detail.append("HX83132 입력 확인")
    elif final and report.get("touch_requested"):
        detail.append("HX83132 입력 미확인")
    if report.get("sensors_verified"):
        detail.append("센서 검사 통과")
    if "iPadOS root authentication failed" in panic or "APFS SystemOS mount or authentication failed" in panic:
        detail.append("launchd 실행 전 중단")
    if report.get("error"):
        detail.append(report["error"])
    view.write_page(main, " · ".join(detail) or "UEFI와 XNU 화면을 수집하고 있어요.",
                    running=not final, kernel_log=report.get("dmesg", ""))


def observe_storage(report):
    """Follow one T70 boot device through BSD selection and APFS mount completion."""
    log = report.get("dmesg", "")
    usb = report["medium"] == "usb"
    driver, controller = ("usb0@5200000", "MT6789 MUSB") if usb else ("msdc1@5240000", "MT6789 MSDC1")
    probe = (f"{controller}: matched UEFI sector {report['esp_lba']}, "
             f"{report['medium_bytes'] // 512} sectors of 512 bytes")
    report["storage_match"] = any(line.endswith(probe) for line in log.splitlines())
    if report["whole_disks"]:
        report["restore_disks"] = re.findall(
            rf"{controller}: SHNGROOT (OS|SystemOS) LBA (\d+), (\d+) sectors, read-only", log)

    # Disk numbers depend on probe order. Never combine one device's UUID with
    # a different mount, or an earlier mount with a subsequent root selection.
    roots = [line for line in log.splitlines() if "Got boot device = " in line]
    root = roots[0] if len(roots) == 1 else ""
    report.update(root_path=root, root_device=None, mount_observed=False)
    child = "OS/" if report["whole_disks"] else ""
    path = f"/{driver}/{controller}/{child}IOBlockStorageDriver/"
    if not report["storage_match"] or path not in root or "/AppleAPFSContainer/" not in root:
        return
    before, _, after = log.partition(root)
    if probe not in before:
        return
    device = re.search(r"BSD root: (disk\d+s\d+),", after)
    if not device or after.count("BSD root: ") != 1:
        return
    name = report["root_device"] = device[1]
    after = after[device.end():]
    identity = re.search(rf"\b{name} vol-uuid: ([\dA-Fa-f-]+)\s", after)
    mounted = re.search(rf"\b{name} mount-complete volume ([^,\n]+),", after)
    report["mount_observed"] = bool(
        identity and mounted and "apfs: mountroot called!" in after[:identity.start()] and
        identity.end() <= mounted.start() and
        identity[1].upper() == report["root_volume_uuid"].upper() and
        mounted[1] == root.rsplit("/", 1)[-1].rsplit("@", 1)[0])


def verified_snapshot(report):
    installed = report["installed_volume"]
    if (not report.get("mount_observed") or not report.get("root_authenticated") or
            report.get("root_auth_errno") is not None or not report.get("system_volume_input") or
            report.get("missing_dt_inputs") or report["root_volume_uuid"] != installed["volume_uuid"] or
            report.get("secure_dt_auth_status") != 1 or report.get("secure_dt_auth_bytes") != 208 or
            report.get("secure_dt_snapshot_status") != 1):
        return False
    name, xid = report["root_device"], installed["xid"]
    log = report["dmesg"]
    root_uuid = installed["volume_uuid"]
    for event in (f"BSD root: {name},", f"{name} Rooting from snapshot with xid {xid}.",
                  f"{name} mounting snapshot w/snap_xid {xid} ", f"{name} successfully validated on-disk root hash",
                  f"{name} vol-uuid: {root_uuid} ", f"{name} mount-complete volume "):
        _, sep, log = log.partition(event)
        if not sep:
            return False
    return True


def mounted_apfs_volume(log, volume_uuid):
    identity = re.search(rf"\b(disk\d+s\d+) vol-uuid: {re.escape(volume_uuid)}\b", log)
    if identity:
        return bool(re.search(rf"\b{identity[1]} mount-complete volume ", log[identity.end():]))
    return False


def observe_mac_userspace(log, report):
    installed = report["installed_volume"]
    report["preboot_mounted"] = mounted_apfs_volume(log, installed["preboot_uuid"])
    report["data_mounted"] = mounted_apfs_volume(log, installed["data_uuid"])
    attempt = log.partition("YUNLUO: execve /sbin/launchd ")[2]
    result = re.search(r"YUNLUO: execve returned (\d+)", attempt)
    report["launchd_executed"] = result is not None and result[1] == "0"
    failed = re.search(r"pid 1 exited -- exit reason [^\n]+", log)
    report["launchd_exit"] = failed[0] if failed else None


def observe(vm, tmp, medium, report, symbols, output, view, collection_state=None):
    monitor_class = runpy.run_path(str(TESTS / "verify-qemu.py"))["Monitor"]
    for _ in range(180):
        if vm.poll() is not None:
            raise RuntimeError("T70 QEMU exited before QMP connected")
        if (tmp / "qmp").exists():
            break
        time.sleep(0.1)
    monitor = monitor_class(tmp / "qmp")
    monitor.s.settimeout(10)
    report["display_backend"] = monitor.command("query-display-options")["type"]
    if report["display_backend"] != DISPLAY.split(",")[0]:
        raise RuntimeError("Expected a graphical QEMU display")
    profile = report["sensor_profile"]
    if profile:
        for key, value in (("sensor-profile", SENSOR_PROFILES[profile]), ("board-dc", 300),
                           ("lid-closed", int(profile == "optical"))):
            monitor.command("qom-set", path="/machine", property=key, value=value)
    if report["touch_requested"]:
        monitor.command("qom-set", path="/machine", property="himax-present", value=1)
        trace = tmp / "trace.txt"
        monitor.command("qom-set", path="/machine", property="platform-trace", value=str(trace))
    if medium == "usb":
        monitor.command("qom-set", path="/machine", property="typec", value=2)
    monitor.command("cont")
    start = time.monotonic()
    kernel_started = False
    checks = (12, 22, 32, 45, 65, 95, 125)
    for seconds in (sorted({*checks, *range(3, 126, 3)}) if view else checks):
        time.sleep(max(0, start + seconds - time.monotonic()))
        status = monitor.command("query-status")["status"]
        pc = re.search(r"PC=([0-9a-fA-F]+)", monitor.hmp("info registers"))
        if not pc:
            raise RuntimeError(f"QEMU register dump is unreadable while {status}")
        if status != "running":
            report["qemu_status"] = status
            try:
                log, panic, ram = read_kernel(monitor, tmp, symbols)
                report.update(dmesg=log, panic=panic, ram_disk=ram)
                if collection_state:
                    collection_state(monitor, tmp, symbols, report)
            except (OSError, ValueError, AssertionError) as error:
                report["kernel_log_read_error"] = str(error)
            frame = tmp / "screen.ppm"
            monitor.command("screendump", filename=str(frame))
            (output / "screen.png").write_bytes(encode_frame(frame))
            break
        kernel_started |= pc[1].lower().startswith("ffff")
        if seconds in (12, 32, 65) and not kernel_started:
            monitor.command("qom-set", path="/machine", property="power-key", value=True)
            time.sleep(0.16)
            monitor.command("qom-set", path="/machine", property="power-key", value=False)
            if seconds == 12 and report["touch_requested"]:
                touch_sequence(monitor, tmp, report)
        monitor.command("screendump", filename=str(tmp / "screen.ppm"))
        if view:
            png = output / ".screen.png"
            png.write_bytes(encode_frame(tmp / "screen.ppm"))
            png.replace(view.frame)
            view.captured = True
            display(view, report)
        elif report.get("macos_userspace"):
            (output / "screen.png").write_bytes(encode_frame(tmp / "screen.ppm"))
        else:
            shutil.move(tmp / "screen.ppm", output / "screen.ppm")
        if not kernel_started or seconds not in checks:
            continue
        try:
            log, panic, ram = read_kernel(monitor, tmp, symbols)
        except (OSError, ValueError, AssertionError) as error:
            report["kernel_log_read_error"] = str(error)
            if collection_state:
                collection_state(monitor, tmp, symbols, report)
            frame = tmp / "screen.ppm"
            monitor.command("screendump", filename=str(frame))
            (output / "screen.png").write_bytes(encode_frame(frame))
            (output / "state.json").write_text(json.dumps(report, indent=2) + "\n")
            continue
        report.update(dmesg=log, panic=panic, ram_disk=ram, elapsed=round(time.monotonic() - start, 2))
        if collection_state:
            collection_state(monitor, tmp, symbols, report)
        seed = report.get("data_seed")
        if seed:
            report["data_ready"] = (ram.get("ready") == ram.get("sparse") == 1 and
                                    ram.get("bytes") == seed["bytes"] and
                                    ram.get("seed_sha256") == seed["sha256"] and
                                    ram.get("failures") == 0)
            data_path = "/System/Volumes/Data" if report.get("installed_volume") else "/private/var"
            report["data_mounted"] = f"APFS Data: {data_path} mounted read-write on RAM" in log
            print("RAM Data", ram, flush=True)
        report["root_authenticated"] = "successfully validated on-disk root hash" in log
        compression = re.search(r"MT6789 APFS: AppleFSCompression start 0x([0-9a-fA-F]+)", log)
        report["compression_start"] = int(compression[1], 16) if compression else None
        host = re.search(r"MT6789 exec: host cputype 0x([0-9a-f]+) subtype 0x([0-9a-f]+)", log)
        if host:
            report["exec_cpu"] = dict(cputype=int(host[1], 16), cpusubtype=int(host[2], 16))
        report["launchd_attempted"] = "load_init_program: attempting to load /sbin/launchd" in log
        failed = re.search(r"load_init_program: failed loading /sbin/launchd: errno (\d+)", log)
        report["launchd_errno"] = int(failed[1]) if failed else None
        auth = re.search(r"APFS root authentication returned errno (\d+)", log)
        report["root_auth_errno"] = int(auth[1]) if auth else None
        report["preboot_mounted"] = "APFS Preboot: read-only mount verified" in log
        if report.get("macos_userspace"):
            observe_mac_userspace(log, report)
        report["systemos_mounted"] = ("APFS SystemOS: read-only union authenticated" in log or
                                       "APFS SystemOS: read-only cryptex authenticated" in log)
        report["appos_mounted"] = "APFS AppOS: read-only cryptex authenticated" in log
        report["volume_errors"] = [line for line in log.splitlines()
                                   if re.search(r"MT6789 APFS: .* errno [1-9]", line)]
        modules = range(len(report.get("trust_cache_entries", [0, 1])))
        report["trust_caches_loaded"] = (all(f"loaded external trust cache module: {i}" in log for i in modules)
                                          and "completed loading external trust cache modules" in log)
        report["missing_dt_inputs"] = [name for name in ("system-volume-auth-blob", "root-snapshot-name")
                                       if any(name in line and ("could not" in line or "failed" in line)
                                              for line in log.splitlines())]
        display(view, report)
        (output / "state.json").write_text(json.dumps(report, indent=2) + "\n")
        if panic:
            break
    if report["touch_requested"]:
        monitor.command("qom-set", path="/machine", property="platform-trace", value=str(trace))
        report["i2c0_trace"] = [line for line in trace.read_text().splitlines()
                                if line.startswith(("11e000", "1021708", "1021709", "102170a"))]
    # Leave the final console visible for inspection before closing the VM.
    if report.get("hold_seconds"):
        try:
            vm.wait(timeout=report["hold_seconds"])
        except subprocess.TimeoutExpired:
            pass
    if vm.poll() is None:
        monitor.command("quit")
    lines = report.get("dmesg", "").splitlines()
    observe_storage(report)
    if report.get("installed_volume"):
        report["snapshot_verified"] = verified_snapshot(report)
    report["driver_log"] = [line for line in lines if re.search(r"\]: (?:MT6789 |MT6366 |HX83132:|MH248:)", line)]
    if profile:
        check_sensors(report)
    if report["touch_requested"]:
        contacts = [(int(seq), int(active)) for seq, active in
                    re.findall(r"HX83132: IOHID accepted report (\d+), contacts (\d+)", report.get("dmesg", ""))]
        report["touch_reports"] = contacts
        report["touch_verified"] = (report.get("touch_frames_read") == 4 and
                                    contacts == [(1, 1), (2, 2), (3, 1), (4, 0)])
        print("Himax handoff", report.get("touch_handoff"), "HID reports", contacts, flush=True)
    report["status"] = "panic" if report.get("panic") else "observation_ended"
    print(*report["driver_log"], report["root_path"], report.get("panic"), sep="\n", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--view", action="store_true", help="Update the local HTML display during this run")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--image-efi", action="store_true",
                        help="Boot the exact ESP in the disk image, ignoring any staged boot update")
    source.add_argument("--boot-bundle", action="store_true",
                        help="Use the packed Android v4 boot image with no ESP payload fallback")
    source.add_argument("--system-volume", action="store_true",
                        help="Supply the verified SystemVolume payload to APFS on a test ESP")
    parser.add_argument("--macos-ipsw", type=Path, help="Local 23G93 IPSW for --macos-volume --system-volume")
    parser.add_argument("--macos-data", action="store_true",
                        help="Supply a new volatile APFS Data mount fixture with original 23G93 release caches")
    parser.add_argument("--cryptexes", action="store_true",
                        help="Stage the original 23G93 SystemOS and App with the matching T70 mount driver")
    inspected = parser.add_mutually_exclusive_group()
    inspected.add_argument("--vm-image", type=Path, help="Inspect this powered-off 23G93 disk on macOS before the run")
    parser.add_argument("--local-image", action="store_true",
                        help="Keep one checked 23G93 qcow2 delta and use a disposable layer per run")
    inspected.add_argument("--installed-system", type=json.loads, metavar="JSON",
                        help="Read-only VM disk description from the macOS installed_system.py inspector")
    parser.add_argument("--whole-disks", action="store_true", help="Boot the full 21H461 disk windows")
    parser.add_argument("--macos-volume", action="store_true",
                        help="Mount the 23G93 System volume using the T70 iOS ABI kernel and on-disk ESP")
    parser.add_argument("--macos-arm64e", action="store_true",
                        help="Use the 23G93 arm64e collection with the inspected System volume in Cocoa")
    parser.add_argument("--macos-userspace", action="store_true",
                        help="Let the installed macOS use the Preboot and Data volumes in a private QEMU USB overlay")
    parser.add_argument("--medium", required=True, choices=("usb", "sd", "both"))
    parser.add_argument("--touch", action="store_true", help="Exercise a two-contact sequence on the HX83132 model")
    parser.add_argument("--sensors", choices=SENSOR_PROFILES, help="Exercise the MT6789 SCP, MH248 and NTC models")
    parser.add_argument("--qemu", type=Path, default=OUT / "tools/t70-board/build" / BOARD_BINARY)
    parser.add_argument("--hold-seconds", type=int, default=12, help="Keep the graphical console visible at the end")
    parser.add_argument("--firmware", type=Path, default=OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.hold_seconds < 0:
        parser.error("Use a non-negative display hold")
    if args.macos_data and not args.cryptexes:
        parser.error("--macos-data requires --cryptexes")
    if args.macos_userspace and (not args.macos_arm64e or args.medium != "usb" or args.macos_data):
        parser.error("--macos-userspace requires arm64e on USB with the installed Preboot and Data volumes")
    if args.local_image and not args.macos_data:
        parser.error("--local-image requires the complete --macos-data fixture")
    if args.vm_image is not None and not (MAC and args.macos_volume and args.system_volume):
        parser.error("--vm-image requires macOS with --macos-volume --system-volume")
    if args.cryptexes and not (args.installed_system or args.vm_image):
        parser.error("--cryptexes requires an installed macOS System")
    if args.installed_system is not None:
        if not (args.system_volume and args.macos_volume and isinstance(args.installed_system, dict)
                and args.installed_system):
            parser.error("--installed-system requires a 23G93 System inspection and --macos-volume --system-volume")
        installed_system.validate_source(args.installed_system)
    if args.system_volume and not (args.whole_disks or args.macos_volume):
        parser.error("--system-volume requires --whole-disks or --macos-volume")
    if bool(args.macos_ipsw) != (args.system_volume and args.macos_volume):
        parser.error("--macos-ipsw is required only for the macOS SystemVolume test")
    if args.macos_arm64e and not (MAC and args.macos_volume and args.system_volume
                               and (args.vm_image or args.installed_system)):
        parser.error("--macos-arm64e requires an inspected 23G93 System volume on macOS")
    if args.macos_volume:
        if args.boot_bundle or args.whole_disks:
            parser.error("--macos-volume cannot use a 21H461 boot bundle or SHNGROOT layout")
        args.image_efi = not args.system_volume
    if not args.locked:
        os.execv(sys.executable,
                 [sys.executable, str(MU / "Resources/Scripts/with-build-lock"),
                  "T70Pro", "Run graphical T70 external boot in QEMU", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])
    if args.vm_image:
        args.installed_system = installed_system.inspect(args.vm_image, include_volume_group=args.macos_userspace)
        print("System binary slices", args.installed_system["slices"], flush=True)
        if args.macos_userspace:
            print("Installed APFS volume group", args.installed_system["volume_group_uuid"], flush=True)
    if args.medium == "both":
        failures = []
        for medium in ("usb", "sd"):
            args.medium = medium
            try:
                run_board(args)
            except SystemExit as error:
                if error.code:
                    failures.append(f"{medium}: {error}")
        if failures:
            sys.exit("\n".join(failures))
    else:
        run_board(args)


def checked_local_image(tmp, package, source, report, assemble):
    """Use native Mac file locking for QEMU and keep just one result on the builder."""
    if not MAC:
        return installed_system.local_image(tmp, package, source, report, assemble)
    # OrbStack makes Linux files readable on macOS, but its shared filesystem
    # does not support the byte-range locks required by the QEMU qcow2 driver.
    saved = package / "installed"
    local = tmp / "installed"
    if saved.is_symlink():
        raise ValueError("Unexpected installed image link")
    present = saved.exists()
    if present:
        local.mkdir(mode=0o700)
        for name in ("image.json", "t70pro-23G93.qcow2"):
            path = saved / name
            if not path.is_file() or path.is_symlink():
                raise ValueError("Missing installed image component: " + name)
            shutil.copyfile(path, local / name)
            (local / name).chmod(0o400)
    # local_image verifies the copied bytes and their exact backing before use.
    disk = installed_system.local_image(tmp, tmp, source, report, assemble)
    if not present:
        with tempfile.TemporaryDirectory(prefix="store-verified-", dir=package) as staging:
            ready = Path(staging) / "ready"
            ready.mkdir(mode=0o700)
            for name in ("image.json", "t70pro-23G93.qcow2"):
                shutil.copyfile(local / name, ready / name)
                (ready / name).chmod(0o400)
            if (digest(ready / "t70pro-23G93.qcow2") != report["local_image_sha256"] or
                    (ready / "image.json").read_bytes() != (local / "image.json").read_bytes()):
                raise ValueError("Error reading back the stored image")
            ready.rename(saved)
    print("Local VM image:", saved / "t70pro-23G93.qcow2", flush=True)
    return disk


def run_board(args):
    if args.boot_bundle:
        args.whole_disks = True
        args.firmware = OUT / "preflight/boot/boot.img"
    package = OUT / ("external-restore" if args.whole_disks else "external-usb")
    if args.macos_volume:
        package = OUT / macos_volume.PACKAGE
    media = json.loads((package / "boot-media.json").read_text())
    if args.macos_volume:
        macos_volume.verify_media(media)
    files = package / "boot-update"
    if not (args.image_efi or args.system_volume) and (files / "boot-update.json").is_file():
        update = json.loads((files / "boot-update.json").read_text())
    else:
        files = None if args.image_efi or args.system_volume else package / "boot-files"
        update = media
    suffix = ("-touch" if args.touch else "") + ("-" + args.sensors if args.sensors else "")
    if args.whole_disks:
        suffix += "-restore"
    if args.macos_volume:
        suffix += "-macos-" + macos_volume.BUILD
    if args.installed_system:
        suffix += "-sealed"
    if args.macos_arm64e:
        suffix += "-arm64e"
    if args.system_volume:
        suffix += "-system-volume"
    if args.cryptexes:
        suffix += "-cryptexes"
    if args.macos_data:
        suffix += "-data"
    if args.macos_userspace:
        suffix += "-userspace"
    if args.image_efi:
        suffix += "-image"
    if args.boot_bundle:
        suffix += "-boot"
        boot = json.loads((args.firmware.parent / "boot.json").read_text())
        if boot["external_boot_files"] != update["boot_files"] or boot["boot_sha256"] != digest(args.firmware):
            raise ValueError("The boot image no longer matches the external files")
    output = OUT / "analysis" / ("t70-native-" + args.medium + suffix)
    output.mkdir(exist_ok=True)
    report = dict(status="running", medium=args.medium, boot_bundle=args.boot_bundle, boot_files=update["boot_files"],
                  display=DISPLAY, hold_seconds=args.hold_seconds,
                  image_sha256=media["image_sha256"], image_bytes=media["image_bytes"],
                  medium_bytes=SD_BYTES if args.medium == "sd" else media["image_bytes"],
                  esp_lba=media["partitions"][0]["offset"] // 512,
                  efi_source="image" if files is None else files.name,
                  kernel_abi="macos-arm64e" if args.macos_arm64e else "ios",
                  volume_build=macos_volume.BUILD if args.macos_volume else "21H461",
                  root_volume_uuid=update["root_volume_uuid"], firmware_sha256=digest(args.firmware),
                  qemu_sha256=digest(args.qemu), physical_device=False, touch_requested=args.touch,
                  sensor_profile=args.sensors, data_seed=update.get("data_seed"), whole_disks=args.whole_disks)
    if args.macos_volume:
        report.update(macos_userspace=args.macos_userspace, mount_test_only=not args.macos_userspace,
                      volume_version=macos_volume.VERSION)
        if args.installed_system:
            installed = args.installed_system
            report.update(installed_volume={k: v for k, v in installed.items() if k != "image"},
                          root_volume_uuid=installed["volume_uuid"],
                          medium_bytes=installed["identity"]["image_bytes"],
                          esp_source_sha256=report.pop("image_sha256"),
                          esp_source_bytes=report.pop("image_bytes"))
        else:
            report["volume_sha256"] = media["system_volume"]["sha256"]
    record = output / "state.json"
    record.write_text(json.dumps(report, indent=2) + "\n")
    (output / "screen.ppm").unlink(missing_ok=True)
    view = None
    if args.view:
        from qemu_view import QemuView
        label = (f"macOS {macos_volume.VERSION} 시스템 볼륨 · iOS ABI 커널" if args.macos_volume
                 else "iPadOS 17.7.11")
        if args.installed_system:
            label = f"macOS {macos_volume.VERSION} 설치본 · System 스냅샷 · iOS ABI 커널"
        if args.macos_arm64e:
            label = f"macOS {macos_volume.VERSION} · arm64e · System 스냅샷"
        view = QemuView(output, LOGS / "t70-native-qemu.log", "MT6789 " + args.medium.upper(), label)
        print("QEMU display:", view.page, flush=True)
    try:
        kernel = arm64e_adt = collection_state = None
        if args.macos_arm64e:
            diagnostic = runpy.run_path(str(HERE / "qemu-arm64e-check.py"))
            kernel, arm64e_adt, symbols, _ = diagnostic["boot_inputs"](collection=True)
            collection_state = diagnostic["collection_state"]
            report["test_kernel_sha256"] = digest(kernel)
            if args.cryptexes:
                store = args.installed_system["identity"]
                report["cryptexes"] = macos_volume.cryptex_layout(
                    store["store_offset"] + store["store_bytes"], store["image_bytes"])
            if args.macos_data:
                from data_seed import macos_seed
                report["data_seed"] = macos_seed(OUT, report["root_volume_uuid"])
        elif args.cryptexes:
            kernel, checksum = test_kernel()
            if args.macos_data:
                from data_seed import macos_seed
                report["data_seed"] = macos_seed(OUT, report["root_volume_uuid"])
            store = args.installed_system["identity"]
            report.update(cryptexes=macos_volume.cryptex_layout(
                store["store_offset"] + store["store_bytes"], store["image_bytes"]),
                test_kernel_sha256=checksum)
            symbols = kernel_symbols(kernel, checksum)
        else:
            symbols = kernel_symbols((files or package / "boot-files") / "xnu/kernel.macho",
                                     update["boot_files"]["xnu/kernel.macho"])
        with tempfile.TemporaryDirectory(prefix="t70-vm-", dir="/private/tmp" if MAC else OUT) as directory:
            tmp = Path(directory)
            def assemble():
                disk = overlay(tmp, args.medium, package, media, update, files, args.boot_bundle,
                               args.installed_system, report.get("cryptexes"))
                if args.cryptexes:
                    macos_volume.stage_cryptexes(args.macos_ipsw, tmp, disk, report["cryptexes"])
                if args.system_volume:
                    supply_volume_input(tmp, disk, report, args.macos_ipsw, args.installed_system,
                                        kernel, arm64e_adt)
                return disk

            if args.local_image:
                disk = checked_local_image(tmp, package, args.installed_system, report, assemble)
            else:
                disk = assemble()
            command = board_command(tmp, args.medium, args.qemu, args.firmware, disk, args.boot_bundle,
                                    pauth=args.macos_arm64e, writable_usb=args.macos_userspace)
            title = "T70 Pro - " + report["volume_build"]
            if args.macos_arm64e:
                title += " arm64e"
            title += " - " + args.medium.upper()
            if args.installed_system:
                title += " - System snapshot"
            if args.cryptexes:
                title += " + Cryptexes"
            if args.macos_data:
                title += " + RAM Data"
            if args.macos_userspace:
                title += " + Preboot and Data"
            command[command.index("-name") + 1] = title
            print("QEMU window:", title, DISPLAY, flush=True)
            with (LOGS / "t70-native-qemu.log").open("wb") as stream:
                vm = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT)
                try:
                    observe(vm, tmp, args.medium, report, symbols, output, view, collection_state)
                finally:
                    if vm.poll() is None:
                        vm.terminate()
                        try:
                            vm.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            vm.kill()
                            vm.wait()
        if args.installed_system:
            installed_system.validate_source(args.installed_system)
            report["backing_identity_unchanged"] = True
    except (Exception, KeyboardInterrupt) as error:
        report.update(status="test_failed", error=str(error))
        raise
    finally:
        record.write_text(json.dumps(report, indent=2) + "\n")
        if view:
            try:
                display(view, report, final=True)
            finally:
                view.scratch.cleanup()
    if not report["storage_match"] or not report["mount_observed"]:
        sys.exit("The native storage handoff or APFS root mount was not observed")
    print("Verified native storage handoff and APFS mount in the T70 model:", record, flush=True)
    if args.installed_system and not report.get("snapshot_verified"):
        sys.exit("The named System snapshot, on-disk hash and root authentication were not all observed")
    if args.touch and not report["touch_verified"]:
        sys.exit("Missing HX83132 handoff or incomplete IOHID report sequence")
    if args.sensors and not report["sensors_verified"]:
        sys.exit("Sensor catalog, samples or auxiliary sensor readings did not match the selected fixture")
    if "xnu/kernel.macho.trustcache" in report["boot_files"] and not report.get("trust_caches_loaded"):
        sys.exit("Not all original trust caches were observed in the XNU log")
    if report["whole_disks"] and report.get("restore_disks") != [
            ("OS", "528384", "11870275"), ("SystemOS", "12400640", "6451200")]:
        sys.exit("The physical transport did not expose both original read-only disk windows")
    if report["data_seed"] and not report.get("data_ready"):
        sys.exit("Data handoff missing or RAM seed identity changed")
    if report.get("panic"):
        sys.exit("Kernel panic after mount. See the board report and framebuffer.")
    if not report.get("root_authenticated") or (report["data_seed"] and not report.get("data_mounted")):
        sys.exit("Root authentication or Data mount was not observed")
    if args.macos_userspace and (report.get("launchd_exit") or not all(
            report.get(key) for key in ("launchd_executed", "preboot_mounted", "data_mounted"))):
        sys.exit("The installed macOS did not reach launchd with both Preboot and Data mounted")


if __name__ == "__main__":
    main()
