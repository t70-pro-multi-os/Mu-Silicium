#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkButtons record (REG_BINARY MtkButtonsDiag).

The driver keeps one versioned record under the KPD0 device's Device
Parameters key (Windows/MtkButtons/ButtonsDiag.h has the layout). Either give
the value's bytes as hex, or read an offline SYSTEM hive:

    decode-buttons-diag.py 4d424447...         hex on the command line
    decode-buttons-diag.py dump.txt            a file: hex, "reg query"
                                               output, a .reg export
                                               (hex:..), or PowerShell's
                                               decimal byte list
    decode-buttons-diag.py --hive SYSTEM       every ControlSet, every
                                               ACPI\\HANA6790 instance
                                               (needs regipy)

On the device:
    reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\HANA6790\\0\\Device Parameters" /v MtkButtonsDiag > buttons.txt

--json prints the decoded fields as JSON instead of the report.
"""
import argparse
import json
import re
import struct
import sys

MAGIC = 0x4744424D
SIZE = 0x2B0
NO_TIME = 0xFFFFFFFF
EVENTS = 16
HID = "HANA6790"
VALUE = "MtkButtonsDiag"

REASONS = {1: "Prepare", 2: "PrepareFailed", 3: "D0Entry", 4: "Event", 5: "Heartbeat",
           6: "D0Exit", 7: "Release", 8: "Target", 9: "DeviceAdd"}
FLAGS = ["prepared", "in D0", "KPD interrupt assigned", "injection target open",
         "PMIC key lease held", "PMIC events trusted", "PMIC acknowledgement pending",
         "reserved", "inbox resynchronization pending",
         "PMIC power-key reads failing", "KPD sample invalid",
         "power key from the PMIC interrupt (not polled)",
         "display off", "200 ms power-key fallback or delivery retry"]
STAGES = ["DeviceAdd", "Resources", "Mapped", "Interrupt", "Prepared", "D0Entry",
          "KpdProgrammed", "Polling", "KpdSample", "PmicSample", "TargetOpen", "Write",
          "KeyEvent", "PmicQuery", "PmicLease"]
BUTTONS = {0: "power", 1: "windows", 2: "volume up", 3: "volume down", 4: "rotation lock",
           0xFF: "-"}
KEYS = ["power", "volume up", "volume down"]
EVENT_KINDS = {1: "key", 2: "write", 3: "dropped", 4: "reserved", 5: "power tap",
               6: "target", 7: "reserved", 8: "reserved", 9: "PMIC"}
TARGET = {1: "opened", 2: "open failed", 3: "closed after failed write", 4: "query remove",
          5: "removed", 6: "remove cancelled", 7: "no interface", 8: "several interfaces"}
PMIC_OP = {1: "query", 2: "lease", 3: "snapshot", 4: "acknowledge", 5: "TOPSTATUS read",
           6: "lease release", 7: "power key path"}
PMIC_MODE = {0: "not decided", 1: "TOPSTATUS reads", 2: "captured key events"}
SOURCE = {0: "none", 1: "TOPSTATUS", 2: "snapshot"}
MALI = ["Ok", "Invalid", "Unsupported", "Busy", "Timeout", "Fault", "Offline"]
STATUS = {0: "SUCCESS", 0x103: "PENDING", 0xC000000D: "INVALID_PARAMETER",
          0xC00000A3: "DEVICE_NOT_READY", 0xC0000184: "INVALID_DEVICE_STATE",
          0xC000009C: "DEVICE_DATA_ERROR", 0xC00000B5: "IO_TIMEOUT", 0xC00000BB: "NOT_SUPPORTED",
          0xC000009A: "INSUFFICIENT_RESOURCES", 0xC000000E: "NO_SUCH_DEVICE",
          0xC0000010: "INVALID_DEVICE_REQUEST", 0xC0000034: "OBJECT_NAME_NOT_FOUND",
          0xC0000043: "SHARING_VIOLATION", 0xC0000022: "ACCESS_DENIED",
          0xC0000120: "CANCELLED", 0xC0000206: "INVALID_BUFFER_SIZE",
          0xC0000182: "DEVICE_CONFIGURATION_ERROR", 0xC0000225: "NOT_FOUND",
          0xC0000056: "DELETE_PENDING", 0xC00002B6: "DEVICE_REMOVED"}
KPD_DEBOUNCE = 1024


def mali(v):
    return MALI[v] if v < len(MALI) else str(v)


def st(v):
    return f"{v:#010x} {STATUS.get(v, '')}".rstrip()


def ms(v):
    return "-" if v == NO_TIME else f"{v} ms"


def decode(data):
    """Field dictionary of one record (raises ValueError if it is not one)."""
    if len(data) < 12:
        raise ValueError(f"{len(data)} bytes: too short for a record header")
    u32 = lambda o: struct.unpack_from("<I", data, o)[0]
    magic, version, size = u32(0), u32(4), u32(8)
    if magic != MAGIC:
        raise ValueError(f"magic {magic:#010x}, not MBDG")
    if version != 1 or size != SIZE or len(data) < SIZE:
        raise ValueError(f"version {version}, size {size:#x}, {len(data)} bytes: unknown layout")
    words = lambda o, names: {k: u32(o + 4 * i) for i, k in enumerate(names)}
    r = words(0, ["Magic", "Version", "Size", "Sequence", "Reason", "Flags", "MsSinceBoot",
                  "MsSinceD0", "StageMask", "FailStage", "FailStatus", "Prepares", "D0Entries",
                  "D0Exits", "Releases", "DiagWriteStatus", "ResourceCount", "MemoryStart",
                  "MemoryLength", "MemoryFlags", "InterruptVector", "InterruptFlags",
                  "TranslatedVector", "InterruptInfo"])

    def kpd(o):
        v = struct.unpack_from("<10H", data, o)
        return {"Mem": list(v[0:5]), "Debounce": v[5], "Sel": v[6], "Enable": v[7],
                "Valid": v[8]}

    def pmic(o):
        result, top, group, generation, source = struct.unpack_from("<IHHII", data, o)
        return {"Result": result, "TopStatus": top, "GroupStatus": group,
                "Generation": generation, "Source": source}

    for name, o in (("KpdFound", 0x60), ("KpdProgrammed", 0x74), ("KpdLastEvent", 0x88),
                    ("KpdLatest", 0x9C)):
        r[name] = kpd(o)
    for name, o in (("PmicFirst", 0xB0), ("PmicLastEvent", 0xC0), ("PmicLatest", 0xD0)):
        r[name] = pmic(o)
    r.update(words(0xE0, ["IsrCalls", "DpcCalls", "TimerTicks", "WorkRuns", "KpdSamples",
                          "KpdInvalid", "KeyDrains", "KeyDrainStatus", "PmicReads",
                          "PmicFailures", "PmicLastFailure", "PmicMode", "SnapshotAcks",
                          "SnapshotAckBusy", "SnapshotAckFailures", "LeaseAcquires",
                          "LeaseReleaseResult", "PowerTaps"]))
    r["Keys"] = []
    for i in range(3):
        v = struct.unpack_from("<4I", data, 0x128 + 16 * i)
        r["Keys"].append(dict(zip(["Presses", "Releases", "Delivered", "WriteFailures"], v)))
    r.update(words(0x158, ["InterfaceQueries", "InterfaceLastStatus", "InterfaceCount",
                           "TargetOpens", "TargetOpenLastStatus", "TargetCloses",
                           "TargetRemovals", "Writes", "WriteFailures", "LastWriteStatus",
                           "LastWrite", "QueueOverflows", "StaleDropped", "Resyncs",
                           "Reserved2", "SuppressedAtBaseline", "D0ExitDelivered",
                           "D0ExitUndelivered", "State", "State2", "EventCount"]))
    count = r["EventCount"]
    kept = min(count, EVENTS)
    r["Events"] = []
    for n in range(count - kept, count):
        o = 0x1B0 + 16 * (n % EVENTS)
        t, kind, button, pressed, detail, status, mem1, top = struct.unpack_from(
            "<IBBBBIHH", data, o)
        r["Events"].append({"Index": n, "Ms": t, "Kind": kind, "Button": button,
                            "Pressed": pressed, "Detail": detail, "Status": status,
                            "Mem1": mem1, "TopStatus": top})
    return r


def volume_down(mem):
    """Matrix status bits are 0 while a key is pressed (stock mtk_kpd)."""
    keys = []
    if not mem[0] & 1:
        keys.append("volume up")
    if not mem[0] & 2:
        keys.append("volume down")
    return keys


def kpd_line(k):
    if not k["Valid"]:
        return "not read"
    mem = " ".join(f"{m:04x}" for m in k["Mem"])
    if not any(k["Mem"]):
        keys = "all status words 0 (block not clocked?)"
    else:
        keys = ", ".join(volume_down(k["Mem"])) or "no key down"
    notes = []
    if not k["Enable"] & 1:
        notes.append("KP_EN clear")
    if k["Debounce"] & 0x3FFF != KPD_DEBOUNCE:
        notes.append(f"debounce {k['Debounce'] & 0x3FFF} (stock {KPD_DEBOUNCE})")
    return (f"MEM1-5 {mem}  DEBOUNCE {k['Debounce']:#06x} SEL {k['Sel']:#06x} "
            f"EN {k['Enable']:#06x}: {keys}" + (f"; {'; '.join(notes)}" if notes else ""))


def pmic_line(p):
    source = SOURCE.get(p["Source"] & 0xFF, str(p["Source"] & 0xFF))
    if p["Source"] & 0x100:
        source += ", trusted"
    if p["Source"] & 0xFF == 0:
        return f"no value (result {mali(p['Result'])})"
    power = "down" if not p["TopStatus"] & 2 else "up"
    text = f"{source}: TOPSTATUS {p['TopStatus']:#06x} (power {power})"
    if p["Source"] & 0xFF == 2:
        events = [n for b, n in ((1, "press"), (4, "release")) if p["GroupStatus"] & b]
        other = p["GroupStatus"] & ~5
        text += (f", PSC status {p['GroupStatus']:#06x} ({', '.join(events) or 'no key event'}"
                 + (f"; other causes {other:#x}" if other else "") + f"), generation {p['Generation']}")
    return text


def event_line(e):
    kind = EVENT_KINDS.get(e["Kind"], f"kind {e['Kind']}")
    b = BUTTONS.get(e["Button"], str(e["Button"]))
    d, s = e["Detail"], e["Status"]
    if e["Kind"] == 1:
        text = f"{b} {'pressed' if e['Pressed'] else 'released'}" + (" (ignored)" if d & 1 else "")
    elif e["Kind"] == 2:
        text = (f"write {e['Button']} ({b} {'press' if e['Pressed'] else 'release'})"
                + (" resync" if d & 1 else "") + (" at D0 exit" if d & 2 else "") + f": {st(s)}")
    elif e["Kind"] == 3:
        text = f"{d} queued writes dropped (too old)"
    elif e["Kind"] == 5:
        text = f"power tap captured between samples (PSC {d:#x})"
    elif e["Kind"] == 6:
        text = f"target {TARGET.get(d, d)}: {st(s)}"
    elif e["Kind"] == 9 and d == 7:
        text = "power key path: " + ("PMIC interrupt" if s else "polled")
    elif e["Kind"] == 9:
        text = f"PMIC {PMIC_OP.get(d, d)}: {mali(s)}"
    else:
        text = f"detail {d:#x} status {s:#x}"
    return f"  #{e['Index']:<4} {e['Ms']:>10} ms  {kind:<13} {text}  [MEM1 {e['Mem1']:04x} TOP {e['TopStatus']:04x}]"


def hints(r):
    """Plain findings for the usual ways the keys fail."""
    out = []
    if not r["Prepares"]:
        out.append("PrepareHardware never ran: the device was added but not started "
                   "(resources or ACPI _STA).")
    if r["FailStatus"] and r["FailStage"] in (1, 2, 3) and not r["Flags"] & 1:
        stage = STAGES[r["FailStage"]] if r["FailStage"] < len(STAGES) else r["FailStage"]
        out.append(f"PrepareHardware failed at {stage}: {st(r['FailStatus'])}.")
    if r["Flags"] & 2:
        if r["KpdProgrammed"]["Valid"] and not r["KpdProgrammed"]["Enable"] & 1:
            out.append("KP_EN reads 0 right after it was written: KPD clock or reset not released.")
        if r["Flags"] & 0x400:
            out.append("Matrix status reads all zero: volume keys cannot be read.")
        if not r["TargetOpens"]:
            if r["InterfaceCount"] > 1:
                out.append("Several inbox button interfaces: none was opened.")
            else:
                out.append("Inbox button interface never opened: no BTN0 (msgpiowin32) "
                           f"interface (last query {st(r['InterfaceLastStatus'])}, open "
                           f"{st(r['TargetOpenLastStatus'])}).")
        if r["Flags"] & 0x200:
            out.append("PMIC power-key reads are failing: power key cannot be read.")
        if r["PmicMode"] & 0xFF == 2 and not r["Flags"] & 0x800:
            out.append("Power key is polled: "
                       + ("the firmware refuses the key acknowledgement."
                          if r["Flags"] & 0x40 else
                          "no PMIC interrupt driver holds the key interface, or no lease."))
        if not r["Flags"] & 4:
            out.append("No KPD interrupt resource: the volume keys are polled.")
    if r["WriteFailures"]:
        out.append(f"{r['WriteFailures']} inbox writes failed (last {st(r['LastWriteStatus'])}).")
    if r["DiagWriteStatus"]:
        out.append(f"Previous registry write failed: {st(r['DiagWriteStatus'])}.")
    return out


def report(r, out):
    p = lambda *a: print(*a, file=out)
    flags = [n for i, n in enumerate(FLAGS) if r["Flags"] >> i & 1]
    p(f"record {r['Sequence']}, reason {REASONS.get(r['Reason'], r['Reason'])}, "
      f"{ms(r['MsSinceBoot'])} since boot, {ms(r['MsSinceD0'])} since D0Entry")
    p("flags:", ", ".join(flags) or "none")
    reached = [n for i, n in enumerate(STAGES) if r["StageMask"] >> i & 1]
    p("stages reached:", ", ".join(reached) or "none")
    if r["FailStatus"]:
        stage = STAGES[r["FailStage"]] if r["FailStage"] < len(STAGES) else r["FailStage"]
        p(f"last failure: {stage}: {st(r['FailStatus'])}")
    p(f"callbacks: PrepareHardware {r['Prepares']}, D0Entry {r['D0Entries']}, "
      f"D0Exit {r['D0Exits']}, ReleaseHardware {r['Releases']}; previous record write "
      f"{st(r['DiagWriteStatus'])}")
    p()
    info = r["InterruptInfo"]
    p(f"resources: {r['ResourceCount']} raw; memory {r['MemoryStart']:#x}+{r['MemoryLength']:#x} "
      f"flags {r['MemoryFlags']:#x}; interrupt GSIV {r['InterruptVector']} flags "
      f"{r['InterruptFlags'] & 0xFFFF:#x} share {r['InterruptFlags'] >> 16}, translated "
      f"{r['TranslatedVector']:#x}")
    if info != NO_TIME:
        p(f"WDF interrupt at D0Entry: {'latched' if info & 0xFF else 'level'}, polarity "
          f"{info >> 8 & 0xFF}, share {info >> 16 & 0xFF}, vector "
          f"{'matches' if info >> 24 & 1 else 'DIFFERS'}")
    p()
    p("KPD (10010000)")
    for name in ("KpdFound", "KpdProgrammed", "KpdLastEvent", "KpdLatest"):
        p(f"  {name[3:]:<11} {kpd_line(r[name])}")
    p(f"  samples {r['KpdSamples']}, invalid {r['KpdInvalid']}")
    p()
    mode = r["PmicMode"]
    p(f"PMIC power key: {PMIC_MODE.get(mode & 0xFF, mode & 0xFF)} (query {mali(mode >> 8 & 0xFF)}, "
      f"lease {mali(mode >> 16 & 0xFF)}); path now: "
      f"{'PMIC interrupt' if r['Flags'] & 0x800 else 'polled'}; calls of the PMIC interrupt "
      f"driver {r['KeyDrains']}" + (f" (last {st(r['KeyDrainStatus'])})" if r["KeyDrains"] else ""))
    for name in ("PmicFirst", "PmicLastEvent", "PmicLatest"):
        p(f"  {name[4:]:<11} {pmic_line(r[name])}")
    last = r["PmicLastFailure"]
    p(f"  reads {r['PmicReads']}, failures {r['PmicFailures']}"
      + (f" (last {PMIC_OP.get(last & 0xFFFF, last & 0xFFFF)}: {mali(last >> 16)})" if last else "")
      + f"; acknowledged {r['SnapshotAcks']}, busy {r['SnapshotAckBusy']}, failed "
      f"{r['SnapshotAckFailures']}; leases {r['LeaseAcquires']}, last release "
      f"{mali(r['LeaseReleaseResult'])}; captured taps {r['PowerTaps']}")
    p()
    p(f"KPD interrupt: ISR {r['IsrCalls']}, DPC {r['DpcCalls']}; timer {r['TimerTicks']}, "
      f"work passes {r['WorkRuns']}")
    p("keys:            presses  releases  delivered  write failures")
    for name, k in zip(KEYS, r["Keys"]):
        p(f"  {name:<14} {k['Presses']:>8} {k['Releases']:>9} {k['Delivered']:>10} "
          f"{k['WriteFailures']:>15}")
    p()
    lw = r["LastWrite"]
    p(f"inbox interface: queries {r['InterfaceQueries']} (last {st(r['InterfaceLastStatus'])}, "
      f"{r['InterfaceCount']} found); opens {r['TargetOpens']} (last "
      f"{st(r['TargetOpenLastStatus'])}), closes {r['TargetCloses']}, removals "
      f"{r['TargetRemovals']}")
    p(f"  writes {r['Writes']}, failed {r['WriteFailures']}, last {st(r['LastWriteStatus'])}"
      + (f" (index {lw & 0xFF} {BUTTONS.get(lw & 0xFF, '?')}, "
         f"{'press' if lw >> 8 & 1 else 'release'}{', resync' if lw >> 16 & 1 else ''}, "
         f"{lw >> 24} byte)" if r["Writes"] else ""))
    p(f"  queue overflows {r['QueueOverflows']}, dropped too old {r['StaleDropped']}, "
      f"resyncs {r['Resyncs']}, ignored at "
      f"start {r['SuppressedAtBaseline']}; at D0 exit delivered {r['D0ExitDelivered']}, "
      f"undelivered {r['D0ExitUndelivered']}")
    s, s2 = r["State"], r["State2"]
    vol = lambda v: "[" + (", ".join(n for b, n in ((2, "volume up"), (4, "volume down"))
                                     if v & b) or "none") + "]"
    p(f"state: held {vol(s)}, wanted {vol(s >> 8)}, down in Windows {vol(s >> 16)}; "
      f"power {'held' if s >> 24 & 1 else 'up'}; ignored until released {vol(s2)}"
      f"{' and power' if s2 >> 8 & 1 else ''}; queued writes {s2 >> 16 & 0xFF}; "
      f"resync {'pending' if s2 >> 24 & 1 else 'no'}")
    p()
    p(f"events ({r['EventCount']} logged, last {len(r['Events'])}):")
    for e in r["Events"]:
        p(event_line(e))
    found = hints(r)
    if found:
        p()
        p("findings:")
        for h in found:
            p("  -", h)


def parse_text(text):
    """Bytes from hex (plain, reg query, .reg hex:) or a decimal byte list."""
    tokens = text.split()
    if tokens and all(t.isdigit() and int(t) < 256 for t in tokens) and len(tokens) >= 32:
        return bytes(int(t) for t in tokens)
    # Only the value itself: "reg query" puts it on the REG_BINARY line, a
    # .reg export after "hex:" with backslash line continuations.
    if "REG_BINARY" in text:
        text = text.split("REG_BINARY", 1)[1].split("\n", 1)[0]
    elif "hex:" in text:
        text = re.sub(r"\\\r?\n", "", text.split("hex:", 1)[1]).split("\n", 1)[0]
    digits = re.sub(r"[^0-9A-Fa-f]", "", text.replace("0x", ""))
    if len(digits) % 2:
        raise ValueError("odd number of hex digits")
    return bytes.fromhex(digits)


def from_hive(path):
    """(label, bytes, other values) for each MtkButtonsDiag in an offline SYSTEM hive."""
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        sys.exit("--hive needs regipy (pip install regipy)")
    hive = RegistryHive(path)
    found = []
    for cs in hive.root.iter_subkeys():
        if not cs.name.lower().startswith("controlset"):
            continue
        base = f"\\{cs.name}\\Enum\\ACPI\\{HID}"
        try:
            device = hive.get_key(base)
        except Exception:
            continue
        for instance in device.iter_subkeys():
            try:
                key = hive.get_key(f"{base}\\{instance.name}\\Device Parameters")
            except Exception:
                continue
            values = {v.name: v.value for v in key.iter_values(trim_values=False)}
            raw = values.pop(VALUE, None)
            if raw is None:
                found.append((f"{base}\\{instance.name}", None, values))
                continue
            if isinstance(raw, str):
                raw = bytes.fromhex(raw)
            elif isinstance(raw, list):
                raw = bytes(raw)
            found.append((f"{base}\\{instance.name}", bytes(raw), values))
    return found


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", help="hex string, or a file holding it ('-' for stdin)")
    ap.add_argument("--hive", help="offline SYSTEM hive")
    ap.add_argument("--json", action="store_true", help="print decoded fields as JSON")
    a = ap.parse_args(argv)
    if bool(a.input) == bool(a.hive):
        ap.error("give either a hex input or --hive")
    if a.hive:
        records = from_hive(a.hive)
        if not records:
            sys.exit(f"no ACPI\\{HID} Device Parameters key in this hive")
    else:
        if a.input == "-":
            text = sys.stdin.read()
        elif re.fullmatch(r"[0-9A-Fa-f\s]+", a.input) and len(a.input) >= 64:
            text = a.input
        else:
            with open(a.input, "rb") as f:
                raw = f.read()
            # regedit exports and PowerShell redirection write UTF-16.
            utf16 = raw[:2] in (b"\xff\xfe", b"\xfe\xff")
            text = raw.decode("utf-16" if utf16 else "utf-8", errors="replace")
        try:
            records = [("input", parse_text(text), {})]
        except ValueError as e:
            sys.exit(f"not a record: {e}")
    decoded = []
    for label, data, others in records:
        entry = {"key": label,
                 "other_values": {k: v for k, v in others.items() if isinstance(v, int)}}
        if data is None:
            entry["error"] = f"no {VALUE} value"
        else:
            try:
                entry["record"] = decode(data)
            except ValueError as e:
                entry["error"] = str(e)
        decoded.append(entry)
    if a.json:
        json.dump(decoded if a.hive else decoded[0].get("record", decoded[0]), sys.stdout, indent=1)
        print()
        return 0 if all("record" in e for e in decoded) else 1
    for e in decoded:
        if a.hive:
            print(f"== {e['key']}")
            for k, v in sorted(e["other_values"].items()):
                print(f"   {k} = {v:#x}")
        if "record" in e:
            report(e["record"], sys.stdout)
        else:
            print("  ", e["error"])
    return 0 if all("record" in e for e in decoded) else 1


if __name__ == "__main__":
    sys.exit(main())
