/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <EmuTpm/NvImage.h>

/* No C library: this file is also built into the Windows kernel helper. */

static uint32_t ReadLe32(const uint8_t *P)
{
  return (uint32_t)P[0] | ((uint32_t)P[1] << 8) | ((uint32_t)P[2] << 16) | ((uint32_t)P[3] << 24);
}

static void WriteLe32(uint8_t *P, uint32_t V)
{
  P[0] = (uint8_t)V;
  P[1] = (uint8_t)(V >> 8);
  P[2] = (uint8_t)(V >> 16);
  P[3] = (uint8_t)(V >> 24);
}

static uint64_t ReadLe64(const uint8_t *P)
{
  return (uint64_t)ReadLe32(P) | ((uint64_t)ReadLe32(P + 4) << 32);
}

static void WriteLe64(uint8_t *P, uint64_t V)
{
  WriteLe32(P, (uint32_t)V);
  WriteLe32(P + 4, (uint32_t)(V >> 32));
}

#define OFF_MAGIC     0x00U
#define OFF_VERSION   0x04U
#define OFF_HDRSIZE   0x06U
#define OFF_IMGSIZE   0x08U
#define OFF_CRC       0x0CU
#define OFF_SEQUENCE  0x10U
#define OFF_INSTANCE  0x18U
#define OFF_ENGSIZE   0x28U

static uint32_t CrcUpdate(uint32_t Crc, const uint8_t *Data, size_t Size)
{
  size_t Index;
  unsigned Bit;
  for (Index = 0; Index < Size; Index++) {
    Crc ^= Data[Index];
    for (Bit = 0; Bit < 8U; Bit++) {
      Crc = (Crc >> 1) ^ (0xEDB88320U & (0U - (Crc & 1U)));
    }
  }
  return Crc;
}

uint32_t EmuTpmCrc32(const void *Data, size_t Size)
{
  return ~CrcUpdate(0xFFFFFFFFU, (const uint8_t *)Data, Size);
}

static uint32_t ImageCrc(const uint8_t *Image)
{
  static const uint8_t Zero[4] = { 0, 0, 0, 0 };
  uint32_t Crc = 0xFFFFFFFFU;
  Crc = CrcUpdate(Crc, Image, OFF_CRC);
  Crc = CrcUpdate(Crc, Zero, sizeof(Zero));
  Crc = CrcUpdate(Crc, Image + OFF_CRC + 4U, EMU_TPM_NV_IMAGE_SIZE - OFF_CRC - 4U);
  return ~Crc;
}

void EmuTpmNvSeal(uint8_t *Image, uint64_t Sequence)
{
  WriteLe32(Image + OFF_MAGIC, EMU_TPM_NV_MAGIC);
  Image[OFF_VERSION] = (uint8_t)EMU_TPM_NV_VERSION;
  Image[OFF_VERSION + 1] = (uint8_t)(EMU_TPM_NV_VERSION >> 8);
  Image[OFF_HDRSIZE] = (uint8_t)EMU_TPM_NV_HEADER_SIZE;
  Image[OFF_HDRSIZE + 1] = (uint8_t)(EMU_TPM_NV_HEADER_SIZE >> 8);
  WriteLe32(Image + OFF_IMGSIZE, EMU_TPM_NV_IMAGE_SIZE);
  WriteLe64(Image + OFF_SEQUENCE, Sequence);
  WriteLe32(Image + OFF_ENGSIZE, EMU_TPM_NV_ENGINE_SIZE);
  WriteLe32(Image + OFF_CRC, 0);
  WriteLe32(Image + OFF_CRC, ImageCrc(Image));
}

int EmuTpmNvValid(const uint8_t *Image)
{
  if (ReadLe32(Image + OFF_MAGIC) != EMU_TPM_NV_MAGIC ||
      (Image[OFF_VERSION] | (Image[OFF_VERSION + 1] << 8)) != EMU_TPM_NV_VERSION ||
      (Image[OFF_HDRSIZE] | (Image[OFF_HDRSIZE + 1] << 8)) != EMU_TPM_NV_HEADER_SIZE ||
      ReadLe32(Image + OFF_IMGSIZE) != EMU_TPM_NV_IMAGE_SIZE ||
      ReadLe32(Image + OFF_ENGSIZE) != EMU_TPM_NV_ENGINE_SIZE) {
    return 0;
  }
  return ReadLe32(Image + OFF_CRC) == ImageCrc(Image);
}

uint64_t EmuTpmNvSequence(const uint8_t *Image)
{
  return ReadLe64(Image + OFF_SEQUENCE);
}

int EmuTpmNvSameInstance(const uint8_t *Left, const uint8_t *Right)
{
  unsigned Index;
  for (Index = 0; Index < EMU_TPM_NV_INSTANCE_SIZE; Index++) {
    if (Left[OFF_INSTANCE + Index] != Right[OFF_INSTANCE + Index]) {
      return 0;
    }
  }
  return 1;
}

static void CopyBytes(uint8_t *To, const uint8_t *From, uint32_t Size)
{
  uint32_t Index;
  for (Index = 0; Index < Size; Index++) {
    To[Index] = From[Index];
  }
}

int EmuTpmNvSlotsLoad(const EMU_TPM_NV_SLOTS *Slots, uint8_t *Image, uint8_t *Scratch)
{
  int Best = -1;
  uint64_t BestSequence = 0;
  unsigned Slot;
  for (Slot = 0; Slot < 2U; Slot++) {
    uint64_t Sequence;
    if (Slots->Read(Slots->Context, Slot, 0, Scratch, EMU_TPM_NV_IMAGE_SIZE) != 0 ||
        !EmuTpmNvValid(Scratch)) {
      continue;
    }
    Sequence = EmuTpmNvSequence(Scratch);
    if (Best < 0 || Sequence > BestSequence) {
      Best = (int)Slot;
      BestSequence = Sequence;
      CopyBytes(Image, Scratch, EMU_TPM_NV_IMAGE_SIZE);
    }
  }
  return Best;
}

int EmuTpmNvSlotsStore(const EMU_TPM_NV_SLOTS *Slots, const uint8_t *Image, int Newest)
{
  static const uint8_t Cleared[4] = { 0, 0, 0, 0 };
  unsigned Target = Newest == 0 ? 1U : 0U;
  if (Slots->Write(Slots->Context, Target, OFF_MAGIC, Cleared, 4) != 0 ||
      Slots->Flush(Slots->Context, Target) != 0 ||
      Slots->Write(Slots->Context, Target, 4, Image + 4, EMU_TPM_NV_IMAGE_SIZE - 4U) != 0 ||
      Slots->Flush(Slots->Context, Target) != 0 ||
      Slots->Write(Slots->Context, Target, OFF_MAGIC, Image, 4) != 0 ||
      Slots->Flush(Slots->Context, Target) != 0) {
    return -1;
  }
  return (int)Target;
}

int EmuTpmNvChoose(const uint8_t *Disk, const uint8_t *Ram)
{
  int DiskValid = Disk != NULL && EmuTpmNvValid(Disk);
  int RamValid = Ram != NULL && EmuTpmNvValid(Ram);
  if (DiskValid) {
    if (RamValid && EmuTpmNvSameInstance(Disk, Ram) &&
        EmuTpmNvSequence(Ram) > EmuTpmNvSequence(Disk)) {
      return EMU_TPM_NV_USE_RAM;
    }
    return EMU_TPM_NV_USE_DISK;
  }
  return RamValid ? EMU_TPM_NV_USE_RAM : EMU_TPM_NV_USE_NONE;
}

int EmuTpmNvMayReplace(const uint8_t *Current, const uint8_t *Next)
{
  if (Next == NULL || !EmuTpmNvValid(Next)) {
    return 0;
  }
  if (Current == NULL || !EmuTpmNvValid(Current)) {
    return 1;
  }
  return EmuTpmNvSameInstance(Current, Next) && EmuTpmNvSequence(Next) > EmuTpmNvSequence(Current);
}
