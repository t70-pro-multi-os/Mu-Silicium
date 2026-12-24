#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode a synthetic MtkUsb Diag key from a hive, its log and text, offline."""
import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("usb_diag", HERE / "decode-usb-diag.py")
diag = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diag)


class HiveWriter:
    """Cells in one hive bin, offsets relative to the first bin like regf."""

    def __init__(self):
        self.bins = bytearray(b"hbin" + bytes(28))

    def cell(self, payload):
        offset = len(self.bins)
        size = (4 + len(payload) + 7) & ~7
        self.bins += struct.pack("<i", -size) + payload + bytes(size - 4 - len(payload))
        return offset

    def value(self, name, value):
        raw = name.encode("latin-1")
        if isinstance(value, int):
            fields = (0x80000004, value, 4)
        else:
            fields = (len(value), self.cell(value), 1)
        return self.cell(b"vk" + struct.pack("<HIIIHH", len(raw), *fields, 1, 0) + raw)

    def key(self, name, children=(), values=None):
        values = values or {}
        children = list(children)
        subkeys = self.cell(b"lf" + struct.pack("<H", len(children)) +
                            b"".join(struct.pack("<II", c, 0) for c in children)) if children else 0xFFFFFFFF
        table = self.cell(b"".join(struct.pack("<I", self.value(n, v)) for n, v in values.items())) \
            if values else 0xFFFFFFFF
        raw = name.encode("latin-1")
        body = bytearray(76)
        body[0:2] = b"nk"
        struct.pack_into("<H", body, 2, 0x20)
        struct.pack_into("<II", body, 20, len(children), 0)
        struct.pack_into("<II", body, 28, subkeys, 0xFFFFFFFF)
        struct.pack_into("<II", body, 36, len(values), table)
        struct.pack_into("<HH", body, 72, len(raw), 0)
        return self.cell(bytes(body) + raw)

    def hive(self, root, sequence):
        bins = self.bins + bytes(-len(self.bins) % 4096)
        struct.pack_into("<I", bins, 8, len(bins))
        base = bytearray(4096)
        base[0:4] = b"regf"
        struct.pack_into("<II", base, 4, sequence, sequence)
        struct.pack_into("<II", base, 0x24, root, len(bins))
        return bytes(base + bins)


def build(diag_values, control_set=1):
    w = HiveWriter()
    leaf = w.key("Diag", values=diag_values)
    parameters = w.key("Parameters", [leaf])
    usb = w.key("MtkUsb", [parameters])
    other = w.key("Other", values={"Start": 3})
    services = w.key("Services", [other, usb])
    sets = [w.key(f"ControlSet{n:03d}", [services] if n == control_set else []) for n in (1, 2)]
    select = w.key("Select", values={"Current": control_set, "Default": control_set})
    return w.hive(w.key("ROOT", sets + [select]), 7)


def log_entry(sequence, pages):
    refs = b"".join(struct.pack("<II", offset, len(page)) for offset, page in pages)
    body = refs + b"".join(page for _, page in pages)
    size = (40 + len(body) + 511) & ~511
    return (b"HvLE" + struct.pack("<IIIII", size, 0, sequence, 4096, len(pages)) + bytes(16) +
            body + bytes(size - 40 - len(body)))


def main():
    values = {"Stage": 0x01000000, "TcStage": 0x04020001, "TcLast": 0x05020698, "TcValue": 0x20,
              "TcPins": 0x01000202, "TcState": 2, "PrevStage": 0x07002f00, "Starts": 3,
              "D0Failed": 0xC00000A3, "VbusWait": 0x01005d01, "RouteHalt": 0x00010300,
              "IsrLastMask": 0x2f, "Note": b"x\x00", "TcPort": 0x0709010c, "TcPartner": 0x02020209,
              "TcVconn": 0x00030002}
    primary = build(values)
    later = build(dict(values, Stage=0x09000503))
    assert len(primary) == len(later)
    changed = [o for o in range(0x1000, len(primary), 4096) if primary[o:o + 4096] != later[o:o + 4096]]
    assert changed == [0x1000]

    found = diag.hive_diag(primary)
    assert found["Stage"] == 0x01000000 and found["TcLast"] == 0x05020698 and found["Note"] == b"x\x00"
    lines = "\n".join(diag.decode_driver(found))
    assert "Stage: 0x01000000 1 add" in lines
    assert "TcStage: 0x04020001 4 probe, state idle, TCPC start-ups 1" in lines
    assert "TcLast: 0x05020698 at 5 probe, status 2 NotReady, step 6 alert, register 0x98 VENDOR_ALERT" in lines
    assert "TcPins: 0x01000202 GPIO48 mode 0 out latch 0 level 0; GPIO86 mode 0 out latch 0 level 0" in lines
    assert "PrevStage: 0x07002f00 7 interrupts masked (firmware left L1INTM 0x002f, INTRUSBE 0x00)" in lines
    assert "D0Failed: 0xc00000a3 STATUS_DEVICE_NOT_READY" in lines
    assert "VbusWait: 0x01005d01 1 first D0 (session not up), DEVCTL 0x5d, path 1 Type-C source (hub)" in lines
    assert "RouteHalt: 0x00010300 source absent, path 3 Type-C only, CC 0" in lines
    assert "IsrLastMask: 0x0000002f TX,RX,USB common,DMA,QMU" in lines
    assert "TcValue: 0x20 (VENDOR_ALERT: Ra detach)" in lines
    assert ("TcPort: 0x0709010c role 0x07 (CC1 open, CC2 Rp, Rp default); CC_STATUS 0x09 "
            "(CC1 Ra, CC2 Rd); VCONN on; POWER_STATUS 0x0c (VBUS present,VBUS detection on)") in lines
    assert ("TcPartner: 0x02020209 last probe saw 2 VCONN sink (Rd+Ra, e.g. alternate mode adapter) "
            "(CC_STATUS 0x09: CC1 Ra, CC2 Rd); served 2 VCONN sink (Rd+Ra, e.g. alternate mode adapter) on CC2") in lines
    assert "TcVconn: 0x00030002 turned on 3, turned off 2 (on now)" in lines

    assert lines.index("PrevStage") < lines.index("D0Failed")

    # The CC sample that ended a probe, and a VCONN fault at release.
    other = "\n".join(diag.decode_driver({"TcLast": 0x05020c1d, "TcValue": 0x09}))
    assert "TcLast: 0x05020c1d at 5 probe, status 2 NotReady, step 12 attach, register 0x1d CC_STATUS" in other
    assert "TcValue: 0x09 (CC_STATUS: CC1 Ra, CC2 Rd)" in other
    other = "\n".join(diag.decode_driver({"TcLast": 0x0c02131f, "TcValue": 0x02, "TcPartner": 0x03000001}))
    assert "at 12 VCONN, status 2 NotReady, step 19 VCONN off, register 0x1f FAULT_STATUS" in other
    assert "TcValue: 0x02 (FAULT_STATUS: VCONN over-current)" in other
    assert "TcPartner: 0x03000001 last probe saw 3 cable (Ra only) (CC_STATUS 0x01: CC1 Ra, CC2 open)" in other
    other = "\n".join(diag.decode_driver({"TcLast": 0x05040e1a, "TcValue": 0x0d}))
    assert "step 14 final validation, register 0x1a ROLE_CONTROL" in other
    assert "TcValue: 0x0d (ROLE_CONTROL: CC1 Rp, CC2 open, Rp default)" in other

    # RECEIVE_DETECT is one byte. A failed read has no value to decode.
    other = "\n".join(diag.decode_driver({"TcLast": 0x05080c2f, "TcValue": 0xffff, "TcPartner": 0x03000004}))
    assert "status 8 Quarantined, step 12 attach, register 0x2f RECEIVE_DETECT" in other
    assert "TcValue: 0xffff (RECEIVE_DETECT read failed, no register value)" in other
    assert "cable (Ra only) (CC_STATUS 0x04: CC1 open, CC2 Ra)" in other
    assert diag.tc_value(0xffff, 0x05030c2f).endswith("no register value)")
    assert diag.tc_value(0x07, 0x05040c2f) == "0x07"
    assert diag.tc_value(0xffff) == "0xffff"

    counts = diag.parse_values("TcI2cRetry=3\nTcI2cStatus=0xc00000b5\nTcChipFault=0x202\n"
                               "TcOwnerErrors=1\nTcPdRecoveryRun=5\n"
                               "TcRaWait=6\nTcRaTimeout=4\nTcRaAttach=1\n")
    lines = "\n".join(diag.decode_driver(counts))
    assert "TcI2cRetry: 3 repeated HUSB311 transfers" in lines
    assert "TcI2cStatus: 0xc00000b5 STATUS_IO_TIMEOUT (last failed attempt)" in lines
    assert "TcChipFault: 0x00000202 FAULT_STATUS cleared 2 times: VCONN over-current" in lines
    assert "TcOwnerErrors: 1 failed charger queries, port served without them" in lines
    assert "TcPdRecoveryRun: 5 error recoveries with this partner (Type-C only)" in lines
    assert "TcRaWait: 6 probes waited for Rd after Ra alone" in lines
    assert "TcRaTimeout: 4 probes timed out after Ra alone" in lines
    assert "TcRaAttach: 1 sources enabled after Ra alone then stable Rd" in lines

    # Accessories: an audio accessory with its own VBUS, a debug accessory on
    # both CC pins, and the stopped port.
    other = "\n".join(diag.decode_driver({"TcStage": 0x0a070002, "TcState": 7, "TcAccessory": 0x01000105,
                                           "TcAccessories": 0x00020005, "TcAccessoryCalls": 0x00040001,
                                           "TcPartner": 0x04040305}))
    assert "TcStage: 0x0a070002 10 audio accessory (Rp stays, no VBUS), state audio accessory, TCPC start-ups 2" in other
    assert "TcState: 7 audio accessory" in other
    assert ("TcAccessory: 0x01000105 1 audio accessory, 0 orientation unknown, VBUS from the accessory, "
            "CC_STATUS 0x05 (CC1 Ra, CC2 Ra)") in other
    assert "TcAccessories: 0x00020005 accessories attached 2, published state 5" in other
    assert "TcAccessoryCalls: 0x00040001 client called 4 times, 1 over the callback time" in other
    assert ("TcPartner: 0x04040305 last probe saw 4 audio accessory (Ra+Ra) (CC_STATUS 0x05: CC1 Ra, CC2 Ra); "
            "served 4 audio accessory (Ra+Ra) on both CC pins") in other
    other = "\n".join(diag.decode_driver({"TcAccessory": 0x0200000a, "TcPartner": 0x0505030a}))
    assert "TcAccessory: 0x0200000a 2 debug accessory, 0 orientation unknown, CC_STATUS 0x0a (CC1 Rd, CC2 Rd)" in other
    assert "served 5 debug accessory (Rd+Rd) on both CC pins" in other
    other = "\n".join(diag.decode_driver({"TcAccessory": 0x00000200}))
    assert "TcAccessory: 0x00000200 0 none, 0 orientation unknown, port stopped, CC_STATUS 0x00 (CC1 open, CC2 open)" in other

    # USB Power Delivery: an adapter with a contract, its identity and
    # SVIDs, the counters and the last messages; then an error recovery.
    other = "\n".join(diag.decode_driver({
        "TcPd": 0x0702f001, "TcPdPdo": 0x26019032, "TcPdRdo": 0x1300c832, "TcPdError": 0,
        "TcPdResets": 0x01010002, "TcPdCounts": 0x00020201, "TcPdTx": 0x03000001,
        "TcPdId": 0xa80005ac, "TcPdProduct": 0x12ab0100, "TcPdCable": 0x180020c2,
        "TcPdSvids": 0xff010000, "TcPdSvids2": 0, "TcPdLog0": 0x80001161, "TcPdLog1": 0x00001242,
        "TcPdLog2": 0xd0000000, "TcPdLog3": 0x90001a4f, "TcPdLog4": 0x8000a5a1, "TcPdLog7": 0}))
    assert "TcPd: 0x0702f001 7 source ready, PD 3.0, contract, source/DFP, VCONN source, started 1 times" in other
    assert ("TcPdPdo: 0x26019032 fixed 5000 mV 500 mA "
            "(dual-role data,USB communications,dual-role power)") in other
    assert ("TcPdRdo: 0x1300c832 position 1, operating 500 mA, maximum 500 mA "
            "(no USB suspend,USB communications)") in other
    assert "TcPdError: 0 (none)" in other
    assert "TcPdResets: 0x01010002 Hard Resets sent 1, received 1, Soft Resets 0, error recoveries 2" in other
    assert "TcPdCounts: 0x00020201 Source_Capabilities sent 2, contracts 2, swaps 1" in other
    assert "TcPdTx: 0x03000001 no GoodCRC 3, discarded 0, protocol errors 0, I/O errors 1" in other
    assert "TcPdId: 0xa80005ac VID 0x05ac, 5 alternate mode adapter, USB host" in other
    assert "TcPdProduct: 0x12ab0100 PID 0x12ab, bcdDevice 0x0100" in other
    assert "TcPdCable: 0x180020c2 VID 0x20c2, 3 passive cable" in other
    assert "TcPdSvids: 0xff010000 0xff01 DisplayPort" in other and "TcPdSvids2: 0x00000000 none" in other
    assert "TcPdLog0: 0x80001161 sent SOP Source_Capabilities, ID 0, PD 2.0, 1 objects" in other
    assert "TcPdLog1: 0x00001242 received SOP Request, ID 1, PD 2.0, 1 objects" in other
    assert "TcPdLog2: 0xd0000000 sent Hard Reset" in other
    assert "TcPdLog3: 0x90001a4f sent SOP' Vendor_Defined, ID 5, PD 2.0, 1 objects" in other
    assert "TcPdLog4: 0x8000a5a1 sent SOP Source_Capabilities_Extended, ID 2, PD 3.0, 2 objects" in other
    assert "TcPdLog7: 0 (empty)" in other
    other = "\n".join(diag.decode_driver({"TcLast": 0x0d080403, "TcPdError": 0x04080003,
                                           "TcPdPdo": 0x8b4190c8, "TcPd": 0x00010000}))
    assert ("TcLast: 0x0d080403 at 13 PD error recovery, reason 8 no response, "
            "in 4 source sending capabilities, detail 3") in other
    assert "TcPdError: 0x04080003 8 no response in 4 source sending capabilities, detail 3" in other
    assert "TcPdPdo: 0x8b4190c8 variable 5000-9000 mV 2000 mA" in other
    assert "TcPd: 0x00010000 0 off, PD 2.0, no contract, sink/UFP, started 0 times" in other
    # What led to a Hard Reset the partner sent, and the step times.
    other = "\n".join(diag.decode_driver({
        "TcPdHrAt": 0x0c018000, "TcPdHrError": 0x0c030000, "TcPdHrLog7": 0x00001161,
        "TcPdHrLog6": 0, "TcStepPeakUs": 31000, "TcQueryPeakUs": 2400, "TcOwnerDefers": 37, "TcOwnerBusy": 5}))
    assert "TcPdHrAt: 0x0c018000 received in 12 sink waiting for capabilities, Hard Reset count 0" in other
    assert ("TcPdHrError: 0x0c030000 3 timeout in 12 sink waiting for capabilities, detail 0 "
            "(before the Hard Reset)") in other
    assert "TcPdHrLog7: 0x00001161 received SOP Source_Capabilities, ID 0, PD 2.0, 1 objects" in other
    assert "TcPdHrLog6: 0 (empty)" in other
    assert "TcStepPeakUs: 31000 us longest USB-C step since start" in other
    assert "TcQueryPeakUs: 2400 us longest charger VBUS query since start" in other
    assert "TcOwnerDefers: 37 steps answered PD as a sink without calling BAT0" in other
    assert "TcOwnerBusy: 5 steps went on while a BAT0 charger poll held the owner" in other
    assert "TcPdHrAt: 0 (none)" in "\n".join(diag.decode_driver({"TcPdHrAt": 0}))
    # The longest transfer and where the last pipe fault was.
    other = "\n".join(diag.decode_driver({
        "MaxXferUs": 4120, "MaxXferEp": 0x05070103, "PeakXferEp": 0x00020002,
        "LastPipeFault": 0x37078103, "PrevStage": 0}))
    assert "MaxXferUs: 4120 us longest control or EP1 PIO transfer in the window" in other
    assert "MaxXferEp: 0x05070103 device 7, EP1 OUT interrupt, 5 timeout" in other
    assert "PeakXferEp: 0x00020002 device 2, EP0 OUT bulk, 0 ok" in other
    assert "LastPipeFault: 0x37078103 a pipe receive, device 7, EP1 IN interrupt, 7 protocol error" in other
    other = "\n".join(diag.decode_driver({"LastPipeFault": 0x20000000}))
    assert "LastPipeFault: 0x20000000 retiring an isochronous pipe, no endpoint" in other
    # As a sink: a charger's Rp 3.0 A on CC2 and a 9 V contract.
    other = "\n".join(diag.decode_driver({"TcState": 8, "TcStage": 0x0b080001, "TcSink": 0x03002003,
                                           "TcSinkInput": 0x23280708, "TcPartner": 0x0707020c,
                                           "TcLast": 0x0e020c1d, "TcValue": 0x0f}))
    assert "TcState: 8 sinking" in other
    assert "TcStage: 0x0b080001 11 sink (PD with a source), state sinking, TCPC start-ups 1" in other
    assert "TcSink: 0x03002003 source Rp 3.0 A, sink attaches 2, PD inputs 3" in other
    assert "TcSinkInput: 0x23280708 9000 mV 1800 mA" in other
    assert ("TcPartner: 0x0707020c last probe saw 7 source (Rp, e.g. a charger) (CC_STATUS 0x0c: "
            "CC1 Rp open, CC2 Rp 3.0 A); served 7 source (Rp, e.g. a charger) on CC2") in other
    assert "TcLast: 0x0e020c1d at 14 sink lease, status 2 NotReady, step 12 attach, register 0x1d CC_STATUS" in other
    assert "TcSinkInput: 0x00000000 Type-C current (no PD limit)" in "\n".join(
        diag.decode_driver({"TcSinkInput": 0}))

    # The newer entry is applied; an older one and one after a gap are not.
    page = later[0x1000:0x2000]
    stale = log_entry(6, [(0, b"\xff" * 4096)])
    newer = log_entry(7, [(0, page)])
    gap = log_entry(9, [(0, b"\xee" * 4096)])
    data, applied = diag.replay_logs(primary, [bytes(512) + stale + newer, bytes(512) + gap])
    assert applied == 1 and diag.hive_diag(data)["Stage"] == 0x09000503
    data, applied = diag.replay_logs(primary, [bytes(512) + log_entry(8, [(0, page)])])
    assert applied == 0 and data == primary

    # Text: reg query output and Name=Value lines.
    text = ("HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\MtkUsb\\Parameters\\Diag\n"
            "    TcLast    REG_DWORD    0x5020698\n    Starts    REG_DWORD    0x4\nStage=0x09000503\nTcPins: 16777730\n")
    assert diag.parse_values(text) == {"TcLast": 0x05020698, "Starts": 4, "Stage": 0x09000503, "TcPins": 0x01000202}

    # The command line, with the log files found next to the hive.
    with tempfile.TemporaryDirectory(prefix="usb-diag-test-") as directory:
        folder = Path(directory)
        (folder / "SYSTEM").write_bytes(primary)
        (folder / "SYSTEM.LOG1").write_bytes(bytes(512) + newer)
        (folder / "SYSTEM.LOG2").write_bytes(bytes(512))
        out = subprocess.run([sys.executable, str(HERE / "decode-usb-diag.py"), "--hive", str(folder / "SYSTEM")],
                             check=True, capture_output=True, text=True).stdout
        assert "2 log files, 1 newer log entries applied" in out and "Stage: 0x09000503 9 running" in out
        out = subprocess.run([sys.executable, str(HERE / "decode-usb-diag.py"), "--hive", str(folder / "SYSTEM"),
                              "--no-logs"], check=True, capture_output=True, text=True).stdout
        assert "0 log files" in out and "Stage: 0x01000000 1 add" in out
        (folder / "diag.txt").write_text(text)
        out = subprocess.run([sys.executable, str(HERE / "decode-usb-diag.py"), "--values", str(folder / "diag.txt")],
                             check=True, capture_output=True, text=True).stdout
        assert "4 values read" in out and "Stage: 0x09000503 9 running" in out
    print("USB Diag decoder: hive, log replay and text passed")


if __name__ == "__main__":
    main()
