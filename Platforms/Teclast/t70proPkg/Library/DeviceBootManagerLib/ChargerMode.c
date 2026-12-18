// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power-off charging for the UEFI slot. When the charger switched the tablet
// on, LK signals power-off charging in /chosen atag,boot and boots the active slot as
// it would boot Android's charger mode. The stock tablet then shows the
// battery for a few seconds and keeps charging with the screen dark; this
// does the same before any boot device is connected. The policy and its
// timings are in ChargerCore.c.
#include <Uefi.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MtkPanelCore.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/MtkGpio.h>
#include <Protocol/MtkPmic.h>
#include <Protocol/MtkPmicGauge.h>
#include <Protocol/StockPowerReadOnly.h>
#include "ChargerCore.h"
#include "ChargerMode.h"

// Stock G100 LK: /chosen atag,boot = { size 16, tag 0x41000802, mode, 2 }.
#define T70_ATAG_BOOT_SIZE          0x10U
#define T70_ATAG_BOOT_MAGIC         0x41000802U
#define T70_ATAG_BOOT_TRAILER       2U
#define T70_LK_NORMAL_BOOT          0U
#define T70_LK_RECOVERY_BOOT        2U
#define T70_LK_POWER_OFF_CHARGING   8U
#define T70_LK_LOW_POWER_OFF_CHARGING 9U

// Panel backlight enable (stock LK panel driver; MtkPanelCore GPIO 15).
#define T70_BACKLIGHT_PIN           15U
#define T70_PINCTRL_BASE            0x10005000U
#define T70_GPIO_MODE(Pin)          (T70_PINCTRL_BASE + 0x300U + ((Pin) / 8U) * 0x10U)
#define T70_GPIO_MODE_SHIFT(Pin)    (((Pin) % 8U) * 4U)

#define T70_CHARGER_POLL_MS         50U
#define T70_CHARGER_LEVEL_EVERY_MS  2000U
#define T70_CHARGER_SUPPLY_EVERY_MS 500U
#define T70_CHARGER_PANEL_STABLE_MS 250U
#define T70_CHARGER_MIN_UI_MV       3500U
// Stock warm battery-0 g-pmic-min-vol is 34500 tenths of a mV.
// Use the existing 3500 mV recovery point to resume a guarded normal boot.
#define T70_NORMAL_BOOT_MIN_MV      3450U
#define T70_NORMAL_BOOT_SAMPLE_MS  500U
#define T70_NORMAL_BOOT_ADC_READS   3U
#define T70_BACKLIGHT_RESTORE_TRIES 4U
#define T70_BACKLIGHT_RESTORE_US    20000U

STATIC BOOLEAN mBootDisplayAdmitted;
#define T70_CHARGER_MAX_DRAW_RETRY_MS 30000U

// SC89890H REG0B CHRG_STAT code 2 is fast charge, followed by charge termination.
#define T70_SC8989X_FAST_CHARGE 2U

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL    *Gop;
  MTK_PMIC_PROTOCOL               *Pmic;
  MTK_PMIC_BATTERY_ADC_PROTOCOL   *Adc;
  STOCK_POWER_READ_ONLY_PROTOCOL  *Supply;
  MTK_GPIO_PROTOCOL               *Gpio;
  BOOLEAN                         BacklightOwned;
  BOOLEAN                         BacklightOn;
  UINT16                          BatteryMillivolts;
} T70_CHARGER_IO;

STATIC
BOOLEAN
ReadLkBootMode (
  OUT UINT32 *Mode
  )
{
  VOID         *Fdt;
  INT32        Node;
  INT32        Length;
  CONST UINT8  *Tag;

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) || (Fdt == NULL) ||
      (FdtCheckHeader (Fdt) != 0)) {
    return FALSE;
  }
  Node = FdtPathOffset (Fdt, "/chosen");
  if (Node < 0) {
    return FALSE;
  }
  Tag = FdtGetProp (Fdt, Node, "atag,boot", &Length);
  if ((Tag == NULL) || (Length != T70_ATAG_BOOT_SIZE) ||
      (ReadUnaligned32 ((CONST UINT32 *)Tag) != T70_ATAG_BOOT_SIZE) ||
      (ReadUnaligned32 ((CONST UINT32 *)(Tag + 4)) != T70_ATAG_BOOT_MAGIC) ||
      (ReadUnaligned32 ((CONST UINT32 *)(Tag + 12)) != T70_ATAG_BOOT_TRAILER)) {
    return FALSE;
  }

  *Mode = ReadUnaligned32 ((CONST UINT32 *)(Tag + 8));
  return TRUE;
}

// LK's panel suspend turns the backlight off *and* drops the panel rails.
// Only take over a dark backlight if the inherited panel is still powered.
STATIC
BOOLEAN
LkPanelPowerIsOn (
  IN T70_CHARGER_IO *Io
  )
{
  STATIC CONST UINT32 Rails[] = {
    MTK_PANEL_GPIO_AVDD,
    MTK_PANEL_GPIO_VDD18,
    MTK_PANEL_GPIO_VDD33,
    MTK_PANEL_GPIO_AVEE,
    MTK_PANEL_GPIO_VDD12
  };
  BOOLEAN Output;
  BOOLEAN High;
  UINT32  Mode;
  UINTN   Index;

  for (Index = 0; Index < ARRAY_SIZE (Rails); Index++) {
    Mode = (MmioRead32 (T70_GPIO_MODE (Rails[Index])) >>
            T70_GPIO_MODE_SHIFT (Rails[Index])) & 7U;
    if ((Mode != 0) ||
        EFI_ERROR (Io->Gpio->GetDir (Rails[Index], &Output)) || !Output ||
        EFI_ERROR (Io->Gpio->GetState (Rails[Index], &High)) || !High) {
      return FALSE;
    }
  }
  Mode = (MmioRead32 (T70_GPIO_MODE (MTK_PANEL_GPIO_EDP_RESET)) >>
          T70_GPIO_MODE_SHIFT (MTK_PANEL_GPIO_EDP_RESET)) & 7U;
  return (Mode == 0) &&
         !EFI_ERROR (Io->Gpio->GetDir (MTK_PANEL_GPIO_EDP_RESET, &Output)) && Output &&
         !EFI_ERROR (Io->Gpio->GetState (MTK_PANEL_GPIO_EDP_RESET, &High)) && !High;
}

// Own GPIO15 in either inherited output state. An inherited high can always
// be turned off; turning a low backlight on has stricter checks in the loop.
STATIC
VOID
TakeBacklight (
  IN OUT T70_CHARGER_IO *Io
  )
{
  BOOLEAN Output;
  BOOLEAN High;
  UINT32  Mode;

  Io->BacklightOwned = FALSE;
  Io->BacklightOn = TRUE;
  if (Io->Gpio == NULL) {
    return;
  }
  Mode = (MmioRead32 (T70_GPIO_MODE (T70_BACKLIGHT_PIN)) >> T70_GPIO_MODE_SHIFT (T70_BACKLIGHT_PIN)) & 7U;
  if ((Mode != 0) ||
      EFI_ERROR (Io->Gpio->GetDir (T70_BACKLIGHT_PIN, &Output)) || !Output ||
      EFI_ERROR (Io->Gpio->GetState (T70_BACKLIGHT_PIN, &High))) {
    return;
  }
  Io->BacklightOwned = TRUE;
  Io->BacklightOn = High;
}

STATIC
VOID
SetBacklight (
  IN OUT T70_CHARGER_IO *Io,
  IN     BOOLEAN        On
  )
{
  // Always retry OFF: a prior ON write may have reached the pin even when a
  // later status/readback failed. Never infer darkness from cached state.
  if (!Io->BacklightOwned || (On && Io->BacklightOn)) {
    return;
  }
  if (!EFI_ERROR (Io->Gpio->SetState (T70_BACKLIGHT_PIN, On))) {
    Io->BacklightOn = On;
  }
}

// Only called after the normal boot gate admits boot. Never drive an
// unverified panel or pin.
STATIC
VOID
RestoreBootBacklight (
  IN OUT T70_CHARGER_IO *Io
  )
{
  UINTN   Attempt;
  BOOLEAN High;

  for (Attempt = 0; Attempt < T70_BACKLIGHT_RESTORE_TRIES; Attempt++) {
    if (Attempt != 0U) {
      MicroSecondDelay (T70_BACKLIGHT_RESTORE_US);
    }
    TakeBacklight (Io);
    if (!Io->BacklightOwned || !LkPanelPowerIsOn (Io)) {
      continue;
    }
    if (Io->BacklightOn) {
      return;
    }
    SetBacklight (Io, TRUE);
    if (!EFI_ERROR (Io->Gpio->GetState (T70_BACKLIGHT_PIN, &High)) && High) {
      return;
    }
  }
}

// A successful platform-logo Blt is the second point at which we can
// restore the existing panel, even if LK handed it off with GPIO15 low.
VOID
T70BootLogoDrawn (
  VOID
  )
{
  T70_CHARGER_IO Io;

  if (!mBootDisplayAdmitted) {
    return;
  }
  ZeroMem (&Io, sizeof (Io));
  if (!EFI_ERROR (gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio)) &&
      (Io.Gpio != NULL)) {
    RestoreBootBacklight (&Io);
  }
}

STATIC
BOOLEAN
FillRect (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
  IN UINTN                        X,
  IN UINTN                        Y,
  IN UINTN                        Width,
  IN UINTN                        Height,
  IN UINT32                       Rgb
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel;

  if ((Width == 0) || (Height == 0)) {
    return FALSE;
  }
  Pixel.Blue = (UINT8)Rgb;
  Pixel.Green = (UINT8)(Rgb >> 8);
  Pixel.Red = (UINT8)(Rgb >> 16);
  Pixel.Reserved = 0;
  return !EFI_ERROR (Gop->Blt (Gop, &Pixel, EfiBltVideoFill, 0, 0, X, Y, Width, Height, 0));
}

STATIC
BOOLEAN
PaintBlack (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop
  )
{
  return (Gop != NULL) && (Gop->Mode != NULL) && (Gop->Mode->Info != NULL) &&
         FillRect (Gop, 0, 0, Gop->Mode->Info->HorizontalResolution,
           Gop->Mode->Info->VerticalResolution, 0x000000);
}

// A battery standing upright in the middle of the screen, outlined in white
// and filled with Frame + 1 green bars of six, like AOSP's battery_scale.
// Frame T70_CHARGER_FRAMES (level unknown) is the empty outline.
STATIC
BOOLEAN
DrawBattery (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
  IN UINT8                        Frame
  )
{
  UINTN Width;
  UINTN Height;
  UINTN BodyHeight;
  UINTN BodyWidth;
  UINTN X;
  UINTN Y;
  UINTN Line;
  UINTN CapWidth;
  UINTN CapHeight;
  UINTN InnerX;
  UINTN InnerY;
  UINTN InnerWidth;
  UINTN InnerHeight;
  UINTN BarHeight;
  UINTN Bars;
  UINTN Bar;

  if ((Gop == NULL) || (Gop->Mode == NULL) || (Gop->Mode->Info == NULL) ||
      (Gop->Mode->Info->HorizontalResolution < 64) ||
      (Gop->Mode->Info->VerticalResolution < 64)) {
    return FALSE;
  }
  Width = Gop->Mode->Info->HorizontalResolution;
  Height = Gop->Mode->Info->VerticalResolution;
  BodyHeight = MIN (Width, Height) * 2 / 5;
  BodyWidth = BodyHeight / 2;
  Line = MAX (BodyHeight / 40, 3);
  CapWidth = BodyWidth / 3;
  CapHeight = BodyHeight / 16;
  X = (Width - BodyWidth) / 2;
  Y = (Height - BodyHeight + CapHeight) / 2;
  // Validate geometry before any Blt; malformed small GOPs stay dark.
  if ((BodyWidth <= 4 * Line) || (BodyHeight <= 4 * Line)) {
    return FALSE;
  }
  InnerX = X + 2 * Line;
  InnerY = Y + 2 * Line;
  InnerWidth = BodyWidth - 4 * Line;
  InnerHeight = BodyHeight - 4 * Line;
  if (InnerHeight < (T70_CHARGER_FRAMES - 1) * Line + T70_CHARGER_FRAMES) {
    return FALSE;
  }
  BarHeight = (InnerHeight - (T70_CHARGER_FRAMES - 1) * Line) / T70_CHARGER_FRAMES;

  if (!PaintBlack (Gop) ||
      !FillRect (Gop, (Width - CapWidth) / 2, Y - CapHeight, CapWidth, CapHeight, 0xFFFFFF) ||
      !FillRect (Gop, X, Y, BodyWidth, Line, 0xFFFFFF) ||
      !FillRect (Gop, X, Y + BodyHeight - Line, BodyWidth, Line, 0xFFFFFF) ||
      !FillRect (Gop, X, Y, Line, BodyHeight, 0xFFFFFF) ||
      !FillRect (Gop, X + BodyWidth - Line, Y, Line, BodyHeight, 0xFFFFFF)) {
    return FALSE;
  }

  Bars = (Frame < T70_CHARGER_FRAMES) ? (UINTN)Frame + 1 : 0;
  for (Bar = 0; Bar < Bars; Bar++) {
    if (!FillRect (Gop, InnerX, InnerY + InnerHeight - (Bar + 1) * BarHeight - Bar * Line,
          InnerWidth, BarHeight, 0x4CAF50)) {
      return FALSE;
    }
  }
  return TRUE;
}

STATIC
INT64
ElapsedMs (
  IN UINT64 Start
  )
{
  return (INT64)DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter () - Start), 1000000);
}

STATIC
BOOLEAN
HasTypecSinkVbus (
  IN STOCK_POWER_READ_ONLY_PROTOCOL *Supply
  )
{
  SP_HUSB311_POWER_STATUS Power;
  SP_HUSB311_CC_STATUS    Cc;
  UINT8                  Role;
  UINT8                  Pulls;

  // HUSB311 POWER_STATUS must show initialized VBUS detection and valid
  // VBUS. CC_STATUS must show a settled local Rd with one external Rp.
  if ((Supply->GetHusb311PowerStatus == NULL) ||
      (Supply->GetHusb311CcStatus == NULL) ||
      EFI_ERROR (Supply->GetHusb311PowerStatus (Supply, &Power)) ||
      ((Power.PowerStatus & 0x4CU) != 0x0CU) || Power.Reg97Bit1 ||
      EFI_ERROR (Supply->GetHusb311CcStatus (Supply, &Cc)) ||
      ((Cc.CcStatus & 0xF0U) != 0x10U) || !Cc.RoleControlWasRead ||
      (((Cc.CcStatus & 0x03U) != 0U) == ((Cc.CcStatus & 0x0CU) != 0U))) {
    return FALSE;
  }

  Role = Cc.RoleControl;
  if ((Role & 0x80U) || ((Role & 0x30U) == 0x30U)) {
    return FALSE;
  }
  Pulls = Role & 0x0FU;
  if (Role & 0x40U) {
    return (Pulls == 0x05U) || (Pulls == 0x0AU);
  }
  // In fixed sink mode the idle CC pin may be Rd or open.
  return (Pulls == 0x0AU) ||
         (Pulls == ((Cc.CcStatus & 0x03U) ? 0x0EU : 0x0BU));
}

STATIC
T70_CHARGER_SUPPLY
ReadSupply (
  IN  T70_CHARGER_IO             *Io,
  IN  BOOLEAN                    ReadPowerPath,
  OUT SP_SC8989X_CHARGE_SNAPSHOT *Snapshot
  )
{
  T70_CHARGER_SUPPLY Supply;
  EFI_STATUS         Status;

  // The snapshot is usable only when this returns Online.
  ZeroMem (Snapshot, sizeof (*Snapshot));
  if (Io->Supply == NULL) {
    return T70ChargerSupplyUnknown;
  }

  Supply = T70ChargerSupplyUnknown;
  Status = EFI_UNSUPPORTED;
  // Classify REG0B without reading the fault latch. Only the unreadable-pack
  // fallback needs the extra reads of the power-path setting in REG03.
  if (ReadPowerPath &&
      (Io->Supply->Revision >= STOCK_POWER_READ_ONLY_CHARGE_SNAPSHOT_REVISION) &&
      (Io->Supply->GetSc8989xChargeSnapshot != NULL)) {
    Status = Io->Supply->GetSc8989xChargeSnapshot (Io->Supply, Snapshot);
  } else if ((Io->Supply->Revision >= STOCK_POWER_READ_ONLY_CHARGE_STATE_REVISION) &&
             (Io->Supply->GetSc8989xChargeState != NULL)) {
    Status = Io->Supply->GetSc8989xChargeState (Io->Supply, &Snapshot->Charge);
  }
  if (!EFI_ERROR (Status)) {
    Supply = T70ChargerSupplyFromStatus (Snapshot->Charge.PowerGood != 0, Snapshot->Charge.VbusStateCode);
    if ((Supply == T70ChargerSupplyOnline) ||
        (Snapshot->Charge.VbusStateCode == T70_CHARGER_SC_VBUS_OTG)) {
      return Supply;
    }
  }

  // A settled Type-C sink attachment is enough to keep waiting while the
  // SC89890H qualifies VBUS or its status is temporarily unreadable.
  return HasTypecSinkVbus (Io->Supply) ? T70ChargerSupplyPending : Supply;
}

STATIC
UINT8
ReadLevel (
  IN T70_CHARGER_IO *Io
  )
{
  UINT16 Millivolts;

  Io->BatteryMillivolts = 0;
  if ((Io->Adc == NULL) || (Io->Adc->Read == NULL) ||
      EFI_ERROR (Io->Adc->Read (MtkPmicBatteryAdcCalibratedVoltage, &Millivolts)) ||
      (Millivolts < 2500) || (Millivolts > 4600)) {
    return T70_CHARGER_LEVEL_UNKNOWN;
  }
  Io->BatteryMillivolts = Millivolts;
  return T70ChargerLevelFromMillivolts (Millivolts);
}

STATIC VOID
WaitPowerSample (
  IN EFI_EVENT Tick OPTIONAL,
  IN UINT32    Milliseconds
  )
{
  UINTN Index;

  if ((Tick != NULL) &&
      !EFI_ERROR (gBS->SetTimer (Tick, TimerRelative, EFI_TIMER_PERIOD_MILLISECONDS (Milliseconds))) &&
      !EFI_ERROR (gBS->WaitForEvent (1, &Tick, &Index))) {
    return;
  }
  gBS->Stall (Milliseconds * 1000U);
}

STATIC VOID
ReadBootVoltage (
  IN OUT T70_CHARGER_IO *Io
  )
{
  if (Io->Adc == NULL) {
    (VOID)gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Io->Adc);
  }
  (VOID)ReadLevel (Io);
}

STATIC VOID
HoldLowBatteryNormalBoot (
  VOID
  )
{
  SP_SC8989X_CHARGE_SNAPSHOT Snapshot;
  T70_CHARGER_IO     Io;
  EFI_EVENT          Tick;
  BOOLEAN            WasBacklightOn;
  BOOLEAN            UnknownPowerOffTried;
  BOOLEAN            PowerOffTried;
  BOOLEAN            LowVoltageSeen;
  UINTN              Attempt;
  INT64              OfflineSince;
  INT64              ReadySince;
  INT64              AdapterReadySince;
  INT64              NoSupplySince;
  INT64              Now;
  UINT64             Start;
  T70_CHARGER_SUPPLY Supply;

  ZeroMem (&Io, sizeof (Io));
  for (Attempt = 0; Attempt < T70_NORMAL_BOOT_ADC_READS; Attempt++) {
    if (Attempt != 0U) {
      WaitPowerSample (NULL, T70_NORMAL_BOOT_SAMPLE_MS);
    }
    ReadBootVoltage (&Io);
    if (Io.BatteryMillivolts != 0U) {
      break;
    }
  }
  if (Io.BatteryMillivolts >= T70_NORMAL_BOOT_MIN_MV) {
    mBootDisplayAdmitted = TRUE;
    return;
  }

  LowVoltageSeen = Io.BatteryMillivolts != 0U;
  if (LowVoltageSeen) {
    DEBUG ((DEBUG_INFO, "T70 normal boot: waiting for battery at %u mV\n", Io.BatteryMillivolts));
  } else {
    DEBUG ((DEBUG_WARN, "T70 normal boot: waiting for a battery reading or qualified input\n"));
  }
  (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
  TakeBacklight (&Io);
  WasBacklightOn = Io.BacklightOwned && Io.BacklightOn;
  SetBacklight (&Io, FALSE);
  Tick = NULL;
  if (EFI_ERROR (gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Tick))) {
    Tick = NULL;
  }

  Start = GetPerformanceCounter ();
  OfflineSince = T70_CHARGER_NEVER;
  ReadySince = T70_CHARGER_NEVER;
  AdapterReadySince = T70_CHARGER_NEVER;
  NoSupplySince = T70_CHARGER_NEVER;
  PowerOffTried = FALSE;
  UnknownPowerOffTried = FALSE;
  for ( ; ; ) {
    Now = ElapsedMs (Start);
    if ((Io.BatteryMillivolts != 0U) && (Io.BatteryMillivolts < T70_NORMAL_BOOT_MIN_MV)) {
      LowVoltageSeen = TRUE;
    }
    if (!LowVoltageSeen && (Io.BatteryMillivolts >= T70_NORMAL_BOOT_MIN_MV)) {
      break;
    }
    if (Io.BatteryMillivolts >= T70_CHARGER_RESTART_MIN_MV) {
      if (ReadySince == T70_CHARGER_NEVER) {
        ReadySince = Now;
      } else if (Now - ReadySince >= T70_NORMAL_BOOT_SAMPLE_MS) {
        break;
      }
    } else {
      ReadySince = T70_CHARGER_NEVER;
    }

    if (Io.Supply == NULL) {
      (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
    }
    Supply = ReadSupply (&Io, !LowVoltageSeen, &Snapshot);
    if (!LowVoltageSeen) {
      // The VSYS comparator only proves reserve against its live threshold.
      // Fast charge can start below the minimum safe boot voltage.
      if ((Supply != T70ChargerSupplyOnline) ||
          (Snapshot.Charge.ChargeStateCode < T70_SC8989X_FAST_CHARGE) ||
          ((Snapshot.Charge.StatusB & SP_SC89890H_STATUS_VSYS_MIN) != 0U) ||
          (Snapshot.PowerPath.SystemMinimumMillivolts < T70_CHARGER_RESTART_MIN_MV) ||
          ((Snapshot.PowerPath.Control3 & SP_SC89890H_CHARGE_ENABLE) == 0U) ||
          ((Snapshot.PowerPath.Control3 & SP_SC8989X_BOOST_ENABLE_MASK) != 0U)) {
        AdapterReadySince = T70_CHARGER_NEVER;
      } else if (AdapterReadySince == T70_CHARGER_NEVER) {
        AdapterReadySince = Now;
      } else if (Now - AdapterReadySince >= T70_NORMAL_BOOT_SAMPLE_MS) {
        DEBUG ((DEBUG_WARN, "T70 normal boot: battery unreadable, continuing with qualified input\n"));
        break;
      }
      if ((Supply == T70ChargerSupplyOnline) || (Supply == T70ChargerSupplyPending)) {
        NoSupplySince = T70_CHARGER_NEVER;
        // A present but unqualified source may still recover under LK's
        // autonomous charging configuration. Do not restart that recovery.
      } else {
        if (NoSupplySince == T70_CHARGER_NEVER) {
          NoSupplySince = Now;
        } else if (!UnknownPowerOffTried &&
                   (Now - NoSupplySince >= T70_CHARGER_UNPLUGGED_OFF_MS)) {
          UnknownPowerOffTried = TRUE;
          DEBUG ((DEBUG_ERROR, "T70 normal boot: battery and charger unavailable, switching off\n"));
          gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
        }
      }
      // A shutdown service returning is not evidence of safe power. Keep
      // sampling without reissuing it or falling through to BDS.
    } else {
      if (Supply == T70ChargerSupplyOnline) {
        PowerOffTried = FALSE;
      }
      if ((Supply != T70ChargerSupplyOffline) || (Io.BatteryMillivolts >= T70_NORMAL_BOOT_MIN_MV)) {
        OfflineSince = T70_CHARGER_NEVER;
      } else if (OfflineSince == T70_CHARGER_NEVER) {
        if (Io.BatteryMillivolts != 0U) {
          OfflineSince = Now;
        }
      } else if (!PowerOffTried && (Now - OfflineSince >= T70_CHARGER_UNPLUGGED_OFF_MS)) {
        DEBUG ((DEBUG_INFO, "T70 normal boot: low battery with no input, switching off\n"));
        gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
        PowerOffTried = TRUE;
      }
    }
    SetBacklight (&Io, FALSE);
    WaitPowerSample (Tick, T70_NORMAL_BOOT_SAMPLE_MS);
    ReadBootVoltage (&Io);
  }

  if (Tick != NULL) {
    (VOID)gBS->CloseEvent (Tick);
  }
  mBootDisplayAdmitted = TRUE;
  if (WasBacklightOn) {
    RestoreBootBacklight (&Io);
  }
  if (Io.BatteryMillivolts != 0U) {
    DEBUG ((DEBUG_INFO, "T70 normal boot: battery at %u mV, continuing\n", Io.BatteryMillivolts));
  }
}

VOID
T70ChargerMode (
  VOID
  )
{
  T70_CHARGER_IO      Io;
  T70_CHARGER_STATE   State;
  T70_CHARGER_INPUT   Input;
  T70_CHARGER_OUTPUT  Output;
  EFI_EVENT           Tick;
  UINT32              BootMode;
  UINT64              Start;
  INT64               LastLevel;
  INT64               LastSupply;
  INT64               LastGop;
  INT64               LastGpio;
  INT64               PanelReadySince;
  UINT32              DrawRetryMs;
  BOOLEAN             CanLight;
  BOOLEAN             WasCanLight;
  BOOLEAN             Pressed;
  BOOLEAN             RestartDue;
  BOOLEAN             PowerOffTried;

  mBootDisplayAdmitted = FALSE;
  if (!ReadLkBootMode (&BootMode)) {
    return;
  }
  // The slotless selector launches UEFI with LK's recovery mode intact.
  if ((BootMode == T70_LK_NORMAL_BOOT) || (BootMode == T70_LK_RECOVERY_BOOT)) {
    HoldLowBatteryNormalBoot ();
    return;
  }
  if ((BootMode != T70_LK_POWER_OFF_CHARGING) && (BootMode != T70_LK_LOW_POWER_OFF_CHARGING)) {
    return;
  }
  ZeroMem (&Io, sizeof (Io));
  (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
  TakeBacklight (&Io);
  SetBacklight (&Io, FALSE);
  // Never fall through into an unverified OS when charger-mode input is
  // missing. The charger IC retains LK's autonomous protection on shutdown.
  if (EFI_ERROR (gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&Io.Pmic)) ||
      (Io.Pmic == NULL) || (Io.Pmic->PowerButtonPressed == NULL)) {
    DEBUG ((DEBUG_ERROR, "T70 charger mode: no power key, switching off\n"));
    gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    for ( ; ; ) {
      if (!Io.BacklightOwned) {
        if (Io.Gpio == NULL) {
          (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
        }
        TakeBacklight (&Io);
      }
      SetBacklight (&Io, FALSE);
      gBS->Stall (1000000);
    }
  }
  Tick = NULL;
  if (EFI_ERROR (gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Tick))) {
    DEBUG ((DEBUG_WARN, "T70 charger mode: timer unavailable, polling with Stall\n"));
    Tick = NULL;
  }
  (VOID)gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Io.Gop);
  (VOID)gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Io.Adc);
  (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
  (VOID)gBS->SetWatchdogTimer (0, 0, 0, NULL);
  DEBUG ((DEBUG_INFO, "T70 charger mode: gop %p adc %p supply %p backlight %d\n",
    Io.Gop, Io.Adc, Io.Supply, Io.BacklightOwned));

  Start = GetPerformanceCounter ();
  T70ChargerInit (&State, 0);
  Input.Supply = T70ChargerSupplyUnknown;
  Input.Charging = FALSE;
  Input.Level = T70_CHARGER_LEVEL_UNKNOWN;
  Input.BatteryMillivolts = 0;
  LastLevel = -(INT64)T70_CHARGER_LEVEL_EVERY_MS;
  LastSupply = -(INT64)T70_CHARGER_SUPPLY_EVERY_MS;
  LastGop = -1000;
  LastGpio = -1000;
  PanelReadySince = T70_CHARGER_NEVER;
  DrawRetryMs = 1000;
  WasCanLight = FALSE;
  PowerOffTried = FALSE;
  for ( ; ; ) {
    Input.Now = ElapsedMs (Start);
    if (!Io.BacklightOwned && (Input.Now - LastGpio >= 1000)) {
      if (Io.Gpio == NULL) {
        (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
      }
      TakeBacklight (&Io);
      SetBacklight (&Io, FALSE);
      LastGpio = Input.Now;
    }
    if ((Io.Gop == NULL) && (Input.Now - LastGop >= 1000)) {
      (VOID)gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Io.Gop);
      LastGop = Input.Now;
    }
    if ((Io.Gpio != NULL) && LkPanelPowerIsOn (&Io)) {
      if (PanelReadySince == T70_CHARGER_NEVER) {
        PanelReadySince = Input.Now;
      }
    } else {
      PanelReadySince = T70_CHARGER_NEVER;
      SetBacklight (&Io, FALSE);
    }
    Pressed = FALSE;
    Io.Pmic->PowerButtonPressed (&Pressed);
    Input.PowerKeyDown = Pressed;
    // A long press can expire between polls. Revalidate both measurements
    // before allowing the restart, including when a read fails.
    RestartDue = T70ChargerRestartDue (&State, &Input);
    if (RestartDue || (Input.Now - LastLevel >= T70_CHARGER_LEVEL_EVERY_MS)) {
      if (Io.Adc == NULL) {
        (VOID)gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Io.Adc);
      }
      Input.Level = ReadLevel (&Io);
      Input.BatteryMillivolts = Io.BatteryMillivolts;
      LastLevel = Input.Now;
    }
    // Recheck the supply at the deadline even if the next poll is later.
    if (RestartDue || (Input.Now - LastSupply >= T70_CHARGER_SUPPLY_EVERY_MS) ||
        (!PowerOffTried && (State.NextPowerCheck != T70_CHARGER_NEVER) &&
         (Input.Now >= State.NextPowerCheck))) {
      SP_SC8989X_CHARGE_SNAPSHOT Snapshot;

      if (Io.Supply == NULL) {
        (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
      }
      Input.Supply = ReadSupply (&Io, FALSE, &Snapshot);
      Input.Charging = (Input.Supply == T70ChargerSupplyOnline) &&
                       (Snapshot.Charge.ChargeStatus == SpPowerSupplyCharging);
      LastSupply = Input.Now;
    }
    // A valid charging input and a measured battery are required before
    // adding display load. This is only a UI gate, not a boot-safety proof.
    CanLight = (Io.Gop != NULL) && Io.BacklightOwned &&
               (Input.Supply == T70ChargerSupplyOnline) &&
               (Io.BatteryMillivolts >= T70_CHARGER_MIN_UI_MV) &&
               (PanelReadySince != T70_CHARGER_NEVER) &&
               (Input.Now - PanelReadySince >= T70_CHARGER_PANEL_STABLE_MS);
    if (CanLight && !WasCanLight) {
      DrawRetryMs = 1000;
      T70ChargerRequestAnimation (&State, Input.Now);
    }
    WasCanLight = CanLight;
    T70ChargerStep (&State, &Input, &Output);

    if (!CanLight) {
      SetBacklight (&Io, FALSE);
    }
    if (Output.Draw && CanLight) {
      if (DrawBattery (Io.Gop, Output.Frame)) {
        DrawRetryMs = 1000;
        SetBacklight (&Io, TRUE);
      } else {
        SetBacklight (&Io, FALSE);
        // Retry a transient Blt failure without hammering a broken GOP.
        T70ChargerRequestAnimation (&State, Input.Now + DrawRetryMs);
        DrawRetryMs = MIN (DrawRetryMs * 2U, T70_CHARGER_MAX_DRAW_RETRY_MS);
      }
    }
    if (Output.Blank) {
      SetBacklight (&Io, FALSE);
      (VOID)PaintBlack (Io.Gop);
    }
    if (Output.Action == T70ChargerRestart) {
      // Like the stock charger: restart, and LK boots normally.
      DEBUG ((DEBUG_INFO, "T70 charger mode: power held, restarting\n"));
      SetBacklight (&Io, FALSE);
      (VOID)PaintBlack (Io.Gop);
      gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    } else if ((Output.Action == T70ChargerPowerOff) && !PowerOffTried) {
      DEBUG ((DEBUG_INFO, "T70 charger mode: unplugged, switching off\n"));
      SetBacklight (&Io, FALSE);
      (VOID)PaintBlack (Io.Gop);
      gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
      // Switch-off refused: stay dark; power held still restarts, and a
      // charger plugged in again resumes charging mode.
      DEBUG ((DEBUG_ERROR, "T70 charger mode: switch-off returned\n"));
      PowerOffTried = TRUE;
    }
    if (Input.Supply == T70ChargerSupplyOnline) {
      PowerOffTried = FALSE;
    }
    WaitPowerSample (Tick, T70_CHARGER_POLL_MS);
  }
}
