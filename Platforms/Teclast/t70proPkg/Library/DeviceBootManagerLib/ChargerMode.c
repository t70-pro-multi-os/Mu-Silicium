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
#define T70_CHARGER_MAX_DRAW_RETRY_MS 30000U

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
LkSwitchedOnByCharger (
  VOID
  )
{
  VOID         *Fdt;
  INT32        Node;
  INT32        Length;
  CONST UINT8  *Tag;
  UINT32       Mode;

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

  Mode = ReadUnaligned32 ((CONST UINT32 *)(Tag + 8));
  return (Mode == T70_LK_POWER_OFF_CHARGING) || (Mode == T70_LK_LOW_POWER_OFF_CHARGING);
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
T70_CHARGER_SUPPLY
ReadSupply (
  IN  T70_CHARGER_IO *Io,
  OUT BOOLEAN        *Charging
  )
{
  SP_SC8989X_CHARGE_STATE Status;

  *Charging = FALSE;
  // Supply classification needs REG0B only. Do not consume fault status.
  if ((Io->Supply == NULL) ||
      (Io->Supply->Revision < STOCK_POWER_READ_ONLY_CHARGE_STATE_REVISION) ||
      (Io->Supply->GetSc8989xChargeState == NULL) ||
      EFI_ERROR (Io->Supply->GetSc8989xChargeState (Io->Supply, &Status))) {
    return T70ChargerSupplyUnknown;
  }
  *Charging = Status.ChargeStatus == SpPowerSupplyCharging;
  return T70ChargerSupplyFromStatus (Status.PowerGood != 0, Status.VbusStateCode);
}

STATIC
UINT8
ReadLevel (
  IN T70_CHARGER_IO *Io
  )
{
  UINT16 Millivolts;

  Io->BatteryMillivolts = 0;
  if ((Io->Adc == NULL) ||
      EFI_ERROR (Io->Adc->Read (MtkPmicBatteryAdcCalibratedVoltage, &Millivolts)) ||
      (Millivolts < 2500) || (Millivolts > 4600)) {
    return T70_CHARGER_LEVEL_UNKNOWN;
  }
  Io->BatteryMillivolts = Millivolts;
  return T70ChargerLevelFromMillivolts (Millivolts);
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
  EFI_STATUS          TimerStatus;
  UINTN               Index;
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

  if (!LkSwitchedOnByCharger ()) {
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
      if (Io.Supply == NULL) {
        (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
      }
      Input.Supply = ReadSupply (&Io, &Input.Charging);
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
    if (Tick != NULL) {
      TimerStatus = gBS->SetTimer (Tick, TimerRelative, EFI_TIMER_PERIOD_MILLISECONDS (T70_CHARGER_POLL_MS));
      if (!EFI_ERROR (TimerStatus)) {
        TimerStatus = gBS->WaitForEvent (1, &Tick, &Index);
        if (!EFI_ERROR (TimerStatus)) {
          continue;
        }
      }
    }
    gBS->Stall (T70_CHARGER_POLL_MS * 1000U);
  }
}
