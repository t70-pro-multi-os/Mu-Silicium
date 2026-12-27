#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the production EL2 bridge with the HCR value seen on a T70 Pro."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from xnu_paths import OUT

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]


def main():
    with tempfile.TemporaryDirectory(prefix="el2-handoff-", dir=OUT) as directory:
        image = Path(directory) / "handoff.elf"
        subprocess.run([
            "clang", "--target=aarch64-none-elf", "-fuse-ld=lld", "-nostdlib", "-static",
            "-Wl,-Ttext=0x40200000", "-Wl,-e,_start",
            # The standalone ELF fixture has no EDK2 AutoGen header.
            "-DASM_PFX(name)=name", "-D_ASM_TYPE(name)=.type name, %function",
            "-DAARCH64_BTI(type)=",
            "-I" + str(REPO / "Mu_Basecore/MdePkg/Include/AArch64"),
            str(HERE.parent / "Tests/QemuXnu/El2Handoff.S"),
            str(HERE / "T70DarwinEntry.S"), "-o", str(image),
        ], check=True)
        result = subprocess.run([
            "qemu-system-aarch64", "-machine", "virt,virtualization=on,gic-version=3",
            "-cpu", "cortex-a76", "-m", "128", "-display", "none",
            "-serial", "stdio", "-monitor", "none", "-nic", "none", "-no-reboot",
            "-semihosting-config", "enable=on,target=native",
            "-device", f"loader,file={image},cpu-num=0",
        ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=12)
        print(result.stdout, end="")
        result.check_returncode()
        if ("EL2 fixture HCR_EL2=0x8800003A" not in result.stdout or
                "PASS: EL1 entry, boot args, timer and GIC; HCR_EL2=0x80000002" not in result.stdout):
            sys.exit("Missing EL2 and EL1 handoff observations.")


if __name__ == "__main__":
    main()
