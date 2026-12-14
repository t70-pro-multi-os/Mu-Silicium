// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/MtkIdleRecord.h>

// Reserved, uncached page of the memory map ("Deep idle record"); the CSRT
// always-on timer descriptor gives Windows the same address.
#define IDLE_RECORD_BASE  0x43F5E000

/* Once per boot, before any OS: give this boot a new sequence number and
 * keep the previous boot's idle session readable when the RAM survived the
 * reset. The CPU PEP compares the numbers to tell a hang from a clean end. */
EFI_STATUS
EFIAPI
IdleRecordEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  (VOID)ImageHandle;
  (VOID)SystemTable;
  MtkIdleBootAdvance ((volatile unsigned char *)(UINTN)IDLE_RECORD_BASE);
  return EFI_SUCCESS;
}
