# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Provide the stock RTC identity and probe runtime services on synthetic PMIC."""
import struct
import subprocess
import uuid

INITIAL = (2026, 1, 2, 3, 4, 5)
HANDOFF = 0x43F7F880
BOOT_ALARM = (2026, 1, 3, 6, 4, 5)
TIME_FORMAT = "<H6BHh4B"
PMIC_EVENTS_FORMAT = "<IHHII"
EFI_TIME_FORMAT = "<H6BIhBB"


def add_rtc_nodes(dtb, stock):
    bus = "/soc/pwrap@10026000"
    for node, properties in (
        (bus, ("compatible", "reg")),
        (bus + "/mt6366", ("compatible", "interrupt-parent", "interrupts")),
        (bus + "/mt6366/mt6358rtc", ("compatible",)),
        ("/soc/apirq@1000b000", ("compatible", "reg", "interrupts", "phandle")),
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


class WakeAlarm:
    def __init__(self, probe):
        self.probe = probe
        system = probe.read64(probe.address("DxeCore", "gDxeCoreST"))
        self.runtime = probe.read64(system + 88)
        self.get = probe.read64(self.runtime + 40)
        self.set = probe.read64(self.runtime + 48)
        self.time = probe.scratch + 0x9C0
        self.flags = probe.scratch + 0x9D0

    def arm(self, date, zone):
        self.probe.write(self.time, struct.pack(EFI_TIME_FORMAT, *date, 0, 0, zone, 0, 0))
        status = self.probe.call_address(self.set, "RealTimeClockRuntimeDxe", "SetWakeupTime", 1, self.time)
        assert status == 0, ("UEFI SetWakeupTime", hex(status))

    def query(self):
        self.probe.write(self.flags, bytes(2))
        status = self.probe.call_address(self.get, "RealTimeClockRuntimeDxe", "GetWakeupTime",
                                         self.flags, self.flags + 1, self.time)
        assert status == 0, ("UEFI GetWakeupTime", hex(status))
        return (tuple(self.probe.r.memory(self.flags, 2)),
                struct.unpack(EFI_TIME_FORMAT, self.probe.r.memory(self.time, 16))[:6])

    def disarm(self):
        status = self.probe.call_address(self.set, "RealTimeClockRuntimeDxe", "SetWakeupTime", 0, 0)
        assert status == 0, ("UEFI clear wakeup time", hex(status))


def exercise_boot_alarm(p, report):
    alarm = WakeAlarm(p)
    alarm.arm(BOOT_ALARM, 0)
    programmed = alarm.query()
    assert programmed == ((1, 0), BOOT_ALARM), programmed
    report["rtc_boot_alarm"] = dict(armed_flags=programmed[0], alarm_utc=programmed[1])


def exercise_calendar(p, report):
    alarm = WakeAlarm(p)
    carried_alarm = alarm.query()
    assert carried_alarm == ((1, 0), BOOT_ALARM), carried_alarm
    alarm.disarm()
    handlers = report["installed_acpi"]["tables"]["PRMT"]["handlers"]
    [rtc] = [handler for handler in handlers if handler["name"] == "MtkRtcPrmHandler"]
    parameter = int(rtc["acpi_parameter_buffer"], 16)
    assert struct.unpack("<4sIQQ", p.r.memory(HANDOFF, 24)) == (b"T7RT", 32, parameter, 1)
    report["rtc_pmic_route_handoff"] = {"address": hex(HANDOFF + 16), "ready": 1}
    assert p.r.memory(parameter, 8) == struct.pack("<4sI", b"PRMP", 32)
    scratch = p.scratch + 0x900
    ranges = scratch + 0x40
    p.write(scratch, struct.pack("<4sHH16sQQ", b"PRMC", 1, 0, uuid.UUID(rtc["guid"]).bytes_le, 0, ranges))
    p.write(ranges, struct.pack("<Q", 4) + b"".join(
        struct.pack("<QQI", base, base, size)
        for base, size in ((0x11270000, 0x3000), (0x10001000, 0x1000),
                           (0x10000000, 0x1000), (0x10026000, 0x1000))
    ))
    def invoke(command, value=bytes(16), result_format=TIME_FORMAT):
        p.write(parameter + 8, struct.pack("<II16s", command, 0, value))
        status = p.call_address(int(rtc["address"], 16), "MtkUfsPrm", "MtkRtcPrmHandler", parameter, scratch)
        assert status == 0, ("RTC PRM", command, hex(status))
        return struct.unpack(result_format, p.r.memory(parameter + 16, 16))

    before = invoke(1)
    assert before[:6] == INITIAL and before[6:] == (1, 1, 0, 0, 0, 0, 0), before
    local = (2028, 2, 29, 3, 4, 5)
    invoke(2, struct.pack(TIME_FORMAT, *local, 0, 0, -540, 0, 0, 0, 0))
    after = invoke(1)
    expected = (2028, 2, 28, 18, 4, 5)
    assert after[:6] == expected, after

    system = p.read64(p.address("DxeCore", "gDxeCoreST"))
    assert p.read64(system + 96) == 0, "boot services still active"
    get_time = p.read64(alarm.runtime + 24)
    efi_time = scratch + 0xC0
    p.write(efi_time, bytes(16))
    status = p.call_address(get_time, "RealTimeClockRuntimeDxe", "GetTime", efi_time, 0)
    assert status == 0, ("UEFI GetTime", hex(status))
    read_efi = struct.unpack(EFI_TIME_FORMAT, p.r.memory(efi_time, 16))[:6]
    assert read_efi == expected, read_efi
    report["rtc_calendar"] = dict(initial_utc=before[:6], acpi_parameter_buffer=hex(parameter),
                                  set_local=local, set_time_zone=-540, prm_utc=after[:6], uefi_utc=read_efi)

    alarm_local = (2028, 2, 29, 15, 4, 5)
    alarm.arm(alarm_local, -540)
    expected_alarm = (2028, 2, 29, 6, 4, 5)
    armed = alarm.query()
    assert armed == ((1, 0), expected_alarm), armed
    alarm.disarm()
    disarmed = alarm.query()
    assert disarmed == ((0, 0), expected_alarm), disarmed
    report["rtc_alarm"] = dict(carried_boot_alarm_utc=carried_alarm[1],
                               set_local=alarm_local, set_time_zone=-540,
                               armed_flags=armed[0], alarm_utc=armed[1], disarmed_flags=disarmed[0])

    # Inject both latched PMIC causes. This checks source service after the
    # firmware handoff without emulating AP interrupt delivery or OS wake.
    alarm.arm(alarm_local, -540)
    acquired = invoke(6, result_format=PMIC_EVENTS_FORMAT)
    route_token = acquired[-1]
    assert acquired == (0, 0, 0, 0, 0x80000001), acquired
    p.write(0x10026FF0, struct.pack("<I", 0x00050001))
    observed = invoke(3, result_format=PMIC_EVENTS_FORMAT)
    assert observed == (0x0C, 1, 5, 1, 0), observed
    serviced = invoke(4, struct.pack(PMIC_EVENTS_FORMAT, 0, 0, 0, 0, route_token), PMIC_EVENTS_FORMAT)
    assert serviced == (4, 0, 5, 3, 1), serviced
    assert alarm.query() == ((0, 1), expected_alarm)
    cleared = invoke(5, struct.pack(PMIC_EVENTS_FORMAT, 0, 0, 0, 0, serviced[-1]), PMIC_EVENTS_FORMAT)
    assert cleared == (4, 0, 5, 0, 0), cleared
    assert alarm.query() == ((0, 0), expected_alarm)
    released = invoke(7, struct.pack(PMIC_EVENTS_FORMAT, 0, 0, 0, 0, route_token), PMIC_EVENTS_FORMAT)
    assert released == acquired, released
    # The released RTC source stays gated even if another latch is injected.
    p.write(0x10026FF0, struct.pack("<I", 0x00050001))
    assert invoke(3, result_format=PMIC_EVENTS_FORMAT) == (4, 0, 5, 0, 0)
    report["pmic_rtc_service"] = dict(observed=observed, serviced=serviced, cleared=cleared,
                                      restored_route_token=route_token, key_latch_preserved=True,
                                      platform_wake_emulated=False)
