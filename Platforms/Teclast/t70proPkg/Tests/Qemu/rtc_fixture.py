# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Provide the stock RTC identity and probe runtime services on synthetic PMIC."""
import struct
import subprocess
import uuid

INITIAL = (2026, 1, 2, 3, 4, 5)
HANDOFF = 0x43F7F880
TIME_FORMAT = "<H6BHh4B"


def add_rtc_nodes(dtb, stock):
    bus = "/soc/pwrap@10026000"
    for node, properties in (
        (bus, ("compatible", "reg")),
        (bus + "/mt6366", ("compatible",)),
        (bus + "/mt6366/mt6358rtc", ("compatible",)),
    ):
        status = subprocess.run(["fdtget", str(stock), node, "status"], capture_output=True, text=True)
        assert not status.stdout.strip() or status.stdout.strip() in ("okay", "ok"), node
        subprocess.run(["fdtput", "-c", str(dtb), node], check=True)
        for name in properties:
            values = subprocess.check_output(["fdtget", "-t", "bx", str(stock), node, name], text=True).split()
            subprocess.run(["fdtput", "-t", "bx", str(dtb), node, name, *values], check=True)


def initial_words():
    year, month, day, hour, minute, second = INITIAL
    return zip(range(0x592, 0x5a0, 2), (second, minute, hour, day, 0, month, year - 1968))


def exercise_calendar(p, report):
    handlers = report["installed_acpi"]["tables"]["PRMT"]["handlers"]
    [rtc] = [handler for handler in handlers if handler["name"] == "MtkRtcPrmHandler"]
    parameter = int(rtc["acpi_parameter_buffer"], 16)
    assert struct.unpack("<4sIQ", p.r.memory(HANDOFF, 16)) == (b"T7RT", 32, parameter)
    assert p.r.memory(parameter, 8) == struct.pack("<4sI", b"PRMP", 32)
    scratch = p.scratch + 0x900
    ranges = scratch + 0x40
    p.write(scratch, struct.pack("<4sHH16sQQ", b"PRMC", 1, 0, uuid.UUID(rtc["guid"]).bytes_le, 0, ranges))
    p.write(ranges, struct.pack("<Q", 4) + b"".join(
        struct.pack("<QQI", base, base, size)
        for base, size in ((0x11270000, 0x3000), (0x10001000, 0x1000),
                           (0x10000000, 0x1000), (0x10026000, 0x1000))
    ))
    def invoke(command, value=bytes(16)):
        p.write(parameter + 8, struct.pack("<II16s", command, 0, value))
        status = p.call_address(int(rtc["address"], 16), "MtkUfsPrm", "MtkRtcPrmHandler", parameter, scratch)
        assert status == 0, ("RTC PRM", command, hex(status))
        return struct.unpack(TIME_FORMAT, p.r.memory(parameter + 16, 16))

    before = invoke(1)
    assert before[:6] == INITIAL and before[6:] == (1, 1, 0, 0, 0, 0, 0), before
    local = (2028, 2, 29, 3, 4, 5)
    invoke(2, struct.pack(TIME_FORMAT, *local, 0, 0, -540, 0, 0, 0, 0))
    after = invoke(1)
    expected = (2028, 2, 28, 18, 4, 5)
    assert after[:6] == expected, after

    system = p.read64(p.address("DxeCore", "gDxeCoreST"))
    assert p.read64(system + 96) == 0, "boot services still active"
    get_time = p.read64(p.read64(system + 88) + 24)
    efi_time = scratch + 0xC0
    p.write(efi_time, bytes(16))
    status = p.call_address(get_time, "RealTimeClockRuntimeDxe", "GetTime", efi_time, 0)
    assert status == 0, ("UEFI GetTime", hex(status))
    read_efi = struct.unpack("<H6BIhBB", p.r.memory(efi_time, 16))[:6]
    assert read_efi == expected, read_efi
    report["rtc_calendar"] = dict(initial_utc=before[:6], acpi_parameter_buffer=hex(parameter),
                                  set_local=local, set_time_zone=-540, prm_utc=after[:6], uefi_utc=read_efi)
