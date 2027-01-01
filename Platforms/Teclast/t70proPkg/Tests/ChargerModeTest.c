// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production pre-console loop with fake time, PMIC, supply and GOP.
#include "MediaTekTest.h"
#include <setjmp.h>
#include "../Library/DeviceBootManagerLib/ChargerCore.c"
#include "../Library/DeviceBootManagerLib/ChargerArtwork.c"
#include "../Library/DeviceBootManagerLib/ChargerMode.c"

EFI_GUID gFdtTableGuid, gMediaTekGpioProtocolGuid, gMediaTekPmicProtocolGuid;
EFI_GUID gMediaTekPmicBatteryAdcProtocolGuid, gStockPowerReadOnlyProtocolGuid;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiDecompressProtocolGuid;
static EFI_RUNTIME_SERVICES Runtime;
EFI_RUNTIME_SERVICES *gRT = &Runtime;
static UINT32 Tag[] = {16, 0x41000802, 8, 2};
static INT32 TagBytes = sizeof(Tag);
static MTK_PMIC_PROTOCOL Pmic;
static MTK_PMIC_BATTERY_ADC_PROTOCOL Adc;
static STOCK_POWER_READ_ONLY_PROTOCOL Supply;
static MTK_GPIO_PROTOCOL Gpio;
static EFI_GRAPHICS_OUTPUT_PROTOCOL Gop;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION Info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE Mode;
static jmp_buf End;
static UINT16 BatteryMv;
static UINT64 PressAt, ReleaseAt, PressAgainAt, PmicAvailableAt;
static UINT64 IntervalNs, DeadlineNs;
static UINTN Reads, Samples, Bars, Lit, FrameBars, MaxBars, Drawn, BlankWrites, InputReads;
static UINTN Waits, Stalls, Restarts, Shutdowns;
static UINTN StockBlits;
static UINT8 StockBackground;
static BOOLEAN UseStockGraphics, StockReadFails;
static struct {
  STOCK_CHARGER_PACKAGE Header;
  UINT32                Compressed[STOCK_FRAME_COUNT][3];
} StockGraphics;
static BOOLEAN Dark, InheritedLit, RestartReturns, ShutdownReturns;
static BOOLEAN Disconnected, PendingSupply, BadTcpc, PanelNotReady;
static BOOLEAN SystemAtMinimum, TcpcSourcing;
static SP_POWER_SUPPLY_STATUS ChargeStatus = SpPowerSupplyCharging;
enum {Returned = 1, Timeout, Restart, Shutdown};

EFI_STATUS EFIAPI EfiGetSystemConfigurationTable(EFI_GUID *Guid, VOID **Fdt) {
  CHECK(Guid == &gFdtTableGuid); *Fdt = Tag; return EFI_SUCCESS;
}
INT32 EFIAPI FdtCheckHeader(CONST VOID *Fdt) { return Fdt != Tag; }
INT32 EFIAPI FdtPathOffset(CONST VOID *Fdt, CONST CHAR8 *Path) {
  CHECK(Fdt == Tag && !strcmp(Path,"/chosen")); return 1;
}
CONST VOID *EFIAPI FdtGetProp(CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Key, INT32 *Len) {
  CHECK(Fdt == Tag && Node == 1 && !strcmp(Key,"atag,boot"));
  *Len = TagBytes; return Tag;
}
UINT32 EFIAPI ReadUnaligned32(CONST VOID *Ptr) {
  UINT32 Value; memcpy(&Value,Ptr,sizeof(Value)); return Value;
}
UINT64 EFIAPI DivU64x32(UINT64 N, UINT32 D) { return N/D; }
UINT64 EFIAPI MultU64x32(UINT64 N, UINT32 D) { return N*D; }
UINT32 EFIAPI MmioRead32(UINTN Address) {
  static const UINT32 Rails[] = {MTK_PANEL_GPIO_AVDD, MTK_PANEL_GPIO_VDD18,
    MTK_PANEL_GPIO_VDD33, MTK_PANEL_GPIO_AVEE, MTK_PANEL_GPIO_VDD12};
  UINT32 Value = 0;
  CHECK(Address >= T70_PINCTRL_BASE && Address < T70_PINCTRL_BASE + 0x1000);
  for (UINTN Index = 0; Index < ARRAY_SIZE(Rails); ++Index) {
    UINT32 Pin = Rails[Index];
    if (Address == T70_GPIO_DOUT(Pin) && (!PanelNotReady || Pin != MTK_PANEL_GPIO_AVDD))
      Value |= 1U << (Pin % 32U);
  }
  if (Address == T70_GPIO_DOUT(T70_BACKLIGHT_PIN) && !Dark)
    Value |= 1U << (T70_BACKLIGHT_PIN % 32U);
  return Value;
}
VOID *EFIAPI AllocatePool(UINTN Size) { return malloc(Size); }

EFI_STATUS EFIAPI GetSectionFromAnyFv(CONST EFI_GUID *Guid, EFI_SECTION_TYPE Type,
    UINTN Instance, VOID **Buffer, UINTN *Size) {
  CHECK(!memcmp(Guid, &mStockChargerGraphicsGuid, sizeof(*Guid)) &&
        Type == EFI_SECTION_RAW && Instance == 0U);
  if (StockReadFails) return EFI_DEVICE_ERROR;
  if (!UseStockGraphics) return EFI_NOT_FOUND;
  *Size = StockGraphics.Header.Size;
  *Buffer = AllocatePool(*Size);
  CHECK(*Buffer);
  CopyMem(*Buffer, &StockGraphics, *Size);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI CheckStockCompression(EFI_DECOMPRESS_PROTOCOL *This, VOID *Source,
    UINT32 Size, UINT32 *OutputBytes, UINT32 *ScratchBytes) {
  (void)This;
  CHECK(Size == 12U && ((UINT32 *)Source)[0] == 4U);
  *OutputBytes = ((UINT32 *)Source)[1];
  *ScratchBytes = 16U;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI DecodeStockTest(EFI_DECOMPRESS_PROTOCOL *This, VOID *Source, UINT32 Size,
    VOID *Destination, UINT32 OutputBytes, VOID *Scratch, UINT32 ScratchBytes) {
  (void)This;
  CHECK(Size == 12U && OutputBytes == 4U && Scratch && ScratchBytes == 16U);
  CopyMem(Destination, (UINT8 *)Source + 8, OutputBytes);
  return EFI_SUCCESS;
}
static EFI_DECOMPRESS_PROTOCOL Decoder = {CheckStockCompression, DecodeStockTest};

static EFI_STATUS EFIAPI Locate(EFI_GUID *Guid, VOID *Registration, VOID **Object) {
  CHECK(!Registration);
  if (Guid == &gMediaTekGpioProtocolGuid) *Object = &Gpio;
  else if (Guid == &gMediaTekPmicProtocolGuid && TimeNs >= PmicAvailableAt) *Object = &Pmic;
  else if (Guid == &gMediaTekPmicBatteryAdcProtocolGuid) *Object = &Adc;
  else if (Guid == &gStockPowerReadOnlyProtocolGuid) *Object = &Supply;
  else if (Guid == &gEfiGraphicsOutputProtocolGuid) *Object = &Gop;
  else if (Guid == &gEfiDecompressProtocolGuid && UseStockGraphics) *Object = &Decoder;
  else return EFI_NOT_FOUND;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetDir(UINT32 Pin, BOOLEAN *Output) {
  (void)Pin; *Output = TRUE; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetState(UINT32 Pin, BOOLEAN *High) {
  // LK can disable the input buffer even while DOUT is driving a rail.
  (void)Pin;
  ++InputReads;
  *High = FALSE;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetState(UINT32 Pin, BOOLEAN High) {
  CHECK(Pin == T70_BACKLIGHT_PIN);
  if (High) {
    CHECK(Drawn && TimeNs >= 250000000ULL);
    ++Lit;
  } else {
    ++BlankWrites;
  }
  Dark = !High; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Blt(EFI_GRAPHICS_OUTPUT_PROTOCOL *This, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixel,
    EFI_GRAPHICS_OUTPUT_BLT_OPERATION Op, UINTN Sx, UINTN Sy, UINTN X, UINTN Y, UINTN W, UINTN H, UINTN Delta) {
  CHECK(This == &Gop && !Sx && !Sy && !Delta);
  CHECK(W && H && X+W <= Info.HorizontalResolution && Y+H <= Info.VerticalResolution);
  if (Op == EfiBltBufferToVideo) {
    CHECK(UseStockGraphics && W == STOCK_WIDTH && H == STOCK_HEIGHT && !X && !Y);
    StockBackground = Pixel[STOCK_WIDTH * 20U + 10U].Blue;
    ++StockBlits;
    return EFI_SUCCESS;
  }
  CHECK(Op == EfiBltVideoFill);
  if (Pixel->Green == 0 && W == Info.HorizontalResolution && H == Info.VerticalResolution)
    FrameBars = 0;
  if (Pixel->Red == 0xff && Pixel->Green == 0xff && Pixel->Blue == 0xff)
    ++Drawn;
  if (Pixel->Green == 0xaf) {
    ++Bars;
    if (++FrameBars > MaxBars) MaxBars = FrameBars;
  }
  return EFI_SUCCESS;
}
static VOID EFIAPI PowerKey(BOOLEAN *Pressed) {
  *Pressed = (TimeNs >= PressAt && TimeNs < ReleaseAt) || TimeNs >= PressAgainAt;
}

static EFI_STATUS EFIAPI Voltage(MTK_PMIC_BATTERY_ADC_CHANNEL Channel, UINT16 *Mv) {
  CHECK(Channel == MtkPmicBatteryAdcCalibratedVoltage);
  ++Reads;
  *Mv = BatteryMv;
  return BatteryMv == 0U ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI StatusRead(STOCK_POWER_READ_ONLY_PROTOCOL *This, SP_SC8989X_CHARGE_STATE *S) {
  CHECK(This == &Supply);
  ++Samples;
  ZeroMem(S, sizeof(*S));
  if (!Disconnected && !PendingSupply) {
    S->PowerGood = 1;
    S->VbusStateCode = 3;
    S->ChargeStatus = ChargeStatus;
    S->StatusB = (UINT8)((S->VbusStateCode << 5) | (S->PowerGood << 2) |
                         (SystemAtMinimum ? SP_SC89890H_STATUS_VSYS_MIN : 0U));
  }
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI PowerRead(STOCK_POWER_READ_ONLY_PROTOCOL *This, SP_HUSB311_POWER_STATUS *S) {
  CHECK(This == &Supply);
  if (BadTcpc) return EFI_DEVICE_ERROR;
  ZeroMem(S, sizeof(*S));
  S->PowerStatus = PendingSupply && !Disconnected ? 0x0cU : 0x08U;
  if (TcpcSourcing) S->PowerStatus |= 0x10U;
  S->VbusPresent = (S->PowerStatus >> 2) & 1U;
  S->Reg97Bit1 = !S->VbusPresent;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI CcRead(STOCK_POWER_READ_ONLY_PROTOCOL *This, SP_HUSB311_CC_STATUS *S) {
  CHECK(This == &Supply);
  ZeroMem(S, sizeof(*S));
  S->CcStatus = 0x11U;
  S->RoleControl = 0x0aU;
  S->RoleControlWasRead = 1U;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Create(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Notify, VOID *Context, EFI_EVENT *Event) {
  CHECK(Type == EVT_TIMER && Tpl == TPL_CALLBACK && !Notify && !Context && Event);
  if (Tag[2] == 8) return EFI_OUT_OF_RESOURCES;
  *Event = (EFI_EVENT)&TimeNs;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Watchdog(UINTN Seconds, UINT64 Code, UINTN Size, CHAR16 *Data) {
  CHECK(!Seconds && !Code && !Size && !Data);
  return EFI_SUCCESS;
}

static void Advance(void) {
  TimeNs += IntervalNs;
  if (TimeNs >= DeadlineNs) longjmp(End, Timeout);
}

static EFI_STATUS EFIAPI Stall(UINTN Us) {
  CHECK(Us == 20000U);
  IntervalNs = Us * 1000ULL;
  ++Stalls;
  Advance();
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ArmTimer(EFI_EVENT Event, EFI_TIMER_DELAY Type, UINT64 Trigger) {
  CHECK(Event == (EFI_EVENT)&TimeNs && Type == TimerRelative && Trigger == 200000ULL);
  IntervalNs = Trigger * 100ULL;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Wait(UINTN Count, EFI_EVENT *Events, UINTN *Index) {
  CHECK(Count == 1 && *Events == (EFI_EVENT)&TimeNs);
  if (++Waits == 2) return EFI_DEVICE_ERROR;
  *Index = 0;
  Advance();
  return EFI_SUCCESS;
}

static VOID EFIAPI Reset(EFI_RESET_TYPE Type, EFI_STATUS Status, UINTN Size, VOID *Data) {
  CHECK(Dark && Status == EFI_SUCCESS && !Size && !Data);
  CHECK(Type == EfiResetCold || Type == EfiResetShutdown);
  if (Type == EfiResetCold) {
    ++Restarts;
    if (!RestartReturns) longjmp(End, Restart);
  } else {
    ++Shutdowns;
    if (!ShutdownReturns) longjmp(End, Shutdown);
  }
}

static int Run(UINT32 BootMode, UINT16 Millivolts, UINT64 StopNs) {
  Tag[2] = BootMode;
  BatteryMv = Millivolts;
  DeadlineNs = StopNs;
  TimeNs = IntervalNs = 0;
  Dark = !InheritedLit;
  Reads = Samples = Bars = Lit = FrameBars = MaxBars = Drawn = BlankWrites = InputReads = 0;
  Waits = Stalls = Restarts = Shutdowns = 0;
  int Outcome = setjmp(End);
  if (Outcome) return Outcome;
  T70ChargerMode();
  return Returned;
}

static VOID AddMockSprite(UINTN Index, UINT8 Blue) {
  STOCK_SPRITE *Sprite = &StockGraphics.Header.Sprites[Index];
  UINT32 *Data = (UINT32 *)((UINT8 *)&StockGraphics + StockGraphics.Header.Size);
  *Sprite = (STOCK_SPRITE){10U, 20U, 1U, 1U, StockGraphics.Header.Size, 12U};
  Data[0] = 4U;
  Data[1] = 4U;
  Data[2] = Blue;
  StockGraphics.Header.Size += 12U;
}

static VOID CheckStockArtwork(VOID) {
  T70_CHARGER_ARTWORK Art = {0};
  T70_CHARGER_ARTWORK Broken = {0};

  Info.HorizontalResolution = STOCK_WIDTH;
  Info.VerticalResolution = STOCK_HEIGHT;
  UseStockGraphics = TRUE;
  StockGraphics.Header.Signature = STOCK_SIGNATURE;
  StockGraphics.Header.Width = STOCK_WIDTH;
  StockGraphics.Header.Height = STOCK_HEIGHT;
  StockGraphics.Header.Count = STOCK_FRAME_COUNT;
  StockGraphics.Header.Revision = 1U;
  StockGraphics.Header.Size = sizeof(StockGraphics.Header);
  // The pack places records in original stock index order.
  AddMockSprite(STOCK_NORMAL_NUMBER + 5U, 5U);
  AddMockSprite(STOCK_NORMAL_NUMBER + 10U, 10U);
  AddMockSprite(STOCK_NORMAL_WAVE, 15U);
  AddMockSprite(STOCK_NORMAL_LOW_FRAME, 25U);
  AddMockSprite(STOCK_NORMAL_BASE, 35U);
  AddMockSprite(STOCK_NORMAL_LINE, 36U);
  AddMockSprite(STOCK_FAST_FRAME, 43U);
  AddMockSprite(STOCK_FAST_NUMBER + 5U, 54U);
  AddMockSprite(STOCK_FAST_NUMBER + 10U, 59U);
  CHECK(T70DrawStockCharger(&Art, &Gop, 0U, 5U, TRUE, FALSE) == EFI_SUCCESS);
  CHECK(StockBlits == 1U && StockBackground == 25U);
  CHECK(T70DrawStockCharger(&Art, &Gop, 0U, 55U, TRUE, FALSE) == EFI_SUCCESS);
  CHECK(StockBlits == 2U && StockBackground == 35U);
  CHECK(Art.Canvas[800U * STOCK_WIDTH + 968U].Blue == 15U);
  CHECK(Art.Canvas[1146U * STOCK_WIDTH + 968U].Blue == 36U);
  CHECK(T70DrawStockCharger(&Art, &Gop, 0U, 5U, TRUE, TRUE) == EFI_SUCCESS);
  CHECK(StockBlits == 3U && StockBackground == 43U);
  FreePool((VOID *)Art.Pack);
  FreePool(Art.Canvas);
  if (Art.Scaled) FreePool(Art.Scaled);

  // An asset escaping the FFS RAW section must fall back before any Blt.
  ++StockGraphics.Header.Sprites[STOCK_FAST_FRAME].CompressedBytes;
  CHECK(T70DrawStockCharger(&Broken, &Gop, 0U, 5U, TRUE, TRUE) == EFI_NOT_FOUND);
  CHECK(StockBlits == 3U && Broken.Pack == NULL);
  UseStockGraphics = FALSE;
}

int main(void) {
  Services.LocateProtocol = Locate; Services.CreateEvent = Create; Services.Stall = Stall;
  Services.SetTimer = ArmTimer; Services.WaitForEvent = Wait;
  Services.SetWatchdogTimer = Watchdog; Runtime.ResetSystem = Reset;
  Gpio.GetDir = GetDir; Gpio.GetState = GetState; Gpio.SetState = SetState;
  Pmic.PowerButtonPressed = PowerKey; Adc.Read = Voltage;
  Supply.Revision = STOCK_POWER_READ_ONLY_PROTOCOL_REVISION;
  Supply.GetSc8989xChargeState = StatusRead;
  Supply.GetHusb311PowerStatus = PowerRead; Supply.GetHusb311CcStatus = CcRead;
  Info.HorizontalResolution = 1400; Info.VerticalResolution = 2240;
  Mode.Info = &Info; Gop.Mode = &Mode; Gop.Blt = Blt;
  PressAt = ReleaseAt = PressAgainAt = MAX_UINT64;

  CHECK(Run(0, 3300, 1000000000ULL) == Returned && !Reads && !Samples);
  CHECK(Run(2, 3300, 1000000000ULL) == Returned && !Reads && !Samples);
  CHECK(Run(99, 3300, 1000000000ULL) == Returned && !Reads && !Samples);
  TagBytes = 12;
  CHECK(Run(8, 3800, 1000000000ULL) == Returned && !Reads && !Samples);
  TagBytes = sizeof(Tag);
  Tag[3] = 0;
  CHECK(Run(9, 3800, 1000000000ULL) == Returned && !Reads && !Samples);
  Tag[3] = 2;

  for (UINT32 ModeNumber = 8U; ModeNumber <= 9U; ++ModeNumber) {
    CHECK(Run(ModeNumber, 3800, 2500000000ULL) == Timeout && Lit && MaxBars > 2);
    CHECK(ModeNumber == 8U ? Waits == 0U && Stalls > 0U : Waits > 0U && Stalls == 1U);
    ChargeStatus = SpPowerSupplyFull;
    CHECK(Run(ModeNumber, 3800, 2500000000ULL) == Timeout && Lit && MaxBars == 2);
    ChargeStatus = SpPowerSupplyCharging;
    CHECK(Run(ModeNumber, 3400, 1000000000ULL) == Timeout && Dark && !Bars);

    // A short press at the next poll sends one normal cold reset, even with
    // no battery sample or no qualified external input yet.
    PressAt = 351000000ULL;
    ReleaseAt = 370000000ULL;
    CHECK(Run(ModeNumber, 3800, 1000000000ULL) == Restart && Lit && Restarts == 1U);
    CHECK(TimeNs == 360000000ULL && Reads == 1U && Samples == 1U);
    Disconnected = TRUE;
    CHECK(Run(ModeNumber, 0, 1000000000ULL) == Restart && !Lit && Restarts == 1U);
    CHECK(TimeNs == 360000000ULL && Reads == 1U && Samples == 1U);
    Disconnected = FALSE;

    // A failed reset is consumed while held. The next press can retry.
    RestartReturns = TRUE;
    ReleaseAt = 700000000ULL;
    CHECK(Run(ModeNumber, 3800, 600000000ULL) == Timeout && Restarts == 1U);
    PressAgainAt = 800000000ULL;
    CHECK(Run(ModeNumber, 3800, 900000000ULL) == Timeout && Restarts == 2U);
    RestartReturns = FALSE;
    PressAt = ReleaseAt = PressAgainAt = MAX_UINT64;
  }

  PmicAvailableAt = 300000000ULL;
  PressAt = 321000000ULL;
  ReleaseAt = 350000000ULL;
  CHECK(Run(8, 3800, 600000000ULL) == Restart && TimeNs == 340000000ULL);
  PmicAvailableAt = 0U;
  PressAt = ReleaseAt = MAX_UINT64;

  PanelNotReady = TRUE;
  CHECK(Run(9, 3800, 650000000ULL) == Timeout && Dark && !Lit && !Bars);
  PanelNotReady = FALSE;

  PendingSupply = TRUE;
  InheritedLit = TRUE;
  CHECK(Run(8, 3800, 200000000ULL) == Timeout && !Dark && !BlankWrites && !Drawn);
  CHECK(Run(8, 3800, 640000000ULL) == Timeout && !Dark && !BlankWrites && Drawn && MaxBars == 2U);
  CHECK(!InputReads);
  InheritedLit = FALSE;
  CHECK(Run(9, 3800, 640000000ULL) == Timeout && !Dark && Lit == 1U && MaxBars == 2U);
  CHECK(Run(8, 3800, 12000000000ULL) == Timeout && Dark && !Shutdowns);
  TcpcSourcing = TRUE;
  CHECK(Run(9, 3800, 640000000ULL) == Timeout && Dark && !Drawn);
  TcpcSourcing = FALSE;
  BadTcpc = TRUE;
  CHECK(Run(9, 3800, 12000000000ULL) == Shutdown && TimeNs == 10000000000ULL);
  PendingSupply = BadTcpc = FALSE;

  CHECK(Run(8, 0, 640000000ULL) == Timeout && !Dark && Lit == 1U && Drawn && !Bars);
  SystemAtMinimum = TRUE;
  CHECK(Run(8, 0, 640000000ULL) == Timeout && Dark && !Drawn);
  SystemAtMinimum = FALSE;
  StockReadFails = TRUE;
  CHECK(Run(9, 3800, 640000000ULL) == Timeout && !Dark && Lit == 1U && Bars);
  StockReadFails = FALSE;

  InheritedLit = TRUE;
  PanelNotReady = TRUE;
  CHECK(Run(9, 3800, 600000000ULL) == Timeout && !Dark && !Drawn && !BlankWrites);
  CHECK(Run(9, 3800, 2300000000ULL) == Timeout && Dark && !Drawn && BlankWrites == 1U);
  PanelNotReady = InheritedLit = FALSE;

  Disconnected = TRUE;
  CHECK(Run(8, 3800, 12000000000ULL) == Shutdown && TimeNs == 10000000000ULL);
  ShutdownReturns = TRUE;
  CHECK(Run(9, 3800, 12000000000ULL) == Timeout && Shutdowns == 1U);
  CheckStockArtwork();
  printf("Charger mode: %u checks passed (LK modes, immediate reset, stock artwork, display and unplug)\n", Checks);
  return 0;
}
