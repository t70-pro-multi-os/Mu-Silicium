#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The SD host (t70-msdc.c) and the platform models (t70-platform-board.inc)
under the qtest accelerator, driven with the register sequences of the stock
drivers.

usage: test-platform-board.py <qemu-system-aarch64> [work folder]
"""
import json, os, runpy, socket, struct, subprocess, sys, tempfile, time
from pathlib import Path


class Board:
    def __init__(self, qemu, out, *args, ram="256M", machine="t70-test"):
        self.log = (out / "qemu.log").open("wb")
        q, m = out / "q", out / "m"
        for p in (q, m):
            p.unlink(missing_ok=True)
        self.vm = subprocess.Popen(
            [str(qemu), "-M", machine, "-accel", "qtest", "-m", ram, "-display", "none",
             "-nodefaults", "-d", "guest_errors", "-qtest-log", "/dev/null", "-qtest", f"unix:{q},server=on,wait=off",
             "-qmp", f"unix:{m},server=on,wait=off", *args], stdout=self.log, stderr=self.log)
        self.q, self.qr = self._connect(q)
        self.m, self.mr = self._connect(m)
        json.loads(self.mr.readline())
        self.qmp("qmp_capabilities")

    def _connect(self, path):
        for _ in range(200):
            sock = socket.socket(socket.AF_UNIX)
            try:
                sock.connect(str(path))
                sock.settimeout(60)
                return sock, sock.makefile("rb")
            except OSError:
                sock.close()
                if self.vm.poll() is not None:
                    raise AssertionError(("qemu ended", self.vm.returncode))
                time.sleep(0.05)
        raise AssertionError("no socket")

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.vm.kill()
        self.vm.wait()
        self.log.close()

    def request(self, cmd):
        self.q.sendall((cmd + "\n").encode())
        while True:
            line = self.qr.readline().decode().split()
            assert line, ("qemu gone", cmd)
            if line[0] != "IRQ":
                assert line[0] == "OK", (cmd, line)
                return line[1:]

    def qmp(self, name, **args):
        self.m.sendall(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        while True:
            reply = json.loads(self.mr.readline())
            if "event" not in reply:
                assert "return" in reply, (name, reply)
                return reply["return"]

    W = {1: "b", 2: "w", 4: "l", 8: "q"}

    def r(self, a, w=4):
        return int(self.request(f"read{self.W[w]} {a:#x}")[0], 0)

    def w(self, a, v, w=4):
        self.request(f"write{self.W[w]} {a:#x} {v:#x}")

    def mem(self, a, n):
        return bytes.fromhex(self.request(f"read {a:#x} {n}")[0][2:])

    def put(self, a, data):
        for i in range(0, len(data), 4096):
            part = data[i:i + 4096]
            self.request(f"write {a + i:#x} {len(part)} 0x{part.hex()}")

    def step(self, ns=None):
        """To the next timer, or by ns; 1 ms when no timer is pending."""
        try:
            return int(self.request("clock_step" + (f" {ns}" if ns else ""))[0])
        except AssertionError as err:
            if ns or "deadline" not in str(err):
                raise
            return self.step(1000000)

    def pending(self, n):
        return bool(self.r(0x0C000200 + 4 * (n >> 5)) >> (n & 31) & 1)


# ---- MSDC1 ----
B = 0x11240000
CFG, PS, INT, INTEN, FIFOCS, TX, RX = 0, 8, 0xC, 0x10, 0x14, 0x18, 0x1C
SDC_CFG, CMD, ARG, STS, RESP, BLK, ACMD = 0x30, 0x34, 0x38, 0x3C, 0x40, 0x50, 0x80
H4, SA, CA, CTRL, DCFG, DLEN, PB1, PB2 = 0x8C, 0x90, 0x94, 0x98, 0x9C, 0xA8, 0xB4, 0xB8
R1, R2, R3, R1B = 1 << 7, 2 << 7, 3 << 7, 7 << 7
SINGLE, MULTI, WR, STOP = 1 << 11, 2 << 11, 1 << 13, 1 << 14
AUTO12, AUTO23 = 1 << 28, 2 << 28
CMDRDY, CMDTMO, CRC, XFER, DATTMO, DATCRC = 1 << 8, 1 << 9, 1 << 10, 1 << 12, 1 << 14, 1 << 15
ACMDRDY, ACMDTMO, DMAQ, BDCS, GPDCS, PROT = 1 << 3, 1 << 4, 1 << 6, 1 << 17, 1 << 18, 1 << 19
HWO = 1


class Host:
    def __init__(self, b, base=0x48000000):
        self.b, self.base = b, base

    def r(self, o, w=4): return self.b.r(B + o, w)
    def w(self, o, v, w=4): self.b.w(B + o, v, w)

    def wait(self, mask, limit_ms=6000):
        """Steps from timer to timer until an event arrives, returns (events, ns)."""
        start = now = self.b.step(1)
        while not self.r(INT) & mask:
            if now - start > limit_ms * 1000000:
                return 0, now - start
            now = self.b.step()
        got = self.r(INT)
        self.w(INT, got)
        return got, now - start

    def clock(self, hz):
        div = 0 if hz * 2 >= 200000000 else -(-200000000 // (4 * hz))
        cfg = self.r(CFG) & ~(0x3FFF00 | 2)
        self.w(CFG, cfg | div << 8)
        assert not self.r(CFG) & 0x80, "CKSTB must drop after a change"
        self.b.step(20000)
        assert self.r(CFG) & 0x80
        self.w(CFG, self.r(CFG) | 2)

    def cmd(self, raw, arg=0, mask=CMDRDY | CMDTMO | CRC):
        self.w(ARG, arg)
        self.w(CMD, raw)
        assert self.r(STS) & 2
        return self.wait(mask)

    def ok(self, raw, arg=0):
        got, ns = self.cmd(raw, arg)
        assert got & CMDRDY and not got & (CMDTMO | CRC), (raw & 63, hex(got))
        self.ns = ns
        return self.r(RESP)

    def init(self, s18r=0):
        self.w(CFG, 1 | 4)
        assert self.r(CFG) & 4
        self.b.step(2000)
        assert not self.r(CFG) & 4
        self.w(FIFOCS, 1 << 31)
        assert self.r(FIFOCS) >> 31
        self.b.step(2000)
        assert not self.r(FIFOCS) >> 31
        self.w(INT, 0xFFFFFFFF)
        self.w(PB1, 0xFFFE4009)
        self.w(PB2, 2)
        self.w(SDC_CFG, 3 << 24)
        self.clock(400000)
        self.ok(0)
        assert self.ok(8 | R1, 0x1AA) == 0x1AA
        for _ in range(100):
            self.ok(55 | R1)
            ocr = self.ok(41 | R3, 0x40FF8000 | s18r << 24)
            if ocr >> 31:
                break
            self.b.step(1000000)
        assert ocr >> 31 and ocr >> 30 & 1, hex(ocr)
        return ocr

    def select(self, hz=50000000):
        self.ok(2 | R2)
        self.rca = self.ok(3 | R1) & 0xFFFF0000
        self.ok(9 | R2, self.rca)
        self.csd = [self.r(RESP + 4 * i) for i in range(4)]
        self.ok(7 | R1B, self.rca)
        self.ok(55 | R1, self.rca)
        self.ok(6 | R1, 2)
        self.w(SDC_CFG, 3 << 24 | 1 << 16)
        self.ok(16 | R1, 512)
        self.clock(hz)

    def state(self): return self.ok(13 | R1, self.rca) >> 9 & 15

    def chain(self, segments, bad=None):
        """GPD, empty GPD and BD list as msdc_dma_setup builds them."""
        def sum16(words):
            raw = struct.pack("<4I", *words)
            words[0] |= (0xFF - sum(raw) & 0xFF) << 8
        at, n = self.base, len(segments)
        bd0 = at + 56
        gpd = [HWO | 2 | ((at + 28) >> 32) << 24 | (bd0 >> 32) << 28, (at + 28) & 0xFFFFFFFF, bd0 & 0xFFFFFFFF, 0]
        sum16(gpd)
        raw = struct.pack("<7I", *gpd, 0, 0, 0) + bytes(28)
        for i, (pa, size) in enumerate(segments):
            nxt = bd0 + 16 * (i + 1) if i + 1 < n else 0
            bd = [(i + 1 == n) | (nxt >> 32) << 24 | (pa >> 32) << 28, nxt & 0xFFFFFFFF, pa & 0xFFFFFFFF, size]
            sum16(bd)
            if bad == i:
                bd[0] ^= 0x100
            raw += struct.pack("<4I", *bd)
        self.b.put(at, raw)
        if bad == "gpd":
            self.b.w(at, gpd[0] ^ 0x100)

    def start(self, basic=0):
        self.w(H4, self.base >> 32)
        self.w(SA, self.base & 0xFFFFFFFF)
        self.w(DCFG, 2)
        self.w(CTRL, 6 << 12 | 1 << 8 | 1)

    def stop(self):
        self.w(CTRL, self.r(CTRL) | 2)
        assert self.r(CTRL) & 2
        self.b.step(2000)
        assert not self.r(CTRL) & 2 and not self.r(DCFG) & 1

    def io(self, op, lba, segments, flags=0, bad=None):
        total = sum(n for _, n in segments)
        self.w(CFG, self.r(CFG) & ~8)
        self.w(BLK, total // 512)
        self.chain(segments, bad)
        wr = WR if op in (24, 25) else 0
        got, _ = self.cmd(op | R1 | (SINGLE if op in (17, 24) else MULTI) | wr | 512 << 16 | flags, lba)
        if not got & CMDRDY:
            return got, 0
        self.start()
        got, ns = self.wait(XFER | DATTMO | DATCRC | BDCS | GPDCS | PROT)
        return got, ns


def pattern(seed, n):
    return b"".join(struct.pack("<II", seed, i) for i in range(n // 8))


def run_msdc(qemu, out):
    card = out / "card.img"
    with card.open("wb") as f:
        f.truncate(64 << 30)
    args = ["-drive", f"if=none,id=sdmedium,file={card},format=raw,cache=unsafe",
            "-device", "sd-card,id=sd,drive=sdmedium,bus=sd-bus"]
    with Board(qemu, out, *args, ram="8G") as b:
        h = Host(b)
        path = b.qmp("qom-list", path="/machine/unattached")
        dev = next("/machine/unattached/" + p["name"] for p in path if p["type"] == "child<t70-msdc>")
        fault = lambda kind, count=1, ms=0: b.qmp("qom-set", path=dev, property="fault", value=kind | count << 8 | ms << 16)
        h.init()
        h.select()
        assert h.state() == 4
        c = h.csd
        c_size = (c[2] & 0x3F) << 16 | c[1] >> 16
        assert (c_size + 1) * 512 * 1024 == 64 << 30, (hex(c_size), [hex(x) for x in c])
        print("ok identification, 64 GiB CSD, 4 bit, 50 MHz")

        # descriptor DMA, three odd segments, buffers above 4 GiB, end of the card
        last = (64 << 21) - 8
        data = pattern(0x11223344, 8 * 512)
        seg = [(0x1C0000000, 1024), (0x4A001000, 512), (0x200000200, 2560)]
        at = 0
        for pa, n in seg:
            b.put(pa, data[at:at + n]); at += n
        b.w(B + INTEN, XFER)
        got, ns = h.io(25, last, seg, AUTO12)
        assert got & XFER and not got & (DATTMO | DATCRC), hex(got)
        assert 4096 * 8 / 4 / 50e6 * 1e9 * .9 < ns < 4096 * 8 / 4 / 50e6 * 1e9 * 2, ns
        assert not h.r(PS) >> 16 & 1, "DAT0 busy after a write"
        assert not b.r(h.base) & HWO, "GPD goes back to software"
        got, _ = h.wait(ACMDRDY | ACMDTMO)
        assert got & ACMDRDY and h.r(ACMD) >> 9 & 15 in (5, 6, 7), hex(h.r(ACMD))
        h.stop()
        b.step(1000000)
        assert h.r(PS) >> 16 & 15 == 15 and not h.r(STS) & 3
        assert h.state() == 4
        for pa, n in seg:
            b.put(pa, bytes(n))
        got, ns = h.io(18, last, seg, AUTO12)
        assert got & XFER, hex(got)
        assert b"".join(b.mem(pa, n) for pa, n in seg) == data
        got, _ = h.wait(ACMDRDY | ACMDTMO)
        assert got & ACMDRDY
        h.stop()
        assert h.state() == 4
        with card.open("rb") as f:
            f.seek(last * 512)
            assert f.read(4096) == data
        assert os.stat(card).st_blocks * 512 < 1 << 20, "sparse file"
        print("ok descriptor DMA write/read at the end of 64 GiB, buffers above 4 GiB, auto CMD12")

        # software CMD12 (stock) and auto CMD23
        got, _ = h.io(18, last, [(0x4A000000, 4096)])
        assert got & XFER and h.state() == 5, "card keeps sending"
        h.ok(12 | R1B | STOP)
        assert h.state() == 4
        h.stop()
        got, _ = h.io(18, last, [(0x4A000000, 4096)], AUTO23)
        assert got & XFER and h.state() == 4
        assert b.mem(0x4A000000, 4096) == data
        h.stop()
        h.ok(23 | R1, 8)
        got, _ = h.io(18, last, [(0x4A000000, 4096)])
        assert got & XFER and h.state() == 4
        h.stop()
        print("ok CMD12 by software, auto CMD23, CMD23 by software")

        # basic DMA with RESUME
        h.w(CFG, h.r(CFG) & ~8)
        h.w(BLK, 2)
        assert h.cmd(18 | R1 | MULTI | 512 << 16 | AUTO12, last)[0] & CMDRDY
        h.w(DCFG, 0)
        h.w(H4, 1)
        h.w(SA, 0x40000000)
        h.w(DLEN, 512)
        h.w(CTRL, 6 << 12 | 1)
        got, _ = h.wait(XFER | DMAQ)
        assert got & DMAQ and not got & XFER, hex(got)
        h.w(H4, 0)
        h.w(SA, 0x4A002000)
        h.w(CTRL, 6 << 12 | 1 << 10 | 4)
        got, _ = h.wait(XFER)
        assert got & XFER
        h.wait(ACMDRDY)
        assert b.mem(0x140000000, 512) + b.mem(0x4A002000, 512) == data[:1024]
        h.stop()
        print("ok basic DMA with RESUME")

        # checksums and bus errors
        for bad, bit in (("gpd", GPDCS), (0, BDCS), (1, BDCS)):
            got, _ = h.io(18, last, [(0x4A000000, 512), (0x4A000200, 512)], AUTO12, bad)
            assert got & bit and not got & XFER, (bad, hex(got))
            h.stop()
            h.w(CFG, h.r(CFG) | 4); b.step(2000)
            h.ok(12 | R1B | STOP)
            assert h.state() == 4
        got, _ = h.io(18, last, [(0x2F0000000, 512)], AUTO12)
        assert got & PROT, hex(got)
        h.w(CFG, h.r(CFG) | 4); b.step(2000)
        h.ok(12 | R1B | STOP)
        print("ok descriptor checksums, DMA outside memory")

        # single block, PIO read/write
        h.w(CFG, h.r(CFG) | 8)
        h.w(BLK, 1)
        assert h.cmd(24 | R1 | SINGLE | WR | 512 << 16, 5)[0] & CMDRDY
        words = struct.unpack("<128I", pattern(0x55, 512))
        i = 0
        while i < 128:
            room = (128 - (h.r(FIFOCS) >> 16 & 0xFF)) // 4
            assert room or b.step()
            for _ in range(min(room, 128 - i)):
                h.w(TX, words[i]); i += 1
        got, _ = h.wait(XFER | DATTMO | DATCRC)
        assert got == XFER, hex(got)
        b.step(1000000)
        assert h.cmd(17 | R1 | SINGLE | 512 << 16, 5)[0] & CMDRDY
        back = []
        for _ in range(1000):
            for _ in range((h.r(FIFOCS) & 0xFF) // 4):
                back.append(h.r(RX))
            if len(back) == 128:
                break
            if not (h.r(FIFOCS) & 0xFF):
                b.step()
        assert tuple(back) == words
        assert h.wait(XFER)[0] & XFER
        assert h.state() == 4
        print("ok PIO single block")

        # tuning blocks and switch function
        for op in (19, 21):
            h.w(BLK, 1)
            assert h.cmd(op | R1 | SINGLE | 64 << 16)[0] & CMDRDY
            for _ in range(100):
                if h.r(FIFOCS) & 0xFF == 64: break
                b.step()
            block = b"".join(struct.pack("<I", h.r(RX)) for _ in range(16))
            assert block.startswith(bytes.fromhex("ff0fff00ffccc3cc")), block.hex()
            h.wait(XFER)
        print("ok tuning CMD19/CMD21")

        # interrupt line is a level: status AND enable
        h.w(INTEN, 0)
        h.w(ARG, h.rca); h.w(CMD, 13 | R1)
        while not h.r(INT) & CMDRDY: b.step()
        assert not b.pending(167)
        h.w(INTEN, CMDRDY)
        assert b.pending(167)
        h.w(INT, CMDRDY)
        assert not b.pending(167)

        # address error: the card answers, sends nothing, DTOC ends it
        h.w(BLK, 1)
        got, _ = h.cmd(17 | R1 | SINGLE | 512 << 16, 0xFFFFFFF0)
        assert got & CMDRDY and h.r(RESP) >> 30, hex(h.r(RESP))
        got, ns = h.wait(DATTMO)
        assert got & DATTMO and abs(ns - (4 << 20) * 20) < 2000000, ns
        print("ok interrupt level, data timeout after DTOC", ns // 1000000, "ms")

        # R1b with and without BUSY_CHECK_SEL
        for sel in (0, 0x80):
            h.w(PB1, 0xFFFE4009 | sel)
            h.ok(32 | R1, 0); h.ok(33 | R1, (32 << 21) - 1)
            h.ok(38 | R1B, 1)
            busy = not h.r(PS) >> 16 & 1
            assert busy == (not sel), sel
            assert (h.ns > 100000000) == bool(sel), h.ns
            b.step(300000000)
            assert h.r(PS) >> 16 & 1 and h.state() == 4
        h.w(PB1, 0xFFFE4009)
        assert os.stat(card).st_blocks * 512 < 4 << 20, "erase keeps the file sparse"
        print("ok erase busy, BUSY_CHECK_SEL")

        # faults
        h.w(CFG, h.r(CFG) & ~8)
        fault(1)
        assert h.cmd(13 | R1, h.rca)[0] & CMDTMO
        assert h.state() == 4
        fault(2, ms=650)
        got, ns = h.cmd(13 | R1, h.rca)
        assert got & CMDRDY and 650000000 < ns < 660000000, ns
        fault(8)
        assert h.cmd(13 | R1, h.rca)[0] & CRC
        for op, count in ((18, 4), (17, 1), (25, 4), (24, 1)):
            fault(8)
            got, _ = h.io(op, 100, [(0x4A000000, 512 * count)], AUTO12 if count > 1 else 0)
            assert got & DATCRC and not got & XFER, hex(got)
            h.stop()
            if count > 1:
                h.ok(12 | R1B | STOP)
            b.step(1000000)
            assert h.state() == 4, op
        fault(16)
        got, ns = h.io(17, 100, [(0x4A000000, 512)])
        assert got == 0 and ns >= 6000000000, (got, ns)
        h.stop()
        assert h.state() == 4
        fault(64)
        got, ns = h.io(17, 100, [(0x4A000000, 512)])
        assert got & DATTMO, hex(got)
        h.stop(); assert h.state() == 4
        fault(32)
        got, _ = h.io(17, 100, [(0x4A000000, 512)])
        assert got & XFER
        h.w(CTRL, h.r(CTRL) | 2)
        b.step(100000000)
        assert h.r(CTRL) & 2
        h.w(CFG, h.r(CFG) | 4); b.step(2000)
        assert not h.r(CTRL) & 2 and h.state() == 4
        fault(4, 0)
        h.w(INTEN, CMDRDY)
        h.w(ARG, h.rca); h.w(CMD, 13 | R1)
        while not h.r(INT) & CMDRDY: b.step()
        h.w(INT, CMDRDY)
        assert b.pending(167)
        fault(0, 0)
        h.w(INT, CMDRDY)
        assert not b.pending(167)
        h.w(INTEN, 0)
        print("ok faults: silent, late, CRC, lost, no data, stuck stop, stuck interrupt")

        # reset in the middle of a transfer
        h.w(BLK, 128)
        h.chain([(0x4A000000, 65536)])
        assert h.cmd(18 | R1 | MULTI | 512 << 16 | AUTO12, 0)[0] & CMDRDY
        h.start()
        b.step(100000)
        assert h.r(DCFG) & 1 and h.r(STS) & 1 and h.r(FIFOCS) & 0xFF
        h.w(CFG, h.r(CFG) | 4)
        b.step(2000)
        assert not h.r(CFG) & 4 and not h.r(DCFG) & 1 and not h.r(FIFOCS) & 0xFF00FF and not h.r(STS) & 3
        h.ok(12 | R1B | STOP)
        assert h.state() == 4
        print("ok reset during DMA")

        # UHS-I: S18A, CMD11, clock gate; VMC stays at 3.3 V here, so the card dies
        assert h.init(1) >> 24 & 1
        assert h.ok(11 | R1 | 1 << 30) == 0x300
        assert not h.r(PS) >> 16 & 15
        h.w(CFG, h.r(CFG) & ~2)
        b.step(10000000)
        h.w(CFG, h.r(CFG) | 2)
        b.step(2000000)
        assert h.cmd(2 | R2)[0] & CMDTMO
        print("ok CMD11 without a 1.8 V rail ends in silence until a power cycle")


# ---- PMIC, pins, I2C, clocks and power ----
PWRAP, GPIO, EINT, KPD, INFRA, SPM = 0x10026000, 0x10005000, 0x1000B000, 0x10010000, 0x10001000, 0x10006000
I2C6, DMA6, I2C0, ADC, LVTS, CPU0, CPU1 = 0x1101A000, 0x10217480, 0x11E00000, 0x11001000, 0x1100B000, 0x0011BC10, 0x0011BD30
US, MS = 1000, 1000000


class Platform:
    def __init__(self, b):
        self.b = b

    def set(self, name, value):
        self.b.qmp("qom-set", path="/machine", property=name, value=value)

    # PMIC through PWRAP, as stock pwrap_read16 and pwrap_write16
    def fsm(self):
        sta = self.b.r(PWRAP + 0x8A8)
        assert sta >> 15 & 1
        return sta >> 1 & 7

    def wait(self, state, limit=200):
        for _ in range(limit):
            if self.fsm() == state:
                return
            self.b.step(5 * US)
        raise AssertionError(("PWRAP state", self.fsm(), state))

    def rd(self, reg):
        self.wait(0)
        self.b.w(PWRAP + 0x880, reg)
        self.wait(6)
        value = self.b.r(PWRAP + 0x894) & 0xFFFF
        self.b.w(PWRAP + 0x8A4, 1)
        return value

    def wr(self, reg, value):
        self.wait(0)
        self.b.w(PWRAP + 0x884, value)
        self.b.w(PWRAP + 0x880, 1 << 29 | reg)
        self.wait(0)

    def eint(self, n, reg):
        return self.b.r(EINT + reg + n // 32 * 4) >> n % 32 & 1

    def eint_w(self, n, reg):
        self.b.w(EINT + reg + n // 32 * 4, 1 << n % 32)

    def din(self, pin):
        return self.b.r(GPIO + 0x200 + pin // 32 * 0x10) >> pin % 32 & 1

    # I2C as stock mtk_i2c_do_transfer programs it
    def i2c(self, base, addr, tx=b"", rx=0, dma=None, start=1, limit_us=20000):
        b = self.b
        b.w(base + 0x38, 1)
        b.w(base + 0x0C, 0x1FF)
        b.w(base + 0x08, 0x1F)
        b.w(base + 0x94, addr << 1 | (0 if tx else 1))
        b.w(base + 0x14, len(tx) if tx else rx)
        b.w(base + 0x18, 2 if tx and rx else 1)
        b.w(base + 0x44, rx if tx else 0)
        b.w(base + 0x10, 0x28 | (0x12 if tx and rx else 0) | (0x304 if dma else 0))
        if dma:
            mem, buf = dma
            b.put(buf, tx)
            b.w(mem + 0x00, 0)
            b.w(mem + 0x18, 0 if tx else 1)
            b.w(mem + 0x1C, buf & 0xFFFFFFFF)
            b.w(mem + 0x54, buf >> 32)
            b.w(mem + 0x20, buf + 0x100 & 0xFFFFFFFF)
            b.w(mem + 0x58, buf + 0x100 >> 32)
            b.w(mem + 0x24, len(tx))
            b.w(mem + 0x28, rx)
            b.w(mem + 0x08, 1)
        else:
            for byte in tx:
                b.w(base, byte, 1)
        b.w(base + 0x24, start)
        assert not b.r(base + 0x0C), "a transfer takes time"
        spent = 0
        while not b.r(base + 0x0C) and spent < limit_us:
            b.step(10 * US)
            spent += 10
        status = b.r(base + 0x0C)
        b.w(base + 0x0C, status)
        if status != 1:
            return status, b"", spent
        data = b.mem(dma[1] + 0x100, rx) if dma else bytes(b.r(base, 1) for _ in range(rx))
        return status, data, spent

    def reg(self, addr, reg, n=1):
        status, data, _ = self.i2c(I2C6, addr, bytes([reg]), n)
        assert status == 1, (hex(addr), hex(reg), status)
        return data[0] if n == 1 else data

    def poke(self, addr, reg, value):
        assert self.i2c(I2C6, addr, bytes([reg, value]))[0] == 1


def run_board_thermal(qemu, out):
    """Exercise both board thermistors with and without a supplied curve."""
    tablet = runpy.run_path(str(Path(__file__).with_name("virtual-tablet.py")))
    stock = tablet["PROJECT"] / "analysis/stock-fdt/effective.dtb"
    # A synthetic curve distinct from the fallback exercises DT loading,
    # fractional degrees, saturation and both ends of the table.
    curve = b"".join(struct.pack(">iI", t * 1000, 1400 - 10 * t) for t in range(-40, 126))
    dt = out / "board.dtb"
    cases = [
        ("stock approximation", None, [(250, 900), (300, 796), (450, 523), (560, 372),
                                       (610, 317), (680, 253), (-400, 1499)]),
        ("table", curve, [(-400, 1499), (0, 1400), (585, 815), (610, 790), (1250, 150)]),
        ("truncated", curve[:-8], [(250, 900)]),
        ("bad last row", curve[:-4] + struct.pack(">I", 1800), [(250, 900)]),
    ]
    if stock.is_file():
        cases.append(("G3D1", stock, [(250, 900), (300, 796), (450, 523), (560, 372),
                                       (585, 344), (610, 317), (640, 288), (680, 253), (850, 147)]))
    for kind, data, samples in cases:
        args = []
        tolerance = 0 if kind in ("table", "G3D1") else 3
        if isinstance(data, Path):
            args = ["-dtb", str(data)]
        elif data is not None:
            dt.write_bytes(tablet["fdt_write"](["", {}, [["thermal-ntc1", {"temperature-lookup-table": data}, []]]], []))
            args = ["-dtb", str(dt)]
        with Board(qemu, out, *args, machine="t70-test,tablet=off,platform-board=on") as b:
            p = Platform(b)
            b.w(INFRA + 0x8C, 1 << 10)
            b.w(ADC + 0x94, 1 << 14)
            for dc, expected in samples:
                p.set("board-dc", dc)
                b.w(ADC + 0x0C, 3)
                b.w(ADC + 0x08, 3)
                b.step(120 * US)
                for channel in range(2):
                    raw = b.r(ADC + 0x14 + channel * 4)
                    mv = (raw & 0xFFF) * 1500 // 4096
                    assert raw >> 12 == 1 and abs(mv - expected) <= tolerance, (
                        kind, dc, channel, raw, mv, expected)
                    if dc == -400:
                        assert raw == 0x1FFF, (kind, raw)
        print("ok board-dc to AUXADC:", kind)


def run_platform(qemu, out):
    args = ("-rtc", "base=2026-12-22T10:00:00,clock=vm")
    with Board(qemu, out, *args, machine="t70-test,tablet=off,platform-board=on") as b:
        p = Platform(b)
        b.step(1 * MS)

        # PWRAP and chip identity
        assert p.fsm() == 0
        b.w(PWRAP + 0x880, 0x0A)
        assert p.fsm() == 2
        b.step(30 * US)
        assert p.fsm() == 6 and b.r(PWRAP + 0x894) >> 8 == 0x66
        b.w(PWRAP + 0x8A4, 1)
        assert p.fsm() == 0 and p.rd(0x28) == 0xA
        print("ok PWRAP: request, data after the SPI time, valid clear; MT6366")

        # regulators: hand-off state, soft start, selector read-back, set/clear aliases
        assert p.rd(0x14A0) & 1 and p.rd(0x149E) & 0x7F == 0x24 and p.rd(0x1AFA) >> 15
        assert not p.rd(0x1CE6) >> 15 and not p.rd(0x1C16) >> 15
        p.wr(0x1E48, 0x200)
        b.w(PWRAP + 0x884, 1)
        b.w(PWRAP + 0x880, 1 << 29 | 0x1CD8)
        b.step(30 * US)
        assert not p.rd(0x1CE6) >> 15, "a rail needs its soft start"
        b.step(300 * US)
        assert p.rd(0x1CE6) >> 15
        p.wr(0x1CD8, 0)
        b.step(300 * US)
        assert not p.rd(0x1CE6) >> 15
        p.wr(0x14AA, 0x30)
        b.step(300 * US)
        assert p.rd(0x149E) & 0x7F == 0x30
        p.wr(0x1C5C, 5)
        p.wr(0x1C5E, 1)
        assert p.rd(0x1C5A) == 4
        p.wr(0x1492, 3)
        p.wr(0x1494, 2)
        assert p.rd(0x1490) == 1
        p.wr(0x1D1C, 1)
        b.step(300 * US)
        assert p.rd(0x1D2C) >> 15
        p.wr(0x1D1C, 0)
        p.wr(0x1D2A, 1)
        b.step(300 * US)
        assert p.rd(0x1D2C) >> 15
        p.wr(0x1D2A, 0)
        print("ok regulators: status and selector follow after the soft start, OP_EN set/clear, VCN33 from either request")

        # interrupt tree to EINT 137 and the GIC
        for reg in (0x400 + 16,):
            b.w(EINT + reg, 0xFFFFFFFF)
        p.eint_w(137, 0x180)   # level
        p.eint_w(137, 0x340)   # active high
        p.eint_w(137, 0x100)   # unmask
        p.wr(0x912, 0x5)       # PSC: power key press and release
        p.set("power-key", True)
        b.step(10 * MS)
        assert p.rd(0x28) & 2, "the key is debounced"
        b.step(30 * MS)
        assert not p.rd(0x28) & 2 and p.rd(0x91C) == 1 and p.rd(0x19E) == 4 and p.rd(0x91E) & 1
        assert p.eint(137, 0) and p.eint(137, 0xA00) and b.pending(276)
        p.wr(0x91C, 1)
        assert not p.rd(0x19E) and not p.eint(137, 0) and not b.pending(276)
        p.set("power-key", False)
        b.step(40 * MS)
        assert p.rd(0x28) & 2 and p.rd(0x91C) == 4 and b.pending(276)
        p.wr(0x91C, 4)
        p.wr(0x918, 1)         # mask the press
        p.set("power-key", True)
        b.step(40 * MS)
        assert p.rd(0x91C) == 1 and not p.rd(0x19E) and not b.pending(276)
        p.wr(0x91A, 1)
        assert p.rd(0x19E) == 4 and b.pending(276)
        p.wr(0x91C, 1)
        p.set("power-key", False)
        p.set("home-key", 1)
        b.step(40 * MS)
        assert not p.rd(0x28) & 8 and p.rd(0x91C) == 4, "home press is not enabled, power release is"
        p.set("home-key", 0)
        b.step(40 * MS)
        p.wr(0x91C, 0xFFFF)
        assert not b.pending(276)
        print("ok PMIC interrupts: enable, mask, status W1C, raw, top status, level on EINT 137 and GSIV 276; key debounce")

        # RTC
        def now():
            return [p.rd(0x592 + 2 * i) for i in range(7)]
        t = now()
        assert t[1:4] == [0, 10, 22] and t[5] == 12 and t[6] == 2026 - 1968 and p.rd(0x5B0) == 0xA357
        b.step(2000 * MS)
        assert now()[0] == t[0] + 2
        p.wr(0x594, 30)
        p.wr(0x596, 7)
        assert now()[1] == 0, "written time waits for WRTGR"
        p.wr(0x588, 0x0021)
        assert p.rd(0x588) == 1, "BBPU needs its key"
        b.w(PWRAP + 0x884, 1)
        b.w(PWRAP + 0x880, 1 << 29 | 0x5C2)
        b.step(30 * US)
        assert p.rd(0x588) & 0x40
        b.step(100 * US)
        assert not p.rd(0x588) & 0x40 and now()[1:3] == [30, 7]
        sec = now()[0]
        for i, v in enumerate([(sec + 3) % 60, 30, 7, 22, 0, 12, 58]):
            p.wr(0x5A0 + 2 * i, v)
        p.wr(0x590, 0x10)
        p.wr(0x58C, 5)
        p.wr(0x530, 1)
        p.wr(0x5C2, 1)
        b.step(2000 * MS)
        assert not p.rd(0x53A) and not b.pending(276)
        b.step(1500 * MS)
        assert p.rd(0x53A) == 1 and p.rd(0x19E) == 8 and b.pending(276)
        assert p.rd(0x58A) == 1 and p.rd(0x58A) == 0 and p.rd(0x58C) == 4
        p.wr(0x53A, 1)
        assert not b.pending(276)
        print("ok RTC: counts from -rtc base, WRTGR with busy, BBPU key, alarm once through SCK to EINT 137, status read-clear")

        # AUXADC, gauge latch, OTP
        p.wr(0x1108, 1 << 0 | 1 << 3 | 1 << 11)
        assert not p.rd(0x108E) >> 15
        b.step(350 * US)
        assert p.rd(0x108E) >> 15 and not p.rd(0x1088) >> 15
        b.step(1200 * US)
        vbat = (p.rd(0x1088) & 0x7FFF) * 5400 / 32768
        ntc = (p.rd(0x108E) & 0xFFF) * 1800 / 4096 * 2
        vbif = (p.rd(0x109E) & 0xFFF) * 1800 / 4096 * 2
        assert abs(vbat - 3900) < 2 and abs(ntc - 1041) < 8 and abs(vbif - 2800) < 2, (vbat, ntc, vbif)
        p.set("battery-mv", 3600)
        p.set("pmic-adc-fault", 0x101)
        p.wr(0x1108, 1)
        b.step(40 * MS)
        assert not p.rd(0x1088) >> 15, "fault: the conversion never ends"
        p.wr(0x1108, 1)
        b.step(1400 * US)
        assert abs((p.rd(0x1088) & 0x7FFF) * 5400 / 32768 - 3600) < 2
        p.wr(0xD0A, 1)
        assert not p.rd(0xD0A) >> 15
        b.step(150 * US)
        assert p.rd(0xD0A) == 0x8001 and p.rd(0xD8A) == (-300 * 1000 // 763 + 1) & 0xFFFF
        p.wr(0xD0A, 8)
        b.step(150 * US)
        assert p.rd(0xD0A) == 8
        p.wr(0x38A, 0x50 * 2)
        p.wr(0x39A, p.rd(0x39A) ^ 1)
        assert p.rd(0x3A4) & 1
        b.step(150 * US)
        assert not p.rd(0x3A4) & 1
        print("ok AUXADC with battery, NTC and VBIF values, conversion fault, gauge latch, OTP read")

        # GPIO
        assert p.din(142) and p.din(143) and p.din(130) and p.din(133) and not p.din(20)
        assert b.r(GPIO + 0x400) >> 8 & 0x77 == 0x11 and b.r(GPIO + 0x30) >> 8 & 1 and p.din(104), \
            "boot defaults of the stock tree: I2C0 pins on their function, GPIO 104 driven high"
        assert p.din(152) and b.r(0x11E200D0) >> 22 & 1 and b.r(0x11EA0080) & 1, "touch reset released, inputs enabled"
        b.w(GPIO + 0x004, 1 << 20)
        b.w(GPIO + 0x104, 1 << 20)
        assert p.din(20) and b.r(GPIO) >> 20 & 1
        b.w(GPIO + 0x108, 1 << 20)
        assert not p.din(20)
        b.w(GPIO + 0x008, 1 << 20)
        p.set("pad", 0x100 | 20)
        assert p.din(20)
        p.set("pad", 20)
        b.w(GPIO + 0x30C + 2 * 0x10, 9 << 16)
        assert b.r(GPIO + 0x320) >> 16 & 15 == 1
        b.w(GPIO + 0x308 + 2 * 0x10, 7 << 16)
        assert not b.r(GPIO + 0x320) >> 16 & 15
        print("ok GPIO: direction, output, input, mode with set, clear and field write; pads")

        # GPIO0 shares RT SMT bit 25 with GPIO1..7. MtkGpio verifies it
        # through the base address after writing +4, before enabling EINT0.
        smt, ies, pull = 0x11EA0140, 0x11EA0070, 0x11EA00C0
        assert not b.r(smt) and b.r(ies) == 0xFFFFFFFF and not b.r(pull)
        b.w(smt + 4, 1 << 14)  # unrelated GPIO8
        b.w(smt + 4, 1 << 25)
        b.w(smt + 4, 1 << 25)
        assert b.r(smt) == (1 << 25 | 1 << 14)
        b.w(smt + 8, 1 << 14)
        assert b.r(smt) == 1 << 25
        b.w(ies + 8, 1 << 20)
        assert b.r(ies) == 0xFFEFFFFF and b.r(smt) == 1 << 25
        b.w(ies + 4, 1 << 20)
        b.w(pull + 4, 1 << 20)
        assert b.r(ies) == 0xFFFFFFFF and b.r(pull) == 1 << 20
        b.w(pull + 8, 1 << 20)
        assert not b.r(pull)
        for reg in (0x11C30030, 0x11D10020, 0x11D40010, 0x11E200C0, 0x11E60050):
            before = b.r(reg)
            b.w(reg + 8, 1)
            assert b.r(reg) == before & ~1
            b.w(reg + 4, 1)
            assert b.r(reg) == before and b.r(smt) == 1 << 25
        print("ok IOCFG: shared cover SMT, pull and input enable via SET/CLR in all six banks")

        # EINT: edge with polarity flip, debounce, stuck and silent line
        b.w(EINT + 0x400, 0xFFFFFFFF)
        p.eint_w(0, 0x340)
        p.eint_w(0, 0x040)
        p.eint_w(0, 0x100)
        assert not p.eint(0, 0) and not b.pending(276)
        p.set("lid-closed", 1)
        assert p.eint(0, 0) and b.pending(276) and p.din(0)
        p.eint_w(0, 0x380)
        p.eint_w(0, 0x040)
        assert not p.eint(0, 0) and not b.pending(276)
        p.set("lid-closed", 0)
        assert p.eint(0, 0) and b.pending(276)
        p.eint_w(0, 0x040)
        p.eint_w(0, 0x380)
        assert not p.eint(0, 0)
        p.eint_w(0, 0x340)
        p.eint_w(0, 0x380)
        assert p.eint(0, 0), "a polarity change to the present level is an edge"
        p.eint_w(0, 0x040)
        b.w(EINT + 0x700, 0xFF)
        b.w(EINT + 0x600, 4 << 4 | 1)
        b.w(EINT + 0x600, 2)
        assert b.r(EINT + 0x500) == 0x41
        p.eint_w(0, 0x340)
        p.eint_w(0, 0x040)
        p.set("lid-closed", 1)
        b.step(5 * MS)
        p.set("lid-closed", 0)
        b.step(30 * MS)
        assert not p.eint(0, 0), "a bounce shorter than 20 ms is no event"
        p.set("lid-closed", 1)
        b.step(15 * MS)
        assert not p.eint(0, 0)
        b.step(10 * MS)
        assert p.eint(0, 0) and b.pending(276)
        p.eint_w(0, 0x0C0)
        assert not p.eint(0, 0) and p.eint(0, 0xA00) and not b.pending(276)
        p.eint_w(0, 0x040)
        p.eint_w(1, 0x240)
        p.eint_w(1, 0x100)
        assert p.eint(1, 0) and b.pending(276)
        p.eint_w(1, 0x280)
        p.set("eint-fault", 4)
        assert b.pending(276)
        p.set("eint-fault", 0)
        assert not b.pending(276)
        b.w(smt + 8, 1 << 25)
        assert not b.r(smt)
        print("ok EINT: edge, polarity, acknowledge, mask, soft, debounce, domain enable, stuck line")

        # keypad
        b.w(0x0C000C00 + 4 * (138 // 16), 2 << 138 % 16 * 2)
        p.set("volume-up", True)
        b.step(20 * MS)
        assert b.r(KPD + 4) == 0xFFFF and not b.pending(138)
        b.step(15 * MS)
        assert b.r(KPD + 4) == 0xFFFE and b.pending(138)
        b.w(0x0C000280 + 4 * (138 // 32), 1 << 138 % 32)
        p.set("volume-up", False)
        b.step(35 * MS)
        assert b.r(KPD + 4) == 0xFFFF and b.pending(138)
        print("ok keypad: KP_MEM after the debounce time, one interrupt per change")

        # I2C6: charger and Type-C controller
        status, data, spent = p.i2c(I2C6, 0x6A, b"\x14", 1)
        assert (status, data) == (1, b"\x64") and 50 <= spent <= 200 and b.r(I2C6 + 0x24) == 0
        b.w(I2C6 + 0x08, 0x1F)
        b.w(I2C6 + 0x94, 0x6A << 1)
        b.w(I2C6 + 0x14, 1)
        b.w(I2C6 + 0x18, 1)
        b.w(I2C6 + 0x10, 0x2A)
        b.w(I2C6, 0x00, 1)
        b.w(I2C6 + 0x24, 0xC001)
        b.step(200 * US)
        assert b.r(I2C6 + 0x0C) == 0x10 and b.r(I2C6 + 0x24) & 1 and b.pending(182)
        b.w(I2C6 + 0x0C, 0x10)
        assert not b.pending(182)
        b.w(I2C6 + 0x94, 0x6A << 1 | 1)
        b.w(I2C6 + 0x14, 2)
        b.w(I2C6 + 0x24, 0x4001)
        b.step(200 * US)
        assert b.r(I2C6 + 0x0C) == 1 and b.r(I2C6 + 0x24) == 0 and b.r(I2C6 + 0xF4) == 0x20
        assert [b.r(I2C6, 1), b.r(I2C6, 1)] == [0x48, 0x06]
        b.w(I2C6 + 0x0C, 1)
        assert p.i2c(I2C6, 0x23, b"\x00", 1)[0] == 3 and p.i2c(I2C0, 0x6A, b"\x14", 1)[0] == 3
        status, data, _ = p.i2c(I2C6, 0x6A, b"\x00", 0x15, dma=(DMA6, 0x48000000))
        assert status == 1 and data[:11] == bytes.fromhex("48061d1a20135e9d03447b") and data[0x14] == 0x64
        assert not b.r(DMA6 + 8) & 1
        b.w(DMA6 + 0x0C, 1)
        assert b.r(DMA6 + 0x0C) == 0
        b.w(DMA6 + 0x0C, 2)
        assert b.r(DMA6 + 0x0C) == 2
        b.w(DMA6 + 0x0C, 0)
        p.set("i2c-fault-at", 7 << 8 | 0x6A)
        p.set("i2c-fault", 0x108)
        assert p.i2c(I2C6, 0x4E, b"\x00", 2)[0] == 1, "the fault names another chip"
        assert p.i2c(I2C6, 0x6A, b"\x14", 1)[0] == 3 and p.i2c(I2C6, 0x6A, b"\x14", 1)[0] == 1
        p.set("i2c-fault", 0x101)
        assert p.i2c(I2C6, 0x6A, b"\x14", 1)[0] == 0 and b.r(I2C6 + 0x24) == 1
        b.w(I2C6 + 0x50, 1)
        assert b.r(I2C6 + 0x24) == 0
        p.set("i2c-fault", 50 << 16 | 0x102)
        status, _, spent = p.i2c(I2C6, 0x6A, b"\x14", 1, limit_us=80000)
        assert status == 1 and 49000 <= spent <= 51000, (status, spent)
        p.set("i2c-fault", 4)
        assert b.pending(182)
        p.set("i2c-fault", 0)
        p.set("i2c-fault-at", 0)
        assert not b.pending(182)
        print("ok I2C: combined and repeated-start transfers in time, FIFO and APDMA, NACK, faults (NACK, silent, late, stuck)")

        # charger SC89890H
        assert p.reg(0x6A, 0x0B) == 0 and p.reg(0x6A, 0x11) == 0
        p.eint_w(12, 0x040)
        p.set("vbus-mv", 5000)
        assert p.reg(0x6A, 0x11) == 0x80 | 24 and p.reg(0x6A, 0x0B) == 0
        b.step(700 * MS)
        assert p.reg(0x6A, 0x0B) == 0 and not p.eint(12, 0xA00)
        b.step(30 * MS)
        assert p.reg(0x6A, 0x0B) == 0x74 and p.eint(12, 0xA00), "power good, DCP, fast charge, INT pulse"
        assert p.din(12)
        p.poke(0x6A, 0x02, 0x9D)
        assert p.reg(0x6A, 0x02) == 0x9D
        b.step(9 * MS)
        assert p.reg(0x6A, 0x02) == 0x1D and p.reg(0x6A, 0x0E) == (3600 - 2304) // 20
        p.set("vbus-mv", 0)
        assert p.reg(0x6A, 0x0B) == 0
        p.poke(0x6A, 0x03, 0x3A)
        assert p.reg(0x6A, 0x0B) == 0xE0
        p.poke(0x6A, 0x03, 0x5A)
        assert p.reg(0x6A, 0x03) == 0x1A and p.reg(0x6A, 0x0B) == 0
        p.poke(0x6A, 0x06, 0x12)
        p.poke(0x6A, 0x14, 0x80)
        assert p.reg(0x6A, 0x06) == 0x5E
        print("ok SC89890H: identity, input detection in time with INT pulse, ADC, boost, watchdog bit, register reset")

        # Type-C port controller HUSB311
        assert p.reg(0x4E, 0x00, 4) == bytes.fromhex("992e1103")
        assert p.reg(0x4E, 0x1D) == 0x10 and p.reg(0x4E, 0x1E) == 0x08 and p.reg(0x4E, 0x97) == 2
        p.poke(0x4E, 0x10, 0xFF)
        p.poke(0x4E, 0x98, 0xFF)
        assert p.din(13)
        p.set("typec", 1)
        p.set("vbus-mv", 5000)
        assert p.reg(0x4E, 0x1D) == 0x11 and p.reg(0x4E, 0x1E) == 0x0C and p.reg(0x4E, 0x10) == 3
        assert p.reg(0x4E, 0x97) == 0 and p.reg(0x4E, 0x98) == 2 and not p.din(13)
        p.poke(0x4E, 0x10, 3)
        assert p.din(13), "the vendor event is masked until 0x99 enables it"
        p.poke(0x4E, 0x99, 2)
        assert not p.din(13)
        p.poke(0x4E, 0x98, 2)
        assert p.din(13)
        p.set("vbus-mv", 0)
        p.set("typec", 0)
        p.poke(0x4E, 0x10, 0xFF)
        p.poke(0x4E, 0x98, 0xFF)
        p.poke(0x4E, 0x1A, 0x4A)
        p.poke(0x4E, 0x23, 0x99)
        b.step(2 * MS)
        assert p.reg(0x4E, 0x1D) == 0x20
        p.set("typec", 0x12)
        assert p.reg(0x4E, 0x1D) == 0x08 and p.reg(0x4E, 0x10) & 1
        p.poke(0x4E, 0x50, 0x30)
        b.step(3 * MS)
        assert p.reg(0x4E, 0x10) & 0x10
        p.poke(0x4E, 0xA0, 1)
        b.step(2 * MS)
        assert p.reg(0x4E, 0x1A) == 0x0A and p.reg(0x4E, 0x1F) == 0x80
        p.set("typec", 0)
        print("ok HUSB311: identity, CC and power status with alert and INT, vendor VBUS event, DRP look-up, failed transmit, reset")

        # clock gates, bus protection, power domains
        b.w(INFRA + 0x80, 1 << 5)
        assert b.r(INFRA + 0x90) == 1 << 5
        b.w(INFRA + 0x84, 1 << 5)
        assert b.r(INFRA + 0x90) == 0
        b.w(INFRA + 0x2A0, 0x80)
        assert b.r(INFRA + 0x220) == 0x80 and b.r(INFRA + 0x228) == 0
        b.step(20 * US)
        assert b.r(INFRA + 0x228) == 0x80
        b.w(INFRA + 0x2A4, 0x80)
        b.step(20 * US)
        assert b.r(INFRA + 0x228) == 0 and b.r(INFRA + 0x220) == 0
        b.w(0x10000014, 0x07000000)
        b.w(0x10000018, 0x02000000)
        b.w(0x10000004, 0xFF)
        assert b.r(0x10000010) == 0x05000000 and b.r(0x10000004) == 0
        assert b.r(SPM) == 0x0B160001 and b.r(SPM + 0x16C) == 1 << 21 == b.r(SPM + 0x170)
        b.w(SPM + 0x308, 0x116)
        assert not b.r(SPM + 0x16C) >> 2 & 1
        b.step(120 * US)
        assert b.r(SPM + 0x16C) >> 2 & 1 and not b.r(SPM + 0x170) >> 2 & 1
        b.w(SPM + 0x308, 0x11E)
        b.step(120 * US)
        assert b.r(SPM + 0x170) >> 2 & 1 and b.r(SPM + 0x308) == 0x111E
        b.w(SPM + 0x308, 0x000D)
        assert b.r(SPM + 0x308) == 0x100D
        b.step(120 * US)
        assert b.r(SPM + 0x308) == 0x000D
        b.w(SPM + 0x304, 0x0C)
        b.step(120 * US)
        assert b.r(SPM + 0x16C) & 2 and b.r(SPM + 0x170) & 2
        p.set("spm-fault", 0x101)
        b.w(SPM + 0x30C, 0x0D)
        b.step(5 * MS)
        assert not b.r(SPM + 0x16C) >> 3 & 1, "fault: the domain never reports power"
        b.w(SPM + 0x30C, 0x0D)
        b.step(120 * US)
        assert b.r(SPM + 0x16C) >> 3 & 1
        print("ok clock gates, mux set/clear, bus protection ready after the bus idles, power domains with SRAM acknowledge and fault")

        # SoC ADC and thermal controllers
        b.w(ADC + 0x94, 1 << 14)
        b.w(ADC + 0x0C, 1)
        b.w(ADC + 0x08, 1)
        assert b.r(ADC + 0x10) == 1 and not b.r(ADC + 0x14) >> 12
        b.step(120 * US)
        raw = b.r(ADC + 0x14)
        assert raw >> 12 == 1 and b.r(ADC + 0x10) == 0, hex(raw)
        # Stock ntc1 at 30 C is 796 mV. A 390k pull-up gave only 303 mV
        # and made Windows throttle at a simulated room temperature.
        assert abs((raw & 0xFFF) * 1500 // 4096 - 796) <= 3, hex(raw)
        b.w(ADC + 0x0C, 1)
        assert not b.r(ADC + 0x14) >> 12
        b.w(INFRA + 0x80, 1 << 10)  # LVTS gate must not block AUXADC.
        b.w(ADC + 0x08, 1)
        b.step(120 * US)
        assert b.r(ADC + 0x14) & 0x1000
        b.w(ADC + 0x0C, 1)
        b.w(INFRA + 0x84, 1 << 10)
        b.w(INFRA + 0x88, 1 << 10)
        b.w(ADC + 0x08, 1)
        b.step(120 * US)
        assert b.r(ADC + 0x14) == 0, "no answer behind a closed clock gate"
        b.w(INFRA + 0x8C, 1 << 10)
        # All four banks must make progress by their own deadlines, even
        # if no timer callback runs between two reads of LVTS_CONFIG.
        for n in range(4):
            bank = LVTS + n * 0x100
            b.w(bank + 0xE4, 1)
            b.w(bank + 0x50, 0xC103FFFF)
        b.step(59 * US)
        for n in range(4):
            assert b.r(LVTS + n * 0x100 + 0x50) == 0xC103FFFF
        b.step(1 * US)
        for n in range(4):
            bank = LVTS + n * 0x100
            assert b.r(bank + 0x50) == 0xC003FFFF
            b.w(bank + 0x50, 0xC502FC00)
        b.step(60 * US)
        for n in range(4):
            assert b.r(LVTS + n * 0x100 + 0x4C) == 0x81 + n
        bank = LVTS + 0x100
        p.set("adc-fault", 0x101)
        b.w(bank + 0x50, 0xC103FFFF)
        b.step(300 * US)
        assert b.r(bank + 0x50) == 0xC103FFFF, "a silent device must still time out"
        p.set("adc-fault", 2 << 16 | 0x102)
        b.w(bank + 0x50, 0xC103FFFF)
        b.step(1 * MS)
        assert b.r(bank + 0x50) == 0xC103FFFF
        b.step(1 * MS)
        assert b.r(bank + 0x50) == 0xC003FFFF
        print("ok four LVTS deadlines, late and missing completions")
        b.w(bank + 0xE4, 1)
        b.w(bank + 0x50, 0xC1030000 | 0x0C << 8 | 0x7C)
        assert b.r(bank + 0x50) >> 24 & 1
        b.step(100 * US)
        assert not b.r(bank + 0x50) >> 24 & 1
        b.w(bank + 0x50, 0xC1020000 | 0x0C << 8)
        b.step(100 * US)
        assert b.r(bank + 0xB0) == 0x7C
        b.w(bank + 0x50, 0xC5020000 | 0xFC << 8)
        b.step(100 * US)
        assert b.r(bank + 0x4C) == 0x82
        assert b.r(bank + 0x94) == 0
        b.w(bank, 0x2)
        raw = b.r(bank + 0x94)
        temp = (-250460 * (raw & 0xFFFF) >> 14) + 60 * 500 + 250460
        assert raw >> 16 == 1 and abs(temp - 45000) < 20 and b.r(bank + 0x90) == 0, (hex(raw), temp)
        print("ok AUXADC 0x11001000 with gate, LVTS device access, identity and samples (45.0 C)")

        # CPU frequency mailbox
        assert b.r(CPU0) == 2000 and b.r(CPU1) == 2200 and b.r(CPU0 + 4 * 31) == 500
        b.w(CPU0, 1)
        b.w(CPU0 + 0x84, 1)
        assert b.r(CPU0) == 2000 and not b.r(CPU0 + 0x8C)
        b.step(1100 * US)
        assert b.r(CPU0 + 0x8C) == 3 and b.r(CPU1 + 0x8C) == 0
        b.w(CPU0 + 0x88, 5)
        assert b.r(CPU0 + 0x88) == 5
        print("ok CPU frequency mailbox: tables, enable acknowledged by the MCUPM")

        # DVFSRC: nothing before INIT, the secure lock, the kernel's vote, START
        DV = 0x10012000
        b.w(DV + 0xC, 3 << 4)
        b.step(1 * MS)
        assert not b.r(DV + 0xD44) and not b.r(SPM + 0x4AC), "the block does not run before VCOREFS INIT"
        p.set("vcorefs", 0)
        assert b.r(SPM + 0x4AC) == 0x10 and b.r(DV + 0x10) == 0x6000 and b.r(DV + 0xD48) == 1 and not b.r(DV + 0xD44)
        b.step(400 * US)
        assert b.r(DV + 0xD44) == 1 and not b.r(DV + 0xD48), "INIT locks the highest point"
        p.set("vcorefs", 1)
        b.step(400 * US)
        assert b.r(DV + 0xD44) == 1 << 17 and not b.r(DV + 0xD48), "VCORE level 3 alone: point (3, 0)"
        b.w(DV + 0xC, 3 << 4 | 4 << 12)
        assert b.r(DV + 0xD48) == 1 << 3
        b.step(400 * US)
        assert b.r(DV + 0xD44) == 1 << 3
        b.w(DV + 0xC, 0)
        b.step(400 * US)
        assert b.r(DV + 0xD44) == 1 << 20
        p.set("dvfsrc-fault", 0x101)
        b.w(DV + 0xC, 3 << 4)
        b.step(5 * MS)
        assert b.r(DV + 0xD44) == 1 << 20, "fault: the level does not follow"
        b.w(DV + 0xC, 2 << 4)
        b.step(400 * US)
        assert b.r(DV + 0xD44) == 1 << 18
        MFG = 0x13FBF000
        b.w(MFG + 4, 1)
        assert b.r(MFG) == 1
        b.w(MFG + 8, 1)
        assert b.r(MFG) == 0
        print("ok DVFSRC: INIT lock, votes, START, level after the supplies moved, fault; MFG gate set/clear")

        # the access list, then reset back to the hand-off state
        trace = out / "trace.txt"
        p.set("platform-trace", str(trace))
        b.r(0x10011000)
        b.r(SPM + 0x16C)
        p.set("platform-trace", str(trace))
        lines = trace.read_text().split("\n")
        assert "10011000 - 1 0 00000000 00000000 1" in lines and "1000616c M 1 0 00000000 00000000 2" in lines
        p.set("pmic-fault", 0x101)
        b.w(PWRAP + 0x880, 0x0A)
        b.step(50 * MS)
        assert p.fsm() == 2, "fault: PWRAP never answers"
        b.qmp("system_reset")
        b.step(1 * MS)
        assert p.rd(0x0A) >> 8 == 0x66 and b.r(SPM + 0x16C) == 1 << 21 and p.rd(0x1CE6) == 0
        p.eint_w(137, 0x180)
        p.eint_w(137, 0x340)
        assert not p.eint(137, 0xA00)
        p.set("pmic-fault", 4)
        assert p.eint(137, 0xA00)
        p.set("pmic-fault", 0)
        assert not p.eint(137, 0xA00)
        print("ok access trace, PWRAP faults, machine reset")

        # watchdog: keys, period, restart, reset with its cause
        WDT, boot = 0x10007000, b.r(GPIO)
        assert b.r(PWRAP) == 1, "INIT_DONE2 as the boot loader leaves it"
        b.w(WDT, 1)
        b.w(WDT + 4, 0x40 << 5)
        assert not b.r(WDT) and not b.r(WDT + 4), "writes without the keys are ignored"
        b.w(WDT + 4, 0x40 << 5 | 8)             # 64 units = 1 s
        b.w(WDT + 8, 0x1971)
        b.w(WDT, 0x22000001)
        assert b.r(WDT) == 1 and b.r(WDT + 4) == 0x800 and not b.r(WDT + 0xC)
        b.w(GPIO, 0)                            # a mark that a reset removes
        b.step(900 * MS)
        b.w(WDT + 8, 0x1971)
        b.step(900 * MS)
        assert not b.r(GPIO), "restarted in time"
        b.step(150 * MS)
        assert b.r(GPIO) == boot and b.r(WDT + 0xC) == 1 << 31 and not b.r(WDT), "the counter resets the machine"
        b.w(GPIO, 0)
        b.w(WDT + 4, 0x40 << 5 | 8)
        b.w(WDT, 0x22000049)                    # interrupt first, reset one period later
        b.step(1500 * MS)
        assert not b.r(GPIO)
        b.step(600 * MS)
        assert b.r(GPIO) == boot and b.r(WDT + 0xC) == 1 << 31
        b.w(GPIO, 0)
        b.w(WDT + 0x14, 0x1209)
        b.step(1 * MS)
        assert b.r(GPIO) == boot and b.r(WDT + 0xC) == 1 << 30
        print("ok watchdog: keys, period, restart, reset by the counter, in two steps and by SWRST, cause in STATUS")


def run_card_power(qemu, out):
    """The card behind the PMIC rails, in the order of the firmware's SD driver."""
    card = out / "card.img"
    with card.open("wb") as f:
        f.truncate(64 << 30)
    args = ["-drive", f"if=none,id=sdmedium,file={card},format=raw,cache=unsafe",
            "-device", "sd-card,id=sd,drive=sdmedium,bus=sd-bus"]
    with Board(qemu, out, *args, machine="t70-test,tablet=off,platform-board=on") as b:
        p, h = Platform(b), Host(b)
        b.step(60 * MS)
        assert p.din(7), "the card-detect switch closes with a card"
        assert not p.rd(0x1CE6) >> 15 and not h.r(PS) >> 16 & 15, "LK leaves the SD rails off"
        p.wr(0x1E48, 5 << 8)                    # VMCH 3.3 V
        p.wr(0x1D70, 0)                         # vmch_eint_low: off when card detect falls
        p.wr(0x1CD8, 1)
        p.wr(0x1D70, 1)
        p.wr(0x1E4C, 13 << 8)                   # VMC 3.3 V
        p.wr(0x1CC4, 1)
        b.step(300 * US)
        assert p.rd(0x1CE6) >> 15 and p.rd(0x1CD2) >> 15
        assert h.init(1) >> 24 & 1
        assert h.ok(11 | R1 | 1 << 30) == 0x300
        h.w(CFG, h.r(CFG) & ~2)
        p.wr(0x1E4C, 4 << 8)                    # VMC 1.8 V while the clock is gated
        b.step(10 * MS)
        h.w(CFG, h.r(CFG) | 2)
        b.step(2 * MS)
        assert h.r(PS) >> 16 & 15 == 15, "the card releases the lines at 1.8 V"
        h.select()
        assert h.state() == 4
        print("ok SD card on the PMIC rails: VMCH with card detect, VMC 3.3 V, CMD11, VMC 1.8 V")
        p.wr(0x1CD8, 0)
        b.step(300 * US)
        assert not p.rd(0x1CE6) >> 15 and not h.r(PS) >> 16 & 15
        p.wr(0x1E4C, 13 << 8)
        p.wr(0x1CD8, 1)
        b.step(300 * US)
        h.init()
        h.select()
        assert h.state() == 4
        p.wr(0x1D70, 5)                         # vmch_eint_high: the rail drops with the card in
        b.step(300 * US)
        assert not p.rd(0x1CE6) >> 15 and not h.r(PS) >> 16 & 15
        print("ok SD power cycle returns the card to 3.3 V; VMCH follows the card-detect polarity")


if __name__ == "__main__":
    for test in (run_msdc, run_card_power, run_board_thermal, run_platform):
        with tempfile.TemporaryDirectory(dir=sys.argv[2] if len(sys.argv) > 2 else None) as d:
            try:
                test(Path(sys.argv[1]), Path(d))
            except BaseException:
                print((Path(d) / "qemu.log").read_text()[-3000:])
                raise
    print("PASS")
