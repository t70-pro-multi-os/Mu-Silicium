// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PlatformBootOptionsLib.h>
#include "T70Setup.h"

VOID
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION **BootOption,
  OUT UINT8                     *BootOptionCount
  )
{
  STATIC EFI_GUID SetupFile = T70_SETUP_FILE_GUID;
  // The Volume Up menu lists active applications. Automatic BDS skips them.
  STATIC CONST EFI_PLATFORM_BOOT_OPTION Options[] = {
    { T70_SETUP_NAME, &SetupFile, LOAD_OPTION_ACTIVE | LOAD_OPTION_CATEGORY_APP },
  };

  // MsBootOptionsLib frees the array after registering the FV entries.
  *BootOption = AllocateCopyPool (sizeof (Options), Options);
  *BootOptionCount = (*BootOption != NULL) ? (UINT8)ARRAY_SIZE (Options) : 0;
}
