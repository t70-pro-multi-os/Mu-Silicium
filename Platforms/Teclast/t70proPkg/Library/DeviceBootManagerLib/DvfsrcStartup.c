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
// DRAM profile and locks the highest OPP. START drops that lock, and VCORE
// then follows the votes that are left, down to 550 mV.
#define T70_VCOREFS_SMC      0xC2000506U
#define T70_DVFSRC_INIT      0U
#define T70_DVFSRC_START     1U
#define T70_SPM_BASE         0x10006000U
#define T70_DVFSRC_WAIT_US   1000U

// Stock drivers vote before START: the SD host for 650 mV (req-vcore), the
// display for the voltage of its clock (opp-table-disp0). The preloader leaves
// that clock on MAINPLL_D4, 546 MHz, which needs the top level, 725 mV. Windows
// keeps the clock and casts neither vote, so the firmware casts this one.
#define T70_VCORE_TOP_LEVEL  3U
// LEVEL has one bit per OPP, the highest OPP first. These run VCORE at 725 mV.
#define T70_VCORE_TOP_OPPS   0x0002224BU
// The lock as INIT places it: DRAM level 6 in the secure firmware's request.
#define T70_DVFSRC_LOCK_REQ  0x010U
#define T70_DVFSRC_LOCK      0x6000U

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
  UINT32 Request = MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_SW_REQ);
  UINT32 Level = MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_LEVEL);

  return (Misc != MAX_UINT32) && (Control != MAX_UINT32) &&
         ((Misc & (MTK_SPM_DVFSRC_ENABLED | MTK_SPM_DVFS_FORCED)) == MTK_SPM_DVFSRC_ENABLED) &&
         ((Control & MTK_DVFSRC_FORCED) == 0U) &&
         ((Request & MTK_DVFSRC_VCORE_MASK) == (T70_VCORE_TOP_LEVEL << MTK_DVFSRC_VCORE_SHIFT)) &&
         ((Level & T70_VCORE_TOP_OPPS) != 0U) && ((Level & (Level - 1U)) == 0U) &&
         (MmioRead32 (MTK_DVFSRC_BASE + MTK_DVFSRC_TARGET) == 0U);
}

// The vendor driver allows 1 us to sample a request and 1 ms to reach it.
STATIC
BOOLEAN
WaitDvfsrcReady (
  VOID
  )
{
  for (UINTN Attempt = 0; Attempt < T70_DVFSRC_WAIT_US; Attempt++) {
    MicroSecondDelay (1);
    if (DvfsrcReady ()) {
      return TRUE;
    }
  }
  return FALSE;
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
  if ((Init.Arg0 != 0U) || (Init.Arg1 != 0U)) {
    // The OPPs of another DRAM profile are unknown, so the lock stays.
    DEBUG ((DEBUG_WARN, "T70 DVFSRC: INIT 0x%Lx, DRAM profile %Lu\n",
            (UINT64)Init.Arg0, (UINT64)Init.Arg1));
    return;
  }

  MmioAndThenOr32 (
    MTK_DVFSRC_BASE + MTK_DVFSRC_SW_REQ,
    ~MTK_DVFSRC_VCORE_MASK,
    T70_VCORE_TOP_LEVEL << MTK_DVFSRC_VCORE_SHIFT
    );
  if (!WaitDvfsrcReady ()) {
    DEBUG ((DEBUG_WARN, "T70 DVFSRC: VCORE vote does not hold, OPP lock kept\n"));
    return;
  }

  ArmCallSmc (&Start);
  // Give a drop that the vote should prevent the time to complete.
  MicroSecondDelay (T70_DVFSRC_WAIT_US);
  if ((Start.Arg0 == 0U) && WaitDvfsrcReady ()) {
    PublishDvfsrc (MTK_DVFSRC_READY_MAGIC);
    return;
  }

  // Without the lock only the vote kept VCORE up. START works once per boot,
  // so take the lock back directly.
  MmioWrite32 (MTK_DVFSRC_BASE + T70_DVFSRC_LOCK_REQ, T70_DVFSRC_LOCK);
  DEBUG ((DEBUG_WARN, "T70 DVFSRC: VCORE vote lost after START, OPP lock restored\n"));
}
