#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the Windows input driver records HmDiag and MtkGpioDiag.

HimaxTouch writes REG_BINARY HmDiag and MtkGpio writes REG_BINARY MtkGpioDiag
under their service keys (HKLM\\SYSTEM\\CurrentControlSet\\Services\\<name>).
The layouts are the ones described at the top of Windows/HimaxTouch/Driver.c
and Windows/MtkGpio/Driver.c.

    decode-input-diag.py --hive SYSTEM    offline SYSTEM hive (needs regipy);
                                          the Select\\Current control set is used
    decode-input-diag.py dump.reg        a .reg export or `reg query` output
    decode-input-diag.py 0100000060...   a bare hex string ('-' reads stdin)

Text input may hold both values; the record kind is taken from its header.
"""
import argparse
import re
import struct
import sys

HM_FIELDS = ("Version Size Writes D0Entries D0Exits D0StepStatus D0Step LastEnterStatus "
             "InterruptEnables EnableDrainFrames D0SnapshotFrames IsrCalls FramesOk "
             "FramesEmpty FramesChecksum FramesUnsupported FramesInvalid BusFailures "
             "VhfReadyCallbacks ReportsSubmitted SubmitFailures LastSubmitStatus "
             "InterruptFaulted InterruptDisabled").split()
# Version 2 appends the pen counters and the raw bytes of the last pen block.
HM_PEN_FIELDS = ("PenTails PenTailsZero PenTailsChecksum PenPresent PenTipDown "
                 "PenIdFrames PenIdMatches PenIdMismatches PenReportsSubmitted "
                 "PenDropped PenLastBattery FramesWholeChecksum PenInRange").split()
# (version, size) of every HmDiag layout.
HM_LAYOUTS = {1: 96, 2: 160}
HM_STEP = {1: "resources missing", 2: "already active", 3: "firmware ready (HMXR)",
           4: "resume ready (HMRD)", 5: "enter failed", 0xFF: "done"}
HM_STATUS = ["HmOk", "HmInvalid", "HmChecksum", "HmEmpty", "HmUnsupported",
             "HmIoError", "HmTimeout", "HmStateError"]

GPIO_HEADER = ("Version Size Writes Ticks Starts LastStartStatus Flags ActiveQueries "
               "ActiveQueriesWithBits UntrackedEnables TimerStatus SlotCount").split()
GPIO_SLOT = ("Pin Mode Polarity Enables Disables Masks Unmasks Hits Clears Reconfigures "
             "LastEnableStatus HwBits").split()
GPIO_SAMPLER = "Samples DinTransitions DinHighSamples PendingSamples".split()
GPIO_FLAGS = [(0x01, "active"), (0x02, "suspended"), (0x04, "power transition"),
              (0x08, "timer armed"), (0x10, "sampled")]
HW_BITS = [(0x01, "STA"), (0x02, "masked"), (0x04, "level"), (0x08, "high"),
           (0x10, "DIN"), (0x20, "no pad"), (0x40, "domain"), (0x80, "valid"),
           (0x100, "raw"), (0x200, "debounce"), (0x400, "pull-up"),
           (0x800, "pull-down"), (0x1000, "IES"), (0x2000, "GPIO mode")]
MODE = {0: "level", 1: "edge"}
POLARITY = {0: "unknown", 1: "high/rising", 2: "low/falling", 3: "both",
            4: "both, trigger low", 5: "both, trigger high"}
PMIC_PIN = 188
# (version, size, slot size) of every MtkGpioDiag layout.
GPIO_LAYOUTS = {1: (432, 48), 2: (560, 64)}


def status(value):
    return f"{value:#010x}"


def bits(value, table):
    names = [n for m, n in table if value & m]
    unknown = value & ~sum(m for m, _ in table)
    if unknown:
        names.append(f"{unknown:#x}?")
    return ",".join(names) or "-"


def pen_block(tail):
    """Stock pen format 2: big-endian X, Y, pressure, tilt, flags, data."""
    x, y, w = struct.unpack_from(">HHH", tail)
    tx, ty = struct.unpack_from("bb", tail, 6)
    flags = tail[8]
    names = [n for m, n in ((1, "hover"), (2, "barrel"), (4, "barrel2"), (8, "id")) if flags & m]
    data = (f"id part {flags >> 4} bytes {tail[9]:02x} {tail[10]:02x}" if flags & 8
            else f"battery {tail[9]}")
    return (f"X={x} Y={y} pressure={w} tilt={tx},{ty} flags={flags:#04x} "
            f"({','.join(names) or 'tip down'}) {data}; "
            f"block sum {sum(tail) & 255:#04x}")


def decode_hm(data):
    if len(data) < 8:
        raise ValueError(f"HmDiag is {len(data)} bytes, shorter than its header")
    version, size = struct.unpack_from("<II", data)
    if HM_LAYOUTS.get(version) != size or len(data) < size:
        raise ValueError(f"HmDiag version {version} size {size} ({len(data)} bytes) "
                         "is not a known layout")
    f = dict(zip(HM_FIELDS, struct.unpack_from("<24I", data)))
    names = HM_FIELDS[2:]
    if version >= 2:
        f.update(zip(HM_PEN_FIELDS, struct.unpack_from("<13I", data, 0x60)))
        names = names + HM_PEN_FIELDS
    out = [f"HmDiag (HimaxTouch) v{version}"]
    for name in names:
        v = f[name]
        if name == "PenLastBattery":
            text = f"{v & 0xFF}" if v & 0x100 else "none"
        elif name == "D0Step":
            text = f"{v} {HM_STEP.get(v, '?')}"
        elif name == "LastEnterStatus":
            text = "not reached" if v == 0xFFFFFFFF else \
                f"{v} {HM_STATUS[v] if v < len(HM_STATUS) else '?'}"
        elif name.endswith("Status"):
            text = status(v)
        else:
            text = str(v)
        out.append(f"  {name:20s} {text}")
    if f["ReportsSubmitted"] and f["VhfReadyCallbacks"] <= 1 and f["FramesOk"] > 1:
        out.append("  note: frames keep arriving but HID class asked for only one report")
    if version >= 2:
        tail = data[0x94:0xA0]
        out.append(f"  {'LastTail':20s} " + (tail.hex(" ") + "\n    " + pen_block(tail)
                                              if any(tail) else "none"))
        if f["PenTailsChecksum"] and not f["PenTails"]:
            out.append("  note: every pen block failed the 68-byte sum")
    return out


def decode_gpio(data):
    if len(data) < 0x30:
        raise ValueError(f"MtkGpioDiag is {len(data)} bytes, shorter than its header")
    h = dict(zip(GPIO_HEADER, struct.unpack_from("<12I", data)))
    layout = GPIO_LAYOUTS.get(h["Version"])
    if not layout or h["Size"] != layout[0] or len(data) < layout[0]:
        raise ValueError(f"MtkGpioDiag version {h['Version']} size {h['Size']} "
                         f"({len(data)} bytes) is not a known layout")
    size, slot_size = layout
    out = [f"MtkGpioDiag (MtkGpio) v{h['Version']}"]
    for name in GPIO_HEADER[2:]:
        v = h[name]
        if name == "Flags":
            text = f"{v:#x} ({bits(v, GPIO_FLAGS)})"
        elif name.endswith("Status"):
            text = status(v)
        else:
            text = str(v)
        out.append(f"  {name:22s} {text}")
    names = GPIO_SLOT + (GPIO_SAMPLER if slot_size == 64 else [])
    for i in range(min(h["SlotCount"], (size - 0x30) // slot_size)):
        s = dict(zip(names, struct.unpack_from(f"<{len(names)}I", data, 0x30 + i * slot_size)))
        if s["Pin"] == 0xFFFFFFFF:
            continue
        pin = "PMIC EINT137 route" if s["Pin"] == PMIC_PIN else \
            f"GPIO{s['Pin']} (bank {s['Pin'] // 32} pin {s['Pin'] % 32})"
        out.append(f"  slot {i}: {pin}")
        out.append(f"    request  {MODE.get(s['Mode'], s['Mode'])}, "
                   f"{POLARITY.get(s['Polarity'], s['Polarity'])}; "
                   f"last enable {status(s['LastEnableStatus'])}")
        out.append("    counts   " + " ".join(f"{n}={s[n]}" for n in GPIO_SLOT[3:10]))
        out.append(f"    HwBits   {s['HwBits']:#06x} ({bits(s['HwBits'], HW_BITS)})")
        if slot_size == 64:
            line = (f"    sampler  {s['Samples']} samples, DIN high in {s['DinHighSamples']}, "
                    f"{s['DinTransitions']} DIN changes, STA set in {s['PendingSamples']}")
            out.append(line)
            if s["DinTransitions"] and not s["Hits"]:
                out.append("    note: the input changed but no interrupt was reported for it")
    return out


def decode(data, name=None):
    if len(data) >= 8:
        version, size = struct.unpack_from("<II", data)
        if name == "HmDiag" or (name is None and HM_LAYOUTS.get(version) == size):
            return decode_hm(data)
        if name == "MtkGpioDiag" or (name is None and size in (432, 560)):
            return decode_gpio(data)
    raise ValueError(f"{name or 'value'}: {len(data)} bytes, not an HmDiag or MtkGpioDiag record")


def from_text(text):
    found = []
    # .reg export: "Name"=hex:01,00,...,\ continued on the next lines.
    for m in re.finditer(r'"(\w+)"=hex:((?:\s*[0-9a-fA-F]{2}\s*,?\s*\\?)+)', text):
        found.append((m.group(1), bytes.fromhex(re.sub(r"[^0-9a-fA-F]", "", m.group(2)))))
    if found:
        return found
    # reg query output: Name    REG_BINARY    0100...
    for m in re.finditer(r"(\w+)\s+REG_BINARY\s+([0-9a-fA-F]+)", text):
        found.append((m.group(1), bytes.fromhex(m.group(2))))
    if found:
        return found
    raw = re.sub(r"0x|[\s,:-]", "", text)
    if raw and len(raw) % 2 == 0 and re.fullmatch(r"[0-9a-fA-F]+", raw):
        return [(None, bytes.fromhex(raw))]
    raise SystemExit("no REG_BINARY hex found in the input")


def value_bytes(value):
    if isinstance(value, (bytes, bytearray)):
        return bytes(value)
    if isinstance(value, str):
        return bytes.fromhex(value)
    raise ValueError(f"unexpected registry value type {type(value).__name__}")


def from_hive(path):
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        raise SystemExit("reading a hive needs regipy (pip install regipy)")
    hive = RegistryHive(path)
    current = None
    for v in hive.get_key("\\Select").iter_values(trim_values=False):
        if v.name == "Current":
            current = v.value
    if not isinstance(current, int):
        raise SystemExit("the hive has no Select\\Current value")
    found = []
    for service, name in (("HimaxTouch", "HmDiag"), ("MtkGpio", "MtkGpioDiag")):
        path = f"\\ControlSet{current:03d}\\Services\\{service}"
        try:
            key = hive.get_key(path)
        except Exception:
            print(f"{path}: no such key", file=sys.stderr)
            continue
        values = {v.name: v.value for v in key.iter_values(trim_values=False)}
        if name not in values:
            print(f"{path}: no {name} value", file=sys.stderr)
            continue
        found.append((name, value_bytes(values[name])))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("input", nargs="?", help="SYSTEM hive, text file with hex, hex string, or -")
    parser.add_argument("--hive", help="offline SYSTEM hive")
    args = parser.parse_args()
    if bool(args.input) == bool(args.hive):
        parser.error("give either an input or --hive")
    if args.hive:
        records = from_hive(args.hive)
    elif args.input == "-":
        records = from_text(sys.stdin.read())
    else:
        try:
            with open(args.input, "rb") as f:
                head = f.read(4)
        except OSError:
            head = None
        if head == b"regf":
            records = from_hive(args.input)
        elif head is not None:
            with open(args.input, encoding="utf-8", errors="replace") as f:
                text = f.read()
            if "\x00" in text:  # regedit writes .reg files as UTF-16
                with open(args.input, encoding="utf-16") as f:
                    text = f.read()
            records = from_text(text)
        else:
            records = from_text(args.input)
    records = [r for r in records if r[0] in (None, "HmDiag", "MtkGpioDiag")]
    if not records:
        raise SystemExit("no HmDiag or MtkGpioDiag value found")
    for name, data in records:
        try:
            print("\n".join(decode(data, name)))
        except ValueError as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
