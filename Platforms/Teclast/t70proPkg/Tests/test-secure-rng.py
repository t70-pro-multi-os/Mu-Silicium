#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the real UEFI RNG producer with a synthetic secure monitor."""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--build-dir", type=Path, help="also test the linked AArch64 DXE and TPM code")
args = parser.parse_args()

tests = Path(__file__).resolve().parent
root = tests.parents[3]
includes = (
    "Mu_Basecore/MdePkg/Include", "Mu_Basecore/MdePkg/Include/AArch64",
    "Silicon/Silicium/SiliciumPkg/Include", "Silicon/MediaTek/MediaTekPkg/Include",
)

with tempfile.TemporaryDirectory(prefix="t70-rng-") as temp:
    executable = Path(temp) / "T70SecureRngDxeTest"
    cmd = [os.environ.get("CC", "clang"), "-std=gnu11", "-O1", "-g", "-fshort-wchar",
           "-DMDEPKG_NDEBUG", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
           "-include", "Base.h"]
    cmd += ["-I" + str(root / include) for include in includes]
    subprocess.run([*cmd, str(tests / "T70SecureRngDxeTest.c"), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)


if args.build_dir:
    import re
    import struct
    import uuid
    from unicorn import Uc, UC_ARCH_ARM64, UC_HOOK_CODE, UC_MODE_ARM
    from unicorn.arm64_const import UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_LR
    from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3

    class LinkedDriver:
        scratch = 0x1000000

        def __init__(self, name):
            pe = (args.build_dir / "AARCH64" / (name + ".efi")).read_bytes()
            nt, = struct.unpack_from("<I", pe, 0x3C)
            assert pe[nt:nt + 6] == b"PE\0\0\x64\xaa"
            count, = struct.unpack_from("<H", pe, nt + 6)
            option_bytes, = struct.unpack_from("<H", pe, nt + 20)
            opt = nt + 24
            self.base, = struct.unpack_from("<Q", pe, opt + 24)
            size, headers = struct.unpack_from("<II", pe, opt + 56)
            self.cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
            self.cpu.mem_map(self.base, (size + 4095) & ~4095)
            self.cpu.mem_write(self.base, pe[:headers])
            for index in range(count):
                row = opt + option_bytes + index * 40
                _, rva, length, offset = struct.unpack_from("<4I", pe, row + 8)
                if length:
                    self.cpu.mem_write(self.base + rva, pe[offset:offset + length])
            [listing] = args.build_dir.glob(f"AARCH64/**/{name}/DEBUG/{name}.map")
            self.symbols = {symbol: self.base + int(offset, 16) for offset, symbol in re.findall(
                r"^([0-9A-Fa-f]{8,16})\s+00000000\s+0\s+(\S+)\s*$", listing.read_text(), re.M)}
            self.cpu.mem_map(self.scratch, 0x20000)
            self.counter = 0
            self.samples = []
            self.return_pc = self.scratch + 0x10000
            self.cpu.hook_add(UC_HOOK_CODE, self.monitor,
                              begin=self.symbols["ArmCallSmc"], end=self.symbols["ArmCallSmc"])

        def monitor(self, cpu, address, size, data):
            frame = cpu.reg_read(UC_ARM64_REG_X0)
            request = struct.unpack("<18Q", cpu.mem_read(frame, 18 * 8))
            assert request == (0x8200026A, 0x74726E67, *(0,) * 16), request
            self.counter += 1
            response = [0x426D7000 | (self.counter << 4) | i for i in range(4)]
            self.samples.append(struct.pack("<4I", *response))
            cpu.mem_write(frame, struct.pack("<4Q", *response))
            cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))

        def call(self, entry, *values):
            for register, value in zip((UC_ARM64_REG_X0, UC_ARM64_REG_X1,
                                        UC_ARM64_REG_X2, UC_ARM64_REG_X3), values):
                self.cpu.reg_write(register, value)
            self.cpu.reg_write(UC_ARM64_REG_SP, self.scratch + 0xF000)
            self.cpu.reg_write(UC_ARM64_REG_LR, self.return_pc)
            self.cpu.emu_start(entry, self.return_pc, count=50000)
            assert self.cpu.reg_read(UC_ARM64_REG_PC) == self.return_pc
            return self.cpu.reg_read(UC_ARM64_REG_X0)

    rng = LinkedDriver("T70SecureRngDxe")
    services = rng.scratch
    install = services + 0x11000
    result = services + 0x500
    protocols = []

    def install_protocol(cpu, address, size, data):
        guid = uuid.UUID(bytes_le=bytes(cpu.mem_read(cpu.reg_read(UC_ARM64_REG_X1), 16)))
        assert guid == uuid.UUID("3152bca5-eade-433d-862e-c01cdc291f44")
        assert cpu.reg_read(UC_ARM64_REG_X2) == 0
        protocols.append(cpu.reg_read(UC_ARM64_REG_X3))
        cpu.reg_write(UC_ARM64_REG_X0, 0)
        cpu.reg_write(UC_ARM64_REG_PC, cpu.reg_read(UC_ARM64_REG_LR))

    rng.cpu.mem_write(rng.symbols["gBS"], struct.pack("<Q", services))
    rng.cpu.mem_write(services + 128, struct.pack("<Q", install))
    rng.cpu.hook_add(UC_HOOK_CODE, install_protocol, begin=install, end=install)
    assert rng.call(rng.symbols["T70SecureRngDxeEntry"], 1, 0) == 0
    [protocol] = protocols
    info, get_rng = struct.unpack("<QQ", rng.cpu.mem_read(protocol, 16))
    rng.cpu.mem_write(result, struct.pack("<Q", 16))
    assert rng.call(info, protocol, result, result + 8) == 0
    raw_guid = bytes(rng.cpu.mem_read(result + 8, 16))
    assert uuid.UUID(bytes_le=raw_guid) == uuid.UUID("e43176d7-b6e8-4827-b784-7ffdc4b68561")
    assert rng.call(get_rng, protocol, 0, 32, result) == 0
    assert rng.counter == 3 and bytes(rng.cpu.mem_read(result, 32)) == b"".join(rng.samples[1:])

    tpm = LinkedDriver("EmuTpmRuntimeDxe")
    assert tpm.call(tpm.symbols["EmuTpmHookEntropy"], result, 32) == 32
    assert tpm.counter == 2 and bytes(tpm.cpu.mem_read(result, 32)) == b"".join(tpm.samples)
    print("ARM64 RNG DXE and TPM: linked code requested secure entropy with the stock SMC arguments")
