// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/ArmMpCoreInfo.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>

#include "../MemoryMapLib/T70BootFdt.h"

#define T70_MAX_CORES  8

STATIC
UINTN
GetCoreInfo (
  IN CONST VOID     *Fdt,
  OUT ARM_CORE_INFO *Cores
  )
{
  CONST CHAR8   *Value;
  CONST UINT32  *Reg;
  INT32         Cpus;
  INT32         AddressCells;
  INT32         Node;
  INT32         Length;
  UINTN         Count;
  UINT64        Mpidr;
  UINT64        BootMpidr;
  BOOLEAN       FoundBootCpu;

  Node = FdtPathOffset (Fdt, "/psci");
  if (Node < 0) {
    return 0;
  }
  Value = FdtGetProp (Fdt, Node, "method", &Length);
  if ((Value == NULL) || (Length != sizeof ("smc")) || (CompareMem (Value, "smc", sizeof ("smc")) != 0)) {
    return 0;
  }

  Cpus = FdtPathOffset (Fdt, "/cpus");
  if (Cpus < 0) {
    return 0;
  }
  AddressCells = FdtAddressCells (Fdt, Cpus);
  if (((AddressCells != 1) && (AddressCells != 2)) || (FdtSizeCells (Fdt, Cpus) != 0)) {
    return 0;
  }

  BootMpidr = GET_MPIDR_AFFINITY_BITS (ArmReadMpidr ());
  FoundBootCpu = FALSE;
  Count = 0;
  FdtForEachSubnode (Node, Fdt, Cpus) {
    Value = FdtGetProp (Fdt, Node, "device_type", &Length);
    if ((Value == NULL) || (Length != sizeof ("cpu")) || (CompareMem (Value, "cpu", sizeof ("cpu")) != 0)) {
      continue;
    }

    Value = FdtGetProp (Fdt, Node, "status", &Length);
    if ((Value != NULL) &&
        !((Length == sizeof ("okay")) && (CompareMem (Value, "okay", sizeof ("okay")) == 0)) &&
        !((Length == sizeof ("ok")) && (CompareMem (Value, "ok", sizeof ("ok")) == 0))) {
      continue;
    }

    Value = FdtGetProp (Fdt, Node, "enable-method", &Length);
    if ((Value == NULL) || (Length != sizeof ("psci")) || (CompareMem (Value, "psci", sizeof ("psci")) != 0)) {
      return 0;
    }

    Reg = FdtGetProp (Fdt, Node, "reg", &Length);
    if ((Reg == NULL) || (Length != AddressCells * sizeof (UINT32)) || (Count == T70_MAX_CORES)) {
      return 0;
    }

    Mpidr = 0;
    for (INT32 Cell = 0; Cell < AddressCells; Cell++) {
      Mpidr = (Mpidr << 32) | SwapBytes32 (ReadUnaligned32 (&Reg[Cell]));
    }
    if (Mpidr != GET_MPIDR_AFFINITY_BITS (Mpidr)) {
      return 0;
    }
    for (UINTN Index = 0; Index < Count; Index++) {
      if (Cores[Index].Mpidr == Mpidr) {
        return 0;
      }
    }

    Cores[Count++].Mpidr = Mpidr;
    FoundBootCpu |= (Mpidr == BootMpidr);
  }

  return FoundBootCpu ? Count : 0;
}

EFI_STATUS
EFIAPI
PlatformPeim (
  VOID
  )
{
  ARM_CORE_INFO  Cores[T70_MAX_CORES] = { 0 };
  CONST VOID     *Fdt;
  UINTN          Count;

  BuildFvHob (PcdGet64 (PcdFvBaseAddress), PcdGet32 (PcdFvSize));
  Fdt = T70GetBootFdt ();
  if (Fdt != NULL) {
    Count = GetCoreInfo (Fdt, Cores);
    if (Count > 1) {
      BuildGuidDataHob (&gArmMpCoreInfoGuid, Cores, Count * sizeof (Cores[0]));
    }
  }
  return EFI_SUCCESS;
}
