/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_CCCI_RUNTIME_HANDOFF_H
#define MTK_CCCI_RUNTIME_HANDOFF_H

#include "MtkCcciMemoryHandoff.h"

/* Separate from the original Boot Status record so existing consumers of
 * the 64-byte v1/v2 handoff keep working. The firmware reserves all ranges
 * before it commits this signature. */
#define MTK_CCCI_RUNTIME_ADDRESS UINT64_C(0x43f7f300)
#define MTK_CCCI_RUNTIME_BYTES 64U
#define MTK_CCCI_RUNTIME_SIGNATURE UINT64_C(0x314354524d443754)
#define MTK_CCCI_RUNTIME_VERSION 1U

typedef struct {
  uint64_t Signature;
  uint32_t Version, Bytes;
  uint64_t TagsBase;
  uint32_t TagsBytes;
  uint16_t TagVersion, TagCount;
  uint64_t SharedBase;
  uint32_t SharedBytes, CachedBytes;
  uint64_t CachedBase;
  uint64_t ModemBase;
} MTK_CCCI_RUNTIME_HANDOFF;

static inline int MtkCcciRuntimeRangeValid(uint64_t Address, uint32_t Bytes)
{
  return Address && Bytes && Address < MTK_CCCI_MEMORY_DMA_LIMIT &&
         Bytes <= MTK_CCCI_MEMORY_DMA_LIMIT - Address;
}

static inline int MtkCcciRangesOverlap(uint64_t A, uint64_t ABytes,
                                       uint64_t B, uint64_t BBytes)
{
  return ABytes && BBytes && A < B + BBytes && B < A + ABytes;
}

static inline int MtkCcciRuntimeHandoffIsValid(const MTK_CCCI_RUNTIME_HANDOFF *H,
                                               const MTK_CCCI_MEMORY_HANDOFF *M)
{
  if (!H || !MtkCcciMemoryHandoffIsValid(M) ||
      H->Signature != MTK_CCCI_RUNTIME_SIGNATURE ||
      H->Version != MTK_CCCI_RUNTIME_VERSION || H->Bytes != MTK_CCCI_RUNTIME_BYTES ||
      H->ModemBase != M->ModemBase || H->TagVersion < 1U || H->TagVersion > 3U ||
      H->TagsBytes > 0x10000U || !H->TagCount ||
      H->TagCount > H->TagsBytes / (H->TagVersion == 1U ? 28U : 76U) ||
      !MtkCcciRuntimeRangeValid(H->TagsBase, 0x10000U) ||
      !MtkCcciRuntimeRangeValid(H->SharedBase, H->SharedBytes) ||
      (H->CachedBytes ? !MtkCcciRuntimeRangeValid(H->CachedBase, H->CachedBytes) :
                        H->CachedBase != 0U))
    return 0;
  return !MtkCcciRangesOverlap(M->ModemBase, M->ModemBytes, H->TagsBase, 0x10000U) &&
         !MtkCcciRangesOverlap(M->ModemBase, M->ModemBytes, H->SharedBase, H->SharedBytes) &&
         !MtkCcciRangesOverlap(M->ModemBase, M->ModemBytes, H->CachedBase, H->CachedBytes) &&
         !MtkCcciRangesOverlap(H->TagsBase, 0x10000U, H->SharedBase, H->SharedBytes) &&
         !MtkCcciRangesOverlap(H->TagsBase, 0x10000U, H->CachedBase, H->CachedBytes) &&
         !MtkCcciRangesOverlap(H->SharedBase, H->SharedBytes, H->CachedBase, H->CachedBytes);
}
#endif
