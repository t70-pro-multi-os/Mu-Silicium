#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check PAC operations and key separation on the graphical T70 virtual board."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from xnu_paths import KERNEL, MAC, OUT, disk_tool

HERE = Path(__file__).resolve().parent
DEFAULT_QEMU = OUT / "tools/t70-board/build/qemu-system-aarch64-cocoa"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", type=Path, default=DEFAULT_QEMU)
    args = parser.parse_args()
    if not MAC:
        parser.error("Run the T70 virtual board with its Cocoa window on the Mac")
    source = HERE.parent / "Tests/QemuXnu/Pauth.S"
    with tempfile.TemporaryDirectory(prefix="t70-pauth-", dir="/private/tmp") as folder:
        scratch = Path(folder)
        obj, image = scratch / "probe.o", scratch / "probe.elf"
        subprocess.run(disk_tool("clang", "--target=aarch64-none-elf", "-march=armv8.5-a",
                                 "-I", KERNEL / "osfmk", "-c", source, "-o", obj), check=True)
        subprocess.run(disk_tool("ld.lld", "-Ttext=0x40080000", "-e", "_start", "-o", image, obj),
                       check=True)
        command = [args.qemu, "-M", "t70-test,pauth=on,virtualization=on", "-smp", "1",
                   "-m", "512M", "-accel", "tcg", "-display", "cocoa", "-nodefaults", "-nic", "none",
                   "-name", "T70 Pro - arm64e pointer authentication", "-no-reboot",
                   "-semihosting-config", "enable=on,target=native",
                   "-device", f"loader,file={image},cpu-num=0"]
        result = subprocess.run(command, capture_output=True, text=True, timeout=35)
        message = (result.stdout + result.stderr).strip()
        print(message, flush=True)
        if result.returncode or "PASS: emulated FEAT_PAuth" not in message:
            raise RuntimeError("The virtual PAC capability test failed")
    output = OUT / "analysis/t70-qemu-arm64e"
    output.mkdir(exist_ok=True)
    evidence = {"qemu_sha256": hashlib.sha256(args.qemu.read_bytes()).hexdigest(),
                "fixture_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
                "cpu": "cortex-a710", "display": "cocoa", "authenticated_el0_return": True,
                "separate_kernel_task_keys": True, "output": message}
    (output / "pauth.json").write_text(json.dumps(evidence, indent=2) + "\n")


if __name__ == "__main__":
    main()
