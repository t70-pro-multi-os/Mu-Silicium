// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_PMIC_BATTERY_TRIP_CORE_H
#define MTK_PMIC_BATTERY_TRIP_CORE_H

#include <Uefi.h>
#include <Library/MtkRtcCalendar.h>
#include <Library/MtkRtcEventWire.h>

/* Zero initialize once per boot and keep this state across Dx. The caller
 * holds the common WACS lock. Program and Release also exclude gauge
 * leases because either can use or recover the FG_CTRL latch. */
typedef struct {
  UINT32 Token;
  UINT32 TokenEpoch;
  UINT32 LastReleasedToken;
  UINT32 Generation;
  UINT32 EventEpoch;
  UINT32 LastAcknowledged;
  UINT32 LowMahTenth;
  UINT32 HighMahTenth;
  UINT16 OriginalThreshold[4];
  UINT16 Touched;
  UINT16 Armed;
  UINT16 Captured;
  UINT16 Queued;
  BOOLEAN LatchOwned;
  BOOLEAN EventNeedsService;
  BOOLEAN RestorePending;
  BOOLEAN ProgramPublished;
  BOOLEAN ProgramCurrent;
} MTK_PMIC_BATTERY_TRIP_CORE;

/* Program returns the input distances and the lease token. A zero-token
 * replay with the same distances returns the token without moving the
 * thresholds. An exact nonzero token requests a new relative program.
 *
 * Read and Service accept zero for the singleton parent dispatcher, or the
 * current token. Release takes that token. Acknowledge also takes the
 * retained generation. Causes and Summary are output fields. Event replies
 * contain the current token, stable retained generation/causes, and a fresh
 * full PMIC summary. Service drains later owned trips while that generation
 * is outstanding. Acknowledging it publishes any queued causes in a new
 * generation, even if those causes have already been cleared in hardware.
 * Release returns no active token and accepts a replay of the last released
 * token.
 *
 * No data is exported on failure. A failed hardware transaction can retain a
 * lease for recovery. Read with token zero obtains that token. Service and
 * acknowledge any captured event, then retry Release or an exact Program.
 * Program/Release require a delay callback that waits at least 1 ms. */
EFI_STATUS
MtkPmicBatteryTripControl (
  MTK_PMIC_BATTERY_TRIP_CORE *Core,
  const MTK_RTC_IO          *Io,
  UINT32                    Command,
  MTK_PMIC_BATTERY_TRIP     *Data,
  VOID                      (*DelayMillisecond)(VOID)
  );

#endif
