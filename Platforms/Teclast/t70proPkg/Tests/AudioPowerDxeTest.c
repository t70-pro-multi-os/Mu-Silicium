// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native host test of the actual AudioPowerDxe with a fake register model and
// a fake SMC; no tablet access or hardware emulation. The final state is
// judged by the actual Windows/MtkAudio AudioPlatform.c rules (read only).
//
// The expected write sequences below are written out by hand from the stock
// T70 kernel (kernel-reference, mindone/modules), not generated from the
// driver: clk-pll.c mtk_pll_set_rate_regs/mtk_pll_prepare, clk-mux.c
// mtk_clk_mux_enable_setclr/set_parent_setclr, clk-gate.c mtk_cg_enable,
// mtk-scpsys-common.c scpsys_power_on, mt6789-afe-clk.c init_clock,
// enable_clock and apll2_mux_setting, mt6789-afe-pcm.c runtime resume and
// probe SMC, pinctrl-paris.c with mt6789-pinctrl.dtsi aud_gpio_i2s3_on, and
// the AFE node's aud_clk_mosi_on, aud_clk_miso_on, aud_dat_miso0_on and
// aud_dat_miso1_on states (stock FDT; pinctrl-mt6789.c register rows).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "../Drivers/AudioPowerDxe/AudioPowerDxe.c"
#include "../../../../Windows/MtkAudio/AudioPlatform.c"

static unsigned Checks;
#define CHECK(x) do { Checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
// Mock invariants on every register access abort the same way but are not counted.
#define MUST(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

EFI_GUID gEfiEventReadyToBootGuid = { 0x7ce88fb3, 0x4bd7, 0x4679, { 0x87, 0xa8, 0xa8, 0xd8, 0xde, 0xe5, 0x0d, 0x2b } };
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;

#define REC_BASE  0x43F7F200UL
#define REC_WORDS 24U

// ---- Fake hardware -------------------------------------------------------
typedef struct {
  UINT32 Con, Status, Status2;                  // SPM 0x358 (no ack bit), 0x16C/0x170 other bits
  UINT32 I094, I0AC, I710, I074;                // INFRACFG_AO
  UINT32 Cfg080, Cfg090, Cfg0D0, Cfg0E0, Cfg100;// TOPCKGEN
  UINT32 Con3, Tuner, C0, C1, C2, C4;           // APMIXEDSYS
  UINT32 Mode6, Dir1;                           // GPIO
  UINT32 Pd, Pu, Smt;                           // IOCFG_BM
  UINT32 Mode21, Mode22, Dir5;                  // GPIO pins 168-183, DIR 160-191
  UINT32 LmPd, LmPu, LmSmt;                     // IOCFG_LM
} MODEL;
static MODEL M;
static UINT32 Rec[REC_WORDS];
static int FaultPower;      // 1: no status bit ever, 2: only PWR_STATUS (scpsys -EINVAL)
static int FaultSram;       // SRAM_PDN_ACK never clears
static int FaultMode;       // GPIO MWR writes ignored
static int FaultPllEn;      // APLL2 CON0 enable bit never sets
static int FaultPcw;        // APLL2 CON2 writes ignored
static int FaultMtkaifMode; // GPIO MODE21/22 MWR writes ignored
static int FaultLmSmt;      // IOCFG_LM SMT SET ignored
static int FaultLmPd;       // IOCFG_LM PD CLR ignored

typedef struct { char K; UINT64 A; UINT64 V; } EV;
#define W(a, v) { 'W', (a), (v) }
#define D(us)   { 'D', 0, (us) }
#define S(op)   { 'S', 0xC2000517ULL, (op) }
static EV Trace[512];
static unsigned TraceCount, TraceLost, Writes, Flushes, SmcCalls, Reads170, Reads358;
static UINT64 TimeUs;
static UINTN SmcResult[2];
static EFI_EVENT_NOTIFY Notify;
static EFI_STATUS CreateStatus;
static unsigned Creates;

static void Log(char K, UINT64 A, UINT64 V) {
  if (TraceCount < ARRAY_SIZE(Trace)) { Trace[TraceCount].K = K; Trace[TraceCount].A = A; Trace[TraceCount].V = V; TraceCount++; }
  else TraceLost++;
}

static UINT32 *Cfg(UINTN Offset) {
  switch (Offset) {
    case 0x080: return &M.Cfg080; case 0x090: return &M.Cfg090; case 0x0D0: return &M.Cfg0D0;
    case 0x0E0: return &M.Cfg0E0; case 0x100: return &M.Cfg100;
  }
  return NULL;
}

// Register reads with the hardware behaviour the driver depends on.
static UINT32 Peek(UINTN A) {
  BOOLEAN On = (M.Con & BIT2) != 0 && FaultPower != 1, On2 = (M.Con & BIT3) != 0 && FaultPower == 0;
  if (A >= 0x10000000UL && A < 0x10000110UL && Cfg(A - 0x10000000UL)) return *Cfg(A - 0x10000000UL);
  switch (A) {
    case 0x1000616C: return M.Status | (On ? BIT22 : 0);
    case 0x10006170: return M.Status2 | (On2 ? BIT22 : 0);
    case 0x10006358: return M.Con | ((FaultSram || (M.Con & BIT8)) ? BIT12 : 0);
    case 0x10001094: return M.I094; case 0x100010AC: return M.I0AC;
    case 0x10001710: return M.I710; case 0x10001074: return M.I074;
    case 0x1000C00C: return M.Con3; case 0x1000C044: return M.Tuner;
    case 0x1000C32C: return M.C0; case 0x1000C330: return M.C1;
    case 0x1000C334: return M.C2; case 0x1000C33C: return M.C4;
    case 0x10005360: return M.Mode6; case 0x10005010: return M.Dir1;
    case 0x11D10030: return M.Pd; case 0x11D10040: return M.Pu; case 0x11D10060: return M.Smt;
    case 0x10005450: return M.Mode21; case 0x10005460: return M.Mode22; case 0x10005050: return M.Dir5;
    case 0x11E200F0: return M.LmPd; case 0x11E20130: return M.LmPu; case 0x11E201E0: return M.LmSmt;
  }
  fprintf(stderr, "unexpected read 0x%llx\n", (unsigned long long)A);
  MUST(0);
  return 0;
}

UINT32 EFIAPI MmioRead32(UINTN A) {
  MUST((A & 3U) == 0);
  MUST(!(A >= 0x43F7F000UL && A < 0x43F80000UL));   // the record is write-only
  if (A == 0x10006170) Reads170++;
  if (A == 0x10006358) Reads358++;
  return Peek(A);
}

UINT32 EFIAPI MmioWrite32(UINTN A, UINT32 V) {
  MUST((A & 3U) == 0);
  if (A >= 0x43F7F000UL && A < 0x43F80000UL) {
    // Only the audio slot 0x200-0x25F of the handoff page.
    MUST(A >= REC_BASE && A < REC_BASE + 4U * REC_WORDS);
    Rec[(A - REC_BASE) / 4U] = V;
    return V;
  }
  Writes++;
  Log('W', A, V);
  if (A >= 0x10000000UL && A < 0x10000110UL) {
    UINTN O = A - 0x10000000UL;
    if (O == 0x008) return V;                                  // CLK_CFG_UPDATE1 pulse
    if (Cfg(O - 4U) && ((O - 4U) & 0xFU) == 0) { *Cfg(O - 4U) |= V; return V; }   // SET
    if (Cfg(O - 8U) && ((O - 8U) & 0xFU) == 0) { *Cfg(O - 8U) &= ~V; return V; }  // CLR
  }
  switch (A) {
    case 0x10006358: M.Con = V & ~BIT12; return V;             // ack bit is read only
    case 0x10001088: M.I094 |= V; return V;
    case 0x1000108C: M.I094 &= ~V; return V;
    case 0x100010A4: M.I0AC |= V; return V;
    case 0x100010A8: M.I0AC &= ~V; return V;
    case 0x10001714: M.I710 |= V; return V;
    case 0x10001718: M.I710 &= ~V; return V;
    case 0x10001074: M.I074 = V; return V;
    case 0x1000C00C: M.Con3 = V; return V;
    case 0x1000C044: M.Tuner = V; return V;
    case 0x1000C32C: M.C0 = FaultPllEn ? (V & ~BIT0) : V; return V;
    case 0x1000C330: M.C1 = V; return V;
    case 0x1000C334: if (!FaultPcw) M.C2 = V; return V;
    case 0x1000C33C: M.C4 = V; return V;
    case 0x1000536C:                                           // MODE MWR: bit 3 of a nibble enables it
      if (!FaultMode)
        for (unsigned N = 0; N < 8U; N++)
          if ((V >> (4U * N)) & 8U) M.Mode6 = (M.Mode6 & ~(0xFU << (4U * N))) | (((V >> (4U * N)) & 7U) << (4U * N));
      return V;
    case 0x10005014: M.Dir1 |= V; return V;
    case 0x10005018: M.Dir1 &= ~V; return V;
    case 0x11D10034: M.Pd |= V; return V;
    case 0x11D10038: M.Pd &= ~V; return V;
    case 0x11D10044: M.Pu |= V; return V;
    case 0x11D10048: M.Pu &= ~V; return V;
    case 0x11D10064: M.Smt |= V; return V;
    case 0x11D10068: M.Smt &= ~V; return V;
    case 0x1000545C: case 0x1000546C: {
      UINT32 *Mode = A == 0x1000545C ? &M.Mode21 : &M.Mode22;
      if (!FaultMtkaifMode)
        for (unsigned N = 0; N < 8U; N++)
          if ((V >> (4U * N)) & 8U) *Mode = (*Mode & ~(0xFU << (4U * N))) | (((V >> (4U * N)) & 7U) << (4U * N));
      return V;
    }
    case 0x10005054: M.Dir5 |= V; return V;
    case 0x10005058: M.Dir5 &= ~V; return V;
    case 0x11E200F4: M.LmPd |= V; return V;
    case 0x11E200F8: if (!FaultLmPd) M.LmPd &= ~V; return V;
    case 0x11E20134: M.LmPu |= V; return V;
    case 0x11E20138: M.LmPu &= ~V; return V;
    case 0x11E201E4:
      if (!(FaultLmSmt == 1 || (FaultLmSmt == 2 && V == BIT24))) M.LmSmt |= V;
      return V;
    case 0x11E201E8: M.LmSmt &= ~V; return V;
  }
  fprintf(stderr, "unexpected write 0x%llx = 0x%x\n", (unsigned long long)A, V);
  MUST(0);
  return V;
}

UINTN EFIAPI MicroSecondDelay(UINTN Us) { TimeUs += Us; Log('D', 0, Us); return Us; }

VOID *EFIAPI WriteBackDataCacheRange(VOID *Address, UINTN Length) {
  MUST((UINTN)Address == REC_BASE && Length == 0x60U);
  Flushes++;
  return Address;
}

VOID ArmCallSmc(IN OUT ARM_SMC_ARGS *Args) {
  MUST(Args->Arg0 == 0xC2000517ULL && Args->Arg1 <= 1U);
  MUST(Args->Arg2 == 0 && Args->Arg3 == 0 && Args->Arg4 == 0 && Args->Arg5 == 0 &&
        Args->Arg6 == 0 && Args->Arg7 == 0);
  // INIT is issued only with the audio MTCMOS on, unprotected and clocked.
  MUST((Peek(0x1000616C) & BIT22) && (Peek(0x10006358) & 0x111FU) == 0xDU &&
        !(M.I710 & BIT4) && !(M.I094 & BIT25) && !(M.Cfg090 & BIT7));
  Log('S', Args->Arg0, Args->Arg1);
  Args->Arg0 = SmcResult[Args->Arg1];
  SmcCalls++;
}

VOID *EFIAPI ZeroMem(VOID *Buffer, UINTN Length) { return memset(Buffer, 0, Length); }
VOID EFIAPI DebugPrint(UINTN ErrorLevel, CONST CHAR8 *Format, ...) { (void)ErrorLevel; (void)Format; }
BOOLEAN EFIAPI DebugPrintLevelEnabled(CONST UINTN ErrorLevel) { (void)ErrorLevel; return FALSE; }

static EFI_STATUS EFIAPI FakeCreate(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Function, CONST VOID *Context,
                                    CONST EFI_GUID *Group, EFI_EVENT *Event) {
  Creates++;
  CHECK(Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Function != NULL && Context == NULL);
  CHECK(Group == &gEfiEventReadyToBootGuid && Event != NULL);
  if (EFI_ERROR(CreateStatus)) return CreateStatus;
  Notify = Function;
  *Event = (EFI_EVENT)(UINTN)0x1234;
  return EFI_SUCCESS;
}

// Audio left off by the preloader: MTCMOS off/isolated, SRAM down, bus
// protected, gates closed, muxes gated on other parents, APLL2 off at another
// rate, I2S3 pins GPIO with pull-down. Unrelated bits must survive.
static void Cold(void) {
  memset(&M, 0, sizeof(M));
  M.Con = 0x00200112;  M.Status = 0x1E; M.Status2 = 0x1E;
  M.I094 = 0xFFFFFFFF; M.I0AC = 0xFFFFFFFF; M.I710 = 0x000000FF; M.I074 = 0;
  M.Cfg080 = 0x81000001; M.Cfg090 = 0x00010182; M.Cfg0D0 = 0x00008081; M.Cfg0E0 = 0x00008080;
  M.Cfg100 = 0x00008180;
  M.Con3 = 0x11; M.Tuner = 0; M.C0 = 0; M.C1 = 0x04000000; M.C2 = 0x12345678; M.C4 = 0x2;
  M.Mode6 = 0x71000011; M.Dir1 = 0xFFFFFFFF; M.Pd = 0xF; M.Pu = 0; M.Smt = 0;
  // MTKAIF pins in their "off" states (GPIO, input, pull-down); neighbours set.
  M.Mode21 = 0x05050505; M.Mode22 = 0x00000070; M.Dir5 = 0xFFFFFFFF;
  M.LmPd = 0x7F; M.LmPu = 0xA0; M.LmSmt = 0x00000001;
}

static void Reset(void) {
  for (unsigned I = 0; I < REC_WORDS; I++) Rec[I] = 0xA5A5A5A5U;
  FaultPower = FaultSram = FaultMode = FaultPllEn = FaultPcw = 0;
  FaultMtkaifMode = FaultLmSmt = FaultLmPd = 0;
  TraceCount = TraceLost = Writes = Flushes = SmcCalls = Reads170 = Reads358 = Creates = 0;
  TimeUs = 0; SmcResult[0] = SmcResult[1] = 0; Notify = NULL; CreateStatus = EFI_SUCCESS;
  Services.CreateEventEx = FakeCreate;
  mDone = FALSE; mSteps = 0;   // fresh driver image
}

static void Entry(void) {
  CHECK(AudioPowerDxeEntryPoint(NULL, NULL) == EFI_SUCCESS && Creates == 1 && Notify != NULL);
  TraceCount = 0; Writes = 0; TimeUs = 0;
  Notify((EFI_EVENT)(UINTN)0x1234, NULL);
}

static int32_t WinRead(void *Context, MTK_AUDIO_REGION Region, uint32_t Offset, uint32_t *Value) {
  (void)Context;
  *Value = Peek((UINTN)MTK_AUDIO_REGION_BASE(Region) + Offset);
  return 0;
}

static MTK_AUDIO_PLATFORM_CODE Windows(void) {
  MTK_AUDIO_PLATFORM_IO Io = { NULL, WinRead };
  return MtkAudioPlatformCheck(&Io).Code;
}

static void Expect(const EV *E, unsigned N) {
  CHECK(TraceLost == 0);
  for (unsigned I = 0; I < N && I < TraceCount; I++) {
    if (Trace[I].K != E[I].K || Trace[I].A != E[I].A || Trace[I].V != E[I].V) {
      fprintf(stderr, "event %u: got %c 0x%llx 0x%llx, want %c 0x%llx 0x%llx\n", I, Trace[I].K,
              (unsigned long long)Trace[I].A, (unsigned long long)Trace[I].V, E[I].K,
              (unsigned long long)E[I].A, (unsigned long long)E[I].V);
      CHECK(0);
    }
  }
  CHECK(TraceCount == N);
}

static const UINTN FinalRegs[15] = {
  0x1000616C, 0x10006170, 0x10006358, 0x10001710, 0x10001094, 0x100010AC, 0x10000080, 0x10000090,
  0x1000C32C, 0x1000C33C, 0x1000C330, 0x1000C334, 0x100000E0, 0x100000D0, 0x10005360
};

static void CheckRecord(UINT32 Result, UINT32 Steps, UINT32 Detail, UINT32 PreStatus, UINT32 PreCon, BOOLEAN Final) {
  CHECK(Rec[0] == 0x41303754U && Rec[1] == 1U && Rec[2] == Result && Rec[3] == Steps && Rec[4] == Detail);
  CHECK(Rec[7] == PreStatus && Rec[23] == PreCon);
  for (unsigned I = 0; I < 15; I++) CHECK(Rec[8 + I] == (Final ? Peek(FinalRegs[I]) : 0U));
}

// clk-pll.c mtk_pll_set_rate_regs for APLL2: tuner off (AP_PLL_CON3 bit 5),
// postdiv code 3 in CON1 (8: first VCO >= 1500 MHz), pcw in CON2, PCW_CHG
// in CON0+4, tuner CON0 = pcw + 1, tuner on, udelay(20).
#define SET_RATE(c1, pcw) \
  W(0x1000C00C, 0x11), W(0x1000C330, (c1)), W(0x1000C334, (pcw)), \
  W(0x1000C330, 0x83000000), W(0x1000C044, (pcw) + 1U), W(0x1000C00C, 0x31), D(20)
#define PINCTRL_I2S3_ON \
  /* pinctrl core: all muxes (MWR 0xA = enable|func 2), then per pin bias-disable */ \
  /* (PU clr, PD clr) and input-schmitt-enable (DIR clr, SMT set) */ \
  W(0x1000536C, 0xA00), W(0x1000536C, 0xA000), W(0x1000536C, 0xA0000), \
  W(0x11D10048, 0x2), W(0x11D10038, 0x2), W(0x10005018, 0x40000), W(0x11D10064, 0x1), \
  W(0x11D10048, 0x1), W(0x11D10038, 0x1), W(0x10005018, 0x80000), W(0x11D10064, 0x1), \
  W(0x11D10048, 0x4), W(0x11D10038, 0x4), W(0x10005018, 0x100000), W(0x11D10064, 0x1)

// One "on" state per pin (mux MWR 0x9 = enable|func 1, PU clr, PD clr,
// DIR clr, SMT set bit 23): GPIO169/173/175/176 = AUD_CLK_MOSI, AUD_CLK_MISO,
// AUD_DAT_MISO0, AUD_DAT_MISO1; IOCFG_LM PU/PD bits 2, 1, 3, 4.
#define MTKAIF_PIN(mwr, nib, bit, dir) \
  W((mwr), 0x9U << (4U * (nib))), W(0x11E20138, (bit)), W(0x11E200F8, (bit)), \
  W(0x10005058, (dir)), W(0x11E201E4, 0x800000)
#define PINCTRL_MTKAIF_ON \
  MTKAIF_PIN(0x1000545C, 1, 0x4, 0x200), MTKAIF_PIN(0x1000545C, 5, 0x2, 0x2000), \
  MTKAIF_PIN(0x1000545C, 7, 0x8, 0x8000), MTKAIF_PIN(0x1000546C, 0, 0x10, 0x10000)
#define PINCTRL_MTKAIF_MOSI_ON \
  W(0x1000545C, 0x9000), W(0x11E20138, 0x20), W(0x11E200F8, 0x20), \
  W(0x10005058, 0x800), W(0x11E201E4, 0x1000000), \
  W(0x1000545C, 0x90000), W(0x11E20138, 0x40), W(0x11E200F8, 0x40), \
  W(0x10005058, 0x1000), W(0x11E201E4, 0x1000000)

static const EV ColdTrace[] = {
  // 1: init_clock: clk_set_rate(apll2, 196608001) then 196608000.
  SET_RATE(0x03000000, 0x3C7EA937),
  SET_RATE(0x83000000, 0x3C7EA932),
  // 2: scpsys basic clock "audio" = aud_intbus_sel: clr pdn bit 7, update bit 1;
  // PWR_ON then PWR_ON_2ND on the value read (with read-only ack bit 12).
  W(0x10000098, 0x80), W(0x10000008, 0x2),
  W(0x10006358, 0x00201116), W(0x10006358, 0x0020111E),
  // 3: udelay(100); CLK_DIS off, ISO off, RST_B on; audio-0 ifrao_audio26m
  // (clr 0xA8 bit 4), audio-1 ifrao_audio (clr 0x8C bit 25); SRAM_PDN off.
  D(100), W(0x10006358, 0x0020110E), W(0x10006358, 0x0020110C), W(0x10006358, 0x0020110D),
  W(0x100010A8, 0x10), W(0x1000108C, 0x02000000), W(0x10006358, 0x0020100D),
  // 4: TOP_AXI_PROT_EN_2 clear BIT(4), BUS_PROT_IGN.
  W(0x10001718, 0x10),
  // 5: enable_clock: audio_sel enable + parent 26M, intbus parent 26M,
  // audio_h parent apll2_ck.
  W(0x10000088, 0x80000000), W(0x10000008, 0x1),
  W(0x10000088, 0x03000000), W(0x10000084, 0x0), W(0x10000008, 0x1),
  W(0x10000098, 0x3), W(0x10000094, 0x0), W(0x10000008, 0x2),
  W(0x10000108, 0x3), W(0x10000104, 0x3), W(0x10000008, 0x20000000),
  // 6: PERI_BUS_DCM_CTRL bit 29.
  W(0x10001074, 0x20000000),
  // 7, 8: MTK_SIP_AUDIO_CONTROL INIT, DRAM_REQUEST.
  S(0), S(1),
  // 9: aud_2_sel enable on 26M, APLL2 prepared when switched to apll2_ck
  // (PWR_ON, udelay 1, ISO off, udelay 1, EN, tuner on, udelay 20), switch;
  // aud_engen2_sel enable and switch to apll2_d8.
  W(0x100000E8, 0x8000), W(0x10000008, 0x400000),
  W(0x1000C33C, 0x3), D(1), W(0x1000C33C, 0x1), D(1), W(0x1000C32C, 0x1), W(0x1000C00C, 0x31), D(20),
  W(0x100000E8, 0x100), W(0x100000E4, 0x100), W(0x10000008, 0x400000),
  W(0x100000D8, 0x8000), W(0x10000008, 0x40000),
  W(0x100000D8, 0x300), W(0x100000D4, 0x300), W(0x10000008, 0x40000),
  // 10: aud_gpio_i2s3_on.
  PINCTRL_I2S3_ON,
  // 12: the four MTKAIF "on" states (11 only reads).
  PINCTRL_MTKAIF_ON,
  PINCTRL_MTKAIF_MOSI_ON,
};

// The same driver over hardware already in the target state: parents
// unchanged skip the switch writes; aud_2_sel already on apll2_ck makes CCF
// prepare APLL2 before the mux gate opens.
static const EV WarmTrace[] = {
  SET_RATE(0x83000000, 0x3C7EA937),
  SET_RATE(0x83000000, 0x3C7EA932),
  W(0x10000098, 0x80), W(0x10000008, 0x2),
  W(0x10006358, 0x0020000D), W(0x10006358, 0x0020000D),
  D(100), W(0x10006358, 0x0020000D), W(0x10006358, 0x0020000D), W(0x10006358, 0x0020000D),
  W(0x100010A8, 0x10), W(0x1000108C, 0x02000000), W(0x10006358, 0x0020000D),
  W(0x10001718, 0x10),
  W(0x10000088, 0x80000000), W(0x10000008, 0x1),
  S(0), S(1),
  W(0x1000C33C, 0x1), D(1), W(0x1000C33C, 0x1), D(1), W(0x1000C32C, 0x1), W(0x1000C00C, 0x31), D(20),
  W(0x100000E8, 0x8000), W(0x10000008, 0x400000),
  W(0x100000D8, 0x8000), W(0x10000008, 0x40000),
  PINCTRL_I2S3_ON,
  PINCTRL_MTKAIF_ON,
  PINCTRL_MTKAIF_MOSI_ON,
};

static void TestLayoutAndConstants(void) {
  // Slot 0x200-0x25F: clear of 0x000-0x1FF, 0x400-0x55F, 0x800-0x84F, 0xFC0-0xFFF.
  static const UINT32 Used[][2] = { {0x000,0x060}, {0x060,0x080}, {0x080,0x100}, {0x100,0x140},
    {0x140,0x148}, {0x150,0x158}, {0x180,0x200}, {0x400,0x500}, {0x500,0x560}, {0x800,0x850}, {0xFC0,0x1000} };
  UINT32 Lo = (UINT32)(AUD_REC - 0x43F7F000UL), Hi = Lo + AUD_REC_BYTES;
  CHECK(AUD_REC == REC_BASE && AUD_REC_BYTES == 4U * REC_WORDS && Lo == 0x200 && Hi == 0x260);
  for (unsigned I = 0; I < ARRAY_SIZE(Used); I++) CHECK(Hi <= Used[I][0] || Lo >= Used[I][1]);
  CHECK(AUD_REC_SIGNATURE == 0x00 && AUD_REC_VERSION_OFS == 0x04 && AUD_REC_RESULT == 0x08 &&
        AUD_REC_STEPS == 0x0C && AUD_REC_DETAIL == 0x10 && AUD_REC_SMC_INIT == 0x14 &&
        AUD_REC_SMC_DRAM == 0x18 && AUD_REC_PRE_STATUS == 0x1C && AUD_REC_FINAL == 0x20 &&
        AUD_REC_FINAL + 4U * AUD_FINAL_WORDS == AUD_REC_PRE_PWR_CON && AUD_REC_PRE_PWR_CON == 0x5C);
  for (unsigned I = 0; I < 15; I++) CHECK(mFinalRegs[I] == FinalRegs[I]);
  // Stock mtk_pll_calc_values / recalc for APLL2.
  UINT32 Code = 9;
  CHECK(AudApll2Pcw(196608000U, &Code) == 0x3C7EA932U && Code == 3U);
  CHECK(AudApll2Pcw(196608001U, &Code) == 0x3C7EA937U && Code == 3U);
  CHECK(MtkAudioApllRate(3U << 24, 0x3C7EA932U) == 196608000U);
  CHECK(AudApll2RateOk(3U << 24, 0x3C7EA932U) && !AudApll2RateOk(4U << 24, 0x3C7EA932U));
  // MTK_SIP_SMC_CMD(0x517) = fast call | SMC64 | SiP owner | 0x517.
  CHECK(AUD_SIP_AUDIO_CONTROL == ((1UL << 31) | (1UL << 30) | (2UL << 24) | 0x517UL));
}

static void TestEntry(void) {
  Reset(); Cold();
  CHECK(AudioPowerDxeEntryPoint(NULL, NULL) == EFI_SUCCESS);
  CHECK(Creates == 1 && Flushes == 1 && Writes == 0 && SmcCalls == 0);
  CHECK(Rec[0] == 0x41303754U && Rec[1] == 1U && Rec[2] == 0U);
  for (unsigned I = 3; I < REC_WORDS; I++) CHECK(Rec[I] == 0);
  Reset(); CreateStatus = EFI_OUT_OF_RESOURCES;
  CHECK(AudioPowerDxeEntryPoint(NULL, NULL) == EFI_OUT_OF_RESOURCES && Notify == NULL && Writes == 0);
  CHECK(Rec[0] == 0x41303754U && Rec[2] == 0U);
}

static void TestColdSuccess(void) {
  Reset(); Cold();
  SmcResult[0] = (UINTN)-1; SmcResult[1] = 0;   // stock ignores x0
  Entry();
  Expect(ColdTrace, ARRAY_SIZE(ColdTrace));
  CheckRecord(1U, 0x3FFEU, 0, 0x1E, 0x00201112, TRUE);
  CHECK(Rec[5] == 0xFFFFFFFFU && Rec[6] == 0 && SmcCalls == 2);
  CHECK(Windows() == MtkAudioPlatformReady);
  // Unrelated fields survive; stock end values.
  CHECK(M.Con == 0x0020000D && M.I094 == 0xFDFFFFFF && M.I0AC == 0xFFFFFFEF && M.I710 == 0xEF);
  CHECK(M.Cfg080 == 0x00000001 && M.Cfg090 == 0x00010100 && M.Cfg0D0 == 0x00000381 &&
        M.Cfg0E0 == 0x00000180 && M.Cfg100 == 0x00008183 && M.I074 == 0x20000000);
  CHECK(M.C0 == 1 && M.C4 == 1 && M.C1 == 0x83000000 && M.C2 == 0x3C7EA932 && M.Tuner == 0x3C7EA933 &&
        M.Con3 == 0x31);
  CHECK(M.Mode6 == 0x71022211 && M.Dir1 == 0xFFE3FFFF && M.Pd == 0x8 && M.Pu == 0 && M.Smt == 1);
  CHECK(M.Mode21 == 0x15111515 && M.Mode22 == 0x71 && M.Dir5 == 0xFFFE45FF &&
        M.LmPd == 0x01 && M.LmPu == 0x80 && M.LmSmt == 0x01800001);
  CHECK(TimeUs == 20 + 20 + 100 + 1 + 1 + 20);   // no poll had to wait
  // ReadyToBoot again (another boot option): nothing more.
  unsigned Before = Writes, F = Flushes;
  TraceCount = 0;
  Notify((EFI_EVENT)(UINTN)0x1234, NULL);
  CHECK(Writes == Before && Flushes == F && TraceCount == 0 && SmcCalls == 2);
}

static void TestWarmSuccess(void) {
  MODEL Done;
  Reset(); Cold(); Entry(); Done = M;
  Reset(); M = Done;
  Entry();
  Expect(WarmTrace, ARRAY_SIZE(WarmTrace));
  CheckRecord(1U, 0x3FFEU, 0, 0x1E | BIT22, 0x0020000D, TRUE);
  CHECK(memcmp(&M, &Done, sizeof(M)) == 0 && Windows() == MtkAudioPlatformReady);
}

// The first N events are the stock sequence; everything after is the 10 us
// poll delay (the logged part of it), with no write, SMC or other delay.
static void SamePrefixThenPolls(unsigned N) {
  CHECK(TraceCount == ARRAY_SIZE(Trace) && N < TraceCount);
  for (unsigned I = 0; I < N; I++)
    CHECK(Trace[I].K == ColdTrace[I].K && Trace[I].A == ColdTrace[I].A && Trace[I].V == ColdTrace[I].V);
  for (unsigned I = N; I < TraceCount; I++) CHECK(Trace[I].K == 'D' && Trace[I].V == 10U);
}

// Every bounded poll: power ack (both scpsys cases) and SRAM ack.
static void TestPowerAckTimeout(int Fault) {
  Reset(); Cold(); FaultPower = Fault;
  Entry();
  // Exactly the stock writes up to the poll, then nothing: no rollback, no SMC.
  CHECK(TraceLost > 0 && Writes == 16 && SmcCalls == 0);
  SamePrefixThenPolls(18);                      // steps 1 and 2 up to the poll
  CHECK(Reads170 == 100001U);                   // 1 s of 10 us polls, then a final read
  CHECK(TimeUs == 20 + 20 + 100000U * 10U);
  CheckRecord(0x82U, 0x2U, 0x1EU | (Fault == 2 ? BIT22 : 0), 0x1E, 0x00201112, FALSE);
  CHECK(Rec[5] == 0 && Rec[6] == 0);
  CHECK(M.Con == 0x0020011E && (M.I710 & BIT4) && Windows() == MtkAudioPlatformDomainOff);
}

static void TestSramAckTimeout(void) {
  Reset(); Cold(); FaultSram = 1;
  Entry();
  CHECK(TraceLost > 0 && Writes == 22 && SmcCalls == 0);
  SamePrefixThenPolls(25);                      // steps 1 to 3 up to the poll
  CHECK(Reads358 == 1U + 1U + 1U + 100001U);    // pre-state, PWR_ON read, SRAM read, poll
  CHECK(TimeUs == 20 + 20 + 100 + 100000U * 10U);
  CheckRecord(0x83U, 0x6U, 0x0020100DU, 0x1E, 0x00201112, FALSE);
  // Stock err_sram leaves the bus protected: Windows refuses before any AFE access.
  CHECK((M.I710 & BIT4) && Windows() == MtkAudioPlatformDomainControl);
}

// Final read-only check: a register that did not take the stock value.
static void TestVerifyFailure(int *Fault, UINT32 Rule, MTK_AUDIO_PLATFORM_CODE Code) {
  Reset(); Cold(); *Fault = 1;
  Entry();
  CHECK(SmcCalls == 2 && TraceLost == 0);
  CheckRecord(0x8BU, 0x7FEU, Rule, 0x1E, 0x00201112, TRUE);
  CHECK(Windows() == Code);
}

// Step 12 runs after every playback prerequisite and fails on its own: the
// playback rules still hold and the record names the readback rule.
static void TestMtkaifFailure(int *Fault, UINT32 Rule) {
  Reset(); Cold(); *Fault = 1;
  Entry();
  CHECK(SmcCalls == 2 && TraceLost == 0);
  const EV MosiTrace[] = { PINCTRL_MTKAIF_MOSI_ON };
  Expect(ColdTrace, ARRAY_SIZE(ColdTrace)-ARRAY_SIZE(MosiTrace)); // step 13 not reached
  CheckRecord(0x8CU, 0xFFEU, Rule, 0x1E, 0x00201112, TRUE);
  CHECK(Windows() == MtkAudioPlatformReady);
}

int main(void) {
  TestLayoutAndConstants();
  TestEntry();
  TestColdSuccess();
  TestWarmSuccess();
  TestPowerAckTimeout(1);
  TestPowerAckTimeout(2);
  TestSramAckTimeout();
  TestVerifyFailure(&FaultPllEn, 9, MtkAudioPlatformApll2Off);
  TestVerifyFailure(&FaultPcw, 11, MtkAudioPlatformApll2Rate);
  TestVerifyFailure(&FaultMode, 14, MtkAudioPlatformPinmux);
  TestMtkaifFailure(&FaultMtkaifMode, 1);
  TestMtkaifFailure(&FaultLmPd, 7);
  TestMtkaifFailure(&FaultLmSmt, 8);
  Reset(); Cold(); FaultLmSmt = 2; Entry();
  Expect(ColdTrace, ARRAY_SIZE(ColdTrace));
  CheckRecord(0x8DU, 0x1FFEU, 8, 0x1E, 0x00201112, TRUE);
  CHECK(Windows() == MtkAudioPlatformReady);
  printf("AudioPowerDxe: %u checks: stock write order and values (cold and warm), "
         "power-ack and SRAM-ack 1 s bounds, MTKAIF pin states, record slot 0x200-0x25F, Windows rules met\n", Checks);
  return 0;
}
