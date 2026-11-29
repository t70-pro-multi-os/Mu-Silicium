// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native host test of the actual GpuPowerDxe (built with T70_GPU_POWER_ON, the
// superset of the survey build) with a fake MT6789 register model and a fake
// PMIC protocol; no tablet access or hardware emulation.
//
// Boot safety, not sequence replay: every poll must end within its stock
// budget, MFG_TOP is touched only with all four MFG domains up (an unpowered
// MFG_TOP or GPU read can stall the bus), the GPU_ID read only with the GPU
// clocked, bus protection is released only after MFG1, VSRAM_GPU never drops
// below an enabled VGPU, and every result the DSDT reads is written back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#define T70_GPU_POWER_ON 1
#include "../Drivers/GpuPowerDxe/GpuPowerDxe.c"

static unsigned Checks;
#define CHECK(x) do { Checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
// Model invariants abort the same way but are not counted.
#define MUST(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

EFI_GUID gEfiEventReadyToBootGuid = { 0x7ce88fb3, 0x4bd7, 0x4679, { 0x87, 0xa8, 0xa8, 0xd8, 0xde, 0xe5, 0x0d, 0x2b } };
EFI_GUID gMediaTekPmicProtocolGuid = { 0xB6028A3A, 0x8A09, 0x428A, { 0x95, 0x33, 0x09, 0xAB, 0x68, 0x8F, 0x40, 0x04 } };
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;
static EFI_DXE_SERVICES Dxe;
EFI_DXE_SERVICES *gDS = &Dxe;

#define REC_WORDS (REC_BYTES / 4U)
#define G57_ID    0x90930011U

// ---- Fake hardware -------------------------------------------------------
typedef struct {
  UINT32 Con[4], Status, Status2;        // SPM MFG0..3 PWR_CON, unrelated status bits
  UINT32 Cfg4, Pll0, Pll1, Pll3;         // TOPCKGEN CLK_CFG_4, APMIXED MFGPLL
  UINT32 Cg, Top20, Top24, TopB0, TopB4, TopF60, Top130;
  UINT32 GpuId;
  BOOLEAN Protect;                       // MFG1 bus protection still set
} MODEL;
static MODEL M;
static UINT32 Record[REC_WORDS], Published[REC_WORDS];
static unsigned Flushes, GpuReads, TopAccess, SpmWrites;
static UINTN TimeUs;
static int StuckPower = -1, StuckSram = -1;   // MFG domain whose status / SRAM ack never moves
static int MapFault, NoPmic, CreateFails;
static EFI_EVENT_NOTIFY Notify;

typedef struct { BOOLEAN On; UINT32 Uv; } RAIL;
static RAIL Vgpu, Vsram;

static BOOLEAN DomainUp (unsigned N) {
  return (M.Con[N] & 0x111FU) == 0xDU && (int)N != StuckPower;
}
static BOOLEAN AllUp (void) {
  for (unsigned N = 0; N < 4U; N++) if (!DomainUp (N)) return FALSE;
  return TRUE;
}
static UINT32 StatusBits (BOOLEAN Second) {
  UINT32 V = Second ? M.Status2 : M.Status;
  for (unsigned N = 0; N < 4U; N++)
    if ((int)N != StuckPower && (M.Con[N] & (Second ? PWR_ON_2ND : PWR_ON))) V |= BIT2 << N;
  return V;
}
static UINT32 *Top (UINTN Offset) {
  switch (Offset) {
    case 0x000: return &M.Cg;   case 0x020: return &M.Top20; case 0x024: return &M.Top24;
    case 0x0B0: return &M.TopB0; case 0x0B4: return &M.TopB4; case 0xF60: return &M.TopF60;
    case 0x130: return &M.Top130;
  }
  return NULL;
}

UINT32 EFIAPI MmioRead32 (UINTN A) {
  MUST ((A & 3U) == 0);
  MUST (!(A >= REC && A < REC + REC_BYTES));          // the record is write-only
  if (A >= MFG_TOP && A < MFG_TOP + SIZE_4KB) {
    MUST (AllUp () && Top (A - MFG_TOP));             // unpowered MFG_TOP stalls the bus
    TopAccess++;
    return *Top (A - MFG_TOP);
  }
  if (A >= GPU && A < GPU + GPU_BYTES) {
    MUST (A == GPU && AllUp () && !(M.Cg & BIT0) && (M.Cfg4 & BIT18) && (M.Pll0 & BIT0) && (M.Pll3 & 3U) == 1U);
    GpuReads++;
    return M.GpuId;
  }
  switch (A) {
    case PWR_STATUS:     return StatusBits (FALSE);
    case PWR_STATUS_2ND: return StatusBits (TRUE);
    case CLK_CFG_4:      return M.Cfg4;
    case MFGPLL_CON0:    return M.Pll0;
    case MFGPLL_CON1:    return M.Pll1;
    case MFGPLL_CON3:    return M.Pll3;
  }
  for (unsigned N = 0; N < 4U; N++) {
    if (A == MFG_PWR_CON (N)) {
      UINT32 V = M.Con[N] & ~SRAM_PDN_ACK;
      if ((M.Con[N] & SRAM_PDN) || (int)N == StuckSram) V |= SRAM_PDN_ACK;
      return V;
    }
  }
  fprintf (stderr, "unexpected read 0x%llx\n", (unsigned long long)A);
  MUST (0);
  return 0;
}

UINT32 EFIAPI MmioWrite32 (UINTN A, UINT32 V) {
  MUST ((A & 3U) == 0);
  if (A >= REC && A < REC + REC_BYTES) { Record[(A - REC) / 4U] = V; return V; }
  if (A >= MFG_TOP && A < MFG_TOP + SIZE_4KB) {
    MUST (AllUp ());
    TopAccess++;
    if (A == MFG_CG_CLR) { M.Cg &= ~V; return V; }
    MUST (Top (A - MFG_TOP) != NULL && A != MFG_CG_STA);
    *Top (A - MFG_TOP) = V;
    return V;
  }
  MUST (!(A >= GPU && A < GPU + GPU_BYTES));
  for (unsigned N = 0; N < 4U; N++) {
    if (A == MFG_PWR_CON (N)) {
      // Parents first: MFGn needs MFG0..MFGn-1 up before it is switched on.
      for (unsigned P = 0; P < N; P++) MUST (!(V & PWR_ON) || DomainUp (P));
      M.Con[N] = V & ~SRAM_PDN_ACK;
      SpmWrites++;
      return V;
    }
  }
  switch (A) {
    case PROTECTEN_CLR: case PROTECTEN_1_CLR: case PROTECTEN_2_CLR:
      MUST (DomainUp (0) && DomainUp (1));            // released only behind a live MFG1
      M.Protect = FALSE;
      return V;
    case CLK_CFG_4_SET:  M.Cfg4 |= V; return V;
    case CLK_CFG_4_CLR:  M.Cfg4 &= ~V; return V;
    case CLK_CFG_UPDATE: MUST (V == MFG_REF_UPD); return V;
    case MFGPLL_CON0:    M.Pll0 = V; return V;
    case MFGPLL_CON1:
      MUST (!(M.Cfg4 & BIT18));                       // never retune the PLL feeding the GPU
      M.Pll1 = V & ~PCW_CHG;
      return V;
    case MFGPLL_CON3:    M.Pll3 = V; return V;
  }
  fprintf (stderr, "unexpected write 0x%llx = 0x%x\n", (unsigned long long)A, V);
  MUST (0);
  return V;
}

UINT32 EFIAPI MmioOr32 (UINTN A, UINT32 Or) { return MmioWrite32 (A, MmioRead32 (A) | Or); }
UINT32 EFIAPI MmioAnd32 (UINTN A, UINT32 And) { return MmioWrite32 (A, MmioRead32 (A) & And); }
UINT32 EFIAPI MmioAndThenOr32 (UINTN A, UINT32 And, UINT32 Or) { return MmioWrite32 (A, (MmioRead32 (A) & And) | Or); }
UINTN EFIAPI MicroSecondDelay (UINTN Us) { TimeUs += Us; return Us; }
VOID *EFIAPI WriteBackDataCacheRange (VOID *Address, UINTN Length) {
  MUST ((UINTN)Address == REC && Length == REC_BYTES);
  memcpy (Published, Record, sizeof (Record));
  Flushes++;
  return Address;
}
VOID EFIAPI DebugPrint (UINTN ErrorLevel, CONST CHAR8 *Format, ...) { (void)ErrorLevel; (void)Format; }
BOOLEAN EFIAPI DebugPrintLevelEnabled (CONST UINTN ErrorLevel) { (void)ErrorLevel; return FALSE; }

// ---- Fake PMIC protocol -----------------------------------------------------
static RAIL *Named (CONST CHAR8 *Name) {
  if (strcmp (Name, VGPU_NAME) == 0) return &Vgpu;
  if (strcmp (Name, VSRAM_NAME) == 0) return &Vsram;
  MUST (0);
  return NULL;
}
static void RailRule (void) { MUST (!Vgpu.On || !Vsram.On || Vsram.Uv >= Vgpu.Uv); }
static EFI_STATUS EFIAPI PmicSetEnable (CONST CHAR8 *Name, BOOLEAN Enable) {
  Named (Name)->On = Enable; RailRule (); return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI PmicIsEnabled (CONST CHAR8 *Name, BOOLEAN *On) { *On = Named (Name)->On; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI PmicSetVoltage (CONST CHAR8 *Name, UINT32 Uv) {
  Named (Name)->Uv = Uv; RailRule (); return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI PmicGetVoltage (CONST CHAR8 *Name, UINT32 *Uv) { *Uv = Named (Name)->Uv; return EFI_SUCCESS; }
static MTK_PMIC_PROTOCOL Pmic = { NULL, NULL, PmicSetEnable, PmicIsEnabled, PmicSetVoltage, PmicGetVoltage };

// ---- Fake boot/DXE services -------------------------------------------------
static EFI_STATUS EFIAPI FakeLocate (EFI_GUID *Guid, VOID *Registration, VOID **Interface) {
  MUST (Guid == &gMediaTekPmicProtocolGuid && Registration == NULL && Interface != NULL);
  if (NoPmic) return EFI_NOT_FOUND;
  *Interface = &Pmic;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeCreate (UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Function, CONST VOID *Context,
                                     CONST EFI_GUID *Group, EFI_EVENT *Event) {
  CHECK (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Function != NULL && Context == NULL);
  CHECK (Group == &gEfiEventReadyToBootGuid && Event != NULL);
  if (CreateFails) return EFI_OUT_OF_RESOURCES;
  Notify = Function;
  *Event = (EFI_EVENT)(UINTN)0x1234;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeDescriptor (EFI_PHYSICAL_ADDRESS Base, EFI_GCD_MEMORY_SPACE_DESCRIPTOR *D) {
  MUST (Base == MFG_TOP || Base == GPU);
  if (MapFault) return EFI_NOT_FOUND;
  memset (D, 0, sizeof (*D));
  D->BaseAddress = Base;
  D->GcdMemoryType = Base == GPU ? EfiGcdMemoryTypeNonExistent : EfiGcdMemoryTypeMemoryMappedIo;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeAdd (EFI_GCD_MEMORY_TYPE Type, EFI_PHYSICAL_ADDRESS Base, UINT64 Length, UINT64 Caps) {
  MUST (Type == EfiGcdMemoryTypeMemoryMappedIo && Base == GPU && Length == GPU_BYTES && Caps == EFI_MEMORY_UC);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeAttributes (EFI_PHYSICAL_ADDRESS Base, UINT64 Length, UINT64 Attributes) {
  MUST (((Base == MFG_TOP && Length == SIZE_4KB) || (Base == GPU && Length == GPU_BYTES)) && Attributes == EFI_MEMORY_UC);
  return EFI_SUCCESS;
}

// Preloader leaves the GPU fully off: no MFG domain, MFGPLL off at another
// rate, mfg_pll_sel on the reference, BG3D gated, rails off elsewhere.
static void Cold (void) {
  memset (&M, 0, sizeof (M));
  for (unsigned N = 0; N < 4U; N++) M.Con[N] = 0x1112U;     // RST asserted, ISO, CLK_DIS, SRAM down
  M.Status = 0x00C00003U; M.Status2 = 0x00C00003U;          // unrelated domains stay as they are
  M.Cfg4 = MFG_REF_PDN | 0x01000000U;                       // ref gated, camtg parent 1
  M.Pll1 = 0x02100000U; M.Pll3 = PLL_ISO_EN;
  M.Cg = BIT0; M.TopB0 = BIT8 | BIT9 | BIT10; M.GpuId = G57_ID; M.Protect = TRUE;
  Vgpu.On = FALSE; Vgpu.Uv = 800000U; Vsram.On = FALSE; Vsram.Uv = 850000U;
  memset (Record, 0xEE, sizeof (Record)); memset (Published, 0xEE, sizeof (Published));
  Flushes = GpuReads = TopAccess = SpmWrites = 0; TimeUs = 0;
  StuckPower = StuckSram = -1; MapFault = NoPmic = CreateFails = 0; Notify = NULL; mDone = FALSE;
}
static void Boot (void) {
  CHECK (GpuPowerDxeEntryPoint (NULL, NULL) == EFI_SUCCESS && Notify == OnReadyToBoot);
  CHECK (Flushes == 1 && Published[0] == REC_MAGIC && Published[1] == (REC_VERSION | BIT8) && Published[2] == RES_SURVEY);
  for (unsigned I = 3; I < REC_WORDS; I++) CHECK (Published[I] == 0);
  Notify ((EFI_EVENT)(UINTN)0x1234, NULL);
}
// Whatever the outcome, the DSDT must see exactly what the driver wrote.
static void Final (UINT32 Result) {
  CHECK (Flushes == 2 && memcmp (Published, Record, sizeof (Record)) == 0 && Published[2] == Result);
}

static void TestEntryFailure (void) {
  Cold (); CreateFails = 1;
  CHECK (GpuPowerDxeEntryPoint (NULL, NULL) == EFI_OUT_OF_RESOURCES && Flushes == 1 && Published[0] == REC_MAGIC);
}

static void TestColdPowerOn (void) {
  Cold (); Boot ();
  Final (RES_POWERED);
  CHECK (Record[0x0C / 4] == 0 && Record[0x3C / 4] == G57_ID && GpuReads == 1 && !M.Protect);
  CHECK (Record[0x10 / 4] == M.Status && Record[0x28 / 4] == (BIT30 | 800000U) && Record[0x2C / 4] == (BIT30 | 850000U));
  CHECK (AllUp () && (StatusBits (TRUE) & MFG_ALL_STA) == MFG_ALL_STA);
  CHECK (M.Pll1 == 0x020F0000U && (M.Pll0 & BIT0) && (M.Pll3 & 3U) == 1U);
  CHECK ((M.Cfg4 & BIT18) && !(M.Cfg4 & MFG_REF_PDN) && (M.Cfg4 & 0x07000000U) == 0x01000000U && !(M.Cg & BIT0));
  CHECK (Vgpu.On && Vgpu.Uv == VGPU_UV && Vsram.On && Vsram.Uv == VSRAM_UV);
  CHECK (M.Top130 == 3U && (M.TopB0 & (BIT8 | BIT9 | BIT10)) == 0 && (M.TopB0 & BIT19) && (M.TopB4 & BIT4));
  CHECK (Record[0x44 / 4] == (BIT31 | BIT30 | VGPU_UV) && Record[0x48 / 4] == (BIT31 | BIT30 | VSRAM_UV));
  // ReadyToBoot is signalled again for a later boot option: nothing repeats.
  unsigned Spm = SpmWrites;
  Notify ((EFI_EVENT)(UINTN)0x1234, NULL);
  CHECK (Flushes == 2 && SpmWrites == Spm && GpuReads == 1);
}

// A powered-up preloader state at another live rate is retuned only after
// mfg_pll_sel is back on the reference, then handed to the GPU again.
static void TestLivePll (void) {
  Cold ();
  for (unsigned N = 0; N < 4U; N++) M.Con[N] = 0xDU;
  M.Cfg4 = BIT18; M.Pll0 = BIT0; M.Pll3 = 1U; M.Pll1 = 0x02100000U;
  Vgpu.On = TRUE; Vgpu.Uv = 700000U; Vsram.On = TRUE; Vsram.Uv = 700000U;
  Boot ();
  Final (RES_POWERED);
  CHECK (M.Pll1 == 0x020F0000U && (M.Cfg4 & BIT18) && GpuReads == 1 && Vgpu.Uv == VGPU_UV && Vsram.Uv == VSRAM_UV);
}

// A domain that never reports power or SRAM ack: bounded by the stock 5 ms
// per poll, no MFG_TOP or GPU access, and the failure step is published.
static void TestStuck (int Power, int Sram, UINT32 Step) {
  Cold (); StuckPower = Power; StuckSram = Sram;
  Boot ();
  Final (RES_FAILED | Step);
  CHECK (Record[0x0C / 4] == Step && GpuReads == 0 && TopAccess == 0);
  CHECK (TimeUs <= 1000U + 4U * 100U + (POLL_TRIES + 1U) * POLL_US);
}

static void TestNoPmic (void) {
  Cold (); NoPmic = 1;
  Boot ();
  Final (RES_FAILED | 2U);
  CHECK (Record[0x28 / 4] == 0 && Record[0x2C / 4] == 0 && SpmWrites == 0 && GpuReads == 0 && TopAccess == 0);
}

static void TestWrongGpu (void) {
  Cold (); M.GpuId = 0x60000000U;
  Boot ();
  Final (RES_FAILED | 11U);
  CHECK (Record[0x0C / 4] == 11U && Record[0x3C / 4] == 0x60000000U);
}

// A mapping failure reads and writes no register, and the failure result is
// written back like every other result (ACPI GPU0._STA reads it).
static void TestMapFailure (void) {
  Cold (); MapFault = 1;
  Boot ();
  Final (RES_FAILED | 1U);
  CHECK (SpmWrites == 0 && GpuReads == 0 && TopAccess == 0 && Record[0x10 / 4] == 0);
}

int main (void) {
  Services.LocateProtocol = FakeLocate;
  Services.CreateEventEx = FakeCreate;
  Dxe.GetMemorySpaceDescriptor = FakeDescriptor;
  Dxe.AddMemorySpace = FakeAdd;
  Dxe.SetMemorySpaceAttributes = FakeAttributes;
  CHECK (REC_BYTES == 0x60U && REC == 0x43F7F500UL && MfgPllCon1 () == 0x020F0000U);
  TestEntryFailure ();
  TestColdPowerOn ();
  TestLivePll ();
  for (int N = 0; N < 4; N++) {
    TestStuck (N, -1, 4U + (UINT32)N);
    TestStuck (-1, N, 4U + (UINT32)N);
  }
  TestNoPmic ();
  TestWrongGpu ();
  TestMapFailure ();
  printf ("GpuPowerDxe: %u checks passed (actual driver, fake MMIO and PMIC)\n", Checks);
  return 0;
}
