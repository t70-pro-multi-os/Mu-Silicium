// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/Fdt.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MtkDvfsrc.h>
#include <Library/TimerLib.h>
#include <Library/UefiLib.h>
#include "DvfsrcStartup.h"

// The MT6789 vendor driver's VCOREFS INIT and START calls. INIT reports the
// DRAM profile. START releases the startup OPP lock to the controller.
#define T70_VCOREFS_SMC      0xC2000506U
#define T70_DVFSRC_INIT      0U
#define T70_DVFSRC_START     1U
#define T70_SPM_BASE         0x10006000U
#define T70_DVFSRC_WAIT_US   1000U

STATIC BOOLEAN mTried;

STATIC
VOID
PublishDvfsrc (
  IN UINT32 Value
  )
{
  MmioWrite32 (MTK_DVFSRC_READY_ADDRESS, Value);
  WriteBackDataCacheRange ((VOID *)(UINTN)MTK_DVFSRC_READY_ADDRESS, sizeof (Value));
}

STATIC
BOOLEAN
StockDvfsrcMatches (
  VOID
  )
{
  STATIC CONST CHAR8 CompatibleName[] = "mediatek,mt6789-dvfsrc";
  VOID         *Fdt;
  INT32        Node;
  INT32        Bytes;
  CONST CHAR8  *Compatible;
  CONST CHAR8  *NodeStatus;
  CONST UINT32 *Regs;

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) ||
      (Fdt == NULL) || (FdtCheckHeader (Fdt) != 0)) {
    return FALSE;
  }
  Node = FdtPathOffset (Fdt, "/soc/dvfsrc@10012000");
  if (Node < 0) {
    return FALSE;
  }
  Compatible = FdtGetProp (Fdt, Node, "compatible", &Bytes);
  if ((Compatible == NULL) || (Bytes != sizeof (CompatibleName)) ||
      (CompareMem (Compatible, CompatibleName, sizeof (CompatibleName)) != 0)) {
    return FALSE;
  }
  NodeStatus = FdtGetProp (Fdt, Node, "status", &Bytes);
  if ((NodeStatus != NULL) &&
      !((Bytes == sizeof ("okay") && CompareMem (NodeStatus, "okay", Bytes) == 0) ||
        (Bytes == sizeof ("ok") && CompareMem (NodeStatus, "ok", Bytes) == 0))) {
    return FALSE;
  }
  Regs = FdtGetProp (Fdt, Node, "reg", &Bytes);
  return (Regs != NULL) && (Bytes == 8 * sizeof (*Regs)) &&
         (Fdt32ToCpu (Regs[0]) == 0U) && (Fdt32ToCpu (Regs[1]) == MTK_DVFSRC_BASE) &&
         (Fdt32ToCpu (Regs[2]) == 0U) && (Fdt32ToCpu (Regs[3]) == MTK_DVFSRC_BYTES) &&
         (Fdt32ToCpu (Regs[4]) == 0U) && (Fdt32ToCpu (Regs[5]) == T70_SPM_BASE) &&
         (Fdt32ToCpu (Regs[6]) == 0U) && (Fdt32ToCpu (Regs[7]) == 0x1000U);
}

STATIC
BOOLEAN
DvfsrcReady (
  VOID
  )
{
  UINT32 Misc = MmioRead32 (T70_SPM_BASE + MTK_SPM_DVFS_MISC);
  UINT32 Control = MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_BASIC_CONTROL);
  UINT32 Level = MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_LEVEL);

  return (Misc != MAX_UINT32) && (Control != MAX_UINT32) &&
         ((Misc & (MTK_SPM_DVFSRC_ENABLED | MTK_SPM_DVFS_FORCED)) == MTK_SPM_DVFSRC_ENABLED) &&
         ((Control & MTK_DVFSRC_FORCED) == 0U) && (Level != 0U) &&
         ((Level & (Level - 1U)) == 0U) && (Level < (1U << MTK_DVFSRC_OPP_COUNT)) &&
         (MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_TARGET) == 0U);
}

VOID
T70PrepareDvfsrc (
  VOID
  )
{
  ARM_SMC_ARGS Init = { T70_VCOREFS_SMC, T70_DVFSRC_INIT };
  ARM_SMC_ARGS Start = { T70_VCOREFS_SMC, T70_DVFSRC_START };

  if (mTried) {
    return;
  }
  mTried = TRUE;
  PublishDvfsrc (0U);
  if (!StockDvfsrcMatches ()) {
    return;
  }

  ArmCallSmc (&Init);
  if (Init.Arg0 != 0U) {
    DEBUG ((DEBUG_WARN, "T70 DVFSRC: secure INIT returned 0x%Lx\n", (UINT64)Init.Arg0));
    return;
  }
  // Release the firmware's startup lock even for an unrecognized profile.
  ArmCallSmc (&Start);
  if ((Start.Arg0 != 0U) || (Init.Arg1 != 0U)) {
    DEBUG ((DEBUG_WARN, "T70 DVFSRC: START 0x%Lx, DRAM profile %Lu\n",
            (UINT64)Start.Arg0, (UINT64)Init.Arg1));
    return;
  }
  for (UINTN Attempt = 0; Attempt < T70_DVFSRC_WAIT_US; Attempt++) {
    if (DvfsrcReady ()) {
      PublishDvfsrc (MTK_DVFSRC_READY_MAGIC);
      return;
    }
    MicroSecondDelay (1);
  }

  DEBUG ((DEBUG_WARN, "T70 DVFSRC: no active OPP after START\n"));
}
