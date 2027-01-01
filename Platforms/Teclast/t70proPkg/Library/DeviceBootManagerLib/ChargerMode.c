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
#include <Protocol/T70UsbTypecDiagnostics.h>
#include "ChargerArtwork.h"
#include "ChargerCore.h"
#include "ChargerMode.h"
#include "../T70LkBoot.h"

// Panel backlight enable (stock LK panel driver; MtkPanelCore GPIO 15).
#define T70_BACKLIGHT_PIN           15U
#define T70_PINCTRL_BASE            0x10005000U
#define T70_GPIO_MODE(Pin)          (T70_PINCTRL_BASE + 0x300U + ((Pin) / 8U) * 0x10U)
#define T70_GPIO_MODE_SHIFT(Pin)    (((Pin) % 8U) * 4U)
#define T70_GPIO_DOUT(Pin)          (T70_PINCTRL_BASE + 0x100U + ((Pin) / 32U) * 0x10U)

#define T70_CHARGER_POLL_MS         20U
#define T70_CHARGER_LEVEL_EVERY_MS  2000U
#define T70_CHARGER_SUPPLY_EVERY_MS 500U
#define T70_CHARGER_PANEL_STABLE_MS 250U
#define T70_CHARGER_MIN_UI_MV       3500U
#define T70_CHARGER_MAX_UI_MV       4600U
#define T70_CHARGER_LK_GRACE_MS     2000U
#define T70_CHARGER_MAX_DRAW_RETRY_MS 30000U
typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL    *Gop;
  MTK_PMIC_PROTOCOL               *Pmic;
  MTK_PMIC_BATTERY_ADC_PROTOCOL   *Adc;
  STOCK_POWER_READ_ONLY_PROTOCOL  *Supply;
  MTK_GPIO_PROTOCOL               *Gpio;
  T70_USB_TYPEC_DIAGNOSTICS        *Typec;
  T70_CHARGER_ARTWORK             Artwork;
  BOOLEAN                         BacklightOwned;
  BOOLEAN                         BacklightOn;
  BOOLEAN                         BatteryVoltageKnown;
  UINT16                          BatteryMillivolts;
} T70_CHARGER_IO;

// The GPIO input buffer can be disabled for an LK output pad. The GPIO
// mode, direction and DOUT latch are the evidence for the driven rails.
STATIC
BOOLEAN
ReadLkOutput (
  IN  MTK_GPIO_PROTOCOL *Gpio,
  IN  UINT32            Pin,
  OUT BOOLEAN           *High
  )
{
  BOOLEAN Output;

  if (Gpio == NULL || Gpio->GetDir == NULL ||
      EFI_ERROR (Gpio->GetDir (Pin, &Output)) || !Output ||
      ((MmioRead32 (T70_GPIO_MODE (Pin)) >> T70_GPIO_MODE_SHIFT (Pin)) & 0xFU) != 0U) {
    return FALSE;
  }
  *High = (MmioRead32 (T70_GPIO_DOUT (Pin)) & (1U << (Pin % 32U))) != 0U;
  return TRUE;
}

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
  BOOLEAN High;
  UINTN   Index;

  for (Index = 0; Index < ARRAY_SIZE (Rails); Index++) {
    if (!ReadLkOutput (Io->Gpio, Rails[Index], &High) || !High) return FALSE;
  }
  return ReadLkOutput (Io->Gpio, MTK_PANEL_GPIO_EDP_RESET, &High) && !High;
}

// Sample either inherited output state before the first backlight write.
STATIC
VOID
TakeBacklight (
  IN OUT T70_CHARGER_IO *Io
  )
{
  Io->BacklightOwned = Io->Gpio != NULL && Io->Gpio->SetState != NULL &&
                       ReadLkOutput (Io->Gpio, T70_BACKLIGHT_PIN, &Io->BacklightOn);
}

STATIC
VOID
SetBacklight (
  IN OUT T70_CHARGER_IO *Io,
  IN     BOOLEAN        On
  )
{
  // Recheck the output latch and pin mode before a write. An earlier
  // unsuccessful request may still have reached the latch.
  if (!Io->BacklightOwned) return;
  if (!ReadLkOutput (Io->Gpio, T70_BACKLIGHT_PIN, &Io->BacklightOn)) {
    Io->BacklightOwned = FALSE;
    return;
  }
  if (Io->BacklightOn != On && !EFI_ERROR (Io->Gpio->SetState (T70_BACKLIGHT_PIN, On))) {
    (VOID)ReadLkOutput (Io->Gpio, T70_BACKLIGHT_PIN, &Io->BacklightOn);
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
DrawFallbackBattery (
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
      ((Power.PowerStatus & 0x7CU) != 0x0CU) || Power.Reg97Bit1 ||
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
  IN  T70_CHARGER_IO          *Io,
  OUT SP_SC8989X_CHARGE_STATE *Charge
  )
{
  T70_CHARGER_SUPPLY Supply;
  EFI_STATUS         Status;

  ZeroMem (Charge, sizeof (*Charge));
  if (Io->Supply == NULL) {
    return T70ChargerSupplyUnknown;
  }

  Supply = T70ChargerSupplyUnknown;
  Status = EFI_UNSUPPORTED;
  // Classify REG0B without reading the fault latch.
  if ((Io->Supply->Revision >= STOCK_POWER_READ_ONLY_CHARGE_STATE_REVISION) &&
      (Io->Supply->GetSc8989xChargeState != NULL)) {
    Status = Io->Supply->GetSc8989xChargeState (Io->Supply, Charge);
  }
  if (!EFI_ERROR (Status)) {
    Supply = T70ChargerSupplyFromStatus (Charge->PowerGood != 0, Charge->VbusStateCode);
    if ((Supply == T70ChargerSupplyOnline) ||
        (Charge->VbusStateCode == T70_CHARGER_SC_VBUS_OTG)) {
      return Supply;
    }
  }

  // A settled Type-C sink attachment is enough to keep waiting while the
  // SC89890H qualifies VBUS or its status is temporarily unreadable.
  if (HasTypecSinkVbus (Io->Supply)) {
    return Charge->PowerGood ? T70ChargerSupplyOnline : T70ChargerSupplyPending;
  }
  return Supply;
}

STATIC
BOOLEAN
ReadFastCharge (
  IN OUT T70_CHARGER_IO *Io
  )
{
  CONST EFI_GUID TypecGuid = T70_USB_TYPEC_DIAGNOSTICS_GUID;
  UINT16         Millivolts;
  UINT16         InputMilliamps;

  if (Io->Typec == NULL) {
    EFI_GUID Guid = TypecGuid;
    (VOID)gBS->LocateProtocol (&Guid, NULL, (VOID **)&Io->Typec);
  }
  return Io->Typec != NULL && Io->Typec->ReadChargeContract != NULL &&
         !EFI_ERROR (Io->Typec->ReadChargeContract (&Millivolts, &InputMilliamps)) &&
         Millivolts == 9000U && InputMilliamps > 100U;
}

STATIC
UINT8
ReadLevel (
  IN T70_CHARGER_IO *Io
  )
{
  UINT16 Millivolts;

  Io->BatteryVoltageKnown = FALSE;
  if ((Io->Adc == NULL) || (Io->Adc->Read == NULL) ||
      EFI_ERROR (Io->Adc->Read (MtkPmicBatteryAdcCalibratedVoltage, &Millivolts))) {
    return T70_CHARGER_LEVEL_UNKNOWN;
  }
  Io->BatteryMillivolts = Millivolts;
  Io->BatteryVoltageKnown = TRUE;
  if ((Millivolts < 2500) || (Millivolts > T70_CHARGER_MAX_UI_MV)) {
    return T70_CHARGER_LEVEL_UNKNOWN;
  }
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
  VOID               *Fdt;
  UINT64              Start;
  INT64               LastLevel;
  INT64               LastSupply;
  INT64               LastGop;
  INT64               LastGpio;
  INT64               PanelReadySince;
  UINT32              DrawRetryMs;
  BOOLEAN             CanLight;
  BOOLEAN             WasCanLight;
  BOOLEAN             SafeBatteryVoltage;
  BOOLEAN             AdapterSupportsDisplay;
  BOOLEAN             PreserveLkImage;
  BOOLEAN             Displayed;
  BOOLEAN             FastCharge;
  BOOLEAN             WasFastCharge;
  BOOLEAN             Pressed;
  BOOLEAN             WasPressed;
  BOOLEAN             PowerOffTried;

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) || !T70LkChargingBoot (Fdt)) {
    return;
  }
  ZeroMem (&Io, sizeof (Io));
  (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
  TakeBacklight (&Io);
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
  LastLevel = -(INT64)T70_CHARGER_LEVEL_EVERY_MS;
  LastSupply = -(INT64)T70_CHARGER_SUPPLY_EVERY_MS;
  LastGop = -1000;
  LastGpio = -1000;
  PanelReadySince = T70_CHARGER_NEVER;
  DrawRetryMs = 1000;
  WasCanLight = FALSE;
  Displayed = FALSE;
  AdapterSupportsDisplay = FALSE;
  FastCharge = WasFastCharge = FALSE;
  WasPressed = FALSE;
  PowerOffTried = FALSE;
  for ( ; ; ) {
    // Handle the key before ADC reads and framebuffer updates.
    if (Io.Pmic == NULL) {
      (VOID)gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&Io.Pmic);
    }
    Pressed = FALSE;
    if (Io.Pmic != NULL && Io.Pmic->PowerButtonPressed != NULL) {
      Io.Pmic->PowerButtonPressed (&Pressed);
    }
    if (Pressed && !WasPressed) {
      SetBacklight (&Io, FALSE);
      gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
      DEBUG ((DEBUG_ERROR, "T70 charger mode: restart returned\n"));
    }
    WasPressed = Pressed;
    Input.Now = ElapsedMs (Start);
    if (!Io.BacklightOwned && (Input.Now - LastGpio >= 1000)) {
      if (Io.Gpio == NULL) {
        (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
      }
      TakeBacklight (&Io);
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
    }
    if (Input.Now - LastLevel >= T70_CHARGER_LEVEL_EVERY_MS) {
      if (Io.Adc == NULL) {
        (VOID)gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Io.Adc);
      }
      Input.Level = ReadLevel (&Io);
      LastLevel = Input.Now;
    }
    // Recheck the supply before switching off at the unplug deadline.
    if ((Input.Now - LastSupply >= T70_CHARGER_SUPPLY_EVERY_MS) ||
        (!PowerOffTried && (State.NextPowerCheck != T70_CHARGER_NEVER) &&
         (Input.Now >= State.NextPowerCheck))) {
      SP_SC8989X_CHARGE_STATE Charge;

      if (Io.Supply == NULL) {
        (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
      }
      Input.Supply = ReadSupply (&Io, &Charge);
      Input.Charging = (Input.Supply == T70ChargerSupplyOnline) &&
                       (Charge.ChargeStatus == SpPowerSupplyCharging);
      AdapterSupportsDisplay = Input.Supply == T70ChargerSupplyOnline &&
                               (Charge.StatusB & SP_SC89890H_STATUS_VSYS_MIN) == 0U;
      FastCharge = Input.Supply == T70ChargerSupplyOnline && ReadFastCharge (&Io);
      LastSupply = Input.Now;
    }
    SafeBatteryVoltage = Io.BatteryVoltageKnown &&
                         Io.BatteryMillivolts >= T70_CHARGER_MIN_UI_MV &&
                         Io.BatteryMillivolts <= T70_CHARGER_MAX_UI_MV;
    // Leave LK's visible picture in place during early sampling. A
    // qualified input with system headroom can show the unknown-level icon
    // while the PMIC ADC is unavailable. A measured low pack stays dark.
    PreserveLkImage = !Displayed && Input.Now < T70_CHARGER_LK_GRACE_MS &&
                      (!Io.BatteryVoltageKnown || SafeBatteryVoltage);
    CanLight = Io.Gop != NULL && Io.BacklightOwned &&
               (Input.Supply == T70ChargerSupplyOnline || Input.Supply == T70ChargerSupplyPending) &&
               (SafeBatteryVoltage || (!Io.BatteryVoltageKnown && AdapterSupportsDisplay)) &&
               (PanelReadySince != T70_CHARGER_NEVER) &&
               (Input.Now - PanelReadySince >= T70_CHARGER_PANEL_STABLE_MS);
    if (CanLight && (!WasCanLight || FastCharge != WasFastCharge)) {
      DrawRetryMs = 1000;
      T70ChargerRequestAnimation (&State, Input.Now);
    }
    WasCanLight = CanLight;
    WasFastCharge = FastCharge;
    T70ChargerStep (&State, &Input, &Output);

    if (!CanLight && !PreserveLkImage) {
      SetBacklight (&Io, FALSE);
    }
    if (Output.Draw && CanLight) {
      EFI_STATUS DrawStatus = T70DrawStockCharger (
                                &Io.Artwork, Io.Gop, Output.Frame, Input.Level,
                                Input.Charging, FastCharge);
      if (!EFI_ERROR (DrawStatus) || DrawFallbackBattery (Io.Gop, Output.Frame)) {
        Displayed = TRUE;
        DrawRetryMs = 1000;
        SetBacklight (&Io, TRUE);
      } else {
        if (!PreserveLkImage) SetBacklight (&Io, FALSE);
        // Retry a transient Blt failure without hammering a broken GOP.
        T70ChargerRequestAnimation (&State, Input.Now + DrawRetryMs);
        DrawRetryMs = MIN (DrawRetryMs * 2U, T70_CHARGER_MAX_DRAW_RETRY_MS);
      }
    }
    if (Output.Blank && !PreserveLkImage) {
      SetBacklight (&Io, FALSE);
      if (Displayed) (VOID)PaintBlack (Io.Gop);
    }
    if ((Output.Action == T70ChargerPowerOff) && !PowerOffTried) {
      DEBUG ((DEBUG_INFO, "T70 charger mode: unplugged, switching off\n"));
      SetBacklight (&Io, FALSE);
      (VOID)PaintBlack (Io.Gop);
      gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
      // A returning shutdown leaves the key and charging loop available.
      DEBUG ((DEBUG_ERROR, "T70 charger mode: switch-off returned\n"));
      PowerOffTried = TRUE;
    }
    if (Input.Supply == T70ChargerSupplyOnline || Input.Supply == T70ChargerSupplyPending) {
      PowerOffTried = FALSE;
    }
    WaitPowerSample (Tick, T70_CHARGER_POLL_MS);
  }
}
