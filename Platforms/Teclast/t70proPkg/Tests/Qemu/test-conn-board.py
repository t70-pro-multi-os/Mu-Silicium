#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run production power/BTIF cores against the opt-in T70 QEMU MMIO fixture."""

import argparse
import ctypes as C
from pathlib import Path
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[5]
PKG = ROOT / "Silicon/MediaTek/MediaTekPkg"
STIM = 0x1F000000
LSR = 0x1100C014
TX, RX = 0x10217B00, 0x10217B80
WP_STATUS, WP_MASK = 0x18004200, 0x18004204
SPM = 0x10006000
BRIDGE = r"""
#include <stdint.h>
#include <time.h>
#include <Library/MtkConnPower.h>
#include <Library/MtkBtifCore.h>

typedef int (*IO)(uint64_t, unsigned, unsigned, unsigned *);
static IO mmio;
static MTK_CONN_POWER power;
static MTK_BTIF_CORE btif;
static int pr(void *c, MTK_CONN_REGION r, unsigned o, unsigned *v) {
    return mmio((r == MtkConnSpm ? 0x10006000 : 0x10001000) + o, 4, 0, v);
}
static int pw(void *c, MTK_CONN_REGION r, unsigned o, unsigned v) {
    return mmio((r == MtkConnSpm ? 0x10006000 : 0x10001000) + o, 4, 1, &v);
}
static int br(void *c, unsigned r, unsigned o, unsigned w, unsigned *v) {
    static const uint64_t base[] = {0x1100c000, 0x10217b00, 0x10217b80};
    return r >= 3 ? 1 : mmio(base[r] + o, w, 0, v);
}
static int bw(void *c, unsigned r, unsigned o, unsigned w, unsigned v) {
    static const uint64_t base[] = {0x1100c000, 0x10217b00, 0x10217b80};
    return r >= 3 ? 1 : mmio(base[r] + o, w, 1, &v);
}
static int waitus(void *c, unsigned microseconds) {
    struct timespec t = { microseconds / 1000000U, (microseconds % 1000000U) * 1000L };
    return nanosleep(&t, 0);
}
static void barrier(void *c) {} /* qtest is synchronous */

int begin(IO io) {
    MTK_CONN_POWER_IO p = {0, pr, pw, waitus, barrier};
    MTK_BTIF_IO b = {0, br, bw, barrier};
    mmio = io;
    int status;
    if ((status = MtkConnPowerInit(&power, &p))) return 100 + status;
    if ((status = MtkConnPowerPrepareOff(&p))) return 200 + status;
    if ((status = MtkConnPowerStart(&power, 0x48000000, MTK_CONN_EMI_SIZE))) return 300 + status;
    if ((status = MtkConnPowerCheck(&power))) return 400 + status;
    if ((status = MtkBtifInit(&btif, &b))) return 500 + status;
    return 0;
}
int begin_btif(void) { return MtkBtifStart(&btif, 8, 1); }
int transfer(void) {
    unsigned written;
    MTK_BTIF_SERVICE svc;
    unsigned char rx[4];
    const unsigned char tx[] = {0x80, 0, 1, 0, 0x5a, 0, 0};
    if (MtkBtifStpWrite(&btif, tx, sizeof(tx), &written) || written != sizeof(tx)) return 1;
    if (MtkBtifService(&btif, rx, sizeof(rx), &svc)) return 2;
    if (svc.Received != 1 || rx[0] != 0xa5 || svc.Transmitted != sizeof(tx) || svc.More) return 3;
    return 0;
}
int end_btif(void) { return MtkBtifStop(&btif); }
int end(void) { return MtkConnPowerStop(&power); }
"""


def test(qemu, out):
    source = out / "bridge.c"
    source.write_text(BRIDGE, encoding="ascii")
    so = out / "cores.so"
    core = PKG / "Library/MtkStpCoreLib"
    subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-I", str(PKG / "Include"),
                    "-o", str(so), str(source), str(core / "MtkConnPower.c"),
                    str(core / "MtkBtifCore.c")], check=True)
    sockname = out / "q"
    with (out / "qemu.log").open("wb") as log, subprocess.Popen(
        [str(qemu), "-M", "t70-test,conn-board=on", "-accel", "tcg",
         "-m", "256M", "-display", "none", "-nodefaults", "-S",
         "-qtest", f"unix:{sockname},server=on,wait=off"], stdout=log, stderr=log
    ) as vm:
        try:
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(5)
                for _ in range(100):
                    try:
                        sock.connect(str(sockname))
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if vm.poll() is not None:
                            raise AssertionError((vm.returncode, out / "qemu.log"))
                        time.sleep(0.05)
                else:
                    raise AssertionError("could not connect to qtest")
                with sock.makefile("rb") as wire:
                    def request(cmd):
                        sock.sendall((cmd + "\n").encode())
                        while True:
                            line = wire.readline().decode().split()
                            assert line, cmd
                            if line[0] != "IRQ":
                                assert line[0] == "OK", (cmd, line)
                                return line[1:]

                    def read(h, w=4):
                        return int(request(f"read{'b' if w == 1 else 'l'} {h:#x}")[0], 0)

                    def write(h, v, w=4):
                        request(f"write{'b' if w == 1 else 'l'} {h:#x} {v:#x}")

                    def pending(n):
                        return bool(read(0x0C000200 + 4 * (n >> 5)) & (1 << (n & 31)))

                    faults = []
                    fun = C.CFUNCTYPE(C.c_int, C.c_uint64, C.c_uint, C.c_uint,
                                      C.POINTER(C.c_uint))

                    @fun
                    def call(addr, width, is_write, val):
                        try:
                            if is_write:
                                write(addr, val[0], width)
                            else:
                                val[0] = read(addr, width)
                        except Exception as exc:
                            faults.append(exc)
                            return 1
                        return 0

                    cores = C.CDLL(str(so))
                    cores.begin.argtypes = [fun]
                    assert read(STIM) == 0x5437434E
                    assert read(SPM + 0x304) == 0x12
                    assert read(LSR) == read(0x180B1010) == 0xFFFFFFFF
                    write(WP_MASK, 1)
                    write(STIM + 4, 1)
                    assert not pending(441)
                    write(SPM + 0x16C, 2)
                    assert not read(SPM + 0x16C) & 2
                    status = cores.begin(call)
                    assert status == 0, (status, faults)
                    assert read(SPM + 0x304) & 0x1F == 0xD
                    assert read(SPM + 0x16C) & 2 and read(SPM + 0x170) & 2
                    assert read(0x180B1010) == 0
                    write(0x10007018, 0)
                    assert read(0x10007018) & 0x1000  # invalid reset key
                    write(0x10007018, 0x88000000)
                    assert read(0x180B1010) == 0x100C0000

                    write(WP_MASK, 1)
                    assert pending(441)
                    write(STIM + 4, 2)
                    assert read(WP_STATUS) == 3
                    write(WP_STATUS, 1)
                    assert read(WP_STATUS) == 2 and not pending(441)
                    write(WP_STATUS, 2)
                    write(STIM + 12, 3)
                    assert pending(442) and not pending(439)
                    write(0x10001F00, 0)
                    assert pending(439)
                    write(STIM + 12, 0)
                    assert not pending(439) and not pending(442)

                    # Original GPIO controller fixture uses SET/CLR and feeds DIN from DOUT.
                    write(0x10005004, 1 << 18)
                    write(0x10005104, 1 << 18)
                    assert read(0x10005200) & (1 << 18)
                    write(0x10005108, 1 << 18)
                    assert not read(0x10005200) & (1 << 18)

                    assert read(LSR) == 0xFFFFFFFF
                    write(0x10001084, 1 << 31)
                    assert read(LSR) == 0x60
                    write(0x1100C004, 3, 1)  # bad-width IER write must not reach backing storage
                    assert read(0x1100C004, 1) == 0xFF and read(0x1100C004) == 0
                    assert cores.begin_btif() == 0, faults
                    write(STIM + 8, 0xA5)
                    assert pending(222)
                    assert cores.transfer() == 0, faults
                    assert read(STIM + 0x20) == 7 and not pending(222)
                    for base, kick, n in ((TX, 16, 216), (RX, 20, 217)):
                        write(base + 4, 1)
                        write(STIM + kick, 1)
                        assert read(base) == 1 and pending(n)
                        write(base, 1)
                        assert pending(n)  # write one preserves
                        write(base, 0)
                        assert not pending(n)
                    assert cores.end_btif() == 0, faults
                    write(0x10001080, 1 << 31)
                    assert read(LSR) == 0xFFFFFFFF
                    assert cores.end() == 0, faults
                    assert read(SPM + 0x304) & 0x1F == 0x12
                    assert read(0x180B1010) == 0xFFFFFFFF
                    print("PASS: production CONN power and BTIF cores; GPIO and six GIC IRQs")
        finally:
            vm.terminate()
            vm.wait(timeout=8)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--qemu", required=True, type=Path)
    args = p.parse_args()
    # Short basename for sockaddr_un on macOS/Linux, logs kept on failure.
    out = Path(tempfile.mkdtemp(prefix="t70-radio-qtest-"))
    print(out, flush=True)
    test(args.qemu.resolve(), out)


if __name__ == "__main__":
    main()
