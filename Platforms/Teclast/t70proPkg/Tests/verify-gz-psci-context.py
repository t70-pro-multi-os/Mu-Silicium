#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the stock and the patched GenieZone PSCI handlers (Tools/gz-psci-context.py)
in Unicorn and check what the woken core will find in x0.

The handlers run from the real image bytes (payload mapped at 0, so every
adrp/branch is as on the device). Their callees are replaced by small stubs:
printing, CPU-number lookups, "is the host AArch64" (yes), a byte memset and
memcpy, the address translation, and the call to the secure monitor, which
records its arguments and the target frame at that moment (for CPU_ON and a
power-down suspend that is the state the core resumes from: the guest-return
path 0x1bf4/0x1c7c loads x0 from frame + 0, ELR_EL2 from +0x100, SPSR_EL2 from
+0x108). Unicorn has no EL2, so the two `mrs xN, tpidr_el2` in the suspend
handler (this core's per-cpu pointer) are replaced by `movz xN, #TPIDR`.

Cases, stock vs patched:
  CPU_ON with context_id = a Windows start block   -> x0 0 vs the block
  CPU_ON with context_id 0 (Linux)                  -> x0 0 in both
  CPU_SUSPEND power-down, context_id = block        -> x0 0 vs the block;
      after the monitor returns (standby/denied) the saved frame is back and
      x0 = the return value in both
  SYSTEM_SUSPEND entry/context                      -> x0 0 vs the context
Everything else in the frame and the monitor arguments must be identical.

Usage: verify-gz-psci-context.py STOCK_GZ_IMG
"""
import importlib.util
import struct
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import (UC_ARM64_REG_SP, UC_ARM64_REG_X0, UC_ARM64_REG_X1,
                                 UC_ARM64_REG_X2, UC_ARM64_REG_X21, UC_ARM64_REG_X29,
                                 UC_ARM64_REG_X30)

TOOL = Path(__file__).resolve().parents[1] / 'Tools' / 'gz-psci-context.py'
spec = importlib.util.spec_from_file_location('gzfix', TOOL)
gzfix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gzfix)

IMAGE = 0x400000          # payload mapped at 0
DATA = 0x1000000          # test buffers (mapped 0x400000)
# GZ per-cpu variables: a global holds the variable's template address and a
# core's copy is at that address + the core's per-cpu offset (tpidr_el2 for
# this core, the table at global 0x2631c0 for any core).
PERCPU = 0x40000
VAR_INDEX = DATA + 0x0000  # u32 core number      (global 0x2632d0)
VAR_FLAG = DATA + 0x0100   # byte flag            (global 0x263088)
VAR_BLOCK = DATA + 0x1000  # core block, frame at +0x1000 (global 0x2634e8)
VAR_OTHER = DATA + 0x8000  # another core array   (global 0x263428)
OFFSETS = DATA + 0x300000  # per-cpu offset table (global 0x2631c0)
CALLER = DATA + 0x310000   # caller's frame (x21 in the SMC trap handler)
RECORD = DATA + 0x320000   # monitor-call record
STACK = DATA + 0x3f0000
DONE = 0x6ef00            # zero padding, `b .` written there for the return address
GZ_ENTRY_PA = 0x4800034c  # what the address-translation stub returns
CPU_SELF, CPU_TARGET = 2, 3
TPIDR = CPU_SELF * PERCPU  # this core's per-cpu offset

CPU_ON, CPU_SUSPEND, SYSTEM_SUSPEND = 0xC4000003, 0xC4000001, 0xC400000E
BLOCK = 0x407F3000        # a Windows start block (context_id)
ENTRY = 0x40C01010        # Windows' startup code (entry point)
FRAME_SIZE = 0x368


def movz_movk(reg, value):
    words = [0xd2800000 | ((value & 0xffff) << 5) | reg]
    for shift in (16, 32, 48):
        part = (value >> shift) & 0xffff
        if part:
            words.append(0xf2800000 | ((shift // 16) << 21) | (part << 5) | reg)
    return words


RET = 0xd65f03c0
STUBS = {
    0x6ca88: [RET],                                      # printf
    0x68930: [0xd503201f, 0x14000000],                   # assert: nop; b .  (must not be reached)
    0x3820c: [RET],
    0x473c4: [0x52800000 | (CPU_TARGET << 5), RET],      # MPIDR -> cpu index
    0x6626c: movz_movk(0, GZ_ENTRY_PA) + [RET],          # VA -> PA of GZ's warm entry
    0x39b10: [0x52800000, RET],                          # CPU_UP_PREPARE notifiers: ok
    0x39b24: [RET], 0x39b7c: [RET], 0x8478: [RET],
    0x22ba0: [0x52800020, RET],                          # host is AArch64
    # memset(x0, w1, x2) bytewise, returns x0
    0x6d39c: [0xaa0003e3, 0xb4000082, 0x38001461, 0xd1000442, 0x17fffffd, RET],
    # memcpy(x0, x1, x2) bytewise, returns x0
    0x6d048: [0xaa0003e3, 0xb40000a2, 0x38401424, 0x38001464, 0xd1000442, 0x17fffffc, RET],
}


def monitor_stub(frame):
    # Record x0..x3 and a copy of the target frame (x0, ELR, SPSR), return 0.
    w = movz_movk(9, RECORD)
    w += [0xa9000520, 0xa9010d22]                        # stp x0,x1,[x9]; stp x2,x3,[x9,#16]
    w += movz_movk(10, frame)
    w += [0xf940014b, 0xf900112b,                        # ldr x11,[x10]; str x11,[x9,#32]
          0xf940814b, 0xf900152b,                        # ldr x11,[x10,#0x100]; str x11,[x9,#40]
          0xf940854b, 0xf900192b,                        # ldr x11,[x10,#0x108]; str x11,[x9,#48]
          0x52800000, RET]                               # mov w0,#0; ret
    return w


class Gz:
    def __init__(self, payload, frame):
        self.mu = mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        mu.mem_map(0, IMAGE)
        mu.mem_write(0, payload)
        mu.mem_map(DATA, 0x400000)
        stubs = dict(STUBS)
        stubs[0x20ec8] = monitor_stub(frame)
        for at, words in stubs.items():
            mu.mem_write(at, struct.pack(f'<{len(words)}I', *words))
        mu.mem_write(DONE, struct.pack('<I', 0x14000000))
        # Globals the handlers read (as GZ's start code would have set them).
        for slot, value in ((0x2631c0, OFFSETS), (0x2634e8, VAR_BLOCK), (0x263088, VAR_FLAG),
                            (0x263428, VAR_OTHER), (0x263348, 0x3800034c), (0x2632d0, VAR_INDEX)):
            mu.mem_write(slot, struct.pack('<Q', value))
        for cpu in range(8):
            mu.mem_write(OFFSETS + 8 * cpu, struct.pack('<Q', PERCPU * cpu))
            mu.mem_write(VAR_FLAG + PERCPU * cpu, b'\1')
            mu.mem_write(VAR_INDEX + PERCPU * cpu, struct.pack('<I', cpu))
        # No EL2 in Unicorn: tpidr_el2 reads become `movz xN, #TPIDR` (one instruction).
        assert TPIDR & 0xffff == 0 and TPIDR >> 16 < 0x10000
        for at, reg in ((0x474f0, 3), (0x475dc, 1)):
            assert struct.unpack('<I', bytes(mu.mem_read(at, 4)))[0] == 0xd53cd040 | reg
            mu.mem_write(at, struct.pack('<I', 0xd2a00000 | ((TPIDR >> 16) << 5) | reg))
        self.trace = []
        mu.hook_add(UC_HOOK_CODE, lambda uc, a, s, u: self.trace.append(a), begin=0x68930, end=0x68934)

    def q(self, address):
        return struct.unpack('<Q', bytes(self.mu.mem_read(address, 8)))[0]

    def put(self, address, *values):
        self.mu.mem_write(address, struct.pack(f'<{len(values)}Q', *values))

    def run(self, start, stop):
        self.mu.emu_start(start, stop, timeout=5_000_000)
        if self.trace:
            raise AssertionError('GenieZone assert path reached')


def cpu_on(payload, context):
    frame = VAR_BLOCK + PERCPU * CPU_TARGET + 0x1000
    gz = Gz(payload, frame)
    gz.put(frame, *([0x5a5a5a5a5a5a5a5a] * (FRAME_SIZE // 8)))   # stale contents
    gz.put(CALLER, CPU_ON, 0x300, ENTRY, context)
    gz.mu.reg_write(UC_ARM64_REG_X21, CALLER)
    gz.mu.reg_write(UC_ARM64_REG_X29, STACK)
    gz.mu.reg_write(UC_ARM64_REG_SP, STACK - 0x100)
    gz.mu.reg_write(UC_ARM64_REG_X0, CPU_ON & 0xffffffff)
    gz.run(0x4969c, 0x497a0)       # up to the store of the result into the caller's x0
    return {
        'frame_x0': gz.q(frame), 'elr': gz.q(frame + 0x100), 'spsr': gz.q(frame + 0x108) & 0xffffffff,
        'rest_zero': all(b == 0 for b in gz.mu.mem_read(frame + 8, 0xf8)),
        'monitor': [gz.q(RECORD + 8 * i) for i in range(4)],
        'result': gz.q(CALLER),
    }


def suspend(payload, function, caller):
    frame = VAR_BLOCK + PERCPU * CPU_SELF + 0x1000
    gz = Gz(payload, frame)
    saved = [0x1000 + i for i in range(FRAME_SIZE // 8)]
    gz.put(frame, *saved)           # the host's registers at the SMC
    gz.put(CALLER, *caller)
    gz.mu.reg_write(UC_ARM64_REG_X0, function)
    gz.mu.reg_write(UC_ARM64_REG_X1, CALLER)
    gz.mu.reg_write(UC_ARM64_REG_X2, 1 if function == SYSTEM_SUSPEND else 0)
    gz.mu.reg_write(UC_ARM64_REG_X30, DONE)
    gz.mu.reg_write(UC_ARM64_REG_SP, STACK)
    gz.run(0x474b8, DONE)
    after = [gz.q(frame + 8 * i) for i in range(FRAME_SIZE // 8)]
    return {
        'monitor': [gz.q(RECORD + 8 * i) for i in range(4)],
        'down_x0': gz.q(RECORD + 32), 'down_elr': gz.q(RECORD + 40), 'down_spsr': gz.q(RECORD + 48) & 0xffffffff,
        'restored': after[1:] == saved[1:], 'returned_x0': after[0],
    }


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    image = Path(sys.argv[1]).read_bytes()
    stock = gzfix.check_stock(image)
    fixed = gzfix.patch_payload(stock)
    checks = 0

    def check(condition, text):
        nonlocal checks
        checks += 1
        if not condition:
            raise SystemExit('FAIL: ' + text)

    for context in (BLOCK, 0):
        a, b = cpu_on(stock, context), cpu_on(fixed, context)
        label = f'CPU_ON context {context:#x}'
        check(a['frame_x0'] == 0, f'{label}: stock gives x0 0')
        check(b['frame_x0'] == context, f'{label}: patched gives x0 = context_id')
        for key in ('elr', 'spsr', 'rest_zero', 'monitor', 'result'):
            check(a[key] == b[key], f'{label}: {key} unchanged ({a[key]} / {b[key]})')
        check(b['elr'] == ENTRY and b['spsr'] == 0x3c5 and b['rest_zero'], f'{label}: entry, EL1h, other registers 0')
        check(b['monitor'] == [CPU_ON, 0x300, GZ_ENTRY_PA, 0], f'{label}: monitor gets target, GZ entry, 0')
        check(b['result'] == 0, f'{label}: caller x0 = SUCCESS')

    cases = ((CPU_SUSPEND, (CPU_SUSPEND, 0x00010001, ENTRY, BLOCK), BLOCK, [CPU_SUSPEND, 0x00010001, GZ_ENTRY_PA, BLOCK]),
             (SYSTEM_SUSPEND, (SYSTEM_SUSPEND, ENTRY, BLOCK, 0), BLOCK, [SYSTEM_SUSPEND, GZ_ENTRY_PA, BLOCK, 0]))
    for function, caller, context, monitor in cases:
        a, b = suspend(stock, function, caller), suspend(fixed, function, caller)
        label = f'{function:#x}'
        check(a['down_x0'] == 0, f'{label}: stock powers down with frame x0 0')
        check(b['down_x0'] == context, f'{label}: patched powers down with frame x0 = context_id')
        for key in ('down_elr', 'down_spsr', 'monitor', 'restored', 'returned_x0'):
            check(a[key] == b[key], f'{label}: {key} unchanged ({a[key]} / {b[key]})')
        check(b['down_elr'] == ENTRY and b['down_spsr'] == 0x3c5, f'{label}: wakes at entry in EL1h')
        check(b['monitor'][:3] == monitor[:3] and (function != CPU_SUSPEND or b['monitor'][3] == monitor[3]),
              f'{label}: monitor arguments {b["monitor"]}')
        check(b['restored'] and b['returned_x0'] == 0, f'{label}: on return the host frame is back, x0 = result')

    changed = [i for i, (x, y) in enumerate(zip(stock, fixed)) if x != y]
    check(all(0x6e600 <= i < 0x6e640 or 0x49728 <= i < 0x4972c or 0x47588 <= i < 0x4758c for i in changed),
          'only the two call sites and the padding change')
    print(f'verify-gz-psci-context: {checks} checks passed')


if __name__ == '__main__':
    main()
