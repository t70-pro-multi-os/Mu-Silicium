# T70 Pro WoA: Orca integration handoff (2026-12-18)

The Orca integration stopped during a five-file conflict. The existing
`woa/prm-stability-eb9ba3a` worktree was resumed in the Linux builder. No
push, tablet connection, boot-slot change, installation or flash was made.

## Changes

- `085d8b1`: audio RTM transactions share the PMIC PRM module between
  completed jobs; integrate deferred modem/CONN start and radio package checks.
  Keep the CONN crash guard, and do not acquire hardware on an unarmed start.
- `f82a7bf`: pair the CONN driver with the WLAN/BT ACPI readiness latch and
  the late notification SSDT (ACPI submodule `c74de72`).
- `9763e96`: pair SPM's bounded PMIC retry with the matching EFI broker;
  re-arm the existing timed-out transaction journal rather than replaying it.
  This does not change every PRM client or prove that a real device recovers.
- `bd640e0` / `0a20e5d`: refuse unready audio PMIC jobs before consuming a
  generation or altering the journal. A failure after acceptance stays
  quarantined. Eliminate duplicate KMDF timer types in the host test shim.
- `6515196`: retain the BAT0 calibrated-voltage fallback for a foreign
  fuel-gauge latch. Read retained SOC only inside a successful first full
  sample's existing lease, and never publish it if lease release fails.
  The stock `mt6358_battery.ko` build ID is
  `d21b18d95f4522a2bba1f438992d0a6a9328c0a5`. Its `fgauge_get_info`
  extracts bits 15:9 of 0x0D9A; its setter updates the same bits from
  software. That is a retained initial estimate, not live hardware SOC,
  and must not re-anchor resume or replace measured voltage.

## Built and checked

Unsigned ARM64: MtkConn 0.1.16.12, MtkAudio 0.3.3.2, MtkMdm 0.1.5.7,
MtkBattery 0.1.6.12, MtkSpm 0.1.2.7. Use the matching EFI; do not mix
the recovery-enabled SPM with an older image for acceptance testing.
The earlier signed MtkBattery 0.1.6.8 is not this build.

- CONN: 670,110 bootstrap checks, KMDF/PDO callbacks, stock ROM and WLAN RAM
  plans, 19 WDK bindings. No Windows PnP or radio hardware validation.
- Battery: 452 battery checks, 920 charger checks, stock profile parity,
  ARM64 production callbacks emulated, and package bindings.
- PMIC: 890,237 Windows PRM checks; 265,807 firmware broker checks.
- Audio: host suites including CapturePmic and duplex tests; stock ACF was
  verified for the actual ARM64 package. Modem ring and ARM64 callback tests
  and 20 Setup index tests passed.
- EFI: release and trial builds linked. Trial booted SD into the EFI shell
  and read SD again after reinsertion. No Windows or Linux kernel boot was
  tested. ACPICA ran the actual QEMU-installed DSDT/SSDTs: both radio-ready
  orders exposed only the corresponding device and notified each exactly once.
  The separate full-platform ACPI checker is not a substitute for this
  focused test and is tracked independently in the build logs.

Outputs and exact logs are in the existing build directory's sibling
`orca-validation.gNazZ4/`; release boot image at
`Build/t70-orca-resume/RELEASE_CLANGPDB/T70Pro-UEFI-boot.img`
SHA-256 `00b9d3fd343570fe10d3d6490e85e8f638e06cc30c2daeeaa0002821a9c0d57d`.

Do not treat the build as a signed install set or as a fix verified on
the T70. After acceptance the useful physical checks are BAT0 first valid
sample/tag, CONN/WLAN/BT enumeration and traffic, and LTE separately.
The earlier 0x154 and Harddisk2/DR2 device mapping are separate open issues.
