# SD operating-condition review

2026-11-18. The host tests inject ACMD41 busy replies and independently alter
CCS without altering CSD. Before the fix, both contradictory CCS/CSD combinations
reached ready state. `MsdcReadSdLastBlock` now checks that the final ready OCR's
addressing type agrees with CSD structure before publishing capacity. CMD8-capable
cards use ready CCS; the legacy CMD8-timeout path remains byte-addressed.

The [SD Association Physical Layer Simplified Specification, section 4.2.3](https://www.sdcard.org/cms/wp-content/themes/sdcard-org/dl.php?f=Part1_Physical_Layer_Simplified_Specification_Ver6.00.pdf)
defines ready as OCR bit 31 set and makes CCS meaningful only in that state:
CCS distinguishes standard capacity from high/extended capacity. The change
rejects inconsistent input rather than guessing which address format to use.

## Polling and remaining limits

- The first zero-voltage ACMD41 is an inquiry. Up to 200 subsequent polls each
  include CMD55/ACMD41 and a 10 ms delay, 2 s as in sd_ops.c:22-28. A card that is
  still busy is power-cycled and asked once more. Tests cover ready immediately,
  after one busy response, at the final poll of each attempt, and still busy after
  all polls. The last case does not reach CMD2 and reports timeout without
  publishing a child.
- This is an iteration limit, not an overall elapsed-time deadline. Each command
  receives its own default timeout; slow transport responses can extend total
  initialization beyond the fast-response simulation.
- The current platform contract has no supported OCR voltage mask. The loop
  echoes the card's reported voltage bits instead of intersecting them with an
  independently established host-supported range. Therefore actual voltage
  compatibility is **not verified** by this code or these tests. No host voltage
  capability was invented and no power-resource code was changed.

## 1.8 V

2026-12-22. On a platform with `Sd18V` a card that answered CMD8 is also asked for
1.8 V (S18R, bit 24). S18A counts only together with the ready bit. `SdSwitchTo18V`
then follows `mmc_set_uhs_voltage` (core.c:1205-1268): CMD11, DAT0 low after 1 ms,
clock off, VMC to 1.8 V, 10 ms, clock on, DAT0 high after 2 ms. The clock stays at
25 MHz or less, and the card is still at 1.8 V when the OS starts.

A card at 1.8 V returns to 3.3 V only when it loses power. So every power-on of the
slot is a power cycle, also when the rails are found on, and any error after S18R
leads to a power cycle and a complete identification at 3.3 V. Windows can read the
result as the SMBIOS OEM string `SdSwitch=<step>,<stage>,<status>`
(Windows/Tools/records/decode-smbios.py).

MsdcTest models the card's supply, signal voltage and timing. MsdcPlatformTest
checks the order of the rails from every state in which they can be found.
No physical card initialization or electrical-voltage test was performed.
