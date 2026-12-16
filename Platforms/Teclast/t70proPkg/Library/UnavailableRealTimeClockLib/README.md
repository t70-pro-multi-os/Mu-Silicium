# Stock RTC boot-time calendar provider

Historical directory name retained to avoid rebasing unrelated board DSC changes.
The selected RealTimeClockLib now supports best-effort `GetTime(Time, NULL)` before
ExitBootServices when the verified DT and existing PMIC-wrapper protocol are present.
Boot-time SetTime and the UEFI wakeup alarm use the same PWRAP protocol.
The calendar path writes its seven halfwords and commits them with WRTGR.

## Stock evidence

- effective DT: `/soc/pwrap@10026000`, `mediatek,mt6789-pwrap`, MMIO size 0x1000;
  child `mt6366` compatible `mediatek,mt6366`; child `mt6358rtc` compatible
  `mediatek,mt6358-rtc`. This is an internal MT6366 PMIC RTC, not an I2C RTC.
- `mt6397.ko`: `mt6366_devs` relocation at read-only data offset 0x7600 references
  `mt6358_rtc_resources` at 0x24d8, whose first resource is 0x0588..0x05c3.
- `rtc-mt6397.ko`: `mtk_rtc_read_time` at text 0x7bc, bulk read at 0x820 reads
  seven 16-bit values at base+0x0a. It reads seconds again at 0x874 and retries
  rollover. Masks: seconds/minutes 0x3f, hours/day 0x1f, month 0xf, year 0x7f;
  field 4 is weekday and skipped. Year conversion at 0x8b8 adds 68 to Linux's
  year-since-1900, hence 1968. No RTC write in this read function.
- This provider requires equal seconds (stricter than stock's rollover check),
  retries at most three snapshots, and rejects invalid Gregorian dates.

SHA256 of existing inputs (not copied into source):

- DT: `a3dd45e28ee284f1995374091eca9634f68c88dfddc5ecd27a37cdcc877dd391`
- MFD module: `becf4329aea9c0e64e8abbcd1f6022889a08d254cda5a8608648b93e850d0610`
- RTC module: `04bfab810f235e3132f47ce3a7e663665e3e96e63e7f168abe0b1ef7d23f0652`

## Windows ACPI clock

The MT6789 FADT advertises the absence of a PC CMOS RTC. The T70 Pro ACPI
namespace describes RTC0 with the ACPI000E time and alarm device ID and the
calendar capability. Both the UEFI time services and RTC0 use the same PMIC
calendar and the shared WACS2 lock in MtkUfsPrm.

RTC0 becomes present when the firmware confirms the stock DT and runtime
PWRAP mapping at BeforeExitBootServices. Its PRM buffer is in runtime memory
and is located through the boot handoff and the PRMT entry for the RTC handler.
The ACPI clock reports the platform's UTC calendar at one-second resolution.
The set method converts an explicit local UTC offset to UTC before committing
the calendar. The existing UEFI wrapper can report the same instant in its
recorded zone. [ACPI time and alarm device](https://uefi.org/specs/ACPI/6.6/09_ACPI_Defined_Devices_and_Device_Specific_Objects.html#time-and-alarm-device).
[Windows ACPI devices](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/acpi-defined-devices#control-method-time-and-alarm-device).

The QEMU calendar probe seeds PMIC register values, then calls the published
PRM handler and the UEFI clock after ExitBootServices. It checks that writing a
zoned time through PRM produces the same UTC calendar on both paths. It also
programs, reads and cancels a UEFI alarm through the runtime table.

## UEFI wakeup alarm

GetWakeupTime checks the MT6366 alarm comparator, the PMIC SCK pending bit,
and the power-on marker. It leaves the read-clear RTC interrupt register
untouched. SetWakeupTime programs the comparator date and the PDN2/SPAR
power-on date the stock driver writes for a scheduled start. Both dates
are read back before the valid and one-shot enable bits are committed.
Disabling first commits the alarm and power-on bits off, then acknowledges
only the RTC's pending bit in the PMIC SCK bank. A separate RTC interrupt
mode keeps ownership of the shared read-clear status.

## Windows scheduled wake

RTC0 advertises timer 0 when the stock PMIC interrupt route is qualified
and the PRM handler confirms the timer interface. The ACPI methods set a
relative delay, return the remaining seconds, and report or clear expiration.
Writing the clock rebases an active ACPI alarm to preserve its remaining
delay. The ACPI timer programs the comparator for S0 idle. UEFI's absolute
alarm continues to support the stock power-on date fields.

The stock RTC interrupt reaches EINT137 through the MT6366 SCK domain.
MtkGpio exposes the shared PMIC line as virtual pin 188, and MtkPmicWake
dispatches the RTC cause and notifies RTC0. Timer programming requires that
shared interrupt lease. Expiration stays latched until the OS clears it or
reprograms the timer. A wake indication is recorded for the matching RTC
generation. The hardware comparator and Windows scheduled wake still need
validation on the tablet.
[ACPI Time and Alarm Device](https://uefi.org/specs/ACPI/6.5_A/09_ACPI_Defined_Devices_and_Device_Specific_Objects.html#time-and-alarm-device).

## PMIC interrupt service for Windows

The RTC PRM handler provides the typed event requests in
`MtkRtcEventWire.h`. The driver that claims virtual GPIO188 can lease the
RTC bit in SCK_TOP_INT_CON0. Releasing the lease restores the bit if the
handler enabled it. The route token identifies that lease. The firmware
checks the stock PMIC interrupt parent and EINT route before accepting an
interrupt request.

Reading events samples the PMIC summary and asserted SCK/PSC status banks.
RTC service requires the route token. It confirms the RTC child cause,
disarms the comparator, acknowledges only the RTC bit in the SCK bank,
and retains a notification generation. The Windows caller clears that
generation after delivery. PSC stays with the Windows key owner.

The Windows dispatcher uses the RTC PRM client and the key-owner callback.
It quarantines a parent with an unserviced source or an unreadable summary.
A recovery pass can release the quarantine after the summary is quiet. The
simulator injects RTC and key causes together and checks that RTC service
leaves the key latch set. MtkPmicWake owns the shared GPIO188 interrupt and
forwards the retained RTC notification to the ACPI device.

## Limits

Boot-time access uses the existing PmicWrapperDxe protocol. For runtime, the
shared MtkUfsPrm owner publishes a separate PWRAP runtime-access protocol; it
serializes RTC access with UFS/PMIC power work and refuses access while another
owner holds the PMIC path. BeforeExitBootServices rechecks the verified DT,
runtime GCD mapping and provider, then enables only GetTime/SetTime in the
runtime-properties table. A gFdtTableGuid notification handles DT installation
after this library initializes, and BeforeExitBootServices also covers shell
paths that skip ReadyToBoot. VirtualAddressChange converts the runtime base and
callback. These paths have host coverage; actual ExitBootServices and virtual
address transition on T70 remain unverified.

GetTime accepts an optional capabilities pointer
and fills resolution 1 count/second, accuracy MAX_UINT32, and SetsToZero=FALSE.
The UEFI field is a numeric accuracy measure, not an unknown-value marker; the
maximum value is returned because no calibrated oscillator measurement is
available, so it must not be presented as a measured accuracy. Failed reads
leave the library caller's outputs unchanged (the parent wrapper itself sets
timezone and daylight first). This does not establish full Windows RTC
compliance.

## Time zone

The PMIC calendar holds UTC, the convention the tablet's other operating
system already uses. `EFI_TIME.TimeZone` follows UEFI 2.10 section 8.3.1:
Localtime = UTC - TimeZone, in minutes (PST is 480, Korea -540), so UTC =
Localtime + TimeZone. The in-tree PL031 and virtual RTC libraries use the
opposite sign; this provider follows the specification. TimeZone already
includes daylight saving time; Daylight is only recorded.

SetTime converts a zoned time to UTC before writing. A time with
`EFI_UNSPECIFIED_TIMEZONE` is a local time of unknown offset and is written
as given. GetTime returns the calendar shifted back to the recorded zone, or
unchanged with no zone, together with the zone and daylight bits of the last
SetTime, as the specification requires. Validation still happens on the
caller's time first, so an invalid time fails exactly as before; a valid
local time whose UTC falls outside 1968..2095 is rejected.

Linux sets the clock with UTC fields and no zone. Windows with
`RealTimeIsUniversal` hands over UTC. Both therefore leave UTC in the
calendar, which the tablet's other operating system reads directly.

Windows ignores the reported zone: by default it reads the RTC as local time.
The installation kit therefore sets
`HKLM\SYSTEM\CurrentControlSet\Control\TimeZoneInformation\RealTimeIsUniversal`
(REG_DWORD 1) in the Setup image and the installed Windows. Microsoft documents
local time as the default and describes this value as not officially
supported; it is the only Windows switch for a UTC hardware clock.

The DT must be available before the pre-exit handoff. Missing/unqualified DT,
failed event creation, absent provider, non-runtime PWRAP mapping or busy
transport leaves runtime calendar services disabled rather than fabricating a
clock. Cross-CPU and secure-world ownership remain outside the EFI WACS2 lock.

## Host regression

From the repository root:

```
CC=gcc python3 Platforms/Teclast/t70proPkg/Tests/test-boot-rtc.py --dtb ../analysis/stock-fdt/effective.dtb
```

Runs the actual providers with fake transport under ASan/UBSan, including the
runtime-wrapper failure tests and the ACPI PRM calendar boundary. Covers all
represented years 1968..2095,
month/day boundaries, rollover/retry limit, each read error, reentry, DT mismatch,
failed event output, EBS and untouched failure output. This is not a full firmware
build, FD integration check or tablet execution.

## Calendar setting contract (code and mock tests only)

Stock `mtk_rtc_set_time` at text 0x24f8 writes full 16-bit fields at 0x592..0x59e.
Its instruction at 0x2520 explicitly zeroes DOW; year is absolute year minus 1968.
No alarm-style reserved-bit RMW is used. After seven successful writes it calls
`mtk_rtc_write_trigger` (0x5a4), which writes 1 at base + data.wrtgr; the MT6358
data entry sets that offset to 0x3a (absolute 0x5c2). It polls bit 6 of base 0x588
for completion. The read of BBPU does not change its control bits. No unlock,
reset, power/clock or interrupt setup is in this calendar-setting sequence.

Cross-check: [Linux v6.6 RTC driver](https://raw.githubusercontent.com/torvalds/linux/v6.6/drivers/rtc/rtc-mt6397.c)
and [register definitions](https://raw.githubusercontent.com/torvalds/linux/v6.6/include/linux/mfd/mt6397/rtc.h).
The older upstream setter leaves DOW uninitialized; this implementation follows
the verified stock zero, not that omission. No GPL implementation text is copied.

Before any I/O the provider validates the full EFI date, representable year
1968..2095, nanoseconds, timezone and daylight bits. It refuses a preexisting
CBUSY commit without writing. It writes the calendar then issues exactly one
trigger. Completion uses a one-second performance-counter deadline and a finite
poll-count fallback (1 ms sampling rather than stock's 10 us). Per-transaction
PWRAP timeouts still apply; a final transport read can exceed the deadline.

Any error after submitting a calendar write leaves the provider quarantined for
this boot, including an uncertain trigger result or completion timeout. There
is no automatic rollback, second trigger or fault-reset API. Subsequent GetTime
and SetTime fail without transport access, rather than exposing an uncertain
shadow calendar. No cross-CPU/secure-world RTC ownership is established.
The shared parent wrapper now keeps timezone/daylight unchanged until both
LibSetTime and any required persistent variable write succeed. Calendar transport
may already have succeeded if variable storage fails; no calendar rollback is
attempted. Same-settings calls still skip variable writes. The actual wrapper
regression covers unsupported/failed providers, invalid input, variable write
failure (including unsupported storage), success and GetTime metadata readback.

`SetRtcTest` exercises the actual public SetTime wrapper with fake variable and
PWRAP callbacks, all supported years and invalid calendar fields, exact address/
value order, one commit, each error boundary, timeout, reentry, quarantine and
EBS. No host test changes the tablet's RTC or any other device state.
