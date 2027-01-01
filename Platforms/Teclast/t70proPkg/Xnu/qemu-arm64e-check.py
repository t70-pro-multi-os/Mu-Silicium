#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate the arm64e kernel on the PAuth-enabled T70 board in Cocoa."""
import argparse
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
from xnu_paths import MAC, OUT, RELEASE, disk_tool

HERE = Path(__file__).resolve().parent
BOARD = runpy.run_path(str(HERE / "qemu-board-check.py"))
DIGEST = BOARD["digest"]
MACHINE = BOARD["TESTS"]
MU = BOARD["MU"]
SUFFIX = "-macos-qemu-arm64e"


def boot_inputs(collection=False):
    stage = RELEASE / ("XnuStage" + SUFFIX) / "xnu"
    kernel, adt = stage / "kernel.macho", stage / "kernel.macho.adt"
    build = json.loads((OUT / "analysis" / ("xnu-kernel" + SUFFIX + "-build.json")).read_text())
    if build["status"] != "passed" or build["architecture"] != "arm64e":
        raise ValueError("Build the arm64e kernel first")
    if DIGEST(kernel) != build["image"]["sha256"] or DIGEST(adt) != build["adt"]["sha256"]:
        raise ValueError("Kernel or ADT differs from the arm64e build")
    required = {"_cpuid_cpu_info", "_msgbuf", "_msgbufp", "_debugger_panic_str"}
    if collection:
        from macos_collection import verified_collection

        kernel, linked = verified_collection(build["image"]["sha256"])
        required.update(("_img4if", "_amfi", "_debugger_panic_args", "_debugger_panic_caller",
                         "_t70_secure_dt_auth_status", "_t70_secure_dt_auth_bytes",
                         "_t70_secure_dt_snapshot_status"))
        member = type(linked)(linked.data, linked.entries["com.apple.kernel"][1])
        symbols = {name: address for address, names in member.symbols().items() for name in names if name in required}
    else:
        names = subprocess.check_output(["xcrun", "nm", "-n", kernel], text=True)
        symbols = {fields[-1]: int(fields[0], 16) for line in names.splitlines()
                   if len(fields := line.split()) == 3 and fields[-1] in required}
    with kernel.open("rb") as stream:
        magic, cpu, subtype = struct.unpack("<III", stream.read(12))
    if (magic, cpu, subtype & 0xFFFFFF) != (0xFEEDFACF, 0x100000C, 2):
        raise ValueError("Expected a Mach-O arm64e kernel")
    if symbols.keys() != required:
        raise ValueError("Missing XNU diagnostics")
    return kernel, adt, symbols, subtype


def make_disk(tmp, kernel, adt):
    raw = tmp / "esp.raw"
    with raw.open("xb") as stream:
        stream.truncate(64 << 20)
    subprocess.run(disk_tool("mkfs.fat", "-F", "32", "-n", "T70PAC", raw), check=True)
    for folder in ("EFI", "EFI/BOOT", "EFI/Teclast", "xnu"):
        subprocess.run(disk_tool("mmd", "-i", raw, "::/" + folder), check=True)
    modules = RELEASE / "AARCH64"
    for path, name in ((modules / "T70QemuXnu.efi", "EFI/BOOT/BOOTAA64.EFI"),
                       (modules / "DarwinBoot.efi", "EFI/Teclast/DarwinBoot.efi"),
                       (kernel, "xnu/kernel.macho"), (adt, "xnu/kernel.macho.adt")):
        subprocess.run(disk_tool("mcopy", "-o", "-i", raw, path, "::/" + name), check=True)
    disk = tmp / "esp.qcow2"
    subprocess.run(["qemu-img", "convert", "-f", "raw", "-O", "qcow2", raw, disk], check=True)
    return disk


def collection_state(monitor, tmp, symbols, report):
    def read(address, length):
        words = (length + 7) // 8
        output = monitor.hmp(f"x/{words}gx {address:#x}")
        values = []
        for line in output.splitlines():
            if ":" not in line:
                continue
            values.extend(int(value, 16) for value in
                          re.findall(r"0x([0-9a-fA-F]{1,16})", line.split(":", 1)[1]))
        if len(values) != words:
            raise ValueError(f"Cannot read kernel diagnostic at {address:#x}")
        return b"".join(value.to_bytes(8, "little") for value in values)[:length]

    def word(address):
        return struct.unpack("<Q", read(address, 8))[0]

    def string(address, length):
        return read(address, length).split(b"\0", 1)[0].decode("utf-8", "replace")

    report["image4_registered"] = word(symbols["_img4if"]) != 0
    report["amfi_registered"] = word(symbols["_amfi"]) != 0
    report["secure_dt_auth_status"] = int.from_bytes(
        read(symbols["_t70_secure_dt_auth_status"], 4), "little", signed=True)
    report["secure_dt_auth_bytes"] = int.from_bytes(
        read(symbols["_t70_secure_dt_auth_bytes"], 4), "little")
    report["secure_dt_snapshot_status"] = int.from_bytes(
        read(symbols["_t70_secure_dt_snapshot_status"], 4), "little", signed=True)
    report["fips_post_passed"] = any("fipspost_post:" in line and "all tests PASSED" in line
                                     for line in report.get("dmesg", "").splitlines())
    reason = report.get("panic")
    if reason:
        report["panic_caller"] = hex(word(symbols["_debugger_panic_caller"]))
        if reason in ("%s", "%s:%d Assertion failed: %s"):
            argument_list = word(symbols["_debugger_panic_args"])
            args = word(argument_list) if argument_list else 0
            if args:
                message = string(word(args), 256)
                if reason != "%s":
                    line = word(args + 8) & 0xffffffff
                    expression = string(word(args + 16), 256)
                    message = f"{message}:{line} Assertion failed: {expression}"
                report["panic_detail"] = message


def observe(qemu, tmp, disk, symbols, report, output, hold, collection=False):
    firmware = OUT.parent / "t70pro-firmware/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img"
    report["firmware_sha256"] = DIGEST(firmware)
    modules = RELEASE / "AARCH64"
    report["efi_sha256"] = {name: DIGEST(modules / name) for name in ("T70QemuXnu.efi", "DarwinBoot.efi")}
    command = BOARD["board_command"](tmp, "usb", qemu, firmware, disk, False, pauth=True)
    command[command.index("-name") + 1] = "T70 Pro - arm64e XNU and pointer authentication"
    monitor_type = runpy.run_path(str(MACHINE / "verify-qemu.py"))["Monitor"]
    log_path = tmp / "qemu.log"
    with log_path.open("wb") as log, subprocess.Popen(command, stdout=log, stderr=log) as vm:
        try:
            socket = tmp / "qmp"
            deadline = time.monotonic() + 15
            while not socket.exists():
                if vm.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("QEMU monitor did not start")
                time.sleep(0.1)
            monitor = monitor_type(socket)
            if monitor.command("query-display-options")["type"] != "cocoa":
                raise RuntimeError("The guest must use the Cocoa window")
            report["display"] = "cocoa"
            monitor.command("qom-set", path="/machine", property="typec", value=2)
            monitor.command("cont")
            begin = time.monotonic()
            png = output / "screen.png"
            for seconds in (8, 15, 25, 40, 60, 80):
                time.sleep(max(0, begin + seconds - time.monotonic()))
                if vm.poll() is not None:
                    raise RuntimeError("QEMU exited before XNU reported the architecture")
                registers = monitor.hmp("info registers")
                report["pc"] = re.search(r"\bPC=([0-9a-fA-F]+)", registers)[1]
                screen = tmp / "screen.ppm"
                monitor.command("screendump", filename=str(screen))
                png.write_bytes(BOARD["encode_frame"](screen))
                if not report["pc"].lower().startswith("ffff"):
                    if seconds in (8, 25, 60):
                        monitor.command("qom-set", path="/machine", property="power-key", value=True)
                        time.sleep(0.16)
                        monitor.command("qom-set", path="/machine", property="power-key", value=False)
                    continue
                address = symbols["_cpuid_cpu_info"]
                readback = tmp / "cpuid.bin"
                monitor.hmp(f"memsave {address:#x} 4 {readback}")
                midr, = struct.unpack("<I", readback.read_bytes())
                report["xnu_cpu_info"] = hex(midr)
                try:
                    dmesg, panic, _ = BOARD["read_kernel"](monitor, tmp, symbols)
                    report.update(dmesg=dmesg, panic=panic)
                except (AssertionError, OSError, ValueError, struct.error):
                    pass
                # cpuid.c reports ARMv8E in the architecture nibble after
                # CPU initialization. osfmk/arm64/cpu.c maps it to ARM64E.
                if (midr >> 16 & 15, midr >> 4 & 4095) == (0xD, 0xD47):
                    report.update(xnu_cpu_subtype=2, arm64e_recognized=True)
                    if collection:
                        collection_state(monitor, tmp, symbols, report)
                        if report.get("panic"):
                            time.sleep(hold)
                            raise RuntimeError(report.get("panic_detail", report["panic"]))
                        if not all(report[key] for key in ("image4_registered", "amfi_registered", "fips_post_passed")):
                            continue
                    print("XNU reports ARM64E on the authenticated A710 CPU", flush=True)
                    time.sleep(hold)
                    return
            if collection and report["arm64e_recognized"]:
                raise RuntimeError("The AppleImage4 and AMFI registration checkpoint was not reached")
            raise RuntimeError("XNU did not report the ARM64E architecture")
        finally:
            if vm.poll() is None:
                vm.terminate()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", type=Path, default=OUT / "tools/t70-board/build/qemu-system-aarch64-cocoa")
    parser.add_argument("--collection", action="store_true", help="Boot the linked 23G93 collection")
    parser.add_argument("--hold-seconds", type=int, default=12)
    parser.add_argument("--locked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not MAC or args.hold_seconds < 0:
        parser.error("Run this test on the Mac with a non-negative hold interval")
    if not args.locked:
        os.execv(sys.executable, [sys.executable, str(MU / "Resources/Scripts/with-build-lock"),
                 "T70Pro", "Run arm64e XNU in Cocoa", "--", sys.executable, "-B", str(Path(__file__)),
                 *sys.argv[1:], "--locked"])
    kernel, adt, symbols, subtype = boot_inputs(args.collection)
    output = OUT / "analysis" / ("t70-qemu-arm64e-23G93" if args.collection else "t70-qemu-arm64e")
    output.mkdir(exist_ok=True)
    report = dict(machine="t70-test", cpu_model="cortex-a710", kernel_sha256=DIGEST(kernel),
                  adt_sha256=DIGEST(adt), macho_cpu_subtype=subtype, qemu_sha256=DIGEST(args.qemu),
                  arm64e_recognized=False)
    record = output / "state.json"
    report["checkpoint"] = "image4_and_amfi" if args.collection else "xnu_cpu_identification"
    if args.collection:
        from macos_volume import BUILD

        report["build"] = BUILD
    record.write_text(json.dumps(report, indent=2) + "\n")
    try:
        with tempfile.TemporaryDirectory(prefix="t70-arm64e-", dir="/private/tmp") as folder:
            tmp = Path(folder)
            observe(args.qemu, tmp, make_disk(tmp, kernel, adt), symbols, report, output, args.hold_seconds,
                    args.collection)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        report["error"] = str(error)
        raise
    finally:
        record.write_text(json.dumps(report, indent=2) + "\n")
        print(record, flush=True)


if __name__ == "__main__":
    main()
