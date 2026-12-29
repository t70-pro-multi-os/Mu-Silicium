// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_USB_PROBE_H
#define T70_USB_PROBE_H

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>

typedef struct {
  EFI_BLOCK_IO_PROTOCOL *Io;
  UINT32 MediaId;
  UINT32 Kind;
  UINT32 LastBlock;
  UINT32 ProbeLba;
  UINT32 ProbeCrc;
  UINT32 BlockSize;
  UINT32 HubPort;
  UINT32 Interface;
} T70_EXTERNAL_MEDIA;

EFI_STATUS T70RunUsbProbe(EFI_HANDLE Image, CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
                          CONST T70_EXTERNAL_MEDIA *Media);

#endif
