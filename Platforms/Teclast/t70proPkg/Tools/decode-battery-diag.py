#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkBattery record (REG_BINARY MtkBatteryDiag).

The battery miniport keeps one versioned record under the BAT0 device's
Device Parameters key (Windows/MtkBattery/BatteryDiag.h has the layout). It
is written at start, at the first failed gauge snapshot (with each PRM call
tried on its own), when the battery becomes valid or is dropped, when the
charger state changes, every 10 minutes and at D0 exit. Either give the
value's bytes as hex, or read an offline SYSTEM hive:

    decode-battery-diag.py 4d425444...         hex on the command line
    decode-battery-diag.py dump.txt            a file: hex, "reg query"
                                               output, a .reg export
                                               (hex:..), or PowerShell's
                                               decimal byte list
    decode-battery-diag.py --hive SYSTEM       every ControlSet, every
                                               ACPI\\HANA67AE instance,
                                               with SYSTEM.LOG1/LOG2
                                               beside it replayed

On the device:
    reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\HANA67AE\\0\\Device Parameters" /v MtkBatteryDiag > battery.txt

--json prints the decoded fields as JSON instead of the report.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import struct
import sys

MAGIC = 0x4454424D
VERSION = 1
HID = "HANA67AE"
VALUE = "MtkBatteryDiag"
PROBE_ADDRESSES = [0x0D0A, 0x03A0, 0x03A4, 0x039A, 0x0FA8, 0x012A]

# (name, struct format) in BatteryDiag.h order.
FIELDS = [
    ("Magic", "I"), ("Version", "I"), ("Size", "I"), ("Sequence", "I"), ("Reason", "I"),
    ("Flags", "I"), ("MsSinceBoot", "I"), ("SamplesOk", "I"), ("SamplesFailed", "I"),
    ("ConsecutiveFailures", "I"), ("TagDrops", "I"), ("DegradedSamples", "I"),
    ("SnapshotResult", "I"), ("FirstFailureMs", "I"), ("FirstFailureResult", "I"),
    ("ProbeMs", "I"), ("ProbeVoltageResult", "I"), ("ProbeVoltageMv", "i"),
    ("ProbeTemperatureResult", "I"), ("ProbeTemperatureDeciC", "i"),
    ("ProbeCurrentRawResult", "I"), ("ProbeCurrentRaw", "I"), ("ProbeCurrentResult", "I"),
    ("ProbeCurrentUnits", "i"), ("ProbeAdcResult", "4I"), ("ProbeAdcRaw", "4I"),
    ("ProbeLeaseResult", "I"), ("ProbeReleaseResult", "I"), ("ProbeReadResult", "6I"),
    ("ProbeReadValue", "6I"), ("VoltageMv", "i"), ("CurrentMa", "i"), ("TemperatureDeciC", "i"),
    ("StateOfCharge10000", "i"), ("UiPercent", "i"), ("RemainingMahTenth", "i"),
    ("PowerState", "I"), ("StateFlags", "I"), ("CycleCount", "I"), ("AcState", "I"),
    ("ChargerState", "I"), ("ChargerResult", "I"), ("Limits", "I"), ("InputMa", "I"),
    ("ChargeMa", "I"), ("CvMv", "I"), ("VindpmMv", "I"), ("VbusMv", "I"), ("VsysMv", "I"),
    ("VbatMv", "I"), ("ChargeAdcMa", "I"), ("Regs", "28s"), ("Kicks", "I"), ("Polls", "I"),
    ("ReadFailures", "I"), ("WriteFailures", "I"), ("VerifyFailures", "I"), ("Bc12Runs", "I"),
    ("Input", "I"), ("InputSequence", "I"), ("InputVoltageMv", "I"), ("InputCurrentMa", "I"),
    ("Vbus", "I"), ("VbusSequence", "I"), ("VbusStatus", "I"), ("OtgMasks", "I"),
    ("PinSample", "I"), ("ClientBinds", "I"), ("LastBusStatus", "I"), ("WriteStatus", "I"),
    ("ClassStatus", "I"),
]
FORMAT = "<" + "".join(f for _, f in FIELDS)
SIZE = struct.calcsize(FORMAT)

REASONS = {1: "Prepare", 2: "D0Entry", 3: "FirstFailure", 4: "Probe", 5: "Valid",
           6: "TagDropped", 7: "Charger", 8: "Heartbeat", 9: "D0Exit", 10: "Release", 11: "PowerChanged"}
FLAGS = ["battery valid", "degraded (voltage only)", "charger resources", "charger active",
         "USB client bound", "boost on", "in D0", "port input reported"]
STATE_FLAGS = ["degraded", "temperature valid", "low voltage", "anchored", "charge completion contradicted by gauge"]
MALI = ["Ok", "Invalid", "Unsupported", "Busy", "Timeout", "Fault", "Offline"]
AC = ["unknown", "offline", "online"]
CHARGER_STATE = ["offline", "charging", "done", "not charging", "boosting", "fault"]
CHARGER_RESULT = ["Ok", "Invalid", "IoError", "Unsupported", "VerifyError"]
LIMITS = ["no input", "unclassified source", "temperature stop", "no temperature (500 mA)",
          "JEITA CV 4.288 V", "VBUS over-voltage", "PD hard reset", "PD contract",
          "PD above 90 %", "Type-C Rp", "BC1.2", "fallback after failed verify",
          "held (PD request pending)", "skin passive cooling"]
INPUT_KIND = ["none", "VBUS only", "Type-C", "PD fixed", "PD PPS"]
RP = ["none", "default", "1.5 A", "3.0 A"]
BC12 = ["unknown", "SDP", "CDP", "DCP", "non-standard"]
INPUT_FLAGS = ["sourcing", "data active", "hard reset", "unconstrained", "requesting"]
VBUS_STATE = ["off", "on", "adopted", "faulted"]
VBUS_REASON = ["none", "request", "unbind", "boost fault", "charger reset", "owner stop", "budget"]
OTG_STATE = ["uninitialized", "idle", "transition", "output enabled", "quarantined"]
OTG_STATUS = ["Success", "Invalid", "NotReady", "Busy", "IoError", "Conflict", "Unsupported",
              "Quarantined"]
VBUS_STAT = ["no input", "SDP", "CDP", "DCP", "HVDCP", "unknown adapter", "non-standard",
             "OTG"]
CHG_STAT = ["not charging", "pre-charge", "fast charge", "done"]
STATUS = {0: "SUCCESS", 0x103: "PENDING", 0xC000000D: "INVALID_PARAMETER",
          0xC00000A3: "DEVICE_NOT_READY", 0xC0000184: "INVALID_DEVICE_STATE",
          0xC000009C: "DEVICE_DATA_ERROR", 0xC00000B5: "IO_TIMEOUT", 0xC00000BB: "NOT_SUPPORTED",
          0xC000009A: "INSUFFICIENT_RESOURCES", 0xC000000E: "NO_SUCH_DEVICE",
          0xC0000010: "INVALID_DEVICE_REQUEST", 0xC0000034: "OBJECT_NAME_NOT_FOUND",
          0xC0000043: "SHARING_VIOLATION", 0xC0000022: "ACCESS_DENIED",
          0xC0000185: "IO_DEVICE_ERROR", 0xC0000182: "DEVICE_CONFIGURATION_ERROR",
          0xC000009D: "DEVICE_NOT_CONNECTED", 0x80000011: "DEVICE_BUSY",
          0xC0000186: "DEVICE_HARDWARE_ERROR", 0xC00002B6: "DEVICE_REMOVED",
          0xC0000225: "NOT_FOUND", 0xC0000002: "NOT_IMPLEMENTED"}


def name(table, value):
    return table[value] if 0 <= value < len(table) else str(value)


def mali(value):
    return name(MALI, value) if value != 0xFF else "not run"


def st(value):
    value &= 0xFFFFFFFF
    return f"{value:#010x} {STATUS.get(value, '')}".rstrip()


def bits(table, value):
    return ", ".join(n for i, n in enumerate(table) if value >> i & 1) or "none"


def signed(value):
    return value - (1 << 32) if value >= 1 << 31 else value


def decode(data):
    """Field dictionary of one record (raises ValueError if it is not one)."""
    if len(data) < 12:
        raise ValueError(f"{len(data)} bytes: too short for a record header")
    magic, version, size = struct.unpack_from("<III", data, 0)
    if magic != MAGIC:
        raise ValueError(f"magic {magic:#010x}, not MBTD")
    if version != VERSION or size < SIZE or len(data) < SIZE:
        raise ValueError(f"version {version}, size {size:#x}, {len(data)} bytes: unknown layout")
    values = struct.unpack_from(FORMAT, data, 0)
    record, index = {}, 0
    for field, fmt in FIELDS:
        count = int(fmt[:-1]) if fmt[:-1].isdigit() and fmt[-1] != "s" else 1
        if count > 1:
            record[field] = list(values[index:index + count])
        elif fmt.endswith("s"):
            record[field] = list(values[index])
        else:
            record[field] = values[index]
        index += count if fmt[-1] != "s" else 1
    for field in ("VbusStatus", "LastBusStatus", "WriteStatus", "ClassStatus"):
        record[field] = record[field] & 0xFFFFFFFF
    return record


def charger_registers(regs):
    reg0b, reg0c = regs[0x0B], regs[0x0C]
    lines = [" ".join(f"{v:02x}" for v in regs[:0x15])]
    lines.append(f"REG0B: {name(VBUS_STAT, reg0b >> 5)}, {name(CHG_STAT, reg0b >> 3 & 3)}, "
                 f"power good {'yes' if reg0b & 4 else 'no'}")
    faults = [n for b, n in ((0x80, "watchdog expired"), (0x40, "boost fault"),
                             (0x08, "battery over-voltage")) if reg0c & b]
    chrg = reg0c >> 4 & 3
    if chrg:
        faults.append(["", "input fault", "thermal shutdown", "safety timer"][chrg])
    ntc = reg0c & 7
    if ntc:
        faults.append(f"NTC {['', 'warm', 'cool', 'cold', 'hot', '5', '6', '7'][ntc]}")
    lines.append("REG0C: " + (", ".join(faults) or "no fault"))
    lines.append(f"REG00 {regs[0]:02x}: input limit {100 + 50 * (regs[0] & 0x3F)} mA"
                 f"{', HIZ' if regs[0] & 0x80 else ''}; REG04: charge {60 * (regs[4] & 0x7F)} mA; "
                 f"REG06: CV {3840 + 16 * (regs[6] >> 2)} mV; REG0D: VINDPM "
                 f"{2600 + 100 * (regs[0x0D] & 0x7F)} mV; REG03 {regs[3]:02x}: charge "
                 f"{'enabled' if regs[3] & 0x10 else 'disabled'}, boost {'on' if regs[3] & 0x20 else 'off'}; "
                 f"REG07 {regs[7]:02x}: watchdog {['off', '40 s', '80 s', '160 s'][regs[7] >> 4 & 3]}")
    pin = regs[0x17]
    lines.append(f"BC1.2 result {regs[0x15]}, tries {regs[0x18]}; GPIO48 written "
                 f"{'unknown' if pin == 0xFF else ('high (charge off)' if pin else 'low (charge on)')}")
    return lines


def hints(r):
    out = []
    if r["ClassStatus"]:
        out.append(f"BatteryClassInitializeDevice failed: {st(r['ClassStatus'])}.")
    if not r["Flags"] & 1:
        if r["FirstFailureResult"]:
            out.append(f"The gauge snapshot first failed with {mali(r['FirstFailureResult'])} "
                       f"at {r['FirstFailureMs']} ms; see the probe for the failing step.")
        elif r["SnapshotResult"] in (1, 6):
            out.append("PRM not reachable (Offline/Invalid): MtkSpm's PRM interface is "
                       "missing or the firmware handler is absent.")
    if r["ProbeMs"]:
        if r["ProbeVoltageResult"] == 0 and r["ProbeCurrentRawResult"] != 0:
            out.append("Voltage reads but the gauge current does not: the gauge path "
                       "(lease, trim/OTP or current latch) fails; temperature depends on it.")
        if r["ProbeLeaseResult"] not in (0, 0xFF):
            out.append(f"Gauge lease refused: {mali(r['ProbeLeaseResult'])} (Busy: another "
                       "client holds it; Fault: the broker quarantined the gauge).")
        if r["ProbeVoltageResult"] != 0:
            out.append(f"Even the plain battery voltage read fails ({mali(r['ProbeVoltageResult'])}): "
                       "AUXADC or the PRM transport.")
    if r["Flags"] & 2:
        out.append("Battery shown from voltage only (no current or temperature): charging "
                   "is limited to 500 mA input, 480 mA charge and CV 4.288 V.")
    if r["TagDrops"]:
        out.append(f"Battery removed from Windows {r['TagDrops']} times after failures.")
    if not r["Flags"] & 4:
        out.append("No charger resources on BAT0 (I2C 0x6A, GPIO48, GPIO86): gauge only, "
                   "the firmware's charger settings stay.")
    elif r["ChargerResult"] == 2:
        out.append(f"Charger register reads fail (bus status {st(r['LastBusStatus'])}).")
    elif r["ChargerResult"] == 3:
        out.append(f"REG14 {r['Regs'][0x14]:#04x} is not an SC89890H: the driver does not write it.")
    if r["VerifyFailures"]:
        out.append(f"{r['VerifyFailures']} programmed values did not read back; the "
                   "watchdog was left to expire to the charger defaults.")
    if r["Regs"][0x0C] & 0x80:
        out.append("Charger watchdog expired: the charger fell back to its defaults.")
    if r["WriteStatus"]:
        out.append(f"Previous registry write failed: {st(r['WriteStatus'])}.")
    return out


def report(r, out):
    p = lambda *a: print(*a, file=out)
    p(f"record {r['Sequence']}, reason {REASONS.get(r['Reason'], r['Reason'])}, "
      f"{r['MsSinceBoot']} ms since boot")
    p("flags:", bits(FLAGS, r["Flags"]))
    p(f"samples ok {r['SamplesOk']}, failed {r['SamplesFailed']} (consecutive "
      f"{r['ConsecutiveFailures']}), degraded {r['DegradedSamples']}, tag drops {r['TagDrops']}; "
      f"last snapshot {mali(r['SnapshotResult'])}; battery class {st(r['ClassStatus'])}")
    if r["FirstFailureMs"]:
        p(f"first failure {mali(r['FirstFailureResult'])} at {r['FirstFailureMs']} ms")
    if r["ProbeMs"]:
        p()
        p(f"PRM probe at {r['ProbeMs']} ms")
        p(f"  voltage      {mali(r['ProbeVoltageResult']):<8} {r['ProbeVoltageMv']} mV")
        p(f"  temperature  {mali(r['ProbeTemperatureResult']):<8} {r['ProbeTemperatureDeciC'] / 10:.1f} C")
        p(f"  current raw  {mali(r['ProbeCurrentRawResult']):<8} {r['ProbeCurrentRaw']:#06x}")
        p(f"  current      {mali(r['ProbeCurrentResult']):<8} {r['ProbeCurrentUnits'] / 10:.1f} mA")
        for i, label in enumerate(("battery", "thermistor", "chip temp", "BIF")):
            p(f"  ADC {label:<11}{mali(r['ProbeAdcResult'][i]):<8} {r['ProbeAdcRaw'][i]:#06x}")
        p(f"  gauge lease  {mali(r['ProbeLeaseResult'])}, release {mali(r['ProbeReleaseResult'])}")
        for address, result, value in zip(PROBE_ADDRESSES, r["ProbeReadResult"], r["ProbeReadValue"]):
            p(f"    {address:#06x}: {mali(result):<8} {value:#06x}")
    p()
    p(f"battery: {r['VoltageMv']} mV, {r['CurrentMa']} mA, "
      f"{r['TemperatureDeciC'] / 10:.1f} C, gauge {r['StateOfCharge10000'] / 100:.2f} %, "
      f"shown {r['UiPercent']} %, remaining {r['RemainingMahTenth'] / 10:.1f} mAh, "
      f"cycles {r['CycleCount']}")
    p(f"  power state {r['PowerState']:#x}, state flags {bits(STATE_FLAGS, r['StateFlags'])}, "
      f"ACAD {name(AC, r['AcState'])}")
    p()
    p(f"charger: {name(CHARGER_STATE, r['ChargerState'])}, last cycle "
      f"{name(CHARGER_RESULT, r['ChargerResult'])}; polls {r['Polls']}, watchdog kicks "
      f"{r['Kicks']}, read failures {r['ReadFailures']}, write failures {r['WriteFailures']}, "
      f"verify failures {r['VerifyFailures']}, BC1.2 runs {r['Bc12Runs']}")
    p(f"  target: input {r['InputMa']} mA, charge {r['ChargeMa']} mA, CV {r['CvMv']} mV, "
      f"VINDPM {r['VindpmMv']} mV; limits {bits(LIMITS, r['Limits'])}")
    p(f"  ADC: VBUS {r['VbusMv']} mV, VSYS {r['VsysMv']} mV, VBAT {r['VbatMv']} mV, "
      f"charge {r['ChargeAdcMa']} mA")
    for line in charger_registers(r["Regs"]):
        p("  " + line)
    i = r["Input"]
    p(f"  port report {r['InputSequence']}: {name(INPUT_KIND, i & 0xFF)}, Rp "
      f"{name(RP, i >> 8 & 0xFF)}, BC1.2 {name(BC12, i >> 16 & 0xFF)}, flags "
      f"{bits(INPUT_FLAGS, i >> 24)}; {r['InputVoltageMv']} mV {r['InputCurrentMa']} mA; "
      f"binds {r['ClientBinds']}")
    v = r["Vbus"]
    p(f"  boost: {name(VBUS_STATE, v & 0xFF)} ({name(VBUS_REASON, v >> 8 & 0xFF)}), core "
      f"{name(OTG_STATE, v >> 16 & 0xFF)} / {name(OTG_STATUS, v >> 24)}, sequence "
      f"{r['VbusSequence']}, status {st(r['VbusStatus'])}, owned {r['OtgMasks'] & 0xFF:#04x} "
      f"restored {r['OtgMasks'] >> 8 & 0xFF:#04x}")
    pins = r["PinSample"]
    if pins >> 24 == 1:
        for pin, byte in ((48, pins & 0xFF), (86, pins >> 8 & 0xFF)):
            p(f"  GPIO{pin}: mode {byte >> 4}, {'output' if byte & 2 else 'input'}, latch "
              f"{byte >> 2 & 1}, level {byte & 1}")
    p(f"  bus status {st(r['LastBusStatus'])}; previous record write {st(r['WriteStatus'])}")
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
    """(label, bytes, other values) for each MtkBatteryDiag in an offline SYSTEM hive.

    The hive is read with decode-usb-diag.py's reader, which needs no package
    and replays SYSTEM.LOG1/LOG2: a boot that ended in a crash leaves its last
    records there."""
    spec = importlib.util.spec_from_file_location(
        "usb_diag", Path(__file__).resolve().with_name("decode-usb-diag.py"))
    usb = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(usb)
    with open(path, "rb") as f:
        primary = f.read()
    logs = []
    for log in usb.find_logs(path):
        with open(log, "rb") as f:
            logs.append(f.read())
    hive = usb.Hive(usb.replay_logs(primary, logs)[0] if logs else primary)
    found = []
    for cs in hive.subkeys(hive.root()):
        cs_name = hive.key_name(cs)
        if not cs_name.lower().startswith("controlset"):
            continue
        # Keep earlier diagnostic records separate from the new BAT0 owner.
        for hid in (HID, "HANA679B"):
            base = f"\\{cs_name}\\Enum\\ACPI\\{hid}"
            device = hive.path(cs_name, "Enum", "ACPI", hid)
            if device is None:
                continue
            for instance in hive.subkeys(device):
                label = f"{base}\\{hive.key_name(instance)}"
                key = hive.child(instance, "Device Parameters")
                if key is None:
                    found.append((label, None, {}))
                    continue
                values = hive.values(key)
                raw = values.pop(VALUE, None)
                found.append((label, None if raw is None or isinstance(raw, int) else bytes(raw), values))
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
            sys.exit(f"no ACPI\\{HID} or legacy battery device in this hive")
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
            entry["error"] = f"no {VALUE} value (driver 0.1.5.0 or later writes it)"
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
