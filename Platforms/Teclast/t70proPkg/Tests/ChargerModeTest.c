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
static SP_POWER_SUPPLY_STATUS ChargeStatus = SpPowerSupplyCharging;
static BOOLEAN Dark, Disconnect, MissingKey, FailedSupply;
static UINT64 LastVoltage, LastSupply;
enum { Returned = 1, Timeout, Restart, Shutdown };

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
  else if (Guid == &gMediaTekPmicBatteryAdcProtocolGuid) *Object = &Adc;
  else if (Guid == &gStockPowerReadOnlyProtocolGuid) *Object = &Supply;
  else if (Guid == &gEfiGraphicsOutputProtocolGuid) *Object = &Gop;
  else return EFI_NOT_FOUND;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetDir(UINT32 Pin, BOOLEAN *Output) {
  (void)Pin; *Output = TRUE; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetState(UINT32 Pin, BOOLEAN *High) {
  *High = Pin == T70_BACKLIGHT_PIN ? !Dark : Pin != MTK_PANEL_GPIO_EDP_RESET;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetState(UINT32 Pin, BOOLEAN High) {
  CHECK(Pin == T70_BACKLIGHT_PIN);
  if (High) {
    if (Tag[2] != T70_LK_NORMAL_BOOT) CHECK(Bars && TimeNs >= 250000000ULL);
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
  *Mv = (UINT16)((TimeNs >= 2350000000ULL && (!SingleRecoverySample || TimeNs < 3000000000ULL))
                  ? FinalMv : InitialMv);
  return *Mv ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
static EFI_STATUS EFIAPI StatusRead(STOCK_POWER_READ_ONLY_PROTOCOL *This, SP_SC8989X_CHARGE_STATE *S) {
  CHECK(This == &Supply); LastSupply = TimeNs; ++Samples;
  if (FailedSupply && TimeNs >= 2350000000ULL) return EFI_DEVICE_ERROR;
  ZeroMem(S,sizeof(*S));
  if (!Disconnect) {
    S->PowerGood = 1; S->VbusStateCode = 3;
    S->ChargeStateCode = ChargeStatus == SpPowerSupplyCharging ? 2 : ChargeStatus == SpPowerSupplyFull ? 3 : 0;
    S->ChargeStatus = ChargeStatus;
  }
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
  if (TimeNs >= ((Disconnect || Tag[2] == T70_LK_NORMAL_BOOT) ? 11000000000ULL : 3000000000ULL))
    longjmp(End,Timeout);
}
static EFI_STATUS EFIAPI Stall(UINTN Us) {
  CHECK(Us == (Tag[2] == T70_LK_NORMAL_BOOT ? 500000 : 50000));
  IntervalNs=Us*1000ULL; ++Stalls;
  Advance();
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI ArmTimer(EFI_EVENT Event, EFI_TIMER_DELAY Type, UINT64 Trigger) {
  CHECK(Event == (EFI_EVENT)&TimeNs && Type == TimerRelative &&
        Trigger == (Tag[2] == T70_LK_NORMAL_BOOT ? 5000000 : 500000));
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
  CHECK(Event == (EFI_EVENT)&TimeNs && Tag[2] == T70_LK_NORMAL_BOOT);
  ++Closes; return EFI_SUCCESS;
}
static VOID EFIAPI Reset(EFI_RESET_TYPE Type, EFI_STATUS Status, UINTN Size, VOID *Data) {
  CHECK(Dark && Status == EFI_SUCCESS && !Size && !Data);
  CHECK(Type == EfiResetCold || Type == EfiResetShutdown);
  longjmp(End,Type == EfiResetCold ? Restart : Shutdown);
}
static int Run(UINT32 BootMode, unsigned Before, unsigned AtPress) {
  Tag[2]=BootMode; InitialMv=Before; FinalMv=AtPress;
  TimeNs=LastVoltage=LastSupply=0; Dark=FALSE; Reads=Samples=Bars=Lit=FrameBars=MaxBars=0;
  Waits=Stalls=Closes=0; IntervalNs=0;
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
  Info.HorizontalResolution=1400; Info.VerticalResolution=2240; Mode.Info=&Info; Gop.Mode=&Mode; Gop.Blt=Blt;
  CHECK(Run(0,3800,3800)==Returned && Reads==1 && !Samples && !Lit && !Waits);
  CHECK(Run(0,3450,3450)==Returned && Reads==1 && !Waits && !Stalls);
  CHECK(Run(0,0,0)==Returned && Reads==1 && !Samples && !Waits);
  CHECK(Run(2,3300,3300)==Returned && !Reads && !Samples && !Waits);
  CHECK(Run(99,3300,3300)==Returned && !Reads && !Samples && !Waits);
  CHECK(Run(0,3400,3400)==Timeout && Dark && !Bars && !Lit);
  CHECK(Run(0,3400,3500)==Returned && TimeNs==3000000000ULL && Closes==1 && !Dark && Lit==1);
  CHECK(Run(0,3400,3499)==Timeout && Dark && !Closes);
  SingleRecoverySample=TRUE;
  CHECK(Run(0,3400,3550)==Timeout && Dark && !Closes);
  SingleRecoverySample=FALSE; FailedSupply=TRUE;
  CHECK(Run(0,3400,0)==Timeout && Dark && !Closes);
  FailedSupply=FALSE; Disconnect=TRUE;
  CHECK(Run(0,3400,3400)==Shutdown && Dark && TimeNs==10000000000ULL);
  Disconnect=FALSE;
  for (unsigned M=8;M<=9;++M) {
    CHECK(Run(M,3400,3400)==Timeout && !Lit && !Bars);
    CHECK(Run(M,3800,3499)==Timeout && Lit && Dark);
    CHECK(Run(M,3800,0)==Timeout && Lit && Dark);
    CHECK(Run(M,3800,3500)==Restart && Lit && Bars);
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
  printf("Charger mode: %u checks passed (production loop, simulated boot services and panel)\n",Checks);
  return 0;
}
