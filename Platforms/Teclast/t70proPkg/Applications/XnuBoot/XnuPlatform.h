// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_XNU_PLATFORM_H
#define T70_XNU_PLATFORM_H
#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
EFI_STATUS T70XnuValidatePlatform(CONST VOID *Tree,UINTN Bytes,
  CONST VOID *Map,UINTN MapBytes,UINTN MapStride,
  CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,UINT64 Mpidr,UINT32 TimerFrequency);
BOOLEAN T70XnuHasSdController(CONST VOID *Tree);
BOOLEAN T70XnuHasUsbController(CONST VOID *Tree);
UINT32 Mt6789AdcTrim(CONST VOID *Tree);
#endif
