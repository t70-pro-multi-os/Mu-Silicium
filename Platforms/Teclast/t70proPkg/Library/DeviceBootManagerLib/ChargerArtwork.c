// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Pi/PiFirmwareFile.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "ChargerArtwork.h"
#include "ChargerCore.h"

#define STOCK_WIDTH             2240U
#define STOCK_HEIGHT            1400U
#define STOCK_CANVAS_BYTES      (STOCK_WIDTH * STOCK_HEIGHT * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL))
#define STOCK_FRAME_COUNT       61U
#define STOCK_SIGNATURE         SIGNATURE_32 ('T', 'C', 'G', '1')
#define STOCK_PACK_LIMIT        (4U * 1024U * 1024U)
#define STOCK_SCRATCH_LIMIT     (256U * 1024U)

#define STOCK_NORMAL_LOW_FRAME  25U
#define STOCK_NORMAL_BASE       35U
#define STOCK_NORMAL_LINE       36U
#define STOCK_NORMAL_FULL       37U
#define STOCK_NORMAL_WAVE       15U
#define STOCK_NORMAL_NUMBER     4U
#define STOCK_FAST_FULL         42U
#define STOCK_FAST_FRAME        43U
#define STOCK_FAST_NUMBER       49U

STATIC CONST EFI_GUID mStockChargerGraphicsGuid = {
  0x49e77173, 0x4721, 0x4385, {0xad, 0x86, 0xd3, 0x7e, 0x4f, 0xa7, 0x0e, 0x49}
};

typedef struct {
  UINT16 X, Y, Width, Height;
  UINT32 Offset, CompressedBytes;
} STOCK_SPRITE;

typedef struct {
  UINT32 Signature;
  UINT16 Width, Height, Count, Revision;
  UINT32 Size;
  STOCK_SPRITE Sprites[STOCK_FRAME_COUNT];
} STOCK_CHARGER_PACKAGE;

STATIC_ASSERT (sizeof (STOCK_SPRITE) == 16, "Stock charger sprite format");
STATIC_ASSERT (OFFSET_OF (STOCK_CHARGER_PACKAGE, Sprites) == 16, "Stock charger package header");

STATIC
BOOLEAN
CheckPackage (
  IN CONST STOCK_CHARGER_PACKAGE *Pack,
  IN UINTN                       Size
  )
{
  UINTN Index;
  UINTN Offset = sizeof (*Pack);

  if (Pack == NULL || Size < sizeof (*Pack) || Size > STOCK_PACK_LIMIT ||
      Pack->Signature != STOCK_SIGNATURE || Pack->Revision != 1U ||
      Pack->Size != Size || Pack->Count != STOCK_FRAME_COUNT ||
      Pack->Width != STOCK_WIDTH || Pack->Height != STOCK_HEIGHT) {
    return FALSE;
  }
  for (Index = 0; Index < STOCK_FRAME_COUNT; ++Index) {
    CONST STOCK_SPRITE *Sprite = &Pack->Sprites[Index];
    if (Sprite->CompressedBytes == 0U) {
      if (Sprite->Offset != 0U || Sprite->Width != 0U || Sprite->Height != 0U) return FALSE;
      continue;
    }
    if (Sprite->Width == 0U || Sprite->Height == 0U ||
        Sprite->X + Sprite->Width > STOCK_WIDTH || Sprite->Y + Sprite->Height > STOCK_HEIGHT ||
        Sprite->Offset != Offset || Sprite->CompressedBytes < 8U ||
        Sprite->CompressedBytes > Size - Offset) {
      return FALSE;
    }
    Offset += Sprite->CompressedBytes;
  }
  return Offset == Size;
}

STATIC
EFI_STATUS
LoadArtwork (
  IN OUT T70_CHARGER_ARTWORK *Art
  )
{
  VOID   *Pack = NULL;
  UINTN  Size = 0;
  EFI_STATUS Status;

  if (!Art->Queried) {
    Art->Queried = TRUE;
    Status = GetSectionFromAnyFv (&mStockChargerGraphicsGuid, EFI_SECTION_RAW, 0, &Pack, &Size);
    if (EFI_ERROR (Status)) return Status;
    if (!CheckPackage (Pack, Size)) {
      if (Pack != NULL) FreePool (Pack);
      return EFI_NOT_FOUND;
    }
    Art->Pack = Pack;
  }
  if (Art->Pack == NULL) return EFI_NOT_FOUND;

  if (Art->Decompress == NULL) {
    Status = gBS->LocateProtocol (&gEfiDecompressProtocolGuid, NULL, (VOID **)&Art->Decompress);
    if (EFI_ERROR (Status)) return Status;
  }
  if (Art->Canvas == NULL) {
    Art->Canvas = AllocatePool (STOCK_CANVAS_BYTES);
    if (Art->Canvas == NULL) return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem (Art->Canvas, STOCK_CANVAS_BYTES);
  return EFI_SUCCESS;
}

// Place a cropped original sprite on the stock canvas. A one-pixel-high
// stock fill row can be repeated without changing the colors of the art.
STATIC
EFI_STATUS
AddSprite (
  IN OUT T70_CHARGER_ARTWORK *Art,
  IN UINTN                   Index,
  IN UINTN                   X,
  IN UINTN                   Y,
  IN UINTN                   Repeat
  )
{
  CONST STOCK_CHARGER_PACKAGE         *Pack = Art->Pack;
  CONST STOCK_SPRITE                  *Sprite;
  VOID                                *Source;
  VOID                                *Scratch;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL       *Pixels;
  UINT32                              DecodedBytes, ScratchBytes;
  UINTN                               Row, Height, LineBytes;
  EFI_STATUS                          Status;

  if (Index >= STOCK_FRAME_COUNT) return EFI_INVALID_PARAMETER;
  Sprite = &Pack->Sprites[Index];
  if (Sprite->CompressedBytes == 0U) return EFI_NOT_FOUND;
  Height = Repeat != 0U ? Repeat : Sprite->Height;
  if ((Repeat != 0U && Sprite->Height != 1U) ||
      X + Sprite->Width > STOCK_WIDTH || Y + Height > STOCK_HEIGHT) {
    return EFI_INVALID_PARAMETER;
  }

  Source = (UINT8 *)Art->Pack + Sprite->Offset;
  LineBytes = Sprite->Width * sizeof (*Pixels);
  Status = Art->Decompress->GetInfo (
                              Art->Decompress, Source, Sprite->CompressedBytes,
                              &DecodedBytes, &ScratchBytes);
  if (EFI_ERROR (Status)) return Status;
  if (DecodedBytes != LineBytes * Sprite->Height || ScratchBytes == 0U ||
      ScratchBytes > STOCK_SCRATCH_LIMIT) {
    return EFI_COMPROMISED_DATA;
  }
  Pixels = AllocatePool (DecodedBytes);
  if (Pixels == NULL) return EFI_OUT_OF_RESOURCES;
  Scratch = AllocatePool (ScratchBytes);
  if (Scratch == NULL) {
    FreePool (Pixels);
    return EFI_OUT_OF_RESOURCES;
  }
  Status = Art->Decompress->Decompress (
                              Art->Decompress, Source, Sprite->CompressedBytes,
                              Pixels, DecodedBytes, Scratch, ScratchBytes);
  if (!EFI_ERROR (Status)) {
    for (Row = 0; Row < Height; ++Row) {
      CopyMem (Art->Canvas + (Y + Row) * STOCK_WIDTH + X,
               Pixels + (Repeat != 0U ? 0U : Row * Sprite->Width), LineBytes);
    }
  }
  FreePool (Scratch);
  FreePool (Pixels);
  return Status;
}

STATIC
EFI_STATUS
AddBackground (
  IN OUT T70_CHARGER_ARTWORK *Art,
  IN UINTN                   Index
  )
{
  CONST STOCK_CHARGER_PACKAGE *Pack = Art->Pack;
  return AddSprite (Art, Index, Pack->Sprites[Index].X, Pack->Sprites[Index].Y, 0);
}

STATIC
EFI_STATUS
AddPercentage (
  IN OUT T70_CHARGER_ARTWORK *Art,
  IN UINT8                   Level,
  IN BOOLEAN                 FastCharge
  )
{
  CONST STOCK_CHARGER_PACKAGE *Pack = Art->Pack;
  UINTN First = FastCharge ? STOCK_FAST_NUMBER : STOCK_NORMAL_NUMBER;
  UINTN DigitWidth = Pack->Sprites[First].Width;
  UINTN PercentWidth = Pack->Sprites[First + 10U].Width;
  UINTN Digits = Level >= 10U ? 2U : 1U;
  UINTN X = (STOCK_WIDTH - Digits * DigitWidth - PercentWidth) / 2U;
  UINTN Y = FastCharge ? 176U : 135U;
  EFI_STATUS Status;

  if (Digits == 2U) {
    Status = AddSprite (Art, First + Level / 10U, X, Y, 0);
    if (EFI_ERROR (Status)) return Status;
    X += DigitWidth;
  }
  Status = AddSprite (Art, First + Level % 10U, X, Y, 0);
  if (EFI_ERROR (Status)) return Status;
  return AddSprite (Art, First + 10U, X + DigitWidth, Y, 0);
}

STATIC
EFI_STATUS
ComposeArtwork (
  IN OUT T70_CHARGER_ARTWORK *Art,
  IN UINT8                   Frame,
  IN UINT8                   Level,
  IN BOOLEAN                 Charging,
  IN BOOLEAN                 FastCharge
  )
{
  UINTN Step;
  EFI_STATUS Status;

  if (Level > 100U) return AddBackground (Art, 2U);
  if (Level == 100U) return AddBackground (Art, FastCharge ? STOCK_FAST_FULL : STOCK_NORMAL_FULL);

  Step = MIN (Frame, T70_CHARGER_FRAMES - 1U);
  if (FastCharge) {
    Status = AddBackground (Art, STOCK_FAST_FRAME + Step);
  } else if (Level < 10U) {
    Status = AddBackground (Art, STOCK_NORMAL_LOW_FRAME + (Charging ? Step : 0U));
  } else {
    // Keep the original wave and fill row inside the stock battery's
    // glass interior. The wave is the top 52 pixels of the fill.
    CONST UINTN FillX = 968U;
    CONST UINTN FillBottom = 1147U;
    CONST UINTN WaveHeight = 52U;
    UINTN FillHeight = (FillBottom - 516U) * Level / 100U;
    UINTN Wave = STOCK_NORMAL_WAVE + (Charging ? Step : 0U);
    Status = AddBackground (Art, STOCK_NORMAL_BASE);
    if (!EFI_ERROR (Status)) {
      Status = AddSprite (
                 Art, STOCK_NORMAL_LINE, FillX, FillBottom - FillHeight + WaveHeight,
                 FillHeight - WaveHeight);
    }
    if (!EFI_ERROR (Status)) Status = AddSprite (Art, Wave, FillX, FillBottom - FillHeight, 0);
  }
  if (EFI_ERROR (Status)) return Status;
  return AddPercentage (Art, Level, FastCharge);
}

STATIC
EFI_STATUS
PresentArtwork (
  IN OUT T70_CHARGER_ARTWORK           *Art,
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL     *Gop
  )
{
  UINTN ScreenWidth = Gop->Mode->Info->HorizontalResolution;
  UINTN ScreenHeight = Gop->Mode->Info->VerticalResolution;
  UINTN Width = MIN (ScreenWidth, STOCK_WIDTH);
  UINTN Height = MIN (ScreenHeight, STOCK_HEIGHT);
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixels = Art->Canvas;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Black = {0};
  EFI_STATUS Status;
  UINTN X, Y, Bytes;

  if (Width < 64U || Height < 64U) return EFI_UNSUPPORTED;
  if (Width * STOCK_HEIGHT > Height * STOCK_WIDTH) {
    Width = Height * STOCK_WIDTH / STOCK_HEIGHT;
  } else {
    Height = Width * STOCK_HEIGHT / STOCK_WIDTH;
  }
  if (Width != STOCK_WIDTH || Height != STOCK_HEIGHT) {
    Bytes = Width * Height * sizeof (*Pixels);
    if (Art->ScaledBytes < Bytes) {
      Pixels = AllocatePool (Bytes);
      if (Pixels == NULL) return EFI_OUT_OF_RESOURCES;
      if (Art->Scaled != NULL) FreePool (Art->Scaled);
      Art->Scaled = Pixels;
      Art->ScaledBytes = Bytes;
    }
    Pixels = Art->Scaled;
    for (Y = 0; Y < Height; ++Y) {
      UINTN Row = Y * STOCK_HEIGHT / Height * STOCK_WIDTH;
      for (X = 0; X < Width; ++X) {
        Pixels[Y * Width + X] = Art->Canvas[Row + X * STOCK_WIDTH / Width];
      }
    }
  }
  if (Width != ScreenWidth || Height != ScreenHeight) {
    Status = Gop->Blt (Gop, &Black, EfiBltVideoFill, 0, 0, 0, 0, ScreenWidth, ScreenHeight, 0);
    if (EFI_ERROR (Status)) return Status;
  }
  return Gop->Blt (
                Gop, Pixels, EfiBltBufferToVideo, 0, 0,
                (ScreenWidth - Width) / 2U, (ScreenHeight - Height) / 2U, Width, Height, 0);
}

EFI_STATUS
T70DrawStockCharger (
  IN OUT T70_CHARGER_ARTWORK           *Art,
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop,
  IN UINT8                            Frame,
  IN UINT8                            Level,
  IN BOOLEAN                          Charging,
  IN BOOLEAN                          FastCharge
  )
{
  EFI_STATUS Status;
  if (Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) return EFI_NOT_READY;
  Status = LoadArtwork (Art);
  if (EFI_ERROR (Status)) return Status;
  Status = ComposeArtwork (Art, Frame, Level, Charging, FastCharge);
  if (EFI_ERROR (Status)) return Status;
  return PresentArtwork (Art, Gop);
}
