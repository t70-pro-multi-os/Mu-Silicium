// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MediaTekTest.h"
#include "../Library/DeviceBootManagerLib/DvfsrcStartup.c"

EFI_GUID gFdtTableGuid;
STATIC UINT32 Record, Registers[8], Profile, BootFlags, CurrentLevel;
STATIC UINT32 Request, Lock, Target;
STATIC UINTN SmcCalls, Flushes, MapStatus, InitStatus, StartStatus, ReadyAfter;
STATIC BOOLEAN DisabledNode, WrongCompatible, VoteLost, VoteIgnored;
STATIC UINT32 Fdt;

// An AP request as earlier firmware could leave it: DRAM level 2, VCORE level 1.
#define OLD_REQUEST    0x2010U
#define VOTED_REQUEST  0x2030U

EFI_STATUS EFIAPI EfiGetSystemConfigurationTable (IN EFI_GUID *Guid, OUT VOID **Table) {
  CHECK(Guid == &gFdtTableGuid && Table != NULL);
  if (MapStatus != EFI_SUCCESS) return MapStatus;
  *Table = &Fdt;
  return EFI_SUCCESS;
}
INT32 EFIAPI FdtCheckHeader (IN CONST VOID *Tree) {
  CHECK(Tree == &Fdt);
  return 0;
}
INT32 EFIAPI FdtPathOffset (IN CONST VOID *Tree, IN CONST CHAR8 *Path) {
  CHECK(Tree == &Fdt && strcmp(Path, "/soc/dvfsrc@10012000") == 0);
  return 1;
}
CONST VOID *EFIAPI FdtGetProp (IN CONST VOID *Tree, IN INT32 Node,
                               IN CONST CHAR8 *Name, OUT INT32 *Bytes) {
  CHECK(Tree == &Fdt && Node == 1);
  if (!strcmp(Name, "compatible")) {
    const char *Compatible = WrongCompatible ? "mediatek,mt6853-dvfsrc" : "mediatek,mt6789-dvfsrc";
    *Bytes = (INT32)strlen(Compatible) + 1;
    return Compatible;
  }
  if (!strcmp(Name, "status")) {
    if (!DisabledNode) {
      *Bytes = -1;
      return NULL;
    }
    *Bytes = sizeof("disabled");
    return "disabled";
  }
  CHECK(!strcmp(Name, "reg"));
  *Bytes = sizeof(Registers);
  return Registers;
}
UINT32 EFIAPI Fdt32ToCpu (IN UINT32 Value) { return __builtin_bswap32(Value); }

VOID EFIAPI ArmCallSmc (IN OUT ARM_SMC_ARGS *Args) {
  CHECK(Args->Arg0 == T70_VCOREFS_SMC && Args->Arg1 == SmcCalls && SmcCalls < 2 &&
        Args->Arg2 == 0 && Args->Arg3 == 0 && Args->Arg4 == 0 && Args->Arg5 == 0 &&
        Args->Arg6 == 0 && Args->Arg7 == 0);
  if (++SmcCalls == 1) {
    CHECK(Request == OLD_REQUEST);
    Args->Arg0 = InitStatus;
    Args->Arg1 = Profile;
    Lock = InitStatus ? 0U : T70_DVFSRC_LOCK;
  } else {
    // The lock may only go once the vote is in the register.
    CHECK(Request == VOTED_REQUEST && Lock == T70_DVFSRC_LOCK);
    Args->Arg0 = StartStatus;
    if (!StartStatus) Lock = 0U;
  }
}
UINT32 EFIAPI MmioAndThenOr32 (IN UINTN Address, IN UINT32 AndData, IN UINT32 OrData) {
  CHECK(Address == MTK_DVFSRC_BASE + MTK_DVFSRC_SW_REQ && SmcCalls == 1 && !InitStatus && !Profile);
  if (!VoteLost) Request = (Request & AndData) | OrData;
  return Request;
}
UINT32 EFIAPI MmioWrite32 (IN UINTN Address, IN UINT32 Value) {
  if (Address == MTK_DVFSRC_BASE + T70_DVFSRC_LOCK_REQ) {
    CHECK(SmcCalls == 2);
    return Lock = Value;
  }
  CHECK(Address == MTK_DVFSRC_READY_ADDRESS && (!Value || Value == MTK_DVFSRC_READY_MAGIC));
  Record = Value;
  return Value;
}
VOID *EFIAPI WriteBackDataCacheRange (IN VOID *Address, IN UINTN Bytes) {
  CHECK((UINTN)Address == MTK_DVFSRC_READY_ADDRESS && Bytes == sizeof(Record));
  Flushes++;
  return Address;
}
UINT32 EFIAPI MmioRead32 (IN UINTN Address) {
  CHECK(SmcCalls && !InitStatus && !Profile && (SmcCalls == 1 || !StartStatus));
  switch (Address) {
    case T70_SPM_BASE + MTK_SPM_DVFS_MISC: return BootFlags;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_BASIC_CONTROL: return 0;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_SW_REQ: return Request;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_LEVEL:
      if ((TimeNs / 1000U) < ReadyAfter) return 0U;
      if (CurrentLevel) return CurrentLevel;
      // Highest OPP under the lock, then the lowest one that meets the vote.
      if (Lock) return BIT0;
      return (Request == VOTED_REQUEST && !VoteIgnored) ? BIT17 : BIT20;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_TARGET: return Target;
    default: CHECK(0); return MAX_UINT32;
  }
}
STATIC VOID ResetMock (VOID) {
  Record = MTK_DVFSRC_READY_MAGIC;
  mTried = FALSE;
  const UINT32 HostRegs[] = {0, MTK_DVFSRC_BASE, 0, MTK_DVFSRC_BYTES, 0, T70_SPM_BASE, 0, 0x1000};
  for (UINTN I=0; I<ARRAY_SIZE(HostRegs); ++I) Registers[I]=__builtin_bswap32(HostRegs[I]);
  DisabledNode = WrongCompatible = VoteLost = VoteIgnored = FALSE;
  SmcCalls = Flushes = TimeNs = Profile = ReadyAfter = 0;
  MapStatus = InitStatus = StartStatus = EFI_SUCCESS;
  BootFlags = MTK_SPM_DVFSRC_ENABLED;
  CurrentLevel = Lock = Target = 0U;
  Request = OLD_REQUEST;
}
// The vote was not proven: no START, so INIT's lock is still there.
STATIC VOID CheckLockKept (VOID) {
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 1 && Lock == T70_DVFSRC_LOCK && TimeNs == T70_DVFSRC_WAIT_US * 1000U);
}
int main(void) {
  ResetMock();
  ReadyAfter = 3;
  T70PrepareDvfsrc();
  CHECK(Record == MTK_DVFSRC_READY_MAGIC && Flushes == 2 && SmcCalls == 2 && !Lock &&
        Request == VOTED_REQUEST && TimeNs == (3U + T70_DVFSRC_WAIT_US + 1U) * 1000U);
  T70PrepareDvfsrc();
  CHECK(Flushes == 2 && SmcCalls == 2);

  ResetMock(); MapStatus = EFI_NOT_FOUND;
  T70PrepareDvfsrc();
  CHECK(!Record && !SmcCalls && Flushes == 1);
  ResetMock(); WrongCompatible = TRUE;
  T70PrepareDvfsrc();
  CHECK(!Record && !SmcCalls);
  ResetMock(); DisabledNode = TRUE;
  T70PrepareDvfsrc();
  CHECK(!Record && !SmcCalls);
  ResetMock(); Registers[3] = 0;
  T70PrepareDvfsrc();
  CHECK(!Record && !SmcCalls);

  ResetMock(); InitStatus = 1;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 1 && !TimeNs && Request == OLD_REQUEST);
  ResetMock(); Profile = 1;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 1 && !TimeNs && Lock == T70_DVFSRC_LOCK && Request == OLD_REQUEST);

  ResetMock(); VoteLost = TRUE;
  CheckLockKept();
  ResetMock(); Target = 1;
  CheckLockKept();
  ResetMock(); BootFlags |= MTK_SPM_DVFS_FORCED;
  CheckLockKept();
  ResetMock(); CurrentLevel = 3;
  CheckLockKept();
  ResetMock(); CurrentLevel = BIT2; // 650 mV
  CheckLockKept();

  ResetMock(); StartStatus = 2;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && Lock == T70_DVFSRC_LOCK);
  ResetMock(); VoteIgnored = TRUE;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && Lock == T70_DVFSRC_LOCK);
  puts("T70 DVFSRC startup: stock FDT, VCORE vote before START, and kept or restored OPP lock fixtures passed");
  return 0;
}
