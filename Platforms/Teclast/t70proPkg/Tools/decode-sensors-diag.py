#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the Windows sensor hub driver's record (Windows/MtkSensors/Diagnostics.h).

On the tablet, in an administrator command prompt:
    reg query "HKLM\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\HANA67A0\\0\\Device Parameters\\MtkSensors" /v MtkSensorsDiag
or export the key with "reg export ... sensors.reg". Save the output in a
text file and run
    decode-sensors-diag.py dump.txt

The input may be the "reg query" line (one long hex string), a .reg export
("hex:53,4e,...", continuation lines allowed, UTF-16 or ASCII) or plain hex
bytes. Only the MtkSensorsDiag value is decoded.
"""
import re
import struct
import sys

MAGIC = 0x44534E53
LAYOUTS = {1: 0xA0, 2: 0xB0, 3: 0xC0, 4: 0xC8, 5: 0xE0, 6: 0x120}
STAGES = ["none", "resources mapped", "interrupt created", "READY answered", "memory shared",
          "time synchronised", "sensor list read", "calibration restored", "sensors created",
          "D0", "left D0", "released"]
SENSORS = ["accelerometer", "gyrometer", "magnetometer", "ambient light", "proximity", "pedometer",
           "orientation", "relative orientation", "geomagnetic orientation", "gravity", "linear acceleration",
           "simple device orientation", "Euler angles", "uncalibrated magnetic field",
           "uncalibrated gyroscope", "significant motion", "step detector", "tilt",
           "wake gesture", "uncalibrated acceleration", "glance gesture", "pick-up gesture",
           "stationary detection", "motion detection", "RGBW", "gyroscope temperature",
           "SAR proximity", "barometer", "hinge angle"]
# Diagnostic bit order is stable across the 12-, 20- and 29-type drivers.
HUB_BY_KIND = [1, 4, 2, 5, 8, 19, 11, 15, 20, 9, 10, 27, 3, 14, 16, 17, 18, 22, 23, 35,
               24, 25, 29, 30, 55, 56, 57, 6, 36]
HUB_TYPES = {1: "accelerometer", 2: "magnetometer", 3: "orientation", 4: "gyroscope", 5: "light",
             8: "proximity", 9: "gravity", 10: "linear acceleration", 11: "rotation vector",
             14: "magnetometer (uncalibrated)", 15: "game rotation vector", 16: "gyroscope (uncalibrated)",
             17: "significant motion", 18: "step detector", 19: "step counter",
             20: "geomagnetic rotation vector", 22: "tilt", 23: "wake gesture", 27: "device orientation",
             6: "pressure", 24: "glance gesture", 25: "pick-up gesture", 29: "stationary detection",
             30: "motion detection", 35: "accelerometer (uncalibrated)", 36: "hinge angle",
             55: "RGBW (T70)", 56: "gyroscope temperature (T70)", 57: "SAR (T70)"}
COMMANDS = {0: "DISABLE", 1: "ENABLE", 2: "FLUSH", 3: "CALI", 4: "CONFIG", 5: "SELFTEST",
            8: "MASK_NOTIFY", 9: "UNMASK_NOTIFY", 10: "TIMESYNC", 11: "SHARE_MEMORY"}
NOTIFIES = {0: "DATA", 1: "FULL", 2: "SUPER_DATA", 3: "SUPER_FULL", 4: "READY", 5: "LIST"}
STATUS = {0: "STATUS_SUCCESS", 0x80070005: "E_ACCESSDENIED", 0xC00000B5: "STATUS_IO_TIMEOUT", 0xC00000A3: "STATUS_DEVICE_NOT_READY",
          0xC0000186: "STATUS_DEVICE_PROTOCOL_ERROR", 0xC0000182: "STATUS_DEVICE_CONFIGURATION_ERROR",
          0xC000009A: "STATUS_INSUFFICIENT_RESOURCES", 0x80000011: "STATUS_DEVICE_BUSY",
          0x80070079: "HRESULT_FROM_WIN32(ERROR_SEM_TIMEOUT)",
          0xC000000D: "STATUS_INVALID_PARAMETER", 0xC00000E5: "STATUS_INTERNAL_ERROR",
          0xC00000BB: "STATUS_NOT_SUPPORTED"}


def parse(text):
    """Return the record bytes from reg query, .reg export or plain hex."""
    m = re.search(r"MtkSensorsDiag\s+REG_BINARY\s+([0-9A-Fa-f]+)", text)
    if m:
        return bytes.fromhex(m.group(1))
    m = re.search(r'"MtkSensorsDiag"\s*=\s*hex:((?:[0-9A-Fa-f]{2}\s*,?\s*\\?\s*)+)', text)
    if m:
        return bytes(int(x, 16) for x in re.findall(r"[0-9A-Fa-f]{2}", m.group(1)))
    return bytes(int(x, 16) for x in re.findall(r"\b[0-9A-Fa-f]{2}\b", text))


def status(value):
    value &= 0xFFFFFFFF
    return f"{value:#010x} {STATUS.get(value, '')}".rstrip()


def stage(value):
    return f"{value} {STAGES[value] if value < len(STAGES) else '?'}"


def sensors(mask):
    return ", ".join(n for b, n in enumerate(SENSORS) if mask >> b & 1) or "none"


def wire_types(d, offset):
    """Return set wire IDs from the three-word type bitset at offset."""
    words = struct.unpack_from("<III", d, offset)
    return [wire_id for wire_id in range(1, 69)
            if words[wire_id // 32] >> (wire_id % 32) & 1]


def format_wire_types(types):
    return ", ".join(f"{t} {HUB_TYPES.get(t, '?')}" for t in types) or "none"


def command(value, table):
    return f"type {value >> 8} ({HUB_TYPES.get(value >> 8, 'hub') if value >> 8 else 'hub'}) " \
           f"{table.get(value & 0xFF, value & 0xFF)}"


def decode(d):
    if len(d) < LAYOUTS[1]:
        sys.exit(f"{len(d)} bytes: the record needs at least {LAYOUTS[1]:#x} bytes")
    u32 = lambda o: struct.unpack_from("<I", d, o)[0]
    i32 = lambda o: struct.unpack_from("<i", d, o)[0]
    u64 = lambda o: struct.unpack_from("<Q", d, o)[0]
    magic, version, size = struct.unpack_from("<IHH", d, 0)
    print(f"magic {magic:#010x} ({'ok' if magic == MAGIC else 'NOT the record'}), version {version}, "
          f"bytes {size:#x}, writes {u32(8)}, tick {u32(0x9c)} ms")
    if size != LAYOUTS.get(version) or len(d) < size:
        sys.exit("invalid or truncated sensor diagnostic layout")
    print(f"stage {stage(u32(0x0c))}, status {status(u32(0x10))}")
    if u32(0x14):
        print(f"FIRST FAILURE: stage {stage(u32(0x14))}, status {status(u32(0x18))}")
    if version >= 6:
        listed = wire_types(d, 0x1c)
    else:
        listed = [t for t in range(96) if u32(0x1c + 4 * (t // 32)) >> (t % 32) & 1]
    print(f"hub list ({u32(0x74)} entries):", ", ".join(f"{t} {HUB_TYPES.get(t, '?')}" for t in listed) or "none")
    print("created:", sensors(u32(0x28)))
    if version >= 6:
        created = set(wire_types(d, 0xf4))
        reported = wire_types(d, 0x100)
        failed = wire_types(d, 0x10c)
        zero_gain = wire_types(d, 0xe8)
        last_type = u32(0x11c)
        print("created by wire type:", format_wire_types(sorted(created)))
        print("reported by wire type:", format_wire_types(reported))
        print("registration failed by wire type:", format_wire_types(failed))
        print("ever observed zero gain:", format_wire_types(zero_gain))
        print(f"sensor list requests {u32(0xe0)}, replies {u32(0xe4)}")
        print(f"last registration type {last_type} {HUB_TYPES.get(last_type, '?')}, "
              f"status {status(i32(0x118))}")
    else:
        created = {t for i, t in enumerate(HUB_BY_KIND) if u32(0x28) & (1 << i)}
    for label, types in (("listed without a Windows object", set(listed) - created),
                         ("existing objects absent from latest list", created - set(listed))):
        if types:
            print(label + ":", ", ".join(f"{t} {HUB_TYPES.get(t, '?')}" for t in sorted(types)))
    print("started:", sensors(u32(0x2c)))
    print("enabled on the hub:", sensors(u32(0x30)))
    print(f"interrupts {u32(0x34)}, acks {u32(0x38)}, ack timeouts {u32(0x3c)}, refused {u32(0x40)} "
          f"(last firmware status {i32(0x60)})")
    print(f"last control: {command(u32(0x64), COMMANDS)}; last notify: {command(u32(0x98), NOTIFIES)}")
    print(f"notifies {u32(0x44)} (data {u32(0x48)}), items {u32(0x4c)}, skipped {u32(0x50)}, "
          f"corrupt ring positions {u32(0x54)}, other dropped {u32(0x58)}, reports {u32(0x5c)}")
    print(f"READY wait {u32(0x68)} ms, SCP restarts {u32(0x90)}, D0 entries {u32(0x6c)}, D0 exits {u32(0x70)}, "
          f"calibration saves {u32(0x94)}")
    print(f"data ring {u64(0x78):#x}+{u32(0x80):#x}, aux {u64(0x88):#x}+{u32(0x84):#x}")
    if version >= 2:
        print(f"wake requested: {sensors(u32(0xa0))}")
        print(f"wake armed: {sensors(u32(0xa4))}, last arm {status(u32(0xa8))}, wake signals {u32(0xac)}")
    if version >= 3:
        print(f"SCP awake transactions {u32(0xb0)}, errors {u32(0xbc)}, "
              f"acquire {status(u32(0xb4))}, release {status(u32(0xb8))}")
    if version >= 4:
        print(f"SCP target open {status(u32(0xc0))}, acquire requests {u32(0xc4)}")
    if version >= 5:
        print(f"SCP READY sends {u32(0xc8)}, send status {status(u32(0xcc))}, header {u32(0xd0):#010x}, "
              f"pending after send {u32(0xd4):#010x}, after wait {u32(0xd8):#010x}, "
              f"inbound after wait {u32(0xdc):#010x}")
    print("counters are written when they reach a power of two; the last write may be older than the counts")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    raw = open(sys.argv[1], "rb").read()
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode("latin-1")
    decode(parse(text))


if __name__ == "__main__":
    main()
