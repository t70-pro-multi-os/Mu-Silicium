/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Fixed arena for the crypto library. Blocks are addressed by offset inside
 * the arena and the arena itself is found PC-relative, so the allocator has
 * no absolute pointers that would go stale when the OS remaps firmware.
 * Callers keep the rule that nothing is live between commands; EmuTpmHeapReset
 * enforces it after every command.
 */
#include "EmuTpmHeap.h"

#define HEAP_ALIGN   16U
#define HEAP_USED    0x80000000U
#define HEAP_SIZE_OF(h)  ((h) & ~HEAP_USED)

typedef struct {
  uint32_t Word;      /* block size including this header | HEAP_USED */
  uint32_t Request;   /* bytes the caller asked for */
  uint32_t Pad[2];
} HEAP_HEADER;

typedef char HeapHeaderCheck[sizeof(HEAP_HEADER) == HEAP_ALIGN ? 1 : -1];

static _Alignas(16) uint8_t mArena[EMU_TPM_HEAP_SIZE];
static uint32_t mLive;
static uint32_t mPeak;
static uint32_t mInUse;
static uint32_t mLeakedResets;

static HEAP_HEADER *At(uint32_t Offset)
{
  return (HEAP_HEADER *)(void *)&mArena[Offset];
}

void EmuTpmHeapReset(void)
{
  if (mLive != 0) {
    mLeakedResets++;
  }
  At(0)->Word = EMU_TPM_HEAP_SIZE;
  At(0)->Request = 0;
  mLive = 0;
  mInUse = 0;
}

uint32_t EmuTpmHeapLive(void)
{
  return mLive;
}

uint32_t EmuTpmHeapPeak(void)
{
  return mPeak;
}

uint32_t EmuTpmHeapLeakedResets(void)
{
  return mLeakedResets;
}

static int Owned(const void *Pointer, uint32_t *Offset)
{
  uintptr_t Base = (uintptr_t)&mArena[0];
  uintptr_t Value = (uintptr_t)Pointer;
  if (Value < Base + sizeof(HEAP_HEADER) || Value >= Base + EMU_TPM_HEAP_SIZE ||
      ((Value - Base) % HEAP_ALIGN) != 0) {
    return 0;
  }
  *Offset = (uint32_t)(Value - Base) - (uint32_t)sizeof(HEAP_HEADER);
  return (At(*Offset)->Word & HEAP_USED) != 0;
}

void *EmuTpmHeapAlloc(size_t Size)
{
  uint32_t Offset = 0;
  uint32_t Need;
  if (Size == 0 || Size > EMU_TPM_HEAP_SIZE / 2U) {
    return NULL;
  }
  if (mLive == 0 && At(0)->Word != EMU_TPM_HEAP_SIZE) {
    EmuTpmHeapReset();
  }
  Need = ((uint32_t)Size + (uint32_t)sizeof(HEAP_HEADER) + HEAP_ALIGN - 1U) & ~(HEAP_ALIGN - 1U);
  while (Offset < EMU_TPM_HEAP_SIZE) {
    HEAP_HEADER *Block = At(Offset);
    uint32_t BlockSize = HEAP_SIZE_OF(Block->Word);
    if ((Block->Word & HEAP_USED) == 0) {
      /* Merge every free block that follows before deciding. */
      while (Offset + BlockSize < EMU_TPM_HEAP_SIZE &&
             (At(Offset + BlockSize)->Word & HEAP_USED) == 0) {
        BlockSize += HEAP_SIZE_OF(At(Offset + BlockSize)->Word);
      }
      Block->Word = BlockSize;
      if (BlockSize >= Need) {
        if (BlockSize - Need >= 2U * sizeof(HEAP_HEADER)) {
          At(Offset + Need)->Word = BlockSize - Need;
          At(Offset + Need)->Request = 0;
          BlockSize = Need;
        }
        Block->Word = BlockSize | HEAP_USED;
        Block->Request = (uint32_t)Size;
        mLive++;
        mInUse += BlockSize;
        if (mInUse > mPeak) {
          mPeak = mInUse;
        }
        return Block + 1;
      }
    }
    if (BlockSize == 0) {
      break;  /* corrupted arena: refuse rather than loop */
    }
    Offset += BlockSize;
  }
  return NULL;
}

void EmuTpmHeapFree(void *Pointer)
{
  uint32_t Offset;
  if (Pointer == NULL || !Owned(Pointer, &Offset)) {
    return;
  }
  mInUse -= HEAP_SIZE_OF(At(Offset)->Word);
  At(Offset)->Word &= ~HEAP_USED;
  mLive--;
}

void *EmuTpmHeapRealloc(void *Pointer, size_t Size)
{
  uint32_t Offset;
  uint32_t Keep;
  uint8_t *Fresh;
  uint32_t Index;
  if (Pointer == NULL) {
    return EmuTpmHeapAlloc(Size);
  }
  if (Size == 0) {
    EmuTpmHeapFree(Pointer);
    return NULL;
  }
  if (!Owned(Pointer, &Offset)) {
    return NULL;
  }
  Fresh = EmuTpmHeapAlloc(Size);
  if (Fresh == NULL) {
    return NULL;
  }
  Keep = At(Offset)->Request < Size ? At(Offset)->Request : (uint32_t)Size;
  for (Index = 0; Index < Keep; Index++) {
    Fresh[Index] = ((const uint8_t *)Pointer)[Index];
  }
  EmuTpmHeapFree(Pointer);
  return Fresh;
}
