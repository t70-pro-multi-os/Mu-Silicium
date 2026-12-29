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
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from xnu_paths import LOGS, OUT

HERE = Path(__file__).resolve().parent
TESTS = HERE.parent / "Tests/Qemu"
MU = HERE.parents[3]
PROJECT = MU.parent
SD_BYTES = 16 << 30
SENSOR_PROFILES = {"g3d1": 1, "optical": 2, "bad-list": 3}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def overlay(tmp, medium, update, package, files, bundled):
    media = json.loads((package / "boot-media.json").read_text())
    original = package / "t70pro-usb.img"
    if (digest(original) != media["image_sha256"] or update["image_sha256"] != media["image_sha256"] or
            media["root_volume_uuid"] != update["root_volume_uuid"]):
        raise ValueError("Boot bundle and external disk do not match")
    disk = tmp / "disk.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", original, disk], check=True)

    def put(source, offset):
        request = f"write -q -s {source} {offset} {source.stat().st_size}"
        subprocess.run(["qemu-io", "-f", "qcow2", "-c", request, disk], check=True)

    if medium == "sd":
        # SDHC needs a supported power-of-two geometry and a corresponding GPT.
        directory = package / f"layout-{SD_BYTES}"
        if not directory.exists():
            stage = runpy.run_path(str(HERE / "stage-external-boot.py"))
            stage["stage_device_layout"](package, SD_BYTES)
        plan = json.loads((directory / "layout.json").read_text())
        if plan["image_sha256"] != media["image_sha256"] or plan["device_bytes"] != SD_BYTES:
            raise ValueError("Wrong SDHC layout")
        subprocess.run(["qemu-img", "resize", "-q", disk, str(SD_BYTES)], check=True)
        for side, at in (("start", 0), ("end", plan["gpt_end_offset"])):
            source = directory / f"gpt-{side}.bin"
            if digest(source) != plan[f"gpt_{side}_sha256"]:
                raise ValueError("SDHC GPT checksum mismatch")
            put(source, at)

    part = media["partitions"][0]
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
        subprocess.run(["mcopy", "-o", "-i", esp, files / name, target], check=True)
        data = subprocess.check_output(["mcopy", "-i", esp, target, "-"])
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError("EFI readback differs for " + name)
    if bundled:
        # Prove that DarwinBoot, XNU and its sidecars really come from the v4
        # ramdisk. Remove every fallback payload from this disposable ESP.
        for name in sorted(expected_files - {"EFI/BOOT/BOOTAA64.EFI"}):
            subprocess.run(["mdel", "-i", esp, "::/" + name], check=True)
    put(esp, part["offset"])
    return disk


def board_command(tmp, medium, qemu, firmware, disk, bundled):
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
    dtb = tmp / "lk.dtb"
    dtb.write_bytes(tree)
    command = [qemu, "-M", "t70-test,virtualization=on", "-accel", "tcg,thread=multi",
               "-smp", "8", "-m", "4G", "-kernel", firmware, "-dtb", dtb, "-display", "none",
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
        command += ["-drive", drive + ",readonly=on", "-device", "usb-storage,drive=medium,bus=usb-bus.0,port=1"]
    else:
        command += ["-drive", drive, "-device", "sd-card,drive=medium,bus=sd-bus"]
    return command


def kernel_symbols(update):
    report = json.loads((OUT / "analysis/xnu-ios-security-t70-external-apfs-prelink-build.json").read_text())
    native = Path(report["native"])
    if update["boot_files"]["xnu/kernel.macho"] != report["sha256"] or digest(native) != report["native_sha256"]:
        raise ValueError("Native symbols differ from the boot bundle")
    nm = PROJECT / "tools/unixnu-linux/CommandLineTools/usr/bin/nm"
    listing = subprocess.check_output([nm, "-n", native], text=True)
    return {fields[2]: int(fields[0], 16) for line in listing.splitlines()
            if len(fields := line.split()) == 3 and (fields[2] in ("_msgbufp", "_debugger_panic_str")
            or fields[2].startswith("_native_ram_block_"))}


def read_kernel(monitor, tmp, symbols):
    def read(address, count):
        # QMP accepts signed int64 addresses for memsave.
        path = tmp / "read.bin"
        path.unlink(missing_ok=True)
        monitor.command("memsave", val=address - (1 << 64), size=count, filename=str(path), **{"cpu-index": 0})
        return path.read_bytes()

    pointer, = struct.unpack("<Q", read(symbols["_msgbufp"], 8))
    magic, size, pos, _, buffer = struct.unpack("<4IQ", read(pointer, 24))
    if magic != 0x63061 or not 0 <= pos < size <= 1048576:
        raise ValueError("Unreadable XNU message buffer")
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
            if "iPadOS root authentication failed" in panic:
                main = "루트 볼륨 인증 실패 · 커널 패닉"
    detail = []
    if report.get("root_auth_errno") is not None:
        detail.append("APFS errno " + str(report["root_auth_errno"]))
    if report.get("boot_bundle") and report.get("dmesg"):
        detail.append("Android v4 FAT initrd")
    if report.get("restore_disks"):
        detail.append("SHNGROOT 디스크 2개" if len(report["restore_disks"]) == 2 else "디스크 구성 미확인")
    if report.get("mount_observed"):
        detail.append("OS 마운트 확인")
    if report.get("data_ready"):
        detail.append("RAM Data 해시 일치")
    if report.get("data_mounted"):
        detail.append("/private/var 마운트 확인")
    if report.get("trust_caches_loaded"):
        detail.append("신뢰 캐시 2개 로드")
    if report.get("touch_verified"):
        detail.append("HX83132 입력 확인")
    elif final and report.get("touch_requested"):
        detail.append("HX83132 입력 미확인")
    if report.get("sensors_verified"):
        detail.append("센서 검사 통과")
    if "iPadOS root authentication failed" in panic:
        detail.append("launchd 실행 전 중단")
    if report.get("error"):
        detail.append(report["error"])
    view.write_page(main, " · ".join(detail) or "UEFI와 XNU 화면을 수집하고 있어요.",
                    running=not final, kernel_log=report.get("dmesg", ""))


def observe(vm, tmp, medium, report, symbols, output, view):
    monitor_class = runpy.run_path(str(TESTS / "verify-qemu.py"))["Monitor"]
    for _ in range(180):
        if vm.poll() is not None:
            raise RuntimeError("T70 QEMU exited before QMP connected")
        if (tmp / "qmp").exists():
            break
        time.sleep(0.1)
    monitor = monitor_class(tmp / "qmp")
    monitor.s.settimeout(10)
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
    checks = (12, 22, 32, 45, 65, 95, 125)
    for seconds in (sorted({*checks, *range(3, 126, 3)}) if view else checks):
        time.sleep(max(0, start + seconds - time.monotonic()))
        status = monitor.command("query-status")["status"]
        pc = re.search(r"PC=([0-9a-fA-F]+)", monitor.hmp("info registers"))
        if not pc or status != "running":
            raise RuntimeError(f"Unexpected T70 VM state {status}")
        in_kernel = pc[1].lower().startswith("ffff")
        if seconds in (12, 32, 65) and not in_kernel:
            monitor.command("qom-set", path="/machine", property="power-key", value=True)
            time.sleep(0.16)
            monitor.command("qom-set", path="/machine", property="power-key", value=False)
            if seconds == 12 and report["touch_requested"]:
                touch_sequence(monitor, tmp, report)
        monitor.command("screendump", filename=str(tmp / "screen.ppm"))
        (tmp / "screen.ppm").replace(output / "screen.ppm")
        if view:
            png = tmp / "screen.png"
            png.write_bytes(encode_frame(output / "screen.ppm"))
            png.replace(view.frame)
            view.captured = True
            display(view, report)
        if not in_kernel or seconds not in checks:
            continue
        log, panic, ram = read_kernel(monitor, tmp, symbols)
        report.update(dmesg=log, panic=panic, ram_disk=ram, elapsed=round(time.monotonic() - start, 2))
        seed = report.get("data_seed")
        if seed:
            report["data_ready"] = (ram.get("ready") == ram.get("sparse") == 1 and
                                    ram.get("bytes") == seed["bytes"] and
                                    ram.get("seed_sha256") == seed["sha256"] and
                                    ram.get("failures") == 0)
            report["data_mounted"] = "APFS Data: /private/var mounted read-write on RAM" in log
            print("RAM Data", ram, flush=True)
        report["root_authenticated"] = "APFS root authenticated" in log
        auth = re.search(r"APFS root authentication returned errno (\d+)", log)
        report["root_auth_errno"] = int(auth[1]) if auth else None
        report["systemos_mounted"] = "APFS SystemOS: read-only union authenticated" in log
        report["trust_caches_loaded"] = (all(f"loaded external trust cache module: {i}" in log for i in (0, 1))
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
    monitor.command("quit")
    lines = report.get("dmesg", "").splitlines()
    driver = "usb0" if medium == "usb" else "msdc1"
    root = next((line for line in lines if "Got boot device =" in line and f"/{driver}@" in line), "")
    mounted = re.search(r"BSD root: (\w+),", report.get("dmesg", ""))
    name = mounted[1] if mounted else None
    controller = "MT6789 MUSB" if medium == "usb" else "MT6789 MSDC1"
    report["storage_match"] = any(f"{controller}: matched UEFI sector" in line for line in lines)
    report["root_path"] = root
    if report["whole_disks"]:
        report["restore_disks"] = re.findall(r"SHNGROOT (OS|SystemOS) LBA (\d+), (\d+) sectors, read-only", report["dmesg"])
    expected = f"/{controller}/" + ("OS/" if report["whole_disks"] else "") + "IOBlockStorageDriver/"
    report["mount_observed"] = bool(root and name and expected in root and
        any(f"{name} vol-uuid: {report['root_volume_uuid']}" in line for line in lines) and
        any(f"{name} mount-complete volume" in line for line in lines))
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
    print(*report["driver_log"], root, report.get("panic"), sep="\n", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--view", action="store_true", help="Update the local HTML display during this run")
    parser.add_argument("--boot-bundle", action="store_true",
                        help="Use the packed Android v4 boot image with no ESP payload fallback")
    parser.add_argument("--whole-disks", action="store_true", help="Boot the full 21H461 disk windows")
    parser.add_argument("--medium", required=True, choices=("usb", "sd"))
    parser.add_argument("--touch", action="store_true", help="Exercise a two-contact sequence on the HX83132 model")
    parser.add_argument("--sensors", choices=SENSOR_PROFILES, help="Exercise the MT6789 SCP, MH248 and NTC models")
    parser.add_argument("--qemu", type=Path, default=OUT / "tools/t70-board/build/qemu-system-aarch64")
    parser.add_argument("--firmware", type=Path, default=OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not args.locked:
        os.execv(str(MU / "Resources/Scripts/with-build-lock"),
                 ["with-build-lock", "T70Pro", "Run T70 external boot in QEMU", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])
    if args.boot_bundle:
        args.whole_disks = True
        args.firmware = OUT / "preflight/boot/boot.img"
    package = OUT / ("external-restore" if args.whole_disks else "external-usb")
    files = package / "boot-update"
    if (files / "boot-update.json").is_file():
        update = json.loads((files / "boot-update.json").read_text())
    else:
        files = package / "boot-files"
        update = json.loads((package / "boot-media.json").read_text())
    suffix = ("-touch" if args.touch else "") + ("-" + args.sensors if args.sensors else "")
    if args.whole_disks:
        suffix += "-restore"
    if args.boot_bundle:
        suffix += "-boot"
        boot = json.loads((args.firmware.parent / "boot.json").read_text())
        if boot["external_boot_files"] != update["boot_files"] or boot["boot_sha256"] != digest(args.firmware):
            raise ValueError("The boot image no longer matches the external files")
    output = OUT / "analysis" / ("t70-native-" + args.medium + suffix)
    output.mkdir(exist_ok=True)
    report = dict(status="running", medium=args.medium, boot_bundle=args.boot_bundle, boot_files=update["boot_files"],
                  root_volume_uuid=update["root_volume_uuid"], firmware_sha256=digest(args.firmware),
                  qemu_sha256=digest(args.qemu), physical_device=False, touch_requested=args.touch,
                  sensor_profile=args.sensors, data_seed=update.get("data_seed"), whole_disks=args.whole_disks)
    record = output / "state.json"
    record.write_text(json.dumps(report, indent=2) + "\n")
    (output / "screen.ppm").unlink(missing_ok=True)
    view = None
    if args.view:
        from qemu_view import QemuView
        view = QemuView(output, LOGS / "t70-native-qemu.log", "MT6789 " + args.medium.upper(), "iPadOS 17.7.11")
        print("QEMU display:", view.page, flush=True)
    try:
        symbols = kernel_symbols(update)
        with tempfile.TemporaryDirectory(prefix="t70-vm-", dir=OUT) as directory:
            tmp = Path(directory)
            disk = overlay(tmp, args.medium, update, package, files, args.boot_bundle)
            command = board_command(tmp, args.medium, args.qemu, args.firmware, disk, args.boot_bundle)
            with (LOGS / "t70-native-qemu.log").open("wb") as stream:
                vm = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT)
                try:
                    observe(vm, tmp, args.medium, report, symbols, output, view)
                finally:
                    if vm.poll() is None:
                        vm.terminate()
                        try:
                            vm.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            vm.kill()
                            vm.wait()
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
    if args.touch and not report["touch_verified"]:
        sys.exit("Missing HX83132 handoff or incomplete IOHID report sequence")
    if args.sensors and not report["sensors_verified"]:
        sys.exit("Sensor catalog, samples or auxiliary sensor readings did not match the selected fixture")
    if "xnu/kernel.macho.trustcache" in report["boot_files"] and not report.get("trust_caches_loaded"):
        sys.exit("Both original trust caches were not observed in the XNU log")
    if report["whole_disks"] and report.get("restore_disks") != [
            ("OS", "528384", "11870275"), ("SystemOS", "12400640", "6451200")]:
        sys.exit("The physical transport did not expose both original read-only disk windows")
    if report["data_seed"] and not report.get("data_ready"):
        sys.exit("Data handoff missing or RAM seed identity changed")
    if report.get("panic"):
        sys.exit("Kernel panic after mount. See the board report and framebuffer.")
    if not report.get("root_authenticated") or (report["data_seed"] and not report.get("data_mounted")):
        sys.exit("Root authentication or Data mount was not observed")


if __name__ == "__main__":
    main()
