// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MediaTekTest.h"
#include "../Library/DeviceBootManagerLib/DvfsrcStartup.c"

EFI_GUID gFdtTableGuid;
STATIC UINT32 Record, Registers[8], Profile, BootFlags, CurrentLevel;
STATIC UINTN SmcCalls, Flushes, MapStatus, InitStatus, StartStatus, ReadyAfter;
STATIC BOOLEAN DisabledNode, WrongCompatible;
STATIC UINT32 Fdt;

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
    Args->Arg0 = InitStatus;
    Args->Arg1 = Profile;
  } else {
    Args->Arg0 = StartStatus;
  }
}
UINT32 EFIAPI MmioWrite32 (IN UINTN Address, IN UINT32 Value) {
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
  CHECK(SmcCalls == 2 && StartStatus == EFI_SUCCESS && Profile == 0U);
  switch (Address) {
    case T70_SPM_BASE + MTK_SPM_DVFS_MISC: return BootFlags;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_BASIC_CONTROL: return 0;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_LEVEL: return (TimeNs / 1000U) >= ReadyAfter ? CurrentLevel : 0U;
    case MTK_DVFSRC_BASE + MTK_DVFSRC_TARGET: return 0;
    default: CHECK(0); return MAX_UINT32;
  }
}
STATIC VOID ResetMock (VOID) {
  Record = MTK_DVFSRC_READY_MAGIC;
  mTried = FALSE;
  const UINT32 HostRegs[] = {0, MTK_DVFSRC_BASE, 0, MTK_DVFSRC_BYTES, 0, T70_SPM_BASE, 0, 0x1000};
  for (UINTN I=0; I<ARRAY_SIZE(HostRegs); ++I) Registers[I]=__builtin_bswap32(HostRegs[I]);
  DisabledNode = WrongCompatible = FALSE;
  SmcCalls = Flushes = TimeNs = Profile = ReadyAfter = 0;
  MapStatus = InitStatus = StartStatus = EFI_SUCCESS;
  BootFlags = MTK_SPM_DVFSRC_ENABLED;
  CurrentLevel = 1U;
}
int main(void) {
  ResetMock();
  ReadyAfter = 3;
  T70PrepareDvfsrc();
  CHECK(Record == MTK_DVFSRC_READY_MAGIC && Flushes == 2 && SmcCalls == 2 && TimeNs == 3000U);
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
  CHECK(!Record && SmcCalls == 1 && !TimeNs);
  ResetMock(); StartStatus = 2;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && !TimeNs);
  ResetMock(); Profile = 1;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && !TimeNs);
  ResetMock(); BootFlags |= MTK_SPM_DVFS_FORCED;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && TimeNs == T70_DVFSRC_WAIT_US * 1000U);
  ResetMock(); CurrentLevel = 3;
  T70PrepareDvfsrc();
  CHECK(!Record && SmcCalls == 2 && TimeNs == T70_DVFSRC_WAIT_US * 1000U);
  puts("T70 DVFSRC startup: stock FDT, SMC ordering, live OPP and rejected handoff fixtures passed");
  return 0;
}
