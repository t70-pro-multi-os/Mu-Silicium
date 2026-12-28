#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkCameraHub record (REG_BINARY MtkCameraHubDiag).

The camera hub keeps one versioned record under the CAMS device's Device
Parameters key (Windows/MtkCamera/Hub/HubDiag.h has the layout). Either give
the value's bytes as hex, or read an offline SYSTEM hive:

    decode-camera-diag.py 4d434847...          hex on the command line
    decode-camera-diag.py dump.txt             a file: hex, "reg query"
                                               output, a .reg export
                                               (hex:..), or PowerShell's
                                               decimal byte list
    decode-camera-diag.py --hive SYSTEM        every ControlSet, every
                                               HANA67AF or HANA67AB instance
                                               (needs regipy)

On the device (use HANA67AB for the original hub):
    reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\HANA67AF\\0\\Device Parameters" /v MtkCameraHubDiag > camera.txt

--json prints the decoded fields as JSON instead of the report.
"""
import argparse
import json
import re
import struct
import sys

MAGIC = 0x4748434D
SIZES = {1: 0x230, 2: 0x250}
EVENTS = 16
HIDS = ("HANA67AB", "HANA67AF")
VALUE = "MtkCameraHubDiag"

REASONS = {1: "DeviceAdd", 2: "Prepare", 3: "PrepareFailed", 4: "D0Entry", 5: "D0Exit",
           6: "Release", 7: "Stage", 8: "Start", 9: "StartFailed", 10: "Stop",
           11: "Interface", 12: "Flash", 13: "QueryRemove"}
FLAGS = ["prepared", "in D0", "CAM lease held", "streaming", "flash on", "flash timer armed",
         "rear open", "front open", "a stream ran", "auxiliary resources", "auxiliary open"]
STAGES = {0: "DeviceAdd", 1: "Resources", 2: "Mapped", 3: "Interrupt", 4: "Targets",
          5: "Lease", 6: "Quiesced", 7: "Probed", 8: "Buffers", 9: "Prepared",
          10: "D0Entry", 11: "Opened", 12: "Frame"}
# The fixed CSI route replaced calibration with the first-frame wait.
# Both implementations wrote version 2, so the record alone cannot distinguish them.
HUB_STAGES = ["None", "Quiesce", "Probe", "SocPower", "SensorOpen", "Exposure", "StreamOn",
              "Route", "Capture", "FirstFrame (legacy Calibrate)", "Streaming", "Stop", "Flash"]
HUB_STATUS = ["Ok", "Invalid", "Busy", "NoSensor", "SensorFailed", "SocFailed", "NoSignal",
              "NoFrame", "NoEntries", "LineFailed"]
SOC_STAGES = ["None", "SpmKey", "DisplayDomain", "CamClock", "CamOn", "CamOn2nd",
              "CamIsolation", "LarbClock", "Sram", "BusProtect", "CamsysClocks",
              "SeninfClock", "Smi", "Mclk", "CsiReset", "Phy", "Csi", "SeninfMux", "CamMux",
              "Signal", "CamsvReset", "Camsv", "Frame", "Stop", "PowerOff"]
SOC_STATUS = ["Ok", "Invalid", "IoError", "Timeout", "NoDisplay", "NoSignal", "NoFrame"]
SENSOR_STATUS = ["Ok", "Invalid", "IoError", "NotFound", "State", "Unsupported"]
SENSOR_STEPS = ["None", "PowerOn", "Identify", "Init", "Mode", "ModeRmw", "StreamOn",
                "StreamOff", "Exposure", "PowerOff"]
SENSORS = {0x560D42: "ov13b10", 0xD855: "ov13855", 0x885A: "ov8856", 0x5608: "ov08d10",
           0x6153: "gc6153", 0x030A: "gc030a"}
BAYER = {0: "RGGB", 1: "GRBG", 2: "GBRG", 3: "BGGR", 0xFF: "-"}
LINES = ["AVDD", "DVDD", "DOVDD", "AFVDD", "rear PDN", "rear RST", "front PDN", "front RST",
         "flash", "aux PDN", "aux RST", "aux AVDD", "aux DVDD"]
SLOTS = {0: "rear", 1: "front", 2: "auxiliary", 0xFF: "-"}
EVENT_KINDS = {1: "probe", 2: "start", 3: "stop", 4: "open", 5: "close", 6: "flash",
               7: "lease", 8: "target", 9: "exposure", 10: "buffers", 11: "focus", 12: "presence", 13: "camsv", 14: "csi-trim"}
STATUS = {0: "SUCCESS", 0x102: "TIMEOUT", 0xC000000D: "INVALID_PARAMETER",
          0xC00000A3: "DEVICE_NOT_READY", 0xC0000184: "INVALID_DEVICE_STATE",
          0xC00000B5: "IO_TIMEOUT", 0xC00000BB: "NOT_SUPPORTED",
          0xC000009A: "INSUFFICIENT_RESOURCES", 0xC000000E: "NO_SUCH_DEVICE",
          0xC0000010: "INVALID_DEVICE_REQUEST", 0xC0000034: "OBJECT_NAME_NOT_FOUND",
          0xC0000022: "ACCESS_DENIED", 0xC0000182: "DEVICE_CONFIGURATION_ERROR",
          0xC0000183: "DRIVER_INTERNAL_ERROR", 0xC00000E5: "INTERNAL_ERROR",
          0x80000011: "DEVICE_BUSY", 0xC000009D: "DEVICE_NOT_CONNECTED",
          0xC0000186: "DEVICE_PROTOCOL_ERROR", 0xC0000483: "DEVICE_HARDWARE_ERROR",
          0x8000001A: "NO_MORE_ENTRIES", 0xC0000056: "DELETE_PENDING",
          0xC00002B6: "DEVICE_REMOVED", 0xC0000225: "NOT_FOUND"}
TARGETS = {**{i: f"I2C {n}" for i, n in enumerate(("rear 0x36", "rear 0x10", "front 0x21",
                                                     "front 0x36", "front 0x10", "DW9714AF", "CN3969PAF",
                                                     "auxiliary 0x40", "auxiliary 0x21"))},
           **{16 + i: f"GPIO {n}" for i, n in enumerate(LINES)},
           32: "rear MCLK pin", 33: "front MCLK pin", 34: "auxiliary MCLK pin"}

HEADER = struct.Struct("<8I8I8I")
SLOT = struct.Struct("<8I")
HUB = struct.Struct("<i7I")
COUNTERS = struct.Struct("<16I")
BUFFERS = struct.Struct("<8I")
INTERFACE = struct.Struct("<4I")
EVENT = struct.Struct("<I4B2I")
HEADER_FIELDS = ("Magic", "Version", "Size", "Sequence", "Reason", "Flags", "MsSinceBoot",
                 "StageNow", "StageMask", "FailStage", "FailStatus", "Prepares", "D0Entries",
                 "D0Exits", "Releases", "DiagWriteStatus", "MemoryCount", "I2cCount",
                 "GpioCount", "FunctionCount", "InterruptVector", "InterruptFlags",
                 "LeaseStatus", "CacheLine")
SLOT_FIELDS = ("Probe", "SensorId", "ProbedId0", "ProbedId1", "Failed", "Size", "Route",
               "Reserved")
HUB_FIELDS = ("Active", "HubStage", "SocStage", "SocFailedValue", "CamsvStatus", "Capture",
              "Tries", "Lines")
COUNTER_FIELDS = ("IsrCalls", "DpcCalls", "Sofs", "Dones", "Errors", "Overruns", "Published",
                  "Discarded", "Resyncs", "NoBuffer", "ArmFailures", "Acquired", "Starts",
                  "StartFailures", "Stops", "FlashOns")
INTERFACE_FIELDS = ("InterfaceRefs", "Opens", "Closes", "EventCount")


def name(table, value):
    if isinstance(table, dict):
        return table.get(value, str(value))
    return table[value] if 0 <= value < len(table) else str(value)


def st(v):
    return f"{v:#010x} {STATUS.get(v, '')}".rstrip()


def stage(v):
    if v >= 16:
        return "core " + name(HUB_STAGES, v - 16)
    return name(STAGES, v)


def route(v):
    port, half, lanes, found = v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24 & 0xFF
    if port == 0xFF or not lanes:
        return "none"
    return (f"CSI{port} {'4D1C' if half == 0 else 'A half' if half == 1 else 'B half'}, "
            f"{lanes} lanes{'' if found else ' (not confirmed)'}")


def decode(data):
    if len(data) < HEADER.size:
        raise ValueError(f"{len(data)} bytes, expected a camera record header")
    r = dict(zip(HEADER_FIELDS, HEADER.unpack_from(data, 0)))
    if r["Magic"] != MAGIC:
        raise ValueError(f"magic {r['Magic']:#010x}, expected {MAGIC:#010x}")
    size = SIZES.get(r["Version"])
    if size is None or r["Size"] != size or len(data) < size:
        raise ValueError(f"version {r['Version']} declares {r['Size']:#x} bytes, got {len(data):#x}")
    slots = (0x60, 0x80, 0x230) if r["Version"] == 2 else (0x60, 0x80)
    r["Slots"] = [dict(zip(SLOT_FIELDS, SLOT.unpack_from(data, offset))) for offset in slots]
    r.update(zip(HUB_FIELDS, HUB.unpack_from(data, 0xA0)))
    r.update(zip(COUNTER_FIELDS, COUNTERS.unpack_from(data, 0xC0)))
    b = BUFFERS.unpack_from(data, 0x100)
    r["BufferCount"], r["BufferBytes"], r["BufferPhysical"] = b[0], b[1], list(b[2:])
    r.update(zip(INTERFACE_FIELDS, INTERFACE.unpack_from(data, 0x120)))
    events = []
    for i in range(EVENTS):
        ms, kind, slot, hub_stage, detail, status, value = EVENT.unpack_from(data, 0x130 + i * 16)
        events.append({"Index": i, "Ms": ms, "Kind": kind, "Slot": slot, "Stage": hub_stage,
                       "Detail": detail, "Status": status, "Value": value})
    count = r["EventCount"]
    if count <= EVENTS:
        ordered = events[:count]
    else:
        start = count % EVENTS
        ordered = events[start:] + events[:start]
    r["Events"] = ordered
    return r


def event_line(e):
    kind = e["Kind"]
    head = (f"  {e['Ms']:>10} ms  {name(EVENT_KINDS, kind):<8} {name(SLOTS, e['Slot']):<5} "
            f"[{name(HUB_STAGES, e['Stage'])}]")
    v, d = e["Value"], e["Detail"]
    if kind == 1:
        sensor = SENSORS.get(v, f"{v:#x}" if v else "none")
        return f"{head} {sensor}, {name(SENSOR_STATUS, e['Status'])}"
    if kind == 2:
        port, half, mux, layout = v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24 & 0xFF
        return (f"{head} {name(HUB_STATUS, d)} {st(e['Status'])}; CSI{port} half {half}, "
                f"cam mux {mux}, layout {layout}")
    if kind == 3:
        return f"{head} {st(e['Status'])}, {v} frames published"
    if kind == 5:
        return f"{head} {v} held frames returned"
    if kind == 6:
        return f"{head} {'on' if d else 'off'}, timeout {v} ms, {st(e['Status'])}"
    if kind == 7:
        return f"{head} {'query' if d == 1 else 'acquire' if d == 2 else d}: {st(e['Status'])}"
    if kind == 8:
        return f"{head} {name(TARGETS, d)}: {st(e['Status'])}"
    if kind == 9:
        return f"{head} {v} lines: {st(e['Status'])}"
    if kind == 11:
        return f"{head} lens {d:#04x}, focus code {v}, {st(e['Status'])}"
    if kind == 10:
        return f"{head} {d} buffers of {v} bytes: {st(e['Status'])}"
    if kind == 12:
        return f"{head} ACPI presence {d} requested, {st(e['Status'])}"
    if kind == 14:
        ports = ", ".join(f"CSI{port}" for port in range(3) if v & (1 << port))
        return f"{head} calibration {ports or 'none'}, {st(e['Status'])}"
    if kind == 13:
        bits = ((4, "TG_ERR"), (5, "TG_GBERR"), (16, "IMGO_ERR"), (17, "IMGO_OVERRUN"))
        errors = ",".join(label for bit, label in bits if v & (1 << bit))
        action = {0: "stop", 1: "retry", 2: "stream recovery"}.get(d, str(d))
        return f"{head} {action} {v:#010x} {errors} {st(e['Status'])}"
    return f"{head} {st(e['Status'])}"


def probe_ids(slot):
    # MtkSensorProbe initializes the candidate IDs to UINT32_MAX. An ID
    # read from an unsupported part does not identify the last address tried.
    return ", ".join("unread" if v == 0xFFFFFFFF else f"{v:#x}"
                     for v in (slot["ProbedId0"], slot["ProbedId1"]))


def hints(r):
    out = []
    flags = r["Flags"]
    if r["Reason"] == 7:
        out.append(f"last saved marker before {stage(r['StageNow'])}, completion unknown")
    if r["FailStatus"]:
        out.append(f"failed in {stage(r['FailStage'])} with {st(r['FailStatus'])}")
    expected = {(5, 9, 2), (7, 9, 2)}
    if r["Version"] == 2:
        expected.add((9, 13, 3))
    connections = (r["I2cCount"], r["GpioCount"], r["FunctionCount"])
    if r["MemoryCount"] != 6 or connections not in expected:
        out.append("unexpected camera hub ACPI resources")
    if r["LeaseStatus"] and r["StageMask"] & (1 << 5):
        out.append(f"the SPM CAM lease failed ({st(r['LeaseStatus'])}): MtkSpm too old or not started")
    for i, s in enumerate(r["Slots"]):
        if i == 2 and not flags & 0x200:
            continue
        if not s["Probe"] & 0xFF and r["StageMask"] & (1 << 7):
            out.append(f"{SLOTS[i]} sensor not identified, candidate IDs {probe_ids(s)}")
        elif r["Version"] == 2 and s["Probe"] & 0xFF and not s["Reserved"]:
            out.append(f"{SLOTS[i]} sensor answered its chip ID and has no verified stream mode")
    soc = r["SocStage"]
    if soc >> 16 & 0xFF:
        out.append(f"SoC failed in {name(SOC_STAGES, soc >> 8 & 0xFF)}: "
                   f"{name(SOC_STATUS, soc >> 16 & 0xFF)} (value {r['SocFailedValue']:#x})")
    # Starts includes attempts which returned before CAMSV was even armed.
    # ISR counts span all slots, whereas SOF is reset on each capture.
    hs = r["HubStage"]
    failed_stage, status = (hs >> 8) & 0xFF, (hs >> 16) & 0xFF
    if (failed_stage == 9 and name(HUB_STATUS, status) in ("NoFrame", "NoSignal")
            and not r["Sofs"] and not r["IsrCalls"]):
        out.append("no camera interrupt recorded by the failed frame wait (check CAMSV2 GSIV and trigger)")
    if r["Errors"] or r["Overruns"]:
        out.append(f"CAMSV reported {r['Errors']} errors and {r['Overruns']} overruns "
                   f"(status {r['CamsvStatus']:#x})")
    return out


def report(r, f):
    p = lambda *a: print(*a, file=f)
    flags = [n for i, n in enumerate(FLAGS) if r["Flags"] >> i & 1]
    p(f"MtkCameraHub record #{r['Sequence']}, reason {name(REASONS, r['Reason'])}, "
      f"at {r['MsSinceBoot']} ms")
    p(f"  flags: {', '.join(flags) or 'none'}")
    reached = [stage(b) for b in range(32) if r["StageMask"] >> b & 1]
    p(f"  stage now {stage(r['StageNow'])}; reached: {', '.join(reached) or 'none'}")
    if r["FailStatus"]:
        p(f"  last failure: {stage(r['FailStage'])} {st(r['FailStatus'])}")
    p(f"  prepare {r['Prepares']}, D0 entry {r['D0Entries']}, D0 exit {r['D0Exits']}, "
      f"release {r['Releases']}; previous registry write {st(r['DiagWriteStatus'])}")
    p(f"resources: memory {r['MemoryCount']}, I2C {r['I2cCount']}, GPIO {r['GpioCount']}, "
      f"function config {r['FunctionCount']}; interrupt vector {r['InterruptVector']} flags "
      f"{r['InterruptFlags']:#x}; lease {st(r['LeaseStatus'])}; cache line {r['CacheLine']}")
    for i, s in enumerate(r["Slots"]):
        probe = s["Probe"]
        sensor = SENSORS.get(s["SensorId"], f"{s['SensorId']:#x}" if s["SensorId"] else "none")
        failed = s["Failed"]
        if not (r["StageMask"] & (1 << 7)) or (i == 2 and not (r["Flags"] & 0x200)):
            p(f"{SLOTS[i]}: no completed probe recorded")
            continue
        status = name(SENSOR_STATUS, probe >> 8 & 0xFF)
        if probe & 0xFF:
            p(f"{SLOTS[i]}: present {sensor} at {probe >> 16 & 0xFF:#04x}, "
              f"{name(BAYER, probe >> 24)}, {s['Size'] & 0xFFFF}x{s['Size'] >> 16}, "
              f"probe {status}, candidate IDs {probe_ids(s)}, route {route(s['Route'])}")
        else:
            p(f"{SLOTS[i]}: unidentified, probe {status}, candidate IDs {probe_ids(s)}")
        if failed:
            p(f"    sensor failure in {name(SENSOR_STEPS, failed & 0xFF)}: "
              f"{name(SENSOR_STATUS, failed >> 8 & 0xFF)} at register {failed >> 16:#06x}")
    hs, soc = r["HubStage"], r["SocStage"]
    active = name(SLOTS, r["Active"]) if r["Flags"] & 8 and r["Active"] >= 0 else "none"
    p(f"hub: active {active}, stage {name(HUB_STAGES, hs & 0xFF)}")
    # The slot byte is filled at the start of every attempt, including successful ones.
    if hs >> 16 & 0xFF:
        p(f"  failure on {name(SLOTS, hs >> 24)} at {name(HUB_STAGES, hs >> 8 & 0xFF)} "
          f"({name(HUB_STATUS, hs >> 16 & 0xFF)})")
    p(f"  SoC stage {name(SOC_STAGES, soc & 0xFF)}; failed {name(SOC_STAGES, soc >> 8 & 0xFF)} "
      f"{name(SOC_STATUS, soc >> 16 & 0xFF)} value {r['SocFailedValue']:#x}; "
      f"CAMSV status {r['CamsvStatus']:#x}")
    c = r["Capture"]
    p(f"  capture {'found' if c & 0xFF else 'not found'}: cam mux {c >> 8 & 0xFF}, IMGO layout "
      f"{c >> 16 & 0xFF}; route tries {r['Tries'] & 0xFFFF}, capture tries {r['Tries'] >> 16}")
    lines = [n for i, n in enumerate(LINES) if r["Lines"] >> i & 1]
    clocks = [n for i, n in enumerate(("rear MCLK", "front MCLK", "auxiliary MCLK"))
              if r["Lines"] >> (16 + i) & 1]
    p(f"  lines high: {', '.join(lines) or 'none'}; clocks on: {', '.join(clocks) or 'none'}")
    p(f"interrupts {r['IsrCalls']}, DPCs {r['DpcCalls']}; SOF {r['Sofs']}, DONE {r['Dones']}, "
      f"errors {r['Errors']}, overruns {r['Overruns']}")
    p(f"  frames published {r['Published']}, discarded {r['Discarded']}, resyncs {r['Resyncs']}, "
      f"no free buffer {r['NoBuffer']}, arm failures {r['ArmFailures']}, acquired {r['Acquired']}")
    p(f"  starts {r['Starts']} (failed {r['StartFailures']}), stops {r['Stops']}, "
      f"flash on {r['FlashOns']}")
    phys = ", ".join(f"{a:#010x}" for a in r["BufferPhysical"][:r["BufferCount"]])
    p(f"buffers: {r['BufferCount']} x {r['BufferBytes']} bytes{': ' + phys if phys else ''}")
    p(f"interface: references {r['InterfaceRefs']}, opens {r['Opens']}, closes {r['Closes']}")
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
    if "REG_BINARY" in text:
        text = text.split("REG_BINARY", 1)[1].split("\n", 1)[0]
    elif "hex:" in text:
        text = re.sub(r"\\\r?\n", "", text.split("hex:", 1)[1]).split("\n", 1)[0]
    digits = re.sub(r"[^0-9A-Fa-f]", "", text.replace("0x", ""))
    if len(digits) % 2:
        raise ValueError("odd number of hex digits")
    return bytes.fromhex(digits)


def from_hive(path):
    """(label, bytes, other values) for each MtkCameraHubDiag in an offline SYSTEM hive."""
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        sys.exit("--hive needs regipy (pip install regipy)")
    hive = RegistryHive(path)
    found = []
    for cs in hive.root.iter_subkeys():
        if not cs.name.lower().startswith("controlset"):
            continue
        for hid in HIDS:
            base = f"\\{cs.name}\\Enum\\ACPI\\{hid}"
            try:
                device = hive.get_key(base)
            except Exception:
                continue
            for instance in device.iter_subkeys():
                label = f"{base}\\{instance.name}"
                try:
                    key = hive.get_key(f"{label}\\Device Parameters")
                except Exception:
                    continue
                values = {v.name: v.value for v in key.iter_values(trim_values=False)}
                raw = values.pop(VALUE, None)
                if isinstance(raw, str):
                    raw = bytes.fromhex(raw)
                found.append((label, bytes(raw) if raw is not None else None, values))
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
            sys.exit("no camera hub Device Parameters key in this hive")
    else:
        if a.input == "-":
            text = sys.stdin.read()
        elif re.fullmatch(r"[0-9A-Fa-f\s]+", a.input) and len(a.input) >= 64:
            text = a.input
        else:
            with open(a.input, "rb") as f:
                raw = f.read()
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
