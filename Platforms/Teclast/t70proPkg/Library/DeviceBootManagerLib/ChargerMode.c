// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power-off charging for the UEFI slot. When the charger switched the tablet
// on, LK says so in /chosen atag,boot (mode 8) and boots the active slot as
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

// Panel backlight enable (stock LK panel driver; MtkPanelCore GPIO 15).
#define T70_BACKLIGHT_PIN           15U
#define T70_PINCTRL_BASE            0x10005000U
#define T70_GPIO_MODE(Pin)          (T70_PINCTRL_BASE + 0x300U + ((Pin) / 8U) * 0x10U)
#define T70_GPIO_MODE_SHIFT(Pin)    (((Pin) % 8U) * 4U)

#define T70_CHARGER_POLL_MS         50U
#define T70_CHARGER_LEVEL_EVERY_MS  2000U
#define T70_CHARGER_SUPPLY_EVERY_MS 500U

// SC8989x REG0B VBUS_STAT: 0 no input, 7 OTG (the tablet supplies VBUS).
#define T70_SC_VBUS_NONE            0U
#define T70_SC_VBUS_OTG             7U

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL    *Gop;
  MTK_PMIC_PROTOCOL               *Pmic;
  MTK_PMIC_BATTERY_ADC_PROTOCOL   *Adc;
  STOCK_POWER_READ_ONLY_PROTOCOL  *Supply;
  MTK_GPIO_PROTOCOL               *Gpio;
  BOOLEAN                         BacklightOwned;
  BOOLEAN                         BacklightOn;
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

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) || (Fdt == NULL) ||
      (FdtCheckHeader (Fdt) != 0)) {
    return FALSE;
  }
  Node = FdtPathOffset (Fdt, "/chosen");
  if (Node < 0) {
    return FALSE;
  }
  Tag = FdtGetProp (Fdt, Node, "atag,boot", &Length);
  return Tag != NULL && Length == 16 &&
         ReadUnaligned32 ((CONST UINT32 *)Tag) == T70_ATAG_BOOT_SIZE &&
         ReadUnaligned32 ((CONST UINT32 *)(Tag + 4)) == T70_ATAG_BOOT_MAGIC &&
         ReadUnaligned32 ((CONST UINT32 *)(Tag + 12)) == T70_ATAG_BOOT_TRAILER &&
         ReadUnaligned32 ((CONST UINT32 *)(Tag + 8)) == T70_LK_POWER_OFF_CHARGING;
}

// Only a backlight LK left on as a plain GPIO output is switched; otherwise
// the screen is only painted black.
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
      EFI_ERROR (Io->Gpio->GetState (T70_BACKLIGHT_PIN, &High)) || !High) {
    return;
  }
  Io->BacklightOwned = TRUE;
}

STATIC
VOID
SetBacklight (
  IN OUT T70_CHARGER_IO *Io,
  IN     BOOLEAN        On
  )
{
  if (!Io->BacklightOwned || (Io->BacklightOn == On)) {
    return;
  }
  if (!EFI_ERROR (Io->Gpio->SetState (T70_BACKLIGHT_PIN, On))) {
    Io->BacklightOn = On;
  }
}

STATIC
VOID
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
    return;
  }
  Pixel.Blue = (UINT8)Rgb;
  Pixel.Green = (UINT8)(Rgb >> 8);
  Pixel.Red = (UINT8)(Rgb >> 16);
  Pixel.Reserved = 0;
  (VOID)Gop->Blt (Gop, &Pixel, EfiBltVideoFill, 0, 0, X, Y, Width, Height, 0);
}

STATIC
VOID
PaintBlack (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop
  )
{
  if (Gop != NULL) {
    FillRect (Gop, 0, 0, Gop->Mode->Info->HorizontalResolution,
      Gop->Mode->Info->VerticalResolution, 0x000000);
  }
}

// A battery standing upright in the middle of the screen, outlined in white
// and filled with Frame + 1 green bars of six, like AOSP's battery_scale.
// Frame T70_CHARGER_FRAMES (level unknown) is the empty outline.
STATIC
VOID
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

  Width = Gop->Mode->Info->HorizontalResolution;
  Height = Gop->Mode->Info->VerticalResolution;
  BodyHeight = MIN (Width, Height) * 2 / 5;
  BodyWidth = BodyHeight / 2;
  Line = MAX (BodyHeight / 40, 3);
  CapWidth = BodyWidth / 3;
  CapHeight = BodyHeight / 16;
  X = (Width - BodyWidth) / 2;
  Y = (Height - BodyHeight + CapHeight) / 2;

  PaintBlack (Gop);
  FillRect (Gop, (Width - CapWidth) / 2, Y - CapHeight, CapWidth, CapHeight, 0xFFFFFF);
  FillRect (Gop, X, Y, BodyWidth, Line, 0xFFFFFF);
  FillRect (Gop, X, Y + BodyHeight - Line, BodyWidth, Line, 0xFFFFFF);
  FillRect (Gop, X, Y, Line, BodyHeight, 0xFFFFFF);
  FillRect (Gop, X + BodyWidth - Line, Y, Line, BodyHeight, 0xFFFFFF);

  InnerX = X + 2 * Line;
  InnerY = Y + 2 * Line;
  InnerWidth = BodyWidth - 4 * Line;
  InnerHeight = BodyHeight - 4 * Line;
  BarHeight = (InnerHeight - (T70_CHARGER_FRAMES - 1) * Line) / T70_CHARGER_FRAMES;
  Bars = (Frame < T70_CHARGER_FRAMES) ? (UINTN)Frame + 1 : 0;
  for (Bar = 0; Bar < Bars; Bar++) {
    FillRect (Gop, InnerX, InnerY + InnerHeight - (Bar + 1) * BarHeight - Bar * Line,
      InnerWidth, BarHeight, 0x4CAF50);
  }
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
VOID
ReadSupply (
  IN     T70_CHARGER_IO *Io,
  IN OUT BOOLEAN        *Online
  )
{
  SP_SC8989X_STATUS Status;

  // A failed read keeps the last answer: never switch off on a bus error.
  if ((Io->Supply == NULL) || EFI_ERROR (Io->Supply->GetSc8989xStatus (Io->Supply, &Status))) {
    return;
  }
  *Online = (Status.PowerGood != 0) ||
            ((Status.VbusStateCode != T70_SC_VBUS_NONE) && (Status.VbusStateCode != T70_SC_VBUS_OTG));
}

STATIC
UINT8
ReadLevel (
  IN T70_CHARGER_IO *Io
  )
{
  UINT16 Millivolts;

  if ((Io->Adc == NULL) ||
      EFI_ERROR (Io->Adc->Read (MtkPmicBatteryAdcCalibratedVoltage, &Millivolts)) ||
      (Millivolts < 2500) || (Millivolts > 4600)) {
    return T70_CHARGER_LEVEL_UNKNOWN;
  }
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
  UINTN               Index;
  UINT64              Start;
  INT64               LastLevel;
  INT64               LastSupply;
  BOOLEAN             Pressed;
  BOOLEAN             PowerOffTried;

  if (!LkSwitchedOnByCharger ()) {
    return;
  }
  ZeroMem (&Io, sizeof (Io));
  // Without the power key nothing could leave this mode; boot normally.
  if (EFI_ERROR (gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&Io.Pmic)) ||
      (Io.Pmic == NULL) || (Io.Pmic->PowerButtonPressed == NULL) ||
      EFI_ERROR (gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Tick))) {
    DEBUG ((DEBUG_ERROR, "T70 charger mode: no power key, booting\n"));
    return;
  }
  (VOID)gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Io.Gop);
  (VOID)gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Io.Adc);
  (VOID)gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Io.Supply);
  (VOID)gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&Io.Gpio);
  TakeBacklight (&Io);
  (VOID)gBS->SetWatchdogTimer (0, 0, 0, NULL);
  DEBUG ((DEBUG_INFO, "T70 charger mode: gop %p adc %p supply %p backlight %d\n",
    Io.Gop, Io.Adc, Io.Supply, Io.BacklightOwned));

  Start = GetPerformanceCounter ();
  T70ChargerInit (&State, 0);
  Input.ChargerOnline = TRUE;
  Input.Level = T70_CHARGER_LEVEL_UNKNOWN;
  LastLevel = -(INT64)T70_CHARGER_LEVEL_EVERY_MS;
  LastSupply = -(INT64)T70_CHARGER_SUPPLY_EVERY_MS;
  PowerOffTried = FALSE;
  for ( ; ; ) {
    Input.Now = ElapsedMs (Start);
    if (Input.Now - LastLevel >= T70_CHARGER_LEVEL_EVERY_MS) {
      Input.Level = ReadLevel (&Io);
      LastLevel = Input.Now;
    }
    if (Input.Now - LastSupply >= T70_CHARGER_SUPPLY_EVERY_MS) {
      ReadSupply (&Io, &Input.ChargerOnline);
      LastSupply = Input.Now;
    }
    Pressed = FALSE;
    Io.Pmic->PowerButtonPressed (&Pressed);
    Input.PowerKeyDown = Pressed;
    T70ChargerStep (&State, &Input, &Output);

    if (Output.Draw && (Io.Gop != NULL)) {
      DrawBattery (Io.Gop, Output.Frame);
    }
    if (Output.Draw) {
      SetBacklight (&Io, TRUE);
    }
    if (Output.Blank) {
      SetBacklight (&Io, FALSE);
      PaintBlack (Io.Gop);
    }
    if (Output.Action == T70ChargerRestart) {
      // Like the stock charger: restart, and LK boots normally.
      DEBUG ((DEBUG_INFO, "T70 charger mode: power held, restarting\n"));
      SetBacklight (&Io, TRUE);
      PaintBlack (Io.Gop);
      gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    } else if ((Output.Action == T70ChargerPowerOff) && !PowerOffTried) {
      DEBUG ((DEBUG_INFO, "T70 charger mode: unplugged, switching off\n"));
      SetBacklight (&Io, FALSE);
      PaintBlack (Io.Gop);
      gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
      // Switch-off refused: stay dark; power held still restarts, and a
      // charger plugged in again resumes charging mode.
      DEBUG ((DEBUG_ERROR, "T70 charger mode: switch-off returned\n"));
      PowerOffTried = TRUE;
    }
    if (Input.ChargerOnline) {
      PowerOffTried = FALSE;
    }
    (VOID)gBS->SetTimer (Tick, TimerRelative, EFI_TIMER_PERIOD_MILLISECONDS (T70_CHARGER_POLL_MS));
    (VOID)gBS->WaitForEvent (1, &Tick, &Index);
  }
}
