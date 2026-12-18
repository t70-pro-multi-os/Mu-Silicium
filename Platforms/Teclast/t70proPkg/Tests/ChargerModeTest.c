// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production pre-console loop with fake time, PMIC, supply and GOP.
#include "MediaTekTest.h"
#include <setjmp.h>
#include "../Library/DeviceBootManagerLib/ChargerCore.c"
#include "../Library/DeviceBootManagerLib/ChargerMode.c"

EFI_GUID gFdtTableGuid, gMediaTekGpioProtocolGuid, gMediaTekPmicProtocolGuid;
EFI_GUID gMediaTekPmicBatteryAdcProtocolGuid, gStockPowerReadOnlyProtocolGuid;
EFI_GUID gEfiGraphicsOutputProtocolGuid;
static EFI_RUNTIME_SERVICES Runtime;
EFI_RUNTIME_SERVICES *gRT = &Runtime;
static UINT32 Tag[] = { 16, 0x41000802, 8, 2 };
static MTK_PMIC_PROTOCOL Pmic;
static MTK_PMIC_BATTERY_ADC_PROTOCOL Adc;
static STOCK_POWER_READ_ONLY_PROTOCOL Supply;
static MTK_GPIO_PROTOCOL Gpio;
static EFI_GRAPHICS_OUTPUT_PROTOCOL Gop;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION Info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE Mode;
static jmp_buf End;
static unsigned InitialMv, FinalMv, Reads, Samples, Bars, Lit, FrameBars, MaxBars;
static unsigned Waits, Stalls, Closes;
static UINT64 IntervalNs;
static BOOLEAN SingleRecoverySample;
static BOOLEAN NoChargerStatus, ShutdownReturns;
static UINT64 AdcAvailableAt;
static unsigned InitialAdcErrors, Shutdowns;
static SP_POWER_SUPPLY_STATUS ChargeStatus = SpPowerSupplyCharging;
static UINT64 ChargeStartsAt;
static BOOLEAN TrickleCharge, AtVsysMin;
static UINT16 SnapshotSysMinMv = 3500U;
static UINT8 SnapshotControl3 = SP_SC89890H_CHARGE_ENABLE | 0x0AU;
static unsigned SnapshotSamples;
static BOOLEAN Dark, Disconnect, MissingKey, FailedSupply, WeakSupply, FailedTcpc;
static UINT8 TcpcPower, TcpcCc, TcpcRole, TcpcSafe0;
static UINT64 VbusLostAt, SourceQualifiedAt;
static BOOLEAN LocalOtgSource;
static unsigned PowerSamples, CcSamples;
static unsigned PanelReadFailures, PanelReads, BacklightWriteFailures, BacklightWrites;
static BOOLEAN InitiallyDark, PanelNotReady;
static UINT64 LastVoltage, LastSupply;
enum { Returned = 1, Timeout, Restart, Shutdown };

static BOOLEAN UsesBootHold(void) {
  return Tag[2] == 0 || Tag[2] == 2;
}

EFI_STATUS EFIAPI EfiGetSystemConfigurationTable(EFI_GUID *Guid, VOID **Fdt) {
  CHECK(Guid == &gFdtTableGuid); *Fdt = Tag; return EFI_SUCCESS;
}
INT32 EFIAPI FdtCheckHeader(CONST VOID *Fdt) { return Fdt != Tag; }
INT32 EFIAPI FdtPathOffset(CONST VOID *Fdt, CONST CHAR8 *Path) {
  CHECK(Fdt == Tag && !strcmp(Path,"/chosen")); return 1;
}
CONST VOID *EFIAPI FdtGetProp(CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Key, INT32 *Len) {
  CHECK(Fdt == Tag && Node == 1 && !strcmp(Key,"atag,boot"));
  *Len = sizeof(Tag); return Tag;
}
UINT32 EFIAPI ReadUnaligned32(CONST VOID *Ptr) {
  UINT32 Value; memcpy(&Value,Ptr,sizeof(Value)); return Value;
}
UINT64 EFIAPI DivU64x32(UINT64 N, UINT32 D) { return N/D; }
UINT64 EFIAPI MultU64x32(UINT64 N, UINT32 D) { return N*D; }
UINT32 EFIAPI MmioRead32(UINTN Address) {
  CHECK(Address >= T70_PINCTRL_BASE && Address < T70_PINCTRL_BASE + 0x1000); return 0;
}
static EFI_STATUS EFIAPI Locate(EFI_GUID *Guid, VOID *Registration, VOID **Object) {
  CHECK(!Registration);
  if (Guid == &gMediaTekGpioProtocolGuid) *Object = &Gpio;
  else if (Guid == &gMediaTekPmicProtocolGuid && !MissingKey) *Object = &Pmic;
  else if (Guid == &gMediaTekPmicBatteryAdcProtocolGuid && TimeNs >= AdcAvailableAt) *Object = &Adc;
  else if (Guid == &gStockPowerReadOnlyProtocolGuid) *Object = &Supply;
  else if (Guid == &gEfiGraphicsOutputProtocolGuid) *Object = &Gop;
  else return EFI_NOT_FOUND;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetDir(UINT32 Pin, BOOLEAN *Output) {
  (void)Pin; *Output = TRUE; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetState(UINT32 Pin, BOOLEAN *High) {
  if (Pin == MTK_PANEL_GPIO_AVDD) {
    ++PanelReads;
    if (PanelReadFailures) {
      --PanelReadFailures;
      return EFI_DEVICE_ERROR;
    }
    if (PanelNotReady) {
      *High = FALSE;
      return EFI_SUCCESS;
    }
  }
  *High = Pin == T70_BACKLIGHT_PIN ? !Dark : Pin != MTK_PANEL_GPIO_EDP_RESET;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetState(UINT32 Pin, BOOLEAN High) {
  CHECK(Pin == T70_BACKLIGHT_PIN);
  if (High) {
    if (!UsesBootHold()) CHECK(Bars && TimeNs >= 250000000ULL);
    ++BacklightWrites;
    if (BacklightWriteFailures) { --BacklightWriteFailures; return EFI_DEVICE_ERROR; }
    ++Lit;
  }
  Dark = !High; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Blt(EFI_GRAPHICS_OUTPUT_PROTOCOL *This, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixel,
    EFI_GRAPHICS_OUTPUT_BLT_OPERATION Op, UINTN Sx, UINTN Sy, UINTN X, UINTN Y, UINTN W, UINTN H, UINTN Delta) {
  CHECK(This == &Gop && Op == EfiBltVideoFill && !Sx && !Sy && !Delta);
  CHECK(W && H && X+W <= Info.HorizontalResolution && Y+H <= Info.VerticalResolution);
  if (Pixel->Green == 0 && W == Info.HorizontalResolution && H == Info.VerticalResolution)
    FrameBars = 0;
  if (Pixel->Green == 0xaf) {
    ++Bars;
    if (++FrameBars > MaxBars) MaxBars = FrameBars;
  }
  return EFI_SUCCESS;
}
static VOID EFIAPI PowerKey(BOOLEAN *Pressed) { *Pressed = TimeNs >= 350000000ULL && !Disconnect; }
static EFI_STATUS EFIAPI Voltage(MTK_PMIC_BATTERY_ADC_CHANNEL Channel, UINT16 *Mv) {
  CHECK(Channel == MtkPmicBatteryAdcCalibratedVoltage);
  LastVoltage = TimeNs; ++Reads;
  if (Reads <= InitialAdcErrors) return EFI_DEVICE_ERROR;
  *Mv = (UINT16)((TimeNs >= 2350000000ULL && (!SingleRecoverySample || TimeNs < 3000000000ULL))
                  ? FinalMv : InitialMv);
  return *Mv ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
static EFI_STATUS EFIAPI StatusRead(STOCK_POWER_READ_ONLY_PROTOCOL *This, SP_SC8989X_CHARGE_STATE *S) {
  CHECK(This == &Supply); LastSupply = TimeNs; ++Samples;
  if (NoChargerStatus || (FailedSupply && TimeNs >= 2350000000ULL)) return EFI_DEVICE_ERROR;
  ZeroMem(S,sizeof(*S));
  if (LocalOtgSource) {
    S->VbusStateCode = T70_CHARGER_SC_VBUS_OTG;
    return EFI_SUCCESS;
  }
  if (!Disconnect && (!WeakSupply || (SourceQualifiedAt && TimeNs >= SourceQualifiedAt))) {
    S->PowerGood = 1; S->VbusStateCode = 3;
    S->ChargeStatus = TimeNs < ChargeStartsAt ? SpPowerSupplyNotCharging : ChargeStatus;
    if (S->ChargeStatus == SpPowerSupplyCharging) {
      S->ChargeStateCode = TrickleCharge ? 1 : 2;
    } else if (S->ChargeStatus == SpPowerSupplyFull) {
      S->ChargeStateCode = 3;
    }
    S->StatusB = (UINT8)((S->VbusStateCode << 5) | (S->ChargeStateCode << 3) |
                         (S->PowerGood << 2) | AtVsysMin);
  }
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SnapshotRead(STOCK_POWER_READ_ONLY_PROTOCOL *This,
    SP_SC8989X_CHARGE_SNAPSHOT *S) {
  EFI_STATUS Status;

  ZeroMem(S, sizeof(*S));
  ++SnapshotSamples;
  Status = StatusRead(This, &S->Charge);
  if (EFI_ERROR(Status)) return Status;
  S->PowerPath.SystemMinimumMillivolts = SnapshotSysMinMv;
  S->PowerPath.Control3 = SnapshotControl3;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI PowerRead(STOCK_POWER_READ_ONLY_PROTOCOL *This,
    SP_HUSB311_POWER_STATUS *S) {
  CHECK(This == &Supply);
  ++PowerSamples;
  if (FailedTcpc) return EFI_DEVICE_ERROR;
  ZeroMem(S,sizeof(*S));
  S->PowerStatus = !WeakSupply || (VbusLostAt && TimeNs >= VbusLostAt) ? 0x08 : TcpcPower;
  S->VbusPresent = (S->PowerStatus >> 2) & 1U;
  S->Reg97Bit1 = S->VbusPresent ? TcpcSafe0 : 1U;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI CcRead(STOCK_POWER_READ_ONLY_PROTOCOL *This,
    SP_HUSB311_CC_STATUS *S) {
  CHECK(This == &Supply);
  ++CcSamples;
  ZeroMem(S,sizeof(*S));
  S->CcStatus=TcpcCc; S->RoleControl=TcpcRole;
  S->RoleControlWasRead=(TcpcCc & 0x20U) == 0;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Create(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Notify, VOID *Context, EFI_EVENT *Event) {
  CHECK(Type == EVT_TIMER && Tpl == TPL_CALLBACK && !Notify && !Context && Event);
  if (Tag[2] == 8) return EFI_OUT_OF_RESOURCES;
  *Event = (EFI_EVENT)&TimeNs;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Watchdog(UINTN Seconds, UINT64 Code, UINTN Size, CHAR16 *Data) {
  CHECK(!Seconds && !Code && !Size && !Data); return EFI_SUCCESS;
}
static void Advance(void) {
  TimeNs += IntervalNs;
  UINT64 Deadline = WeakSupply ? 26000000000ULL :
                    (Disconnect || UsesBootHold()) ? 12500000000ULL : 3000000000ULL;
  if (TimeNs >= Deadline)
    longjmp(End,Timeout);
}
static EFI_STATUS EFIAPI Stall(UINTN Us) {
  CHECK(Us == (UsesBootHold() ? 500000 : 50000));
  IntervalNs=Us*1000ULL; ++Stalls;
  Advance();
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI ArmTimer(EFI_EVENT Event, EFI_TIMER_DELAY Type, UINT64 Trigger) {
  CHECK(Event == (EFI_EVENT)&TimeNs && Type == TimerRelative &&
        Trigger == (UsesBootHold() ? 5000000 : 500000));
  IntervalNs=Trigger*100ULL;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Wait(UINTN Count, EFI_EVENT *Events, UINTN *Index) {
  CHECK(Count == 1 && *Events == (EFI_EVENT)&TimeNs);
  if (++Waits == 2) return EFI_DEVICE_ERROR; // one transient failure falls back to Stall
  *Index = 0;
  Advance();
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Close(EFI_EVENT Event) {
  CHECK(Event == (EFI_EVENT)&TimeNs && UsesBootHold());
  ++Closes; return EFI_SUCCESS;
}
static VOID EFIAPI Reset(EFI_RESET_TYPE Type, EFI_STATUS Status, UINTN Size, VOID *Data) {
  CHECK(Dark && Status == EFI_SUCCESS && !Size && !Data);
  CHECK(Type == EfiResetCold || Type == EfiResetShutdown);
  if (Type == EfiResetShutdown) {
    ++Shutdowns;
    if (ShutdownReturns) return;
  }
  longjmp(End,Type == EfiResetCold ? Restart : Shutdown);
}
static int Run(UINT32 BootMode, unsigned Before, unsigned AtPress) {
  Tag[2]=BootMode; InitialMv=Before; FinalMv=AtPress;
  TimeNs=LastVoltage=LastSupply=0; Dark=InitiallyDark; Reads=Samples=Bars=Lit=FrameBars=MaxBars=0;
  PanelReads=BacklightWrites=0;
  Waits=Stalls=Closes=PowerSamples=CcSamples=Shutdowns=SnapshotSamples=0; IntervalNs=0;
  int Outcome=setjmp(End);
  if (Outcome) return Outcome;
  T70ChargerMode();
  return Returned;
}
int main(void) {
  Services.LocateProtocol=Locate; Services.CreateEvent=Create; Services.Stall=Stall;
  Services.SetTimer=ArmTimer; Services.WaitForEvent=Wait; Services.CloseEvent=Close;
  Services.SetWatchdogTimer=Watchdog; Runtime.ResetSystem=Reset;
  Gpio.GetDir=GetDir; Gpio.GetState=GetState; Gpio.SetState=SetState;
  Pmic.PowerButtonPressed=PowerKey; Adc.Read=Voltage;
  Supply.Revision=STOCK_POWER_READ_ONLY_PROTOCOL_REVISION; Supply.GetSc8989xChargeState=StatusRead;
  Supply.GetSc8989xChargeSnapshot=SnapshotRead;
  Supply.GetHusb311PowerStatus=PowerRead; Supply.GetHusb311CcStatus=CcRead;
  Info.HorizontalResolution=1400; Info.VerticalResolution=2240; Mode.Info=&Info; Gop.Mode=&Mode; Gop.Blt=Blt;
  const unsigned BootModes[] = {0, 2}; // Normal and slotless recovery-to-UEFI.
  for (unsigned Index=0; Index<ARRAY_SIZE(BootModes); ++Index) {
    unsigned M=BootModes[Index];
    CHECK(Run(M,3800,3800)==Returned && Reads==1 && !Samples && !Lit && !Waits);
    CHECK(Run(M,3450,3450)==Returned && Reads==1 && !Waits && !Stalls);
    InitiallyDark=TRUE;
    CHECK(Run(M,3800,3800)==Returned && Dark && !BacklightWrites);
    T70BootLogoDrawn();
    CHECK(!Dark && BacklightWrites==1);
    CHECK(Run(M,3800,3800)==Returned && Dark);
    PanelNotReady=TRUE;
    T70BootLogoDrawn();
    CHECK(Dark && !BacklightWrites);
    PanelNotReady=FALSE;
    InitiallyDark=FALSE;
    TrickleCharge=TRUE;
    CHECK(Run(M,0,0)==Timeout && Dark && !BacklightWrites);
    T70BootLogoDrawn();
    CHECK(Dark && !BacklightWrites);
    SnapshotSysMinMv=3400U;
    CHECK(Run(M,0,0)==Timeout && Dark && !BacklightWrites);
    SnapshotSysMinMv=3500U;
    TrickleCharge=FALSE;
    PanelReadFailures=1;
    CHECK(Run(M,3400,3500)==Returned && !Dark && Lit==1 && PanelReads==2 &&
          TimeNs==3020000000ULL);
    PanelNotReady=TRUE;
    CHECK(Run(M,3400,3500)==Returned && Dark && !BacklightWrites &&
          PanelReads==4 && TimeNs==3060000000ULL);
    PanelNotReady=FALSE;
    InitiallyDark=TRUE;
    CHECK(Run(M,3400,3500)==Returned && Dark && !BacklightWrites && !PanelReads &&
          TimeNs==3000000000ULL);
    InitiallyDark=FALSE;
    BacklightWriteFailures=1;
    CHECK(Run(M,3400,3500)==Returned && !Dark && Lit==1 && PanelReads==2 &&
          BacklightWrites==2 && TimeNs==3020000000ULL);

    CHECK(Run(M,0,0)==Returned && TimeNs==1500000000ULL && Reads>=4 &&
          Samples==2 && Closes==1 && !Dark && !Shutdowns);
    ChargeStatus=SpPowerSupplyNotCharging;
    CHECK(Run(M,0,0)==Timeout && Dark && Samples>20 && !Shutdowns);
    CHECK(Run(M,0,3650)==Returned && TimeNs==2500000000ULL && Closes==1 && !Shutdowns);
    ChargeStatus=SpPowerSupplyCharging;
    ChargeStartsAt=8000000000ULL;
    CHECK(Run(M,0,0)==Returned && TimeNs==8500000000ULL && Closes==1 && !Shutdowns);
    ChargeStartsAt=0;
    TrickleCharge=TRUE;
    CHECK(Run(M,0,0)==Timeout && Dark && Samples>20 && !Shutdowns);
    TrickleCharge=FALSE;
    AtVsysMin=TRUE;
    CHECK(Run(M,0,0)==Timeout && Dark && Samples>20 && !Shutdowns);
    AtVsysMin=FALSE;
    ChargeStatus=SpPowerSupplyFull;
    CHECK(Run(M,0,0)==Returned && TimeNs==1500000000ULL && Samples==2 && SnapshotSamples==2 && !Shutdowns);
    ChargeStatus=SpPowerSupplyCharging;
    SnapshotSysMinMv=3400U;
    CHECK(Run(M,0,0)==Timeout && Dark && SnapshotSamples>20 && !Shutdowns);
    SnapshotSysMinMv=0U;
    CHECK(Run(M,0,0)==Timeout && Dark && SnapshotSamples>20 && !Shutdowns);
    SnapshotSysMinMv=3500U;
    SnapshotControl3=0x0AU; // CHG_CONFIG clear
    CHECK(Run(M,0,0)==Timeout && Dark && SnapshotSamples>20 && !Shutdowns);
    SnapshotControl3=SP_SC89890H_CHARGE_ENABLE | SP_SC8989X_BOOST_ENABLE_MASK | 0x0AU;
    CHECK(Run(M,0,0)==Timeout && Dark && SnapshotSamples>20 && !Shutdowns);
    SnapshotControl3=SP_SC89890H_CHARGE_ENABLE | 0x0EU;
    SnapshotSysMinMv=3700U;
    CHECK(Run(M,0,0)==Returned && TimeNs==1500000000ULL && SnapshotSamples==2 && !Shutdowns);
    Supply.Revision=STOCK_POWER_READ_ONLY_CHARGE_STATE_REVISION;
    CHECK(Run(M,0,0)==Timeout && Dark && !SnapshotSamples && Samples>20 && !Shutdowns);
    Supply.Revision=STOCK_POWER_READ_ONLY_PROTOCOL_REVISION;
    SnapshotSysMinMv=3500U;
    SnapshotControl3=SP_SC89890H_CHARGE_ENABLE | 0x0AU;
    AdcAvailableAt=500000000ULL;
    CHECK(Run(M,3400,3500)==Returned && TimeNs==3000000000ULL && Reads>=5 &&
          Samples>=4 && Closes==1 && !Shutdowns);
    AdcAvailableAt=0;
    InitialAdcErrors=1;
    CHECK(Run(M,3300,3500)==Returned && TimeNs==3000000000ULL && Samples>=4 && !Shutdowns);
    InitialAdcErrors=0;
    NoChargerStatus=TRUE;
    CHECK(Run(M,0,0)==Shutdown && Dark && Shutdowns==1 && TimeNs==11000000000ULL);
    ShutdownReturns=TRUE;
    CHECK(Run(M,0,0)==Timeout && Shutdowns==1 && !Closes && Dark);
    CHECK(Dark && !BacklightWrites && !PanelReads);
    AdcAvailableAt=11500000000ULL;
    CHECK(Run(M,3650,3650)==Returned && Shutdowns==1 && Closes==1 && !Dark);
    CHECK(TimeNs==11500000000ULL);
    AdcAvailableAt=0;
    ShutdownReturns=NoChargerStatus=FALSE;
    CHECK(Run(M,3300,3300)==Timeout && Dark && !Bars && !Lit && Samples && Waits);
    CHECK(Run(M,3400,3500)==Returned && TimeNs==3000000000ULL && Closes==1 && !Dark && Lit==1 && !SnapshotSamples);
    CHECK(Run(M,3400,3499)==Timeout && Dark && !Closes);
    SingleRecoverySample=TRUE;
    CHECK(Run(M,3400,3550)==Timeout && Dark && !Closes);
    SingleRecoverySample=FALSE; FailedSupply=TRUE;
    CHECK(Run(M,3400,0)==Timeout && Dark && !Closes);
    FailedSupply=FALSE; Disconnect=TRUE;
    CHECK(Run(M,3400,3400)==Shutdown && Dark && TimeNs==10000000000ULL);
    CHECK(Run(M,3400,0)==Shutdown && Dark && TimeNs==10000000000ULL && Shutdowns==1);
    Disconnect=FALSE;
  }
  CHECK(Run(99,3300,3300)==Returned && !Reads && !Samples && !Waits);
  for (unsigned M=8;M<=9;++M) {
    CHECK(Run(M,3400,3400)==Timeout && !Lit && !Bars);
    CHECK(Run(M,3800,3499)==Timeout && Lit && Dark);
    CHECK(Run(M,3800,0)==Timeout && Lit && Dark);
    CHECK(Run(M,3800,3500)==Restart && Lit && Bars && !SnapshotSamples);
    CHECK(LastVoltage==2350000000ULL && LastSupply==LastVoltage);
    CHECK(M==8 ? (Stalls==47 && Waits==0) : (Waits==47 && Stalls==1));
    CHECK(MaxBars > 2); // charging at about 35 percent advances the bars
    ChargeStatus=SpPowerSupplyNotCharging;
    CHECK(Run(M,3800,3800)==Restart && Lit && MaxBars==2);
    ChargeStatus=SpPowerSupplyFull;
    CHECK(Run(M,3800,3800)==Restart && Lit && MaxBars==2);
    ChargeStatus=SpPowerSupplyCharging;
    FailedSupply=TRUE;
    CHECK(Run(M,3800,3800)==Timeout && Dark);
    FailedSupply=FALSE; Disconnect=TRUE;
    CHECK(Run(M,3800,3800)==Shutdown && !Lit && TimeNs==10000000000ULL);
    Disconnect=FALSE; MissingKey=TRUE;
    CHECK(Run(M,3800,3800)==Shutdown && !Lit);
    MissingKey=FALSE;
  }

  // The SC89890H has not qualified VBUS, but TCPC still sees a source.
  WeakSupply=TRUE; TcpcPower=0x0c; TcpcCc=0x11; TcpcRole=0x4a;
  CHECK(Run(0,3400,3400)==Timeout && Dark && !Lit && PowerSamples && CcSamples);
  CHECK(Run(2,3400,3400)==Timeout && Dark && !Lit && PowerSamples && CcSamples);
  CHECK(Run(8,3800,3800)==Timeout && Dark && !Bars && !Lit && PowerSamples && CcSamples);
  CHECK(Run(9,3400,3400)==Timeout && Dark && !Bars && !Lit && PowerSamples && CcSamples);

  for (unsigned Index=0; Index<ARRAY_SIZE(BootModes); ++Index) {
    unsigned M=BootModes[Index];
    CHECK(Run(M,0,0)==Timeout && Dark && PowerSamples && CcSamples && !Shutdowns);
    CHECK(TimeNs==26000000000ULL && !Closes);
    NoChargerStatus=TRUE;
    CHECK(Run(M,0,0)==Timeout && Dark && PowerSamples && CcSamples && !Shutdowns);
    CHECK(TimeNs==26000000000ULL && !Closes);
    NoChargerStatus=FALSE;
    SourceQualifiedAt=11000000000ULL;
    CHECK(Run(M,0,0)==Returned && TimeNs==11500000000ULL && Closes==1 && !Shutdowns);
    SourceQualifiedAt=0;
    CHECK(Run(M,0,3650)==Returned && TimeNs==2500000000ULL && Closes==1 && !Shutdowns);
    VbusLostAt=12000000000ULL;
    CHECK(Run(M,0,0)==Shutdown && Dark && TimeNs==22000000000ULL && Shutdowns==1);
    VbusLostAt=0;
    LocalOtgSource=TRUE;
    CHECK(Run(M,0,0)==Shutdown && Dark && TimeNs==11000000000ULL && !PowerSamples);
    LocalOtgSource=FALSE;
  }

  TcpcRole=0x0e; // Fixed Rd on CC1, with CC2 open.
  CHECK(Run(2,3400,3400)==Timeout && Dark && !Lit && PowerSamples && CcSamples);
  TcpcRole=0x4a;

  // The unplug timer starts fresh once the external VBUS sample disappears.
  VbusLostAt=1000000000ULL;
  CHECK(Run(2,3400,3400)==Shutdown && Dark && TimeNs==11000000000ULL && CcSamples==2);
  VbusLostAt=0;

  // Uninitialized/disabled TCPC and a local source do not prove sink VBUS.
  TcpcPower=0x4c;
  CHECK(Run(2,3400,3400)==Shutdown && TimeNs==10000000000ULL && !CcSamples);
  TcpcPower=0x04;
  CHECK(Run(2,3400,3400)==Shutdown && TimeNs==10000000000ULL && !CcSamples);
  TcpcPower=0x0c; TcpcCc=0x01; TcpcRole=0x05;
  CHECK(Run(9,3400,3400)==Shutdown && Dark && TimeNs==10000000000ULL && CcSamples);
  TcpcCc=0x31; TcpcRole=0x4a;
  CHECK(Run(2,3400,3400)==Shutdown && TimeNs==10000000000ULL && CcSamples);
  TcpcCc=0x11; TcpcSafe0=1;
  CHECK(Run(2,3400,3400)==Shutdown && TimeNs==10000000000ULL && !CcSamples);
  TcpcSafe0=0; FailedTcpc=TRUE;
  CHECK(Run(2,3400,3400)==Shutdown && TimeNs==10000000000ULL && PowerSamples && !CcSamples);
  printf("Charger mode: %u checks passed (production loop, simulated boot services and panel)\n",Checks);
  return 0;
}
