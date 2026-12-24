#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkGnss record (REG_BINARY Diag and its DWORDs).

The driver writes, under the GNSS device's Device Parameters\\MtkGnss key
(Windows/MtkGnss/Diag.h has the layout):

    Attempt      0x100|stage, flushed before each risky stage; the bare
                 stage once it returned
    Stage, Status, Detail, PoisonCount
    Diag         the 488-byte record

Either give the Diag bytes, or read an offline SYSTEM hive:

    decode-gnss-diag.py 474e5344...         hex on the command line
    decode-gnss-diag.py dump.txt            a file: hex, "reg query"
                                            output, a .reg export
                                            (hex:..), or PowerShell's
                                            decimal byte list
    decode-gnss-diag.py --hive SYSTEM       every ControlSet, every
                                            MTK\\MT6789_GNSS instance
                                            (needs regipy)

On the device:
    reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\MTK\\MT6789_GNSS\\<instance>\\Device Parameters\\MtkGnss" > gnss.txt

A "reg query" dump of the whole key also gives the Attempt, Stage, Status,
Detail and PoisonCount values to the report.

--json prints the decoded fields as JSON instead of the report.
"""
import argparse
import json
import re
import struct
import sys

MAGIC = 0x44534E47
SIZE = 488
ATTEMPT_MARK = 0x100
ENUMERATOR, DEVICE = "MTK", "MT6789_GNSS"
SUBKEY = "MtkGnss"
VALUE = "Diag"
DWORDS = ("Attempt", "Stage", "Status", "Detail", "PoisonCount")

STAGES = {0: "none", 1: "lower open", 2: "lower query", 3: "engine image load",
          4: "engine create", 5: "engine start", 6: "engine stop", 7: "engine destroy",
          8: "reset recovery", 9: "D0 exit", 10: "AGNSS injection", 11: "delete aiding"}
DETAILS = {0: "none", 1: "supplier offers no GPS function", 2: "CONN channel not ready",
           3: "engine lock wait expired", 4: "engine host not built in",
           5: "L5 open failed; L1 only until ResetEngine", 6: "libmnl aborted; restarting in a new host",
           7: "engine reported a channel reset", 8: "CONN channel reset",
           9: "engine asked for a CONN assert", 10: "engine asked to be restarted",
           11: "engine silent for 10 s; restarted"}
MNL = {0: "MNL_OK", -1: "MNL_E_INVALID", -2: "MNL_E_IMAGE", -3: "MNL_E_MEMORY", -4: "MNL_E_EXEC",
       -5: "MNL_E_SYMBOL", -6: "MNL_E_TIMEOUT", -7: "MNL_E_LOWER", -8: "MNL_E_RESET",
       -9: "MNL_E_ENGINE", -10: "MNL_E_POISONED"}
ENGINE = {0: "none", 1: "idle", 2: "running", 3: "failed", 4: "poisoned"}
START = {0: "hot", 1: "warm", 2: "cold", 3: "full"}
ASSERTS = {1: "abort", 2: "exit", 3: "stack guard", 4: "fortify", 5: "heap"}
EVENTS = {0: "none", 1: "loaded", 2: "DSP booted", 3: "DSP boot failed", 4: "running",
          5: "stopped", 6: "reset needed", 7: "assert"}
FLAGS = ["dynamic code prohibited in the host process", "mitigation policy unknown",
         "engine built for L1+L5", "L5 disabled after a failed open", "faulted",
         "location service enabled", "session active", "final fix delivered",
         "platform supports AGNSS", "next start cold", "engine image loaded", "D0 ready",
         "L5 enabled for this device", "L5 channel in use"]
LOWER_STATE = {0: "unknown", 1: "READY", 2: "RESETTING", 3: "FAILED"}
RESET_PHASE = {0: "none", 1: "started", 2: "failed", 3: "stopping"}
LOWER_EVENT = {0: "none", 1: "RESET_START", 2: "RESET_END", 3: "RESET_FAIL", 4: "STOPPING"}
LOWER_FLAGS = ["target open", "L1 open", "L5 open", "reset observed", "WAIT_EVENT pending",
               "event watcher stopped", "L5 offered", "L5 open failed", "reads aborted"]
FUNCTIONS = {1: "FM", 2: "GPS", 6: "GPS_L5"}
IOCTLS = ["QUERY_INFO", "OPEN", "CLOSE", "WRITE", "READ", "WAIT_EVENT", "MCU", "SET_SUSPEND",
          "SET_LNA", "EMI_INIT", "EMI_READ", "TRIGGER_ASSERT"]
STATUS = {0: "SUCCESS", 0x102: "TIMEOUT", 0x103: "PENDING", 0x80000011: "DEVICE_BUSY",
          0xC0000001: "UNSUCCESSFUL", 0xC0000008: "INVALID_HANDLE", 0xC000000D: "INVALID_PARAMETER",
          0xC0000010: "INVALID_DEVICE_REQUEST", 0xC0000022: "ACCESS_DENIED",
          0xC0000034: "OBJECT_NAME_NOT_FOUND", 0xC000003C: "DATA_OVERRUN",
          0xC0000043: "SHARING_VIOLATION", 0xC000009A: "INSUFFICIENT_RESOURCES",
          0xC000009D: "DEVICE_NOT_CONNECTED", 0xC00000A3: "DEVICE_NOT_READY",
          0xC00000B5: "IO_TIMEOUT", 0xC00000BB: "NOT_SUPPORTED", 0xC00000E5: "INTERNAL_ERROR",
          0xC0000120: "CANCELLED", 0xC0000182: "DEVICE_CONFIGURATION_ERROR",
          0xC0000184: "INVALID_DEVICE_STATE", 0xC0000185: "IO_DEVICE_ERROR",
          0xC000020D: "CONNECTION_RESET", 0xC0000225: "NOT_FOUND", 0xC00002B6: "DEVICE_REMOVED",
          0xC00002D3: "POWER_STATE_INVALID", 0xC0000604: "DYNAMIC_CODE_BLOCKED"}

HEAD = ["Magic", "Version", "Size", "Sequence", "Stage", "Status", "Detail", "Flags",
        "EngineState", "StartType", "PoisonCount", "LastEvent", "LastEventDetail", "Starts",
        "StartFailures", "Stops", "Recoveries", "Sessions", "Fixes", "FinalFixes", "InjectTime",
        "InjectPosition", "AgnssRequests", "DeleteAiding", "NmeaSentences", "NmeaAccepted",
        "NmeaChecksum", "NmeaMalformed", "NmeaIgnored", "NmeaEpochs", "NmeaNoFix", "NmeaNoDate",
        "NmeaGsvDropped", "ImageBytes", "SessionStatus", "Reserved0", "LowerState", "Functions",
        "ResetPhase", "MaxWrite", "MaxRead", "LowerFlags", "LowerLastEvent", "Reserved1"]
LOWER = ["Queries", "QueryFailures", "Opens", "OpenFailures", "Closes", "CloseStale",
         "CloseFailures", "Writes", "WriteChunks", "WriteBusy", "WriteTimeouts", "WriteFailures",
         "Reads", "ReadSlices", "ReadTimeouts", "ReadFailures", "ConnectionResets",
         "InvalidHandles", "Events", "EventGaps", "EventFailures", "McuCommands", "McuFailures",
         "Other", "LastWmtStatus", "LastStatus", "LastIoctl", "Overruns"]
HOST = ["Size", "Stage", "LastError", "MissingImports", "Threads", "BootAttempts"]


def st(v):
    return f"{v:#010x} {STATUS.get(v, '')}".rstrip()


def detail(v):
    if v < 0:
        return f"{v} {MNL.get(v, '')}".rstrip()
    return f"{v} {DETAILS.get(v, '')}".rstrip()


def bits(v, names):
    return [n for i, n in enumerate(names) if v >> i & 1] + \
           [f"bit {i}" for i in range(len(names), 32) if v >> i & 1]


def ioctl(code):
    index = ((code >> 2) & 0xFFF) - 0xA00
    return IOCTLS[index] if 0 <= index < len(IOCTLS) else ("-" if not code else f"{code:#010x}")


def decode(data):
    """Field dictionary of one record (raises ValueError if it is not one)."""
    if len(data) < 12:
        raise ValueError(f"{len(data)} bytes: too short for a record header")
    magic, version, size = struct.unpack_from("<III", data, 0)
    if magic != MAGIC:
        raise ValueError(f"magic {magic:#010x}, not GNSD")
    if version != 1 or size != SIZE or len(data) != SIZE:
        raise ValueError(f"version {version}, size {size}, {len(data)} bytes: unknown layout")
    r = dict(zip(HEAD, struct.unpack_from("<44I", data, 0)))
    r["Detail"] = struct.unpack_from("<i", data, 24)[0]
    r["Session"] = list(struct.unpack_from("<2I", data, 176))
    r["Generation"], r["EventSequence"] = struct.unpack_from("<QQ", data, 184)
    r["ChipId"], r["AdieId"], r["IcHwVersion"], r["IcFwVersion"] = struct.unpack_from("<4I", data, 200)
    lower = dict(zip(LOWER, struct.unpack_from("<28I", data, 216)))
    lower["LastWmtStatus"] = struct.unpack_from("<i", data, 216 + 24 * 4)[0]
    lower["BytesWritten"] = list(struct.unpack_from("<2Q", data, 328))
    lower["BytesRead"] = list(struct.unpack_from("<2Q", data, 344))
    r["Lower"] = lower
    host = dict(zip(HOST, struct.unpack_from("<6I", data, 360)))
    host["LastError"] = struct.unpack_from("<i", data, 368)[0]
    host["BytesWritten"] = list(struct.unpack_from("<2Q", data, 384))
    host["BytesRead"] = list(struct.unpack_from("<2Q", data, 400))
    host["NmeaSentences"] = struct.unpack_from("<Q", data, 416)[0]
    host["LastAbort"] = data[424:488].split(b"\0", 1)[0].decode("utf-8", "replace")
    r["Host"] = host
    return r


def hints(r, values):
    found = []
    attempt = values.get("Attempt")
    if attempt is not None and attempt & ATTEMPT_MARK:
        found.append(f"the last attempt ({STAGES.get(attempt & 0xFF, attempt & 0xFF)}) never "
                     "returned: the host process died or hung in it")
    if r["Flags"] & 1:
        found.append("the host process prohibits dynamic code; the engine cannot map libmnl")
    if r["Detail"] == 1:
        found.append(f"the supplier is READY without function 2 (Functions {r['Functions']:#x})")
    if r["LowerState"] == 2 and not r["Generation"]:
        found.append("the CONN transport never attached (generation 0)")
    if r["LowerState"] == 3:
        found.append("the last CONN reset failed")
    if r["EngineState"] == 4:
        found.append(f"engine threads did not stop; {r['PoisonCount']} host(s) lost in a row")
    if r["Host"]["MissingImports"]:
        found.append(f"{r['Host']['MissingImports']} libmnl imports have no shim")
    if r["LastEvent"] == 7:
        found.append(f"libmnl asserted ({ASSERTS.get(r['LastEventDetail'], r['LastEventDetail'])}); "
                     "the device restarts in a new host process")
    if r["Host"]["LastAbort"]:
        found.append(f"libmnl aborted: {r['Host']['LastAbort']}")
    if r["LowerFlags"] & 0x20:
        found.append("WAIT_EVENT kept failing; CONN resets are found by polling only")
    if r["Lower"]["EventGaps"]:
        found.append(f"{r['Lower']['EventGaps']} CONN event sequence gaps")
    if r["Starts"] and not r["Fixes"] and r["NmeaSentences"] and not r["NmeaAccepted"]:
        found.append("NMEA arrived but none was accepted")
    return found


def report(r, values, out):
    p = lambda *a: print(*a, file=out)
    v = r
    p(f"MtkGnss record {v['Sequence']}: stage {STAGES.get(v['Stage'], v['Stage'])}, "
      f"status {st(v['Status'])}, detail {detail(v['Detail'])}")
    if values:
        p("values: " + ", ".join(
            f"{k} {values[k]:#x}" + (" (" + ("attempt " if values[k] & ATTEMPT_MARK else "") +
                                     STAGES.get(values[k] & 0xFF, "?") + ")" if k in ("Attempt", "Stage") else "")
            for k in DWORDS if k in values))
    p("flags: " + (", ".join(bits(v["Flags"], FLAGS)) or "none"))
    p(f"engine: {ENGINE.get(v['EngineState'], v['EngineState'])}, next start "
      f"{START.get(v['StartType'], v['StartType'])}, image {v['ImageBytes']} bytes, "
      f"poison count {v['PoisonCount']}")
    p(f"  starts {v['Starts']} (failed {v['StartFailures']}), stops {v['Stops']}, "
      f"recoveries {v['Recoveries']}; last event {EVENTS.get(v['LastEvent'], v['LastEvent'])} "
      f"detail {v['LastEventDetail']:#x}")
    p(f"sessions {v['Sessions']}, fixes {v['Fixes']} (final {v['FinalFixes']}), last session "
      f"status {st(v['SessionStatus'])}")
    p(f"AGNSS: requests {v['AgnssRequests']}, time injected {v['InjectTime']}, position injected "
      f"{v['InjectPosition']}, aiding deleted {v['DeleteAiding']}")
    p(f"NMEA: sentences {v['NmeaSentences']}, accepted {v['NmeaAccepted']}, bad checksum "
      f"{v['NmeaChecksum']}, malformed {v['NmeaMalformed']}, ignored {v['NmeaIgnored']}, "
      f"epochs {v['NmeaEpochs']}, no fix {v['NmeaNoFix']}, no date {v['NmeaNoDate']}, "
      f"GSV dropped {v['NmeaGsvDropped']}")
    functions = [FUNCTIONS.get(i, f"bit {i}") for i in range(32) if v["Functions"] >> i & 1]
    p(f"CONN channel: {LOWER_STATE.get(v['LowerState'], v['LowerState'])}, generation "
      f"{v['Generation']}, functions {v['Functions']:#x} [{', '.join(functions) or 'none'}], "
      f"reset {RESET_PHASE.get(v['ResetPhase'], v['ResetPhase'])}, last event "
      f"{LOWER_EVENT.get(v['LowerLastEvent'], v['LowerLastEvent'])} (sequence {v['EventSequence']})")
    p(f"  chip {v['ChipId']:#x}, adie {v['AdieId']:#x}, hw {v['IcHwVersion']:#x}, "
      f"fw {v['IcFwVersion']:#x}; MaxWrite {v['MaxWrite']}, MaxRead {v['MaxRead']}; "
      f"sessions L1 {v['Session'][0]}, L5 {v['Session'][1]}")
    p("  flags: " + (", ".join(bits(v["LowerFlags"], LOWER_FLAGS)) or "none"))
    lo = v["Lower"]
    p(f"  queries {lo['Queries']} (failed {lo['QueryFailures']}), opens {lo['Opens']} (failed "
      f"{lo['OpenFailures']}), closes {lo['Closes']} (stale {lo['CloseStale']}, failed "
      f"{lo['CloseFailures']})")
    p(f"  writes {lo['Writes']} in {lo['WriteChunks']} chunks (busy {lo['WriteBusy']}, timed out "
      f"{lo['WriteTimeouts']}, failed {lo['WriteFailures']}); reads {lo['Reads']} in "
      f"{lo['ReadSlices']} slices (empty {lo['ReadTimeouts']}, failed {lo['ReadFailures']}, "
      f"overruns {lo['Overruns']})")
    p(f"  resets seen {lo['ConnectionResets']}, unknown sessions {lo['InvalidHandles']}, events "
      f"{lo['Events']} (gaps {lo['EventGaps']}, failed waits {lo['EventFailures']}), MCU "
      f"{lo['McuCommands']} (failed {lo['McuFailures']}, WMT status {lo['LastWmtStatus']}), "
      f"other {lo['Other']}")
    p(f"  last failure {st(lo['LastStatus'])} on {ioctl(lo['LastIoctl'])}; bytes written "
      f"L1 {lo['BytesWritten'][0]}, L5 {lo['BytesWritten'][1]}; read L1 {lo['BytesRead'][0]}, "
      f"L5 {lo['BytesRead'][1]}")
    h = v["Host"]
    p(f"engine host: last event {EVENTS.get(h['Stage'], h['Stage'])}, last error "
      f"{h['LastError']} {MNL.get(h['LastError'], '')}, missing imports {h['MissingImports']}, "
      f"threads {h['Threads']}, DSP boots {h['BootAttempts']}, NMEA {h['NmeaSentences']}")
    p(f"  bytes written L1 {h['BytesWritten'][0]}, L5 {h['BytesWritten'][1]}; read L1 "
      f"{h['BytesRead'][0]}, L5 {h['BytesRead'][1]}"
      + (f"; abort: {h['LastAbort']}" if h["LastAbort"] else ""))
    found = hints(v, values)
    if found:
        p()
        p("findings:")
        for item in found:
            p("  -", item)


def dwords(text):
    """Attempt/Stage/... REG_DWORD lines of a "reg query" dump or .reg export."""
    values = {}
    for name in DWORDS:
        m = re.search(rf"^\s*\"?{name}\"?\s+REG_DWORD\s+0x([0-9A-Fa-f]+)", text, re.M) or \
            re.search(rf"^\s*\"{name}\"=dword:([0-9A-Fa-f]{{8}})", text, re.M)
        if m:
            values[name] = int(m.group(1), 16)
    return values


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
    elif re.search(r"REG_DWORD|=dword:", text):
        raise ValueError("no Diag value in this dump")
    digits = re.sub(r"[^0-9A-Fa-f]", "", text.replace("0x", ""))
    if len(digits) % 2:
        raise ValueError("odd number of hex digits")
    return bytes.fromhex(digits)


def from_hive(path):
    """(label, bytes, DWORD values) for each GNSS device key in an offline SYSTEM hive."""
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        sys.exit("--hive needs regipy (pip install regipy)")
    hive = RegistryHive(path)
    found = []
    for cs in hive.root.iter_subkeys():
        if not cs.name.lower().startswith("controlset"):
            continue
        base = f"\\{cs.name}\\Enum\\{ENUMERATOR}\\{DEVICE}"
        try:
            device = hive.get_key(base)
        except Exception:
            continue
        for instance in device.iter_subkeys():
            label = f"{base}\\{instance.name}\\Device Parameters\\{SUBKEY}"
            try:
                key = hive.get_key(label)
            except Exception:
                found.append((label, None, {}))
                continue
            values = {v.name: v.value for v in key.iter_values(trim_values=False)}
            raw = values.pop(VALUE, None)
            if isinstance(raw, str):
                raw = bytes.fromhex(raw)
            elif isinstance(raw, list):
                raw = bytes(raw)
            found.append((label, None if raw is None else bytes(raw),
                          {k: v for k, v in values.items() if k in DWORDS and isinstance(v, int)}))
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
            sys.exit(f"no {ENUMERATOR}\\{DEVICE} device key in this hive")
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
        values = dwords(text)
        try:
            records = [("input", parse_text(text), values)]
        except ValueError as e:
            if not values:
                sys.exit(f"not a record: {e}")
            records = [("input", None, values)]
    decoded = []
    for label, data, values in records:
        entry = {"key": label, "values": values}
        if data is None:
            entry["error"] = f"no {VALUE} value"
        else:
            try:
                entry["record"] = decode(data)
            except ValueError as e:
                entry["error"] = str(e)
        decoded.append(entry)
    ok = all("record" in e for e in decoded)
    if a.json:
        json.dump(decoded if a.hive else decoded[0].get("record", decoded[0]), sys.stdout, indent=1)
        print()
        return 0 if ok else 1
    for e in decoded:
        if a.hive:
            print(f"== {e['key']}")
        if "record" in e:
            report(e["record"], e["values"], sys.stdout)
        else:
            if e["values"]:
                print("values: " + ", ".join(f"{k} {v:#x}" for k, v in e["values"].items()))
            print("  ", e["error"])
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
