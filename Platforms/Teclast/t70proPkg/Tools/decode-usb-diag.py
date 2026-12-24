#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the USB records: the firmware's USB-C decision record and the
Windows driver's Diag key.

Driver (MtkUsb, Services\\MtkUsb\\Parameters\\Diag), offline from the Windows
partition:
    decode-usb-diag.py --hive Windows/System32/config/SYSTEM
reads the hive and, unless --no-logs, the SYSTEM.LOG1/SYSTEM.LOG2 next to
it, so values a stopped boot flushed but Windows did not yet write back to
the hive are included. Or from text, one value per line, as "Name=Value" or
as reg query prints it:
    decode-usb-diag.py --values diag.txt

Firmware: on the tablet, in the UEFI boot menu: EFI Shell, then
    dmem 43F7F400 C0
Copy the hex rows (a photo transcribed, or the shell's output) into a text
file and run
    decode-usb-diag.py dump.txt

Rows may be in the EFI Shell format ("00000000: 54 37 30 43 ...  *T70C...*")
or plain hex; only the address and the hex bytes are used. The layout is the
one TypecDiagWrite (Drivers/MusbHandoffDxe/MusbHandoffDxe.c) writes at
0x43F7F400; +0xB8..0xBA are the QMU takeover bytes and +0xBC..0xBF the Type-C
power-up result, +0xBB the charger's REG03 at power-up.
"""
import os
import re
import struct
import sys

STATUS = ["Success", "Invalid", "NotReady", "IoError", "Conflict", "Timeout",
          "Busy", "StaleToken", "Quarantined", "Pending"]
STATE = ["Uninitialized", "Idle", "Preparing", "Owned", "Cleaning", "Quarantined"]
STEP = {1: "guards", 2: "identity", 3: "VBUS 0 V", 4: "TCPC/power control", 5: "fault",
        6: "alert", 7: "saved fields", 8: "RX stop", 9: "CC open", 10: "quiet",
        11: "Rp advertised", 12: "attach", 13: "header", 14: "final validation",
        15: "plug orientation", 16: "Ra pin open", 17: "VCONN on", 18: "VCONN validation",
        19: "VCONN off", 20: "VBUS present (sink)"}
EXIT = {1: "releasing route", 2: "retry wait", 3: "sense read failed", 4: "contended, host up",
        5: "read failed, OTG not bound", 6: "read failed, holding", 7: "retained source live",
        8: "VBUS dip held", 9: "detach debounce", 10: "source not allowed yet",
        11: "source power on", 12: "VBUS up", 13: "waiting for VBUS",
        14: "route released", 15: "passive sense pending", 16: "sense woken",
        17: "VBUS present or detection off (not sourcing)", 18: "probe stepped",
        19: "TCPC power-up (stock start-up) run"}
WAKE = {1: "not settled/busy", 2: "lease", 3: "identity/power read failed",
        4: "VCONN path", 5: "passive VBUS sense", 6: "power status not handled"}
POWER_STAGE = {1: "token invalid", 2: "read failed", 3: "boost already on",
               4: "VBUS not at 0 V", 5: "pin read failed", 6: "pin owned",
               7: "GPIO86 left high", 8: "pin drive failed", 9: "source power failed"}
POWERUP_STEP = {1: "identity", 2: "front end", 3: "VCONN off", 4: "VBUS detection",
                5: "initialized wait", 6: "fault clear", 7: "alert clear",
                8: "vendor alert clear", 9: "done"}
PINS = [10, 99, 4, 104, 48, 86]


def efi(code):
    return f"{code & 0x7f}{' (error)' if code & 0x80 else ''}"


def name(table, value):
    return f"{value} {table.get(value, '?')}" if isinstance(table, dict) else \
        f"{value} {table[value] if value < len(table) else '?'}"


def parse(text):
    data = bytearray(0xC0)
    seen = 0
    for line in text.splitlines():
        m = re.match(r"\s*([0-9A-Fa-f]{8})\s*:?\s+((?:[0-9A-Fa-f]{2}[\s-]+){1,16})", line + " ")
        if not m:
            continue
        address = int(m.group(1), 16) & 0xFFF
        offset = address - 0x400 if address >= 0x400 else address
        for i, byte in enumerate(re.findall(r"[0-9A-Fa-f]{2}", m.group(2))[:16]):
            if 0 <= offset + i < len(data):
                data[offset + i] = int(byte, 16)
                seen += 1
    return bytes(data), seen


# MtkUsb Diag values (Windows/MtkUsb/Driver.c and TypecSource.h).
DRIVER_STAGE = {1: "add", 2: "prepare", 3: "D0 entry", 4: "take-over", 5: "core start",
                6: "adopted", 7: "interrupts masked", 8: "interrupt connected", 9: "running",
                10: "VBUS wait", 11: "route halt", 12: "session restart", 13: "resume",
                14: "D0 exit", 15: "D0 off", 16: "failed", 17: "released"}
TC_MARK = {0: "none", 1: "start", 2: "adopt", 3: "TCPC start-up", 4: "probe", 5: "enable (boost on next)",
           6: "sourcing", 7: "release", 8: "fault", 9: "stop", 10: "audio accessory (Rp stays, no VBUS)",
           11: "sink (PD with a source)"}
TC_STATE = ["stopped", "init", "idle", "probing", "sourcing", "releasing", "faulted", "audio accessory",
            "sinking"]
TC_WHERE = {0: "none", 1: "identity", 2: "pins", 3: "adopt", 4: "port", 5: "probe", 6: "enable",
            7: "disable", 8: "cleanup", 9: "restore", 10: "boost lost", 11: "TCPC start-up",
            12: "VCONN", 13: "PD error recovery", 14: "sink lease"}
# USB Power Delivery engine (Windows/MtkUsb/UsbPd.h).
PD_STATE = ["off", "error recovery", "source start-up", "source cable discovery",
            "source sending capabilities", "source waiting for Request", "source transition",
            "source ready", "source disabled (Type-C only)", "source Hard Reset", "source to default",
            "sink start-up", "sink waiting for capabilities", "sink Request sent", "sink transition",
            "sink ready", "sink disabled", "sink to default", "Soft Reset", "Discover Identity",
            "Discover SVIDs", "PR_Swap source off", "PR_Swap sink waiting for VBUS off",
            "PR_Swap new source on", "VCONN_Swap", "BIST test data"]
PD_REASON = {0: "none", 1: "I/O", 2: "transmit failed", 3: "timeout", 4: "unexpected message",
             5: "Hard Reset", 6: "port", 7: "Request", 8: "no response"}
SINK_RP = ["open", "default", "1.5 A", "3.0 A"]
PD_REVISION = {0: "1.0", 1: "2.0", 2: "3.0", 3: "reserved"}
PD_CONTROL = {1: "GoodCRC", 2: "GotoMin", 3: "Accept", 4: "Reject", 5: "Ping", 6: "PS_RDY",
              7: "Get_Source_Cap", 8: "Get_Sink_Cap", 9: "DR_Swap", 10: "PR_Swap", 11: "VCONN_Swap",
              12: "Wait", 13: "Soft_Reset", 14: "Data_Reset", 15: "Data_Reset_Complete",
              16: "Not_Supported", 17: "Get_Source_Cap_Extended", 18: "Get_Status", 19: "FR_Swap",
              20: "Get_PPS_Status", 21: "Get_Country_Codes"}
PD_DATA = {1: "Source_Capabilities", 2: "Request", 3: "BIST", 4: "Sink_Capabilities",
           5: "Battery_Status", 6: "Alert", 7: "Get_Country_Info", 15: "Vendor_Defined"}
PD_EXTENDED = {1: "Source_Capabilities_Extended", 2: "Status", 3: "Get_Battery_Cap",
               4: "Get_Battery_Status", 5: "Battery_Capabilities", 6: "Get_Manufacturer_Info",
               7: "Manufacturer_Info", 14: "Country_Codes"}
PD_FRAME = {0: "SOP", 1: "SOP'", 2: "SOP''"}
SVID = {0xff00: "PD SID", 0xff01: "DisplayPort", 0x8087: "Thunderbolt", 0x05ac: "Apple"}
PD_PRODUCT = {0: "undefined", 1: "PDUSB hub", 2: "PDUSB peripheral", 3: "PSD", 5: "alternate mode adapter",
              6: "VCONN-powered device"}
CABLE_PRODUCT = {0: "undefined", 3: "passive cable", 4: "active cable"}
# HUSB311 core partner classes (MTK_HUSB311_TYPEC_PARTNER_*).
PARTNER = {0: "none", 1: "sink (Rd)", 2: "VCONN sink (Rd+Ra, e.g. alternate mode adapter)",
           3: "cable (Ra only)", 4: "audio accessory (Ra+Ra)", 5: "debug accessory (Rd+Rd)",
           6: "looking (CC not valid yet)", 7: "source (Rp, e.g. a charger)", 0xff: "reserved CC state"}
ROLE_CC = ["Ra", "Rp", "Rd", "open"]
SRC_CC = ["open", "Ra", "Rd", "reserved"]
RP_LEVEL = ["default", "1.5 A", "3.0 A", "reserved"]
# MtkTypecAccessoryInterface.h state as MtkUsb publishes it.
ACCESSORY_KIND = {0: "none", 1: "audio accessory", 2: "debug accessory"}
ORIENTATION = {0: "orientation unknown", 1: "CC1", 2: "CC2"}
TCPC_REGISTER = {0x10: "ALERT", 0x11: "ALERT_HIGH", 0x19: "TCPC_CONTROL", 0x1a: "ROLE_CONTROL",
                 0x1c: "POWER_CONTROL",
                 0x1d: "CC_STATUS", 0x1e: "POWER_STATUS", 0x1f: "FAULT_STATUS", 0x23: "COMMAND",
                 0x2e: "MESSAGE_HEADER", 0x2f: "RECEIVE_DETECT", 0x90: "BMC", 0x95: "VCONN_CLIMITEN",
                 0x97: "VENDOR_STATUS", 0x98: "VENDOR_ALERT", 0x9b: "IDLE", 0xa1: "FILTER"}
VBUS_WAIT = {1: "first D0 (session not up)", 2: "route", 3: "resume", 4: "lost session"}
VBUS_LOST_AT = {1: "cold resume start", 2: "cold resume advance", 3: "controller reset",
                4: "route halt", 5: "lost session", 6: "session restart", 7: "resume", 8: "D0 exit"}
SOURCE = ["unknown", "absent", "ready"]
POWER_PATH = {0: "legacy", 1: "Type-C source (hub)", 2: "ID low, hub power (pogo)", 3: "Type-C only"}
RESTORE_STEP = {1: "signals", 2: "FIFO", 3: "idle interrupts", 4: "registers", 5: "FIFO restore",
                6: "port and state"}
NTSTATUS = {0: "STATUS_SUCCESS", 0xC0000001: "STATUS_UNSUCCESSFUL", 0xC00000A3: "STATUS_DEVICE_NOT_READY",
            0xC00000B5: "STATUS_IO_TIMEOUT", 0xC0000185: "STATUS_IO_DEVICE_ERROR",
            0xC000009C: "STATUS_DEVICE_DATA_ERROR",
            0xC0000184: "STATUS_INVALID_DEVICE_STATE", 0xC0000120: "STATUS_CANCELLED",
            0xC00000BB: "STATUS_NOT_SUPPORTED", 0x80000011: "STATUS_DEVICE_BUSY",
            0xC0000022: "STATUS_ACCESS_DENIED", 0xC000000D: "STATUS_INVALID_PARAMETER"}
WDF_POWER = {1: "D0", 2: "D1", 3: "D2", 4: "D3", 5: "D3Final", 6: "PrepareForHibernation",
             7: "Maximum"}
PORT_BITS = ["connection", "enable", "suspend", "overcurrent", "reset", None, None, None,
             "power", "low speed", "high speed"]
DEVCTL_BITS = ["SESSION", "HOSTREQ", "HOSTMODE", "VBUS0", "VBUS1", "LSDEV", "FSDEV", "BDEVICE"]
L1_GROUPS = {0: "TX", 1: "RX", 2: "USB common", 3: "DMA", 5: "QMU"}


def bits(value, names):
    return ",".join(n for b, n in enumerate(names) if n and value >> b & 1) or "none"


def ntstatus(value):
    return f"{value:#010x} {NTSTATUS.get(value, '')}".rstrip()


def tcpc_detail(where, detail):
    step, register = detail >> 8 & 0xff, detail & 0xff
    table = POWERUP_STEP if where == 11 else STEP
    return f"step {name(table, step)}, register {register:#04x} {TCPC_REGISTER.get(register, '')}".rstrip()


def driver_stage(value):
    stage, detail = value >> 24, value & 0xffffff
    text = f"{value:#010x} {name(DRIVER_STAGE, stage)}"
    if stage == 3:
        text += f" ({'first D0, ' if detail & 0x100 else ''}from {WDF_POWER.get(detail & 0xff, detail & 0xff)})"
    elif stage == 4:
        text += (f" (boot record {'valid' if detail & 0x100 else 'missing'}, "
                 f"path {name(POWER_PATH, detail & 0xff)})")
    elif stage in (5, 12):
        text += f" (DEVCTL {detail & 0xff:#04x} {bits(detail & 0xff, DEVCTL_BITS)})"
    elif stage in (6, 9):
        text += f" (port {bits(detail, PORT_BITS)})"
    elif stage == 7:
        text += f" (firmware left L1INTM {detail >> 8:#06x}, INTRUSBE {detail & 0xff:#04x})"
    elif stage == 10:
        text += f" ({name(VBUS_WAIT, detail >> 16)}, DEVCTL {detail & 0xff:#04x})"
    elif stage == 11:
        text += (f" (source {SOURCE[detail >> 16] if detail >> 16 < 3 else detail >> 16}, "
                 f"path {name(POWER_PATH, detail >> 8 & 0xff)}, CC {detail & 0xff})")
    elif stage in (13, 14):
        text += f" ({WDF_POWER.get(detail & 0xff, detail & 0xff)})"
    elif stage == 15:
        text += (f" ({WDF_POWER.get(detail & 0xff, detail & 0xff)}"
                 f"{', waiting for VBUS' if detail & 0x100 else ''}{', D0 exit FAILED' if detail & 0x8000 else ''})")
    elif stage == 16:
        text += f" (in {name(DRIVER_STAGE, detail)})"
    return text


def tc_stage(value):
    state = value >> 16 & 0xff
    return (f"{value:#010x} {name(TC_MARK, value >> 24)}, state "
            f"{TC_STATE[state] if state < len(TC_STATE) else state}, TCPC start-ups {value & 0xffff}")


def tc_last(value):
    if not value:
        return "0 (none)"
    where, status = value >> 24, value >> 16 & 0xff
    if where == 13:
        return (f"{value:#010x} at {name(TC_WHERE, where)}, reason {name(PD_REASON, status)}, "
                f"in {name(PD_STATE, value >> 8 & 0xff)}, detail {value & 0xff}")
    text = f"{value:#010x} at {name(TC_WHERE, where)}, status {name(STATUS, status)}"
    if where in (4, 5, 8, 9, 11, 12, 14):
        text += f", {tcpc_detail(where, value & 0xffff)}"
    else:
        text += f", detail {value & 0xffff:#06x}"
    return text


def role(value):
    text = f"CC1 {ROLE_CC[value & 3]}, CC2 {ROLE_CC[value >> 2 & 3]}, Rp {RP_LEVEL[value >> 4 & 3]}"
    return text + (", DRP" if value & 0x40 else "") + (", reserved bit 7" if value & 0x80 else "")


def cc_status(value, sink=False):
    """CC_STATUS as a source sees it (Rp presented on the pin), or as a sink
    (Rd presented: the source's Rp)."""
    if sink:
        text = f"CC1 Rp {SINK_RP[value & 3]}, CC2 Rp {SINK_RP[value >> 2 & 3]}"
    else:
        text = f"CC1 {SRC_CC[value & 3]}, CC2 {SRC_CC[value >> 2 & 3]}"
    if value & 0x10:
        text += ", connect result"
    if value & 0x20:
        text += ", looking for a connection"
    return text + (", reserved bits" if value & 0xc0 else "")


def power_status(value):
    names = ["sink VBUS", "VCONN present", "VBUS present", "VBUS detection on", "VBUS source",
             "high voltage", "TCPC initializing", "debug accessory"]
    return bits(value, names)


TCPC_VALUE = {
    0x19: lambda v: f"plug orientation {'VCONN on CC1' if v & 1 else 'VCONN on CC2'}"
                    + (", BIST" if v & 2 else ""),
    0x1a: role, 0x1d: cc_status, 0x1e: power_status,
    0x1c: lambda v: f"VCONN {'on' if v & 1 else 'off'}",
    0x1f: lambda v: bits(v, ["I2C error", "VCONN over-current", "VBUS over-voltage", "VBUS over-current",
                            "forced discharge", "auto discharge", "force off VBUS", "all registers reset"]),
    0x98: lambda v: bits(v, ["wake-up", "VBUS 80", None, None, None, "Ra detach"]),
    0x9b: lambda v: f"auto idle {'on' if v & 8 else 'off'}",
}


def tc_value(value, last=None):
    """The value read at the register TcLast names."""
    text = f"{value:#04x}"
    if last is None or not last or last >> 24 not in (4, 5, 8, 9, 11, 12, 14):
        return text
    register = last & 0xff
    if last >> 24 == 5 and register == 0x2f and value == 0xffff:
        return text + " (RECEIVE_DETECT read failed, no register value)"
    if register in TCPC_VALUE:
        text += f" ({TCPC_REGISTER.get(register, hex(register))}: {TCPC_VALUE[register](value)})"
    return text


def tc_port(value):
    r, cc, power, status = value >> 24, value >> 16 & 0xff, value >> 8 & 0xff, value & 0xff
    return (f"{value:#010x} role {r:#04x} ({role(r)}); CC_STATUS {cc:#04x} ({cc_status(cc)}); "
            f"VCONN {'on' if power & 1 else 'off'}; POWER_STATUS {status:#04x} ({power_status(status)})")


def tc_partner(value):
    seen, served, pin, cc = value >> 24, value >> 16 & 0xff, value >> 8 & 0xff, value & 0xff
    text = (f"{value:#010x} last probe saw {name(PARTNER, seen)} "
            f"(CC_STATUS {cc:#04x}: {cc_status(cc, seen == 7)})")
    if served:
        text += f"; served {name(PARTNER, served)} on " + ("both CC pins" if pin == 3 else f"CC{pin}")
    return text


def tc_accessory(value):
    kind, orientation, flags, cc = value >> 24, value >> 16 & 0xff, value >> 8 & 0xff, value & 0xff
    text = f"{value:#010x} {name(ACCESSORY_KIND, kind)}, {name(ORIENTATION, orientation)}"
    text += "".join(f", {n}" for bit, n in ((1, "VBUS from the accessory"), (2, "port stopped")) if flags & bit)
    if flags & ~3:
        text += f", flags {flags:#04x}"
    return text + f", CC_STATUS {cc:#04x} ({cc_status(cc)})"


def tc_pins(value):
    if value >> 24 != 0x01:
        return f"{value:#010x} (no sample)"
    out = []
    for pin, byte in ((48, value & 0xff), (86, value >> 8 & 0xff)):
        out.append(f"GPIO{pin} mode {byte >> 4} {'out' if byte & 2 else 'in'} latch {byte >> 2 & 1} "
                   f"level {byte & 1}")
    return f"{value:#010x} " + "; ".join(out)


def pd_header(header):
    """A PD message header: the message, its ID, revision and roles."""
    kind, count = header & 0x1f, header >> 12 & 7
    if header & 0x8000:
        message = PD_EXTENDED.get(kind, f"extended {kind}")
    elif count:
        message = PD_DATA.get(kind, f"data {kind}")
    else:
        message = PD_CONTROL.get(kind, f"control {kind}")
    text = f"{message}, ID {header >> 9 & 7}, PD {PD_REVISION[header >> 6 & 3]}"
    return text + (f", {count} objects" if count else "")


def pd_log(value):
    if not value:
        return "0 (empty)"
    way = "sent" if value >> 31 else "received"
    frame = value >> 28 & 7
    if frame == 5:
        return f"{value:#010x} {way} Hard Reset"
    return f"{value:#010x} {way} {PD_FRAME.get(frame, frame)} {pd_header(value & 0xffff)}"


def pdo(value):
    """A power data object."""
    kind = value >> 30
    if kind == 0:
        text = f"{value:#010x} fixed {(value >> 10 & 0x3ff) * 50} mV {(value & 0x3ff) * 10} mA"
        flags = bits(value >> 25 & 0x1f, ["dual-role data", "USB communications", "unconstrained",
                                          "USB suspend", "dual-role power"])
        return text + ("" if flags == "none" else f" ({flags})")
    if kind == 1:
        return (f"{value:#010x} battery {(value >> 10 & 0x3ff) * 50}-{(value >> 20 & 0x3ff) * 50} mV "
                f"{(value & 0x3ff) * 250} mW")
    if kind == 2:
        return (f"{value:#010x} variable {(value >> 10 & 0x3ff) * 50}-{(value >> 20 & 0x3ff) * 50} mV "
                f"{(value & 0x3ff) * 10} mA")
    return (f"{value:#010x} programmable {(value >> 8 & 0xff) * 100}-{(value >> 17 & 0xff) * 100} mV "
            f"{(value & 0x7f) * 50} mA")


def rdo(value):
    """A fixed or variable request data object."""
    if not value:
        return "0 (none)"
    flags = bits(value >> 24 & 0xf, ["no USB suspend", "USB communications", "capability mismatch",
                                     "GiveBack"])
    text = (f"{value:#010x} position {value >> 28 & 0xf}, operating {(value >> 10 & 0x3ff) * 10} mA, "
            f"maximum {(value & 0x3ff) * 10} mA")
    return text + ("" if flags == "none" else f" ({flags})")


def tc_pd(value):
    state = value >> 24
    text = (f"{value:#010x} {name(PD_STATE, state)}, PD {PD_REVISION.get(value >> 16 & 0xff, '?')}, "
            f"{'contract' if value >> 15 & 1 else 'no contract'}, "
            f"{'source' if value >> 13 & 1 else 'sink'}/{'DFP' if value >> 12 & 1 else 'UFP'}")
    return text + (", VCONN source" if value >> 14 & 1 else "") + f", started {value & 0xfff} times"


def pd_error(value):
    if not value:
        return "0 (none)"
    return (f"{value:#010x} {name(PD_REASON, value >> 16 & 0xff)} in {name(PD_STATE, value >> 24)}, "
            f"detail {value & 0xffff}")


def pd_identity(value):
    if not value:
        return "0 (none)"
    text = f"{value:#010x} VID {value & 0xffff:#06x}, {name(PD_PRODUCT, value >> 27 & 7)}"
    text += "".join(f", {n}" for bit, n in ((31, "USB host"), (30, "USB device"), (26, "modal"))
                    if value >> bit & 1)
    return text


def svids(value):
    out = [f"{v:#06x} {SVID.get(v, '')}".rstrip() for v in (value >> 16, value & 0xffff) if v]
    return f"{value:#010x} " + (", ".join(out) if out else "none")


MUSB_STATUS = ["ok", "invalid", "unsupported", "not ready", "busy", "timeout", "stall",
               "protocol error", "buffer overflow", "disconnected", "I/O error", "cancelled"]
EP_TYPE = ["control", "isochronous", "bulk", "interrupt"]
PIPE_FAULT_SITE = {1: "closing a pipe", 2: "retiring an isochronous pipe", 3: "a pipe receive",
                   4: "opening a pipe", 5: "a fault with no URB waiting"}


def ep_id(value):
    """Driver.c UsbEpId: status << 24 | device << 16 | endpoint << 8 | type."""
    ep = value >> 8 & 0xff
    return (f"device {value >> 16 & 0xff}, EP{ep & 0xf} {'IN' if ep & 0x80 else 'OUT'} "
            f"{EP_TYPE[value & 3] if value & 0xff < 4 else value & 0xff}, "
            f"{name(MUSB_STATUS, value >> 24 & 0xf)}")


def pd_hard_reset(value):
    if not value:
        return "0 (none)"
    return (f"{value:#010x} {'received' if value >> 16 & 1 else 'sent'} in "
            f"{name(PD_STATE, value >> 24)}, Hard Reset count {value & 0xff}")


def l1_groups(value):
    names = [f"{L1_GROUPS.get(b, 'bit%d' % b)}" for b in range(32) if value >> b & 1]
    return f"{value:#010x} {','.join(names) or 'none'}"


DRIVER_FIELDS = {
    "Stage": driver_stage, "PrevStage": driver_stage, "OlderStage": driver_stage,
    "D0FailedAt": driver_stage, "PrevD0FailedAt": driver_stage,
    "TcStage": tc_stage, "PrevTcStage": tc_stage, "OlderTcStage": tc_stage,
    "TcLast": tc_last,
    "TcState": lambda v: f"{v} {TC_STATE[v] if v < len(TC_STATE) else '?'}",
    "TcPins": tc_pins,
    "TcValue": tc_value,
    "TcPort": tc_port,
    "TcPartner": tc_partner,
    "TcI2cRetry": lambda v: f"{v} repeated HUSB311 transfers",
    "TcI2cStatus": lambda v: ntstatus(v) + " (last failed attempt)" if v else "0 (none failed)",
    "TcChipFault": lambda v: f"{v:#010x} FAULT_STATUS cleared {v >> 8} times" +
                             (f": {TCPC_VALUE[0x1f](v & 0xff)}" if v & 0xff else ""),
    "TcOwnerErrors": lambda v: f"{v} failed charger queries, port served without them",
    "TcPdRecoveryRun": lambda v: f"{v} error recoveries with this partner" +
                                 (" (Type-C only)" if v > 4 else ""),
    "TcRaWait": lambda v: f"{v} probes waited for Rd after Ra alone",
    "TcRaTimeout": lambda v: f"{v} probes timed out after Ra alone",
    "TcRaAttach": lambda v: f"{v} sources enabled after Ra alone then stable Rd",
    "TcVconn": lambda v: f"{v:#010x} turned on {v >> 16}, turned off {v & 0xffff}"
                         + (" (on now)" if (v >> 16) != (v & 0xffff) else ""),
    "TcAccessory": tc_accessory,
    "TcAccessories": lambda v: f"{v:#010x} accessories attached {v >> 16}, published state {v & 0xffff}",
    "TcAccessoryCalls": lambda v: f"{v:#010x} client called {v >> 16} times, {v & 0xffff} over "
                                  "the callback time",
    "TcSink": lambda v: (f"{v:#010x} source Rp {SINK_RP[v >> 24 & 3]}, sink attaches {v >> 12 & 0xfff}, "
                         f"PD inputs {v & 0xfff}"),
    "TcSinkInput": lambda v: (f"{v:#010x} " + (f"{v >> 16} mV {v & 0xffff} mA" if v >> 16 else
                                                 "Type-C current (no PD limit)")),
    "TcPd": tc_pd,
    "TcPdPdo": lambda v: pdo(v) if v else "0 (none)",
    "TcPdRdo": rdo,
    "TcPdError": pd_error,
    "TcPdResets": lambda v: (f"{v:#010x} Hard Resets sent {v >> 24}, received {v >> 16 & 0xff}, "
                             f"Soft Resets {v >> 8 & 0xff}, error recoveries {v & 0xff}"),
    "TcPdCounts": lambda v: (f"{v:#010x} Source_Capabilities sent {v >> 16}, contracts {v >> 8 & 0xff}, "
                             f"swaps {v & 0xff}"),
    "TcPdTx": lambda v: (f"{v:#010x} no GoodCRC {v >> 24}, discarded {v >> 16 & 0xff}, "
                         f"protocol errors {v >> 8 & 0xff}, I/O errors {v & 0xff}"),
    "TcPdId": pd_identity,
    "TcPdProduct": lambda v: f"{v:#010x} PID {v >> 16:#06x}, bcdDevice {v & 0xffff:#06x}" if v else "0 (none)",
    "TcPdCable": lambda v: (f"{v:#010x} VID {v & 0xffff:#06x}, {name(CABLE_PRODUCT, v >> 27 & 7)}"
                            if v else "0 (none)"),
    "TcPdCableVdo": lambda v: f"{v:#010x}" if v else "0 (none)",
    "TcPdSvids": svids, "TcPdSvids2": svids,
    "TcPdHrAt": pd_hard_reset,
    "TcPdHrError": lambda v: pd_error(v) + " (before the Hard Reset)" if v else "0 (none)",
    "TcStepPeakUs": lambda v: f"{v} us longest USB-C step since start (PD answers within 24-30 ms)",
    "TcQueryPeakUs": lambda v: f"{v} us longest charger VBUS query since start",
    "TcOwnerDefers": lambda v: f"{v} steps answered PD as a sink without calling BAT0",
    "TcOwnerBusy": lambda v: f"{v} steps went on while a BAT0 charger poll held the owner",
    "MaxXferUs": lambda v: f"{v} us longest control or EP1 PIO transfer in the window",
    "PeakMaxXferUs": lambda v: f"{v} us longest control or EP1 PIO transfer since start",
    "MaxXferEp": lambda v: f"{v:#010x} {ep_id(v)}" if v else "0 (none)",
    "PeakXferEp": lambda v: f"{v:#010x} {ep_id(v)}" if v else "0 (none)",
    "LastPipeFault": lambda v: (f"{v:#010x} {PIPE_FAULT_SITE.get(v >> 28, v >> 28)}, " +
                                (ep_id(v) if v >> 28 != 2 else "no endpoint")) if v else "0 (none)",
    "D0Failed": ntstatus, "PrevD0Failed": ntstatus, "D0ExitFailed": ntstatus,
    "UcxFailedAt": lambda v: f"{v:#010x} from {'D0' if v >> 24 == 1 else 'controller reset' if v >> 24 == 2 else v >> 24}, "
                             f"in {name(DRIVER_STAGE, v & 0xff)}",
    "VbusWait": lambda v: f"{v:#010x} {name(VBUS_WAIT, v >> 24)}, DEVCTL {v >> 8 & 0xff:#04x}, "
                          f"path {name(POWER_PATH, v & 0xff)}",
    "VbusLostAt": lambda v: f"{v:#010x} at {name(VBUS_LOST_AT, v >> 24)}, core status {v & 0xffffff}",
    "RouteHalt": lambda v: f"{v:#010x} source {SOURCE[v >> 16] if v >> 16 < 3 else v >> 16}, "
                           f"path {name(POWER_PATH, v >> 8 & 0xff)}, CC {v & 0xff}",
    "RestoreFailed": lambda v: f"{v:#010x} step {name(RESTORE_STEP, v >> 24)}, DEVCTL {v >> 8 & 0xff:#04x}, "
                               f"POWER {v & 0xff:#04x}",
    "IsrLastStatus": l1_groups, "IsrLastMask": l1_groups,
    "Devctl": lambda v: f"{v:#04x} {bits(v, DEVCTL_BITS)}",
    "Port": lambda v: f"{v:#06x} {bits(v, PORT_BITS)}",
    "Step": lambda v: f"{v:#x} " + {0x100: "first D0 done", 1: "no boot record and no clock",
                                     2: "take-over refused", 3: "session not up, retrying",
                                     4: "core start failed"}.get(v, ""),
}
for _index in range(8):
    DRIVER_FIELDS[f"TcPdLog{_index}"] = pd_log
    DRIVER_FIELDS[f"TcPdHrLog{_index}"] = pd_log
for _name in ("PrevVbusWait", "PrevVbusLostAt", "PrevRouteHalt", "PrevRestoreFailed",
              "PrevIsrLastStatus", "PrevIsrLastMask", "PrevUcxFailedAt"):
    DRIVER_FIELDS[_name] = DRIVER_FIELDS[_name[4:]]


def decode_driver(values):
    """Lines for a Diag key: the stage markers first, then everything by name."""
    lines = []
    for key in ("Stage", "TcStage", "PrevStage", "PrevTcStage", "OlderStage", "OlderTcStage", "Starts"):
        if key in values:
            lines.append(f"{key}: {DRIVER_FIELDS.get(key, lambda v: f'{v}')(values[key])}")
    for key in sorted(values, key=str.lower):
        if key in ("Stage", "TcStage", "PrevStage", "PrevTcStage", "OlderStage", "OlderTcStage", "Starts"):
            continue
        value = values[key]
        if key == "TcValue" and isinstance(value, int):
            lines.append(f"{key}: {tc_value(value, values.get('TcLast'))}")
        elif isinstance(value, int):
            lines.append(f"{key}: {DRIVER_FIELDS[key](value) if key in DRIVER_FIELDS else value}")
        else:
            lines.append(f"{key}: {value!r}")
    return lines


def parse_values(text):
    """Name=Value or reg query lines ("    Stage    REG_DWORD    0x9000503")."""
    values = {}
    for line in text.splitlines():
        m = re.match(r"\s*([A-Za-z0-9_]+)\s+REG_DWORD\s+(0x[0-9A-Fa-f]+|\d+)\s*$", line) or \
            re.match(r"\s*([A-Za-z0-9_]+)\s*[=:]\s*(0x[0-9A-Fa-f]+|\d+)\s*$", line)
        if m:
            values[m.group(1)] = int(m.group(2), 0)
    return values


class Hive:
    """A registry hive file, read only; enough to find keys and DWORD values."""

    def __init__(self, data):
        if data[:4] != b"regf":
            raise ValueError("not a registry hive (no regf signature)")
        self.data = bytes(data)

    def _u16(self, o):
        return struct.unpack_from("<H", self.data, o)[0]

    def _u32(self, o):
        return struct.unpack_from("<I", self.data, o)[0]

    def _cell(self, offset):
        o = 0x1000 + offset
        if offset == 0xFFFFFFFF or o + 4 > len(self.data):
            raise ValueError(f"cell {offset:#x} outside the hive")
        size = struct.unpack_from("<i", self.data, o)[0]
        size = -size if size < 0 else size
        if size < 8 or o + size > len(self.data):
            raise ValueError(f"cell {offset:#x} has a bad size")
        return o + 4

    def root(self):
        return self._key(self._u32(0x24))

    def _key(self, offset):
        o = self._cell(offset)
        if self.data[o:o + 2] != b"nk":
            raise ValueError(f"cell {offset:#x} is not a key")
        return o

    def key_name(self, o):
        n = self._u16(o + 72)
        raw = self.data[o + 76:o + 76 + n]
        return raw.decode("latin-1") if self._u16(o + 2) & 0x20 else raw.decode("utf-16-le")

    def _list(self, offset, depth=0):
        o = self._cell(offset)
        sig, n = self.data[o:o + 2], self._u16(o + 2)
        if sig in (b"lf", b"lh"):
            return [self._u32(o + 4 + 8 * i) for i in range(n)]
        if sig == b"li":
            return [self._u32(o + 4 + 4 * i) for i in range(n)]
        if sig == b"ri" and depth < 4:
            return [x for i in range(n) for x in self._list(self._u32(o + 4 + 4 * i), depth + 1)]
        raise ValueError(f"cell {offset:#x} is not a subkey list")

    def subkeys(self, o):
        """The subkeys of key o (cell offsets), in the hive's order."""
        if not self._u32(o + 20):
            return []
        return [self._key(offset) for offset in self._list(self._u32(o + 28))]

    def child(self, o, wanted):
        for key in self.subkeys(o):
            if self.key_name(key).lower() == wanted.lower():
                return key
        return None

    def path(self, *names):
        key = self.root()
        for part in names:
            key = self.child(key, part)
            if key is None:
                return None
        return key

    def values(self, o):
        count, offset, out = self._u32(o + 36), self._u32(o + 40), {}
        if not count or offset == 0xFFFFFFFF:
            return out
        table = self._cell(offset)
        for i in range(count):
            v = self._cell(self._u32(table + 4 * i))
            if self.data[v:v + 2] != b"vk":
                raise ValueError("value list entry is not a value")
            n, size, data_offset, kind = self._u16(v + 2), self._u32(v + 4), self._u32(v + 8), self._u32(v + 12)
            raw = self.data[v + 20:v + 20 + n]
            value_name = raw.decode("latin-1") if self._u16(v + 16) & 1 else raw.decode("utf-16-le")
            if size & 0x80000000:
                payload = struct.pack("<I", data_offset)[:size & 0x7FFFFFFF]
            else:
                d = self._cell(data_offset)
                payload = self.data[d:d + size]
            if kind == 4 and len(payload) == 4:
                out[value_name] = struct.unpack("<I", payload)[0]
            else:
                out[value_name] = payload
        return out


def replay_logs(primary, logs):
    """Apply the newer log entries (HvLE, Windows 8.1 and later) to a copy of the
    hive: what Windows flushed to SYSTEM.LOG1/LOG2 but had not yet written
    back. Returns (data, applied entries). Entries older than the hive, or
    after a gap in the sequence, are left out."""
    data = bytearray(primary)
    secondary = struct.unpack_from("<I", data, 8)[0]
    entries = []
    for log in logs:
        o = 512
        while o + 40 <= len(log) and log[o:o + 4] == b"HvLE":
            size, _, sequence, bins, count = struct.unpack_from("<IIIII", log, o + 4)
            if size < 40 + 8 * count or o + size > len(log) or size % 512:
                break
            pages, cursor = [], o + 40 + 8 * count
            for i in range(count):
                offset, length = struct.unpack_from("<II", log, o + 40 + 8 * i)
                pages.append((offset, log[cursor:cursor + length]))
                cursor += length
            if cursor > o + size:
                break
            entries.append((sequence, bins, pages))
            o += size
    applied, expected = 0, secondary
    for sequence, bins, pages in sorted(entries, key=lambda e: e[0]):
        if sequence < expected:
            continue
        if sequence != expected:
            break
        if len(data) < 0x1000 + bins:
            data.extend(bytes(0x1000 + bins - len(data)))
        for offset, page in pages:
            if 0x1000 + offset + len(page) > len(data):
                break
            data[0x1000 + offset:0x1000 + offset + len(page)] = page
        applied += 1
        expected = sequence + 1
    return bytes(data), applied


def find_logs(hive_path):
    folder, base = os.path.split(os.path.abspath(hive_path))
    names = {n.lower(): n for n in os.listdir(folder or ".")}
    return [os.path.join(folder, names[n]) for n in (base.lower() + ".log1", base.lower() + ".log2") if n in names]


def hive_diag(data):
    hive = Hive(data)
    select = hive.path("Select")
    current = hive.values(select).get("Current", 1) if select is not None else 1
    key = hive.path(f"ControlSet{current:03d}", "Services", "MtkUsb", "Parameters", "Diag")
    if key is None:
        raise ValueError(f"no ControlSet{current:03d}\\Services\\MtkUsb\\Parameters\\Diag in the hive")
    return hive.values(key)


def main_driver(argv):
    if argv[0] == "--values":
        values = parse_values(open(argv[1]).read())
        print(f"{len(values)} values read")
    else:
        primary = open(argv[1], "rb").read()
        logs = [] if "--no-logs" in argv else find_logs(argv[1])
        data, applied = replay_logs(primary, [open(p, "rb").read() for p in logs]) if logs else (primary, 0)
        try:
            values = hive_diag(data)
        except ValueError as error:
            if not applied:
                raise
            print(f"logs left out ({error}); the hive alone:")
            values, applied = hive_diag(primary), 0
        print(f"hive {argv[1]}: {len(logs)} log files, {applied} newer log entries applied")
    for line in decode_driver(values):
        print(line)


def main():
    if len(sys.argv) >= 3 and sys.argv[1] in ("--hive", "--values"):
        return main_driver(sys.argv[1:])
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    d, seen = parse(open(sys.argv[1]).read())
    u8 = lambda o: d[o]
    u16 = lambda o: struct.unpack_from("<H", d, o)[0]
    u32 = lambda o: struct.unpack_from("<I", d, o)[0]
    print(f"{seen} bytes read; magic {u32(0):#010x} ({'ok' if u32(0) == 0x43303754 else 'NOT the record'})")
    flags = u32(8)
    print(f"ticks {u32(4)}, last exit {name(EXIT, flags >> 24)}")
    print("flags:", ", ".join(n for b, n in enumerate(["OTG bound", "Type-C bound", "probe pending",
          "VBUS", "releasing", "retained source", "host bus connected", "pogo"]) if flags >> b & 1) or "none",
          f"| sense owned {flags >> 8 & 0x7f:#x} | device id {flags >> 16 & 0xff:#x}"
          f"{' | charger OTG_CONFIG put back to 0' if flags & 0x8000 else ''}")
    print(f"Type-C status {efi(u8(0x0c))}, core state {name(STATE, u8(0x0d))}, attached CC {u8(0x0e)}, "
          f"waiting for attach {u8(0x0f)}")
    if u8(0x13):
        print(f"last sample: ROLE {u8(0x10):#04x} CC {u8(0x11):#04x} POWER {u8(0x12):#04x}")
    print(f"first sample: ROLE {u8(0x14):#04x} CC {u8(0x15):#04x} POWER {u8(0x16):#04x} (valid {u8(0x17)})")
    print(f"ticks: loss {u8(0x18)}, read failures {u8(0x19)}, retry {u8(0x1a)}, sense {u8(0x1b)}, power {u8(0x1c)}")
    print(f"core last error {name(STATUS, u8(0x1d))}, probe failure {name(STATUS, u8(0x1e))}, "
          f"guard step {u8(0x1f)}")
    for title, o in (("first failure", 0x20), ("last diagnostic", 0x28)):
        print(f"{title}: step {name(STEP, u8(o))}, register {u8(o + 1):#04x}, guard flags {u8(o + 2):#04x}, "
              f"status {name(STATUS, u8(o + 3))}, value {u16(o + 4):#06x}, read {name(STATUS, u8(o + 6))}")
    g = u8(0x22)
    if g != 0xff:
        print("  guard flags (first failure):", ", ".join(f"{n}={'yes' if g >> b & 1 else 'NO'}" for b, n in enumerate(
            ["lease", "TCPC initialized", "VBUS detection on", "boost off", "VBUS 0 V",
             "MUSB session clear", "controller idle"])))
    print(f"expected ROLE {u8(0x27):#04x}, original ROLE {u8(0x2f):#04x}")
    v = d[0x30:0x38]
    print(f"VCONN path: POWER {v[0]:#04x} CC {v[1]:#04x} ROLE {v[2]:#04x} SC03 {v[3]:#04x} "
          f"CONTROL {v[4]:#04x} FAULT {v[5]:#04x} stage {v[6]} count {v[7]}")
    p = d[0x38:0x40]
    print(f"source power: SC03 {p[0]:#04x} POWER {p[1]:#04x} VENDOR97 {p[2]:#04x} GPIO48 {p[3]:#04x} "
          f"GPIO86 {p[4]:#04x} stage {name(POWER_STAGE, p[5])} count {p[6]}")
    w = d[0x40:0x44]
    print(f"sense wake: POWER {w[0]:#04x} stage {name(WAKE, w[1])} count {w[2]} status {efi(w[3])}")
    print(f"exit history ({u32(0x44)} changes):", ", ".join(
        f"{i}:{u16(0x48 + 2 * i)}" for i in range(32) if u16(0x48 + 2 * i)))
    count = u32(0x44)
    ring = [u32(0x88 + 4 * i) for i in range(8)]
    order = [(count - 8 + i) % 8 for i in range(8)] if count >= 8 else list(range(count))
    for i in order:
        e = ring[i]
        print(f"  exit {e >> 24:2} POWER {e >> 16 & 0xff:#04x} CC {e >> 8 & 0xff:#04x} ROLE {e & 0xff:#04x}"
              if e & 0xffffff != 0xeeeeee else f"  exit {e >> 24:2} (no sample)")
    f2 = u8(0xa8)
    print("handoff:", ", ".join(n for b, n in enumerate(["EndOfDxe", "pins bound", "device settled",
          "ready installed", "preparation failed", "OTG bound", "EndOfDxe observed", "route retiring"])
          if f2 >> b & 1) or "none", f"| retry: power bus {u8(0xa9)} board {u8(0xaa)} route {u8(0xab)}")
    print(f"bind: {' '.join(f'{x:#04x}' for x in d[0xac:0xb0])}")
    print("pins:", ", ".join(f"GPIO{p} mode {d[0xb0 + i]} {'out' if d[0xb6] >> i & 1 else 'in'}"
                             f"{'=1' if d[0xb7] >> i & 1 else '=0'}" for i, p in enumerate(PINS)))
    print(f"QMU: takeover {u8(0xb8):#04x}, exit boot services {u8(0xb9):#04x}, resets {u8(0xba)}")
    print(f"Type-C power-up: step {name(POWERUP_STEP, u8(0xbc))}, status {name(STATUS, u8(0xbd))}, "
          f"POWER at entry {u8(0xbe):#04x}, FAULT at entry {u8(0xbf):#04x}")
    sc = u8(0xbb)
    print(f"charger REG03 at power-up {sc:#04x}" + ("" if sc == 0xee else
          f" (OTG_CONFIG {'1: stale unless GPIO86 is high' if sc & 0x20 else '0'})"))


if __name__ == "__main__":
    main()
