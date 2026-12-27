#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare G3D1 SCP startup and sensor channel layouts on both processors offline."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess

from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32
from unicorn.riscv_const import (UC_RISCV_REG_A0, UC_RISCV_REG_A1,
                                UC_RISCV_REG_A2, UC_RISCV_REG_A4, UC_RISCV_REG_PC,
                                UC_RISCV_REG_S1, UC_RISCV_REG_SP)


def ready_message(path):
    image = path.read_bytes()
    if hashlib.sha256(image).hexdigest() != "2b8987e9a523494e9705fd899e4f99e3b25416657aa070367df5ae62b4534058":
        raise ValueError("expected unmodified G3D1 V1.08 scp.img")
    # The RV55_A image starts after the MediaTek 0x200-byte header.
    # Run just the argument setup and calls, stopping at each callee.
    # No RTOS, MMIO or timing model. The sender runs before the scheduler
    # call in main. C_SLEEP uses a different, task-based reply path.
    cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    cpu.mem_map(0, 0xc0000)
    cpu.mem_write(0, image[0x200:0xbf800])
    cpu.reg_write(UC_RISCV_REG_SP, 0xbd000)

    def call(start, target):
        cpu.emu_start(start, target, count=16)
        assert cpu.reg_read(UC_RISCV_REG_PC) == target
        return tuple(cpu.reg_read(reg) for reg in (UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A2))

    ipi, ptr, words = call(0x2f31a, 0x309a)
    assert words == 1
    size, = struct.unpack("<I", cpu.mem_read(ptr, 4))
    call(0x2f3ce, 0x68aa)  # scheduler startup, later in main

    # Sleep registers the channel-5 callback, then creates a priority-1
    # task which waits for requests and replies on the same IPI.
    assert call(0x9880, 0x300e) == (5, 0x98e6, 0)
    entry, name, _ = call(0x98be, 0x6084)
    assert entry == 0x9a6c and cpu.reg_read(UC_RISCV_REG_A4) == 1
    assert cpu.mem_read(name, 14) == b"slp_ipi_debug\0"
    assert call(entry + 2, 0x31e2) == (5, 0x7e9d8, 1)

    # Execute the receiver's two halfword loads for the second word of
    # command 7, stopping before its nonstandard register restore and
    # clock switch. Use distinct synthetic calibration codes.
    targets = struct.unpack("<3I", cpu.mem_read(0x79004, 12))
    assert targets == (250, 330, 400)
    for mhz, code in zip(targets, (11, 69, 107)):
        cpu.mem_write(0xbd100, struct.pack("<II", 7, mhz | (code << 16)))
        cpu.reg_write(UC_RISCV_REG_S1, 0xbd100)
        assert call(0x9996, 0x999e)[:2] == (mhz, code)

    # Stock RV55_A initializes the two descriptor counts at 0xe07c.
    # From the AP's perspective the SCP's receive descriptors are sends.
    # Rebuild their slot indices as the loops at 0xe0b6 do, independently
    # of the AP's DT. The initialized high bits describe the word width.
    call(0xe07c, 0xe090)
    rx, tx = struct.unpack("<II", cpu.mem_read(0xbb1e8, 8))
    assert (rx, tx) == (14, 16)
    used = [0] * 4
    peer = {}
    for table, start, stride, count in (("send", 0x796d8, 64, rx), ("recv", 0x79558, 24, tx)):
        for i in range(count):
            control, words, _, channel = struct.unpack("<4I", cpu.mem_read(start + i * stride, 16))
            box = control & 15
            cfg, capacity = struct.unpack("<II", cpu.mem_read(0x79488 + box * 52, 8))
            assert (cfg >> 30, capacity, cfg & 15) == (1, 64, box)
            assert (table, channel) not in peer
            peer[table, channel] = (box, used[box], words)
            used[box] += (words + 1) // 2
            assert used[box] <= 32
    return ipi, size, peer, targets


def check_routes(dtb, ipi, size, peer, targets):
    def prop(name, fmt="x"):
        raw = subprocess.check_output(["fdtget", "-t", fmt, dtb, "/soc/scp@10500000", name],
                                      text=True).split()
        return raw if fmt == "s" else [int(x, 16) for x in raw]

    def rows(name, width):
        data = prop(name)
        assert data and len(data) % width == 0
        return [data[i:i + width] for i in range(0, len(data), width)]

    assert prop("scp-sram-size") == [size] == [0xc0000]
    names = prop("reg-names", "s")
    regs = dict(zip(names, rows("reg", 4), strict=True))
    # mbox_setup_pin_table places senders before receivers on each mailbox,
    # rounding each message up from 32-bit words to 64-bit slots.
    used = [0] * prop("mbox-count")[0]
    routes = {}
    for table, width in (("send", 3), ("recv", 4)):
        for channel, box, words, *flags in rows(table + "-table", width):
            assert (table, channel) not in routes
            routes[table, channel] = (box, used[box], words, *flags)
            used[box] += (words + 1) // 2
            assert used[box] <= 32

    assert len(peer) == 30 and {("send", 5), ("recv", 5), ("recv", ipi),
                                ("send", 29), ("send", 31), ("recv", 30), ("recv", 32)} <= peer.keys()
    assert ipi == 22 and routes["recv", ipi] == (3, 15, 1, 0)
    assert routes["recv", 9] == (1, 15, 1, 0)
    assert routes["send", 5] == (1, 2, 2) and routes["recv", 5] == (1, 21, 1, 1)
    # Compare both directions, including the wake/ack and the routes used
    # by Windows MtkSensors after handoff. AP-only channels are irrelevant.
    assert routes["send", 29] == (2, 0, 16) and routes["send", 31] == (2, 8, 7)
    assert routes["recv", 30] == (2, 13, 2, 0) and routes["recv", 32] == (2, 14, 7, 0)
    for key, route in peer.items():
        assert route == routes[key][:3], (key, route, routes[key])
    clocks = subprocess.check_output(["fdtget", "-t", "i", dtb, "/soc/scp-dvfs",
                                      "ulposc-cali-target"], text=True).split()
    assert tuple(map(int, clocks)) == targets
    for box, base in ((1, 0x107fc000), (2, 0x107fd000), (3, 0x107fe000)):
        assert regs[f"mbox{box}_base"] == [0, base, 0, 0x100]
        assert regs[f"mbox{box}_set"] == [0, base + 0x100, 0, 4]
        assert regs[f"mbox{box}_clr"] == [0, base + 0x10c, 0, 4]
    print(f"Stock READY IPI {ipi}, word {size:#x}, mailbox 3 slot 15. "
          f"{len(peer)} peer routes, C_SLEEP reply task, calibration fields and sensor channels verified.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("dtb", type=Path)
    args = parser.parse_args()
    check_routes(args.dtb, *ready_message(args.image))
