// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_CHARGER_ARTWORK_H
#define T70_CHARGER_ARTWORK_H

#include <Protocol/Decompress.h>
#include <Protocol/GraphicsOutput.h>

typedef struct {
  BOOLEAN                            Queried;
  CONST VOID                        *Pack;
  EFI_DECOMPRESS_PROTOCOL           *Decompress;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL     *Canvas;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL     *Scaled;
  UINTN                             ScaledBytes;
} T70_CHARGER_ARTWORK;

EFI_STATUS
T70DrawStockCharger (
  IN OUT T70_CHARGER_ARTWORK            *Art,
  IN     EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop,
  IN     UINT8                          Frame,
  IN     UINT8                          Level,
  IN     BOOLEAN                        Charging,
  IN     BOOLEAN                        FastCharge
  );

#endif
