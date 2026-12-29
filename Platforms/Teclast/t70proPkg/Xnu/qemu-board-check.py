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
PACKAGE = OUT / "external-usb"
UPDATE = PACKAGE / "boot-update"
SD_BYTES = 16 << 30


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def overlay(tmp, medium, update):
    media = json.loads((PACKAGE / "boot-media.json").read_text())
    original = PACKAGE / "t70pro-usb.img"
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
        directory = PACKAGE / f"layout-{SD_BYTES}"
        if not directory.exists():
            stage = runpy.run_path(str(HERE / "stage-external-boot.py"))
            stage["stage_device_layout"](PACKAGE, SD_BYTES)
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
    if digest(esp) != part["sha256"] or update["boot_files"].keys() != media["boot_files"].keys():
        raise ValueError("Unexpected ESP or boot file set")
    for name, expected in update["boot_files"].items():
        target = "::/" + name
        subprocess.run(["mcopy", "-o", "-i", esp, UPDATE / name, target], check=True)
        data = subprocess.check_output(["mcopy", "-i", esp, target, "-"])
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError("EFI readback differs for " + name)
    put(esp, part["offset"])
    return disk


def board_command(tmp, medium, qemu, firmware, disk):
    tablet = runpy.run_path(str(TESTS / "virtual-tablet.py"))
    stock = (OUT / "stock-fdt/effective.dtb").read_bytes()
    lk = (PROJECT / "t70pro-lk/out/stock/00-lk.bin").read_bytes()
    tree, loads = tablet["lk_handoff"](stock, lk, 4 << 30)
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
            if len(fields := line.split()) == 3 and fields[2] in ("_msgbufp", "_debugger_panic_str")}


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
    return log, reason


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


def observe(vm, tmp, medium, report, symbols, output):
    monitor_class = runpy.run_path(str(TESTS / "verify-qemu.py"))["Monitor"]
    for _ in range(180):
        if vm.poll() is not None:
            raise RuntimeError("T70 QEMU exited before QMP connected")
        if (tmp / "qmp").exists():
            break
        time.sleep(0.1)
    monitor = monitor_class(tmp / "qmp")
    monitor.s.settimeout(10)
    if report["touch_requested"]:
        monitor.command("qom-set", path="/machine", property="himax-present", value=1)
        trace = tmp / "trace.txt"
        monitor.command("qom-set", path="/machine", property="platform-trace", value=str(trace))
    if medium == "usb":
        monitor.command("qom-set", path="/machine", property="typec", value=2)
    monitor.command("cont")
    start = time.monotonic()
    for seconds in (12, 22, 32, 45, 65, 95, 125):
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
        if not in_kernel:
            continue
        log, panic = read_kernel(monitor, tmp, symbols)
        report.update(dmesg=log, panic=panic, elapsed=round(time.monotonic() - start, 2))
        if panic or "APFS root authenticated" in log:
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
    report["mount_observed"] = bool(root and name and f"/{controller}/IOBlockStorageDriver/" in root and
        any(f"{name} vol-uuid: {report['root_volume_uuid']}" in line for line in lines) and
        any(f"{name} mount-complete volume" in line for line in lines))
    report["driver_log"] = [line for line in lines if re.search(r"\]: (?:MT6789 |MT6366 |HX83132:)", line)]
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
    parser.add_argument("--medium", required=True, choices=("usb", "sd"))
    parser.add_argument("--touch", action="store_true", help="Exercise a two-contact sequence on the HX83132 model")
    parser.add_argument("--qemu", type=Path, default=OUT / "tools/t70-board/build/qemu-system-aarch64")
    parser.add_argument("--firmware", type=Path, default=OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img")
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not args.locked:
        os.execv(str(MU / "Resources/Scripts/with-build-lock"),
                 ["with-build-lock", "T70Pro", "Run T70 external boot in QEMU", "--",
                  sys.executable, "-B", str(Path(__file__).resolve()), *sys.argv[1:], "--locked"])
    update = json.loads((UPDATE / "boot-update.json").read_text())
    output = OUT / "analysis" / ("t70-native-" + args.medium + ("-touch" if args.touch else ""))
    output.mkdir(exist_ok=True)
    report = dict(status="running", medium=args.medium, boot_files=update["boot_files"],
                  root_volume_uuid=update["root_volume_uuid"], firmware_sha256=digest(args.firmware),
                  qemu_sha256=digest(args.qemu), physical_device=False, touch_requested=args.touch)
    record = output / "state.json"
    record.write_text(json.dumps(report, indent=2) + "\n")
    (output / "screen.ppm").unlink(missing_ok=True)
    try:
        symbols = kernel_symbols(update)
        with tempfile.TemporaryDirectory(prefix="t70-vm-", dir=OUT) as directory:
            tmp = Path(directory)
            disk = overlay(tmp, args.medium, update)
            command = board_command(tmp, args.medium, args.qemu, args.firmware, disk)
            with (LOGS / "t70-native-qemu.log").open("wb") as stream:
                vm = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT)
                try:
                    observe(vm, tmp, args.medium, report, symbols, output)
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
    if not report["storage_match"] or not report["mount_observed"]:
        sys.exit("The native storage handoff or APFS root mount was not observed")
    print("Verified native storage handoff and APFS mount in the T70 model:", record, flush=True)
    if args.touch and not report["touch_verified"]:
        sys.exit("Missing HX83132 handoff or incomplete IOHID report sequence")
    if report.get("panic"):
        sys.exit("Kernel panic after mount. See the board report and screen.ppm.")


if __name__ == "__main__":
    main()
