// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <IndustryStandard/ArmStdSmc.h>
#include <Library/ArmMonitorLib.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>

STATIC_ASSERT (sizeof (ARM_MONITOR_ARGS) == sizeof (ARM_SMC_ARGS),
               "PSCI monitor ABI");

VOID
EFIAPI
ArmMonitorCall (
  IN OUT ARM_MONITOR_ARGS  *Args
  )
{
  UINTN         Function;
  ARM_SMC_ARGS  ColdReset;

  Function = Args->Arg0;
  // T70 advertises the SMC conduit in FADT. Use the standard ARM SMC ABI.
  ArmCallSmc ((ARM_SMC_ARGS *)Args);

  if (Function == ARM_SMC_ID_PSCI_SYSTEM_RESET2_AARCH64) {
    // A successful warm reset never returns. A feature query can succeed
    // even when the monitor declines the subsequent warm reset.
    ZeroMem (&ColdReset, sizeof (ColdReset));
    ColdReset.Arg0 = ARM_SMC_ID_PSCI_SYSTEM_RESET;
    ArmCallSmc (&ColdReset);
    Args->Arg0 = ColdReset.Arg0;
  }
}
