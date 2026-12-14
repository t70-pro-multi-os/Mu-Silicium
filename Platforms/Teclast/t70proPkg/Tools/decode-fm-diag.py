#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkFm diagnostic record.

MtkFm writes Attempt, Stage, Status, Detail (REG_DWORD) and Diag (REG_BINARY,
MTK_FM_DIAG of Windows/MtkFm/Diagnostics.h) into
Enum\\<bus>\\MT6789_FM\\<instance>\\Device Parameters\\MtkFm.

    decode-fm-diag.py SYSTEM            offline SYSTEM hive (needs regipy); every
                                        MT6789_FM instance of Select\\Current
    decode-fm-diag.py dump.reg          a .reg export (UTF-8 or UTF-16) or `reg query` output
    decode-fm-diag.py 464d4447...       the Diag value as hex ('-' reads stdin)
    --json                              the decoded fields as JSON
"""
import argparse
import json
import re
import struct
import sys

MAGIC = 0x47444D46
SIZE = 0x100
DEVICE = "MT6789_FM"
SERVICE = "MtkFm"
VALUES = ("Attempt", "Stage", "Status", "Detail")

STAGES = {0: "None", 1: "Clock", 2: "Rom", 3: "Patch", 4: "Coeff", 5: "Digital", 6: "Audio", 7: "Ready",
          8: "Tune", 9: "Search", 10: "Rds", 11: "PowerDown", 0x10: "Add", 0x11: "Target", 0x12: "Query",
          0x13: "Open", 0x14: "Close", 0x15: "Reset"}
STAGE_TEXT = {
    1: "CONN and A-die clocks on, receiver id", 2: "DSP ROM version", 3: "patch download",
    4: "coefficient download", 5: "digital init and clock check", 6: "I2S output on", 7: "ready",
    8: "tune", 9: "seek or scan", 10: "RDS on or off", 11: "power down", 0x10: "device add",
    0x11: "open the CONN target by file", 0x12: "wait for CONN READY with FM",
    0x13: "OPEN of the FM function", 0x14: "CLOSE of the session", 0x15: "session lost to a CONN reset"}
CORE = ["Ok", "Timeout", "LinkFailed", "Reset", "Protocol", "WrongChip", "NoClock", "NoFirmware",
        "BadFirmware", "Cancelled", "Invalid", "NotFound", "NotPowered", "Deadline"]
NTSTATUS = {
    0x00000000: "SUCCESS", 0xC0000001: "UNSUCCESSFUL", 0xC0000008: "INVALID_HANDLE",
    0xC000000D: "INVALID_PARAMETER", 0xC0000010: "INVALID_DEVICE_REQUEST", 0xC000000F: "NO_SUCH_FILE",
    0xC0000022: "ACCESS_DENIED", 0xC0000023: "BUFFER_TOO_SMALL", 0xC0000034: "OBJECT_NAME_NOT_FOUND",
    0xC0000043: "SHARING_VIOLATION", 0xC000009A: "INSUFFICIENT_RESOURCES", 0xC00000A3: "DEVICE_NOT_READY",
    0xC00000AE: "PIPE_BUSY", 0xC00000B5: "IO_TIMEOUT", 0xC0000120: "CANCELLED", 0xC0000184: "INVALID_DEVICE_STATE",
    0xC0000185: "IO_DEVICE_ERROR", 0xC0000186: "DEVICE_PROTOCOL_ERROR", 0xC00000E5: "INTERNAL_ERROR",
    0xC000020D: "CONNECTION_RESET", 0xC0000225: "NOT_FOUND", 0xC0000102: "FILE_CORRUPT_ERROR",
    0xC00002B6: "DEVICE_REMOVED", 0xC000003C: "DATA_OVERRUN", 0x80000011: "DEVICE_BUSY",
    0xC0000182: "DEVICE_CONFIGURATION_ERROR", 0xC000009D: "DEVICE_NOT_CONNECTED",
    0xC00002D3: "POWER_STATE_INVALID", 0xC000016E: "DEVICE_POWER_FAILURE", 0xC00000BB: "NOT_SUPPORTED"}
STATES = {0: "unknown", 1: "READY", 2: "RESETTING", 3: "FAILED"}
FUNCTIONS = {1: "FM", 2: "GPS", 6: "GPS L5"}
LOWER = {0xA00: "QUERY_INFO", 0xA01: "OPEN", 0xA02: "CLOSE", 0xA03: "WRITE", 0xA04: "READ", 0xA05: "WAIT_EVENT"}
OPCODES = {0x03: "RegRead", 0x04: "RegWrite", 0x07: "Enable", 0x09: "Tune", 0x0D: "RdsData", 0x0E: "RampDown",
           0x11: "Modify", 0x12: "Patch", 0x13: "Coeff", 0x17: "SoftMute", 0x18: "HostRead", 0x19: "HostWrite",
           0x20: "TopWrite", 0x21: "TopRead"}
FLAGS = [(0x1, "powered"), (0x2, "muted"), (0x4, "mono"), (0x8, "RDS"), (0x10, "clock hopped"),
         (0x20, "75 us de-emphasis"), (0x40, "session open"), (0x80, "target open"), (0x100, "started (D0)"),
         (0x200, "app handle open")]

# (name, format, offset) of every field of MTK_FM_DIAG.
FIELDS = []
for _i, _n in enumerate(("Magic Version Size Writes TickMs Attempt Stage Status Detail FailedStage FailedStatus "
                         "FailedDetail State Functions InfoFlags ChipId AdieId MaxWrite").split()):
    FIELDS.append((_n, "<I", _i * 4))
FIELDS.append(("RadioGeneration", "<Q", 0x48))
for _i, _n in enumerate("RomVersion PatchVersion PatchBytes CoeffBytes ReceiverId TopId ConnHwId FrequencyKHz".split()):
    FIELDS.append((_n, "<I", 0x50 + _i * 4))
FIELDS.append(("Flags", "<I", 0x9C))
COUNTERS = ("PowerUps PowerFailures PowerDowns Resets Opens Closes LowerFailures LastLowerFunction LastLowerStatus "
            "WriteRetries ReadyWaitMs Tunes Seeks Scans Commands Timeouts Malformed Oversize JunkBytes LastOpcode "
            "LastCoreStatus RdsGroups RdsBadBlocks EventsDropped").split()
for _i, _n in enumerate(COUNTERS):
    FIELDS.append((_n, "<I", 0xA0 + _i * 4))
CLOCK_OFFSET, CLOCK_COUNT = 0x70, 11


def decode(data):
    """MTK_FM_DIAG bytes -> dict of every field."""
    if len(data) < 12:
        raise ValueError(f"record too short: {len(data)} bytes")
    magic, version, size = struct.unpack_from("<III", data)
    if magic != MAGIC:
        raise ValueError(f"bad magic {magic:#010x}: not FMDG")
    if version != 1 or size != SIZE or len(data) != SIZE:
        raise ValueError(f"unknown layout: version {version}, size {size:#x}, {len(data)} bytes")
    r = {name: struct.unpack_from(fmt, data, offset)[0] for name, fmt, offset in FIELDS}
    r["Clock"] = list(struct.unpack_from(f"<{CLOCK_COUNT}I", data, CLOCK_OFFSET))
    return r


def status_text(value):
    return f"{value:#010x} {NTSTATUS.get(value, 'SUCCESS' if value < 0x40000000 else '?')}"


def stage_text(stage):
    name = STAGES.get(stage, "?")
    return f"{stage:#x} {name}" + (f" ({STAGE_TEXT[stage]})" if stage in STAGE_TEXT else "")


def functions_text(mask):
    names = [FUNCTIONS[n] for n in sorted(FUNCTIONS) if mask & (1 << n)]
    return f"{mask:#x}" + (f" ({', '.join(names)})" if names else "")


def detail_text(stage, detail):
    if stage == 0x12:
        state = (detail >> 8) & 0xFF
        return (f"A-die {detail >> 16:#06x}, state {STATES.get(state, state)}, "
                f"functions {functions_text(detail & 0xFF)}")
    if stage in (0x13, 0x14):
        return f"session {detail}"
    if stage == 0x15:
        return f"after {LOWER.get(detail, hex(detail))}"
    if 1 <= stage <= 11:
        core, op, freq = detail >> 24, (detail >> 16) & 0xFF, detail & 0xFFFF
        name = CORE[core] if core < len(CORE) else "?"
        text = f"core {name}, last command {OPCODES.get(op, hex(op))}"
        return text + (f", {freq * 10 / 1000:.2f} MHz" if freq else "")
    return f"{detail:#x}"


def flags_text(value):
    names = [n for m, n in FLAGS if value & m]
    unknown = value & ~sum(m for m, _ in FLAGS)
    if unknown:
        names.append(f"{unknown:#x}?")
    return ", ".join(names) or "none"


def report(r, out, values=None):
    w = lambda line: out.write(line + "\n")
    w(f"MtkFm diag v{r['Version']}: write {r['Writes']}, tick {r['TickMs']} ms")
    attempt = r["Attempt"]
    if attempt & 0x100 and (attempt & 0xFF) != r["Stage"]:
        w(f"  stopped inside stage {stage_text(attempt & 0xFF)}: it was attempted and never finished")
    w(f"  last stage {stage_text(r['Stage'])}: {status_text(r['Status'])}; {detail_text(r['Stage'], r['Detail'])}")
    if r["FailedStage"]:
        w(f"  first failure: stage {stage_text(r['FailedStage'])}: {status_text(r['FailedStatus'])}; "
          f"{detail_text(r['FailedStage'], r['FailedDetail'])}")
    else:
        w("  no failure recorded since the device was added")
    w(f"  CONN: state {STATES.get(r['State'], r['State'])}, functions {functions_text(r['Functions'])}, "
      f"chip {r['ChipId']:#06x}, A-die {r['AdieId']:#06x}, flags {r['InfoFlags']:#x}, "
      f"generation {r['RadioGeneration']}, max write {r['MaxWrite']}")
    if r["AdieId"] == 0x6631:
        w("  note: MT6631 needs VCN28 from the firmware PMIC broker for FM")
    if r["ReceiverId"]:
        w(f"  receiver {r['ReceiverId']:#06x}: ROM {r['RomVersion']}, patch v{r['PatchVersion']} "
          f"{r['PatchBytes']} bytes, coefficients {r['CoeffBytes']} bytes, top id {r['TopId']:#010x}, "
          f"CONN hw id {r['ConnHwId']:#x}")
    else:
        w("  receiver: not identified yet")
    w(f"  frequency: {r['FrequencyKHz'] / 1000:.2f} MHz" if r["FrequencyKHz"] else "  frequency: off")
    w(f"  flags {r['Flags']:#x}: {flags_text(r['Flags'])}")
    w(f"  power: {r['PowerUps']} up, {r['PowerFailures']} failed, {r['PowerDowns']} down, {r['Resets']} resets lost "
      f"a session; {r['Opens']} opens, {r['Closes']} closes; last READY wait {r['ReadyWaitMs']} ms")
    lower = f"  supplier: {r['LowerFailures']} failed requests"
    if r["LowerFailures"]:
        lower += (f", last {LOWER.get(r['LastLowerFunction'], hex(r['LastLowerFunction']))} "
                  f"{status_text(r['LastLowerStatus'])}")
    w(lower + f"; {r['WriteRetries']} WRITE retries while busy")
    core = r["LastCoreStatus"]
    w(f"  receiver commands: {r['Commands']}, timeouts {r['Timeouts']}, malformed {r['Malformed']}, "
      f"oversize {r['Oversize']}, junk bytes {r['JunkBytes']}, last command "
      f"{OPCODES.get(r['LastOpcode'], hex(r['LastOpcode']))}, last core failure "
      f"{CORE[core] if core < len(CORE) else hex(core)}")
    w(f"  app: {r['Tunes']} tunes, {r['Seeks']} seeks, {r['Scans']} scans; RDS {r['RdsGroups']} groups, "
      f"{r['RdsBadBlocks']} bad blocks; {r['EventsDropped']} events dropped")
    w("  clock snapshot: " + " ".join(f"{v:#x}" for v in r["Clock"]))
    for name, value in (values or {}).items():
        mark = ""
        if name in ("Stage", "Attempt") and isinstance(value, int):
            mark = f" ({stage_text(value & 0xFF)})"
        elif name == "Status" and isinstance(value, int):
            mark = f" ({status_text(value)})"
        w(f"  {name} = {value:#x}{mark}" if isinstance(value, int) else f"  {name} = {value!r}")


def _dword_values(text):
    values = {}
    for m in re.finditer(r'"(\w+)"=dword:([0-9a-fA-F]{8})', text):
        values[m.group(1)] = int(m.group(2), 16)
    for m in re.finditer(r"(\w+)\s+REG_DWORD\s+0x([0-9a-fA-F]+)", text):
        values[m.group(1)] = int(m.group(2), 16)
    return {k: v for k, v in values.items() if k in VALUES}


def parse_text(text):
    """The Diag bytes from a .reg export, `reg query` output or plain hex/decimal bytes."""
    m = re.search(r'"Diag"=hex:([0-9a-fA-F,\\\s]+)', text)
    if m:
        return bytes.fromhex(re.sub(r"[^0-9a-fA-F]", "", m.group(1)))
    m = re.search(r"\bDiag\s+REG_BINARY\s+([0-9a-fA-F]+)", text)
    if m:
        return bytes.fromhex(m.group(1))
    tokens = text.split()
    if len(tokens) > 1 and all(re.fullmatch(r"\d{1,3}", t) for t in tokens):
        return bytes(int(t) for t in tokens)
    raw = re.sub(r"0x|[\s,:-]", "", text)
    if raw and len(raw) % 2 == 0 and re.fullmatch(r"[0-9a-fA-F]+", raw):
        return bytes.fromhex(raw)
    raise ValueError("no Diag hex found in the input")


def value_bytes(value):
    if isinstance(value, (bytes, bytearray)):
        return bytes(value)
    if isinstance(value, str):
        return bytes.fromhex(value)
    raise ValueError(f"unexpected registry value type {type(value).__name__}")


def from_hive(path):
    """[(instance key path, Diag bytes or None, other values)] of every MT6789_FM instance."""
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
    enum = f"\\ControlSet{current:03d}\\Enum"
    found = []
    for bus in hive.get_key(enum).iter_subkeys():
        for device in bus.iter_subkeys():
            if device.name.upper() != DEVICE:
                continue
            for instance in device.iter_subkeys():
                label = f"{enum}\\{bus.name}\\{device.name}\\{instance.name}"
                # The driver writes the ServiceName subkey; Device Parameters itself
                # is read when that subkey is missing.
                params = next((k for k in instance.iter_subkeys() if k.name == "Device Parameters"), None)
                key = None if params is None else \
                    next((k for k in params.iter_subkeys() if k.name == SERVICE), params)
                values = {} if key is None else {v.name: v.value for v in key.iter_values(trim_values=False)}
                diag = values.pop("Diag", None)
                found.append((label, None if diag is None else value_bytes(diag),
                              {k: v for k, v in values.items() if k in VALUES}))
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("input", help="SYSTEM hive, .reg or reg query file, hex string, or - for stdin")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--hive", action="store_true", help="treat the input as a SYSTEM hive")
    args = parser.parse_args(argv)
    try:
        if args.input == "-":
            text = sys.stdin.read()
            records = [(None, parse_text(text), _dword_values(text))]
        else:
            try:
                with open(args.input, "rb") as f:
                    raw = f.read()
            except OSError:
                raw = None
            if args.hive or (raw is not None and raw[:4] == b"regf"):
                records = from_hive(args.input)
                if not records:
                    print(f"no {DEVICE} device in the hive")
                    return 1
            else:
                if raw is None:
                    text = args.input
                elif raw[:2] in (b"\xff\xfe", b"\xfe\xff") or b"\x00" in raw[:64]:
                    text = raw.decode("utf-16")
                else:
                    text = raw.decode("utf-8", errors="replace")
                records = [(None, parse_text(text), _dword_values(text))]
    except ValueError as e:
        print(f"error: {e}")
        return 1
    status = 0
    decoded = []
    for label, data, values in records:
        if label:
            print(label)
        if data is None:
            print(f"  no Diag value under Device Parameters\\{SERVICE}")
            for name, value in values.items():
                print(f"  {name} = {value:#x}" if isinstance(value, int) else f"  {name} = {value!r}")
            status = 1
            continue
        try:
            r = decode(data)
        except ValueError as e:
            print(f"error: {e}")
            status = 1
            continue
        if args.json:
            decoded.append(dict(r, Values=values, **({"Key": label} if label else {})))
        else:
            report(r, sys.stdout, values)
    if args.json:
        print(json.dumps(decoded[0] if len(decoded) == 1 and not records[0][0] else decoded, indent=2))
    return status


if __name__ == "__main__":
    sys.exit(main())
