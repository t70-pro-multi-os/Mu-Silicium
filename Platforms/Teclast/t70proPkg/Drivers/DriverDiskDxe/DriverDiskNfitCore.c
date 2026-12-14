// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure portable NFIT + 4K-native MBR/FAT16/VFAT-LFN builder core for
// DriverDiskDxe. Produces the exact 224-byte NFIT table and 111-byte
// ACPI0012 SSDT consumed by Windows 11 inbox scmbus.sys + pmem.sys, and packs
// \$WinPEDriver$ into a 2 MiB-aligned 4096-byte-sector FAT16 RAM disk.

#include "DriverDiskNfitCore.h"

#ifdef DRIVER_DISK_NFIT_CORE_HOST
#include <string.h>
#define DRIVER_DISK_ZERO_MEM(Ptr, Len)       memset ((Ptr), 0, (Len))
#define DRIVER_DISK_COPY_MEM(Dst, Src, Len)  memcpy ((Dst), (Src), (Len))
#define DRIVER_DISK_CMP_MEM(A, B, Len)       memcmp ((A), (B), (Len))
#else
#include <Library/BaseMemoryLib.h>
#define DRIVER_DISK_ZERO_MEM(Ptr, Len)       ZeroMem ((Ptr), (Len))
#define DRIVER_DISK_COPY_MEM(Dst, Src, Len)  CopyMem ((Dst), (Src), (Len))
#define DRIVER_DISK_CMP_MEM(A, B, Len)       CompareMem ((A), (B), (Len))
#endif

// Byte-Addressable Persistent Memory Region GUID:
// 66F0D379-B4F3-4074-AC43-0D3318B78CDB (required by scmbus.sys for GenPmDisk).
STATIC CONST UINT8 mPmemRegionGuid[16] = {
  0x79, 0xD3, 0xF0, 0x66, 0xF3, 0xB4, 0x74, 0x40,
  0xAC, 0x43, 0x0D, 0x33, 0x18, 0xB7, 0x8C, 0xDB
};

// Compiled by iasl from:
//   DefinitionBlock ("", "SSDT", 2, "T70PRO", "T70NFIT ", 1) {
//     External (\_SB, DeviceObj)
//     Scope (\_SB) {
//       Device (NVDR) {
//         Name (_HID, "ACPI0012")
//         Method (_STA, 0, NotSerialized) { Return (0x0F) }
//         Device (NVD0) {
//           Name (_ADR, 0x0000FFFE)
//           Method (_STA, 0, NotSerialized) { Return (0x0F) }
//         }
//       }
//     }
//   }
CONST UINT8 gDriverDiskNfitSsdtAml[DRIVER_DISK_NFIT_SSDT_SIZE] = {
  0x53, 0x53, 0x44, 0x54, 0x6F, 0x00, 0x00, 0x00, 0x02, 0x7B, 0x54, 0x37,
  0x30, 0x50, 0x52, 0x4F, 0x54, 0x37, 0x30, 0x4E, 0x46, 0x49, 0x54, 0x20,
  0x01, 0x00, 0x00, 0x00, 0x49, 0x4E, 0x54, 0x4C, 0x12, 0x12, 0x25, 0x20,
  0xA0, 0x0A, 0x00, 0x15, 0x5C, 0x5F, 0x53, 0x42, 0x5F, 0x06, 0x00, 0x10,
  0x3F, 0x5C, 0x5F, 0x53, 0x42, 0x5F, 0x5B, 0x82, 0x37, 0x4E, 0x56, 0x44,
  0x52, 0x08, 0x5F, 0x48, 0x49, 0x44, 0x0D, 0x41, 0x43, 0x50, 0x49, 0x30,
  0x30, 0x31, 0x32, 0x00, 0x14, 0x09, 0x5F, 0x53, 0x54, 0x41, 0x00, 0xA4,
  0x0A, 0x0F, 0x5B, 0x82, 0x17, 0x4E, 0x56, 0x44, 0x30, 0x08, 0x5F, 0x41,
  0x44, 0x52, 0x0B, 0xFE, 0xFF, 0x14, 0x09, 0x5F, 0x53, 0x54, 0x41, 0x00,
  0xA4, 0x0A, 0x0F
};

STATIC VOID
PutLe16 (
  OUT UINT8  *Dst,
  IN  UINT16 Val
  )
{
  Dst[0] = (UINT8)(Val & 0xFFU);
  Dst[1] = (UINT8)((Val >> 8) & 0xFFU);
}

STATIC VOID
PutLe32 (
  OUT UINT8  *Dst,
  IN  UINT32 Val
  )
{
  Dst[0] = (UINT8)(Val & 0xFFU);
  Dst[1] = (UINT8)((Val >> 8) & 0xFFU);
  Dst[2] = (UINT8)((Val >> 16) & 0xFFU);
  Dst[3] = (UINT8)((Val >> 24) & 0xFFU);
}

STATIC UINT16
GetLe16 (
  IN CONST UINT8 *Src
  )
{
  return (UINT16)((UINT16)Src[0] | ((UINT16)Src[1] << 8));
}

UINT8
DriverDiskAcpiChecksum (
  IN CONST UINT8 *Data,
  IN UINTN       Length
  )
{
  UINT8 Sum;
  UINTN Index;

  Sum = 0;
  for (Index = 0; Index < Length; Index++) {
    Sum = (UINT8)(Sum + Data[Index]);
  }
  return (UINT8)(0U - Sum);
}

BOOLEAN
DriverDiskBuildNfitTable (
  IN  UINT64         SpaBase,
  IN  UINT64         SpaSize,
  OUT DRIVER_DISK_NFIT_TABLE *OutNfit
  )
{
  if ((OutNfit == NULL) || (SpaBase == 0ULL) || (SpaSize < DRIVER_DISK_NFIT_ALIGN_BYTES)) {
    return FALSE;
  }
  if (((SpaBase & (DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL)) != 0ULL) ||
      ((SpaSize & (DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL)) != 0ULL)) {
    return FALSE;
  }
  if ((SpaBase + SpaSize) < SpaBase) {
    return FALSE;
  }

  DRIVER_DISK_ZERO_MEM (OutNfit, sizeof (*OutNfit));
  OutNfit->Signature       = 0x5449464EU; /* "NFIT" */
  OutNfit->Length          = sizeof (*OutNfit);
  OutNfit->Revision        = 1;
  DRIVER_DISK_COPY_MEM (OutNfit->OemId, "T70PRO", 6);
  DRIVER_DISK_COPY_MEM (OutNfit->OemTableId, "T70NFIT ", 8);
  OutNfit->OemRevision     = 1;
  OutNfit->CreatorId       = 0x50303754U; /* "T70P" */
  OutNfit->CreatorRevision = 1;

  OutNfit->SpaType       = 0;
  OutNfit->SpaLength     = 0x38;
  OutNfit->SpaIndex      = 1;
  OutNfit->SpaFlags      = 0;
  DRIVER_DISK_COPY_MEM (OutNfit->SpaRangeTypeGuid, mPmemRegionGuid, 16);
  OutNfit->SpaBase       = SpaBase;
  OutNfit->SpaSize       = SpaSize;
  OutNfit->SpaMemoryAttr = 0x8008ULL; /* EFI_MEMORY_WB | EFI_MEMORY_NV */

  OutNfit->MapType            = 1;
  OutNfit->MapLength          = 0x30;
  OutNfit->MapNfitHandle      = DRIVER_DISK_NFIT_HANDLE_NVD0;
  OutNfit->MapSpaIndex        = 1;
  OutNfit->MapCtrlIndex       = 1;
  OutNfit->MapRegionSize      = SpaSize;
  OutNfit->MapInterleaveWays  = 1;
  OutNfit->MapStateFlags      = 0x0020; /* No platform SMART/health notifications */

  OutNfit->CtrlType            = 4;
  OutNfit->CtrlLength          = 0x50;
  OutNfit->CtrlIndex           = 1;
  OutNfit->CtrlVendorId        = 0xD504;
  OutNfit->CtrlDeviceId        = 0x9852;
  OutNfit->CtrlSubsysVendorId  = 0xD504;
  OutNfit->CtrlSubsysDeviceId  = 0x9852;
  OutNfit->CtrlSubsysRevId     = 1;
  OutNfit->CtrlValidFields     = 1;
  OutNfit->CtrlMfgLocation     = 1;
  OutNfit->CtrlMfgDate         = 0x4217;
  OutNfit->CtrlSerialNumber    = DRIVER_DISK_NFIT_HANDLE_NVD0;
  OutNfit->CtrlFormatCode      = 0x1900; /* SCMNVD\CC_1900 synthetic label-less */
  OutNfit->CtrlNumBlockCtrlWin = 0;

  OutNfit->Checksum = DriverDiskAcpiChecksum ((CONST UINT8 *)OutNfit, sizeof (*OutNfit));
  return TRUE;
}

STATIC UINTN
Fat1Offset (
  IN CONST DRIVER_DISK_FAT16_IMAGE *Img
  )
{
  (VOID)Img;
  return (UINTN)(DRIVER_DISK_FAT16_PART_START_LBA + DRIVER_DISK_FAT16_RESERVED_SECS) * DRIVER_DISK_FAT16_SECTOR_SIZE;
}

STATIC UINTN
RootDirOffset (
  IN CONST DRIVER_DISK_FAT16_IMAGE *Img
  )
{
  return (UINTN)(DRIVER_DISK_FAT16_PART_START_LBA + DRIVER_DISK_FAT16_RESERVED_SECS +
                 DRIVER_DISK_FAT16_NUM_FATS * Img->FatSecs) * DRIVER_DISK_FAT16_SECTOR_SIZE;
}

STATIC UINTN
ClusterOffset (
  IN CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN UINT16                Cluster
  )
{
  return (UINTN)(DRIVER_DISK_FAT16_PART_START_LBA + Img->DataStartRel +
                 ((UINT32)Cluster - 2U)) * DRIVER_DISK_FAT16_SECTOR_SIZE;
}

STATIC UINT16
FatGet (
  IN CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN UINT32                Cluster
  )
{
  return GetLe16 (Img->Buffer + Fat1Offset (Img) + ((UINTN)Cluster * 2U));
}

STATIC VOID
FatSet (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT32          Cluster,
  IN     UINT16          Value
  )
{
  PutLe16 (Img->Buffer + Fat1Offset (Img) + ((UINTN)Cluster * 2U), Value);
}

STATIC VOID
WriteDirEntry (
  OUT UINT8       *Dst,
  IN  CONST UINT8 Short11[11],
  IN  UINT8       Attr,
  IN  UINT16      FirstCluster,
  IN  UINT32      FileSize
  )
{
  // Fixed valid FAT timestamp: 2026-12-10 12:00:00
  CONST UINT16 FatDate = (UINT16)(((2026U - 1980U) << 9) | (12U << 5) | 10U);
  CONST UINT16 FatTime = (UINT16)(12U << 11);

  DRIVER_DISK_ZERO_MEM (Dst, 32);
  DRIVER_DISK_COPY_MEM (Dst, Short11, 11);
  Dst[11] = Attr;
  PutLe16 (Dst + 14, FatTime);
  PutLe16 (Dst + 16, FatDate);
  PutLe16 (Dst + 18, FatDate);
  PutLe16 (Dst + 22, FatTime);
  PutLe16 (Dst + 24, FatDate);
  PutLe16 (Dst + 26, FirstCluster);
  PutLe32 (Dst + 28, FileSize);
}

STATIC BOOLEAN
IsAllowedShortChar (
  IN UINT16 Ch
  )
{
  if ((Ch >= 'A') && (Ch <= 'Z')) return TRUE;
  if ((Ch >= '0') && (Ch <= '9')) return TRUE;
  switch (Ch) {
    case '$': case '%': case '\'': case '-': case '_': case '@':
    case '~': case '`': case '!':  case '(': case ')': case '{':
    case '}': case '^': case '#':  case '&':
      return TRUE;
    default:
      return FALSE;
  }
}

STATIC UINT16
ToAsciiUpper (
  IN UINT16 Ch
  )
{
  if ((Ch >= 'a') && (Ch <= 'z')) {
    return (UINT16)(Ch - ('a' - 'A'));
  }
  return Ch;
}

STATIC UINT8
LfnChecksum (
  IN CONST UINT8 Short11[11]
  )
{
  UINT8 Sum;
  UINTN Index;

  Sum = 0;
  for (Index = 0; Index < 11; Index++) {
    Sum = (UINT8)((((Sum & 1U) != 0U) ? 0x80U : 0U) + (Sum >> 1) + Short11[Index]);
  }
  return Sum;
}

STATIC BOOLEAN
ShortNameExistsInDir (
  IN CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN UINT16                ParentCluster,
  IN CONST UINT8           Short11[11]
  )
{
  UINT32 Index;
  UINT16 Cur;
  UINT32 Steps;

  if (ParentCluster == 0) {
    CONST UINT8 *Root = Img->Buffer + RootDirOffset (Img);
    for (Index = 0; Index < Img->RootEntryUsed; Index++) {
      CONST UINT8 *Ent = Root + ((UINTN)Index * 32U);
      if (Ent[0] == 0x00U) {
        break;
      }
      if ((Ent[11] != 0x0FU) && ((Ent[11] & 0x08U) == 0U) &&
          (DRIVER_DISK_CMP_MEM (Ent, Short11, 11) == 0)) {
        return TRUE;
      }
    }
    return FALSE;
  }

  Cur   = ParentCluster;
  Steps = 0;
  while ((Cur >= 2U) && (Cur < (Img->DataClusters + 2U)) && (Steps < Img->DataClusters)) {
    CONST UINT8 *ClusterPtr = Img->Buffer + ClusterOffset (Img, Cur);
    for (Index = 0; Index < (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U); Index++) {
      CONST UINT8 *Ent = ClusterPtr + ((UINTN)Index * 32U);
      if (Ent[0] == 0x00U) {
        return FALSE;
      }
      if ((Ent[11] != 0x0FU) && (DRIVER_DISK_CMP_MEM (Ent, Short11, 11) == 0)) {
        return TRUE;
      }
    }
    Cur = FatGet (Img, Cur);
    if (Cur >= 0xFFF8U) {
      break;
    }
    Steps++;
  }
  return FALSE;
}

STATIC BOOLEAN
ValidateAndMeasureName (
  IN  CONST CHAR16 *Name,
  OUT UINTN        *OutLen
  )
{
  UINTN Len;
  UINTN Index;

  if ((Name == NULL) || (Name[0] == 0)) {
    return FALSE;
  }
  Len = 0;
  while (Name[Len] != 0) {
    UINT16 Ch = Name[Len];
    if ((Ch < 0x20U) || (Ch == '/') || (Ch == '\\') || (Ch == ':') ||
        (Ch == '*') || (Ch == '?') || (Ch == '"') || (Ch == '<') ||
        (Ch == '>') || (Ch == '|')) {
      return FALSE;
    }
    Len++;
    if (Len > 255U) {
      return FALSE;
    }
  }
  if ((Len == 1U && Name[0] == '.') || (Len == 2U && Name[0] == '.' && Name[1] == '.')) {
    return FALSE;
  }
  // Trailing spaces or dots are invalid in FAT filenames.
  Index = Len - 1U;
  if ((Name[Index] == ' ') || (Name[Index] == '.')) {
    return FALSE;
  }
  *OutLen = Len;
  return TRUE;
}

STATIC BOOLEAN
GenerateShortName (
  IN  CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN  UINT16                ParentCluster,
  IN  CONST CHAR16          *Name,
  IN  UINTN                 NameLen,
  OUT UINT8                 Short11[11],
  OUT BOOLEAN               *NeedLfn
  )
{
  UINTN   Start;
  UINTN   LastDot;
  BOOLEAN HasDot;
  UINT8   BaseClean[8];
  UINT8   ExtClean[3];
  UINTN   BaseLen;
  UINTN   ExtLen;
  BOOLEAN ExactUpper83;
  UINTN   Index;
  UINT32  Num;

  Start = 0;
  while ((Start < NameLen) && (Name[Start] == '.')) {
    Start++;
  }

  HasDot  = FALSE;
  LastDot = NameLen;
  for (Index = NameLen; Index > Start; Index--) {
    if (Name[Index - 1U] == '.') {
      LastDot = Index - 1U;
      HasDot  = TRUE;
      break;
    }
  }

  BaseLen      = 0;
  ExtLen       = 0;
  ExactUpper83 = (Start == 0);

  for (Index = Start; Index < LastDot; Index++) {
    UINT16 Raw = Name[Index];
    UINT16 Up  = ToAsciiUpper (Raw);
    if ((Raw != Up) || !IsAllowedShortChar (Up) || (BaseLen >= 8U)) {
      ExactUpper83 = FALSE;
    }
    if (IsAllowedShortChar (Up) && (BaseLen < 8U)) {
      BaseClean[BaseLen++] = (UINT8)Up;
    }
  }

  if (HasDot) {
    for (Index = LastDot + 1U; Index < NameLen; Index++) {
      UINT16 Raw = Name[Index];
      UINT16 Up  = ToAsciiUpper (Raw);
      if ((Raw != Up) || !IsAllowedShortChar (Up) || (ExtLen >= 3U)) {
        ExactUpper83 = FALSE;
      }
      if (IsAllowedShortChar (Up) && (ExtLen < 3U)) {
        ExtClean[ExtLen++] = (UINT8)Up;
      }
    }
    if (ExtLen == 0) {
      ExactUpper83 = FALSE;
    }
  }

  if (BaseLen == 0) {
    DRIVER_DISK_COPY_MEM (BaseClean, "FILE", 4);
    BaseLen      = 4;
    ExactUpper83 = FALSE;
  }

  if (ExactUpper83) {
    DRIVER_DISK_COPY_MEM (Short11, "           ", 11);
    DRIVER_DISK_COPY_MEM (Short11, BaseClean, BaseLen);
    DRIVER_DISK_COPY_MEM (Short11 + 8, ExtClean, ExtLen);
    if (!ShortNameExistsInDir (Img, ParentCluster, Short11)) {
      *NeedLfn = FALSE;
      return TRUE;
    }
  }

  *NeedLfn = TRUE;
  for (Num = 1; Num <= 9999U; Num++) {
    UINT8  Suffix[6];
    UINTN  SufLen;
    UINTN  StemLen;
    UINT32 Tmp;
    UINT8  Digits[5];
    UINTN  DigLen;

    Tmp    = Num;
    DigLen = 0;
    while (Tmp > 0U) {
      Digits[DigLen++] = (UINT8)('0' + (Tmp % 10U));
      Tmp /= 10U;
    }
    Suffix[0] = '~';
    for (Index = 0; Index < DigLen; Index++) {
      Suffix[1U + Index] = Digits[DigLen - 1U - Index];
    }
    SufLen  = 1U + DigLen;
    StemLen = (BaseLen > (8U - SufLen)) ? (8U - SufLen) : BaseLen;

    DRIVER_DISK_COPY_MEM (Short11, "           ", 11);
    DRIVER_DISK_COPY_MEM (Short11, BaseClean, StemLen);
    DRIVER_DISK_COPY_MEM (Short11 + StemLen, Suffix, SufLen);
    DRIVER_DISK_COPY_MEM (Short11 + 8, ExtClean, ExtLen);

    if (!ShortNameExistsInDir (Img, ParentCluster, Short11)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC BOOLEAN
AllocOneCluster (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  OUT    UINT16          *OutCluster
  )
{
  UINT16 Clus;

  if (Img->NextCluster >= (Img->DataClusters + 2U)) {
    return FALSE;
  }
  Clus = (UINT16)Img->NextCluster;
  Img->NextCluster++;
  FatSet (Img, Clus, 0xFFFFU);
  DRIVER_DISK_ZERO_MEM (Img->Buffer + ClusterOffset (Img, Clus), DRIVER_DISK_FAT16_SECTOR_SIZE);
  *OutCluster = Clus;
  return TRUE;
}

STATIC BOOLEAN
AppendDirEntries (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT16          ParentCluster,
  IN     CONST UINT8     *Entries,
  IN     UINT32          NumEntries
  )
{
  UINT32 Index;

  if (ParentCluster == 0) {
    if ((Img->RootEntryUsed + NumEntries) > DRIVER_DISK_FAT16_ROOT_ENTRIES) {
      return FALSE;
    }
    DRIVER_DISK_COPY_MEM (
      Img->Buffer + RootDirOffset (Img) + ((UINTN)Img->RootEntryUsed * 32U),
      Entries,
      (UINTN)NumEntries * 32U
      );
    Img->RootEntryUsed += NumEntries;
    return TRUE;
  }

  // Walk to the last cluster of ParentCluster and find first empty slot.
  UINT16 Cur   = ParentCluster;
  UINT32 Steps = 0;
  UINT32 Slot  = 0;

  while (TRUE) {
    UINT16 Next;
    if ((Cur < 2U) || (Cur >= (Img->DataClusters + 2U)) || (Steps >= Img->DataClusters)) {
      return FALSE;
    }
    Next = FatGet (Img, Cur);
    if (Next >= 0xFFF8U) {
      break;
    }
    Cur = Next;
    Steps++;
  }

  {
    CONST UINT8 *ClusPtr = Img->Buffer + ClusterOffset (Img, Cur);
    while ((Slot < (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U)) && (ClusPtr[Slot * 32U] != 0x00U)) {
      Slot++;
    }
  }

  // Check free cluster headroom BEFORE mutating directory clusters.
  {
    UINT32 FreeInCur = (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U) - Slot;
    UINT32 ExtraClus = 0;
    if (NumEntries > FreeInCur) {
      UINT32 Rem = NumEntries - FreeInCur;
      ExtraClus = (Rem + (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U) - 1U) / (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U);
    }
    if ((Img->NextCluster + ExtraClus) > (Img->DataClusters + 2U)) {
      return FALSE;
    }
  }

  for (Index = 0; Index < NumEntries; Index++) {
    if (Slot >= (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U)) {
      UINT16 NewClus = 0;
      if (!AllocOneCluster (Img, &NewClus)) {
        return FALSE;
      }
      FatSet (Img, Cur, NewClus);
      Cur  = NewClus;
      Slot = 0;
    }
    DRIVER_DISK_COPY_MEM (
      Img->Buffer + ClusterOffset (Img, Cur) + ((UINTN)Slot * 32U),
      Entries + ((UINTN)Index * 32U),
      32U
      );
    Slot++;
  }
  return TRUE;
}

STATIC BOOLEAN
BuildEntryBlock (
  IN  CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN  UINT16                ParentCluster,
  IN  CONST CHAR16          *Name,
  IN  UINT8                 Attr,
  IN  UINT16                FirstCluster,
  IN  UINT32                FileSize,
  OUT UINT8                 *EntryBuf,    // Must hold at least 21 * 32 bytes
  OUT UINT32                *OutNumEntries
  )
{
  UINTN   NameLen;
  UINT8   Short11[11];
  BOOLEAN NeedLfn;
  UINT32  NumLfn;
  UINT32  OutIdx;

  if (!ValidateAndMeasureName (Name, &NameLen)) {
    return FALSE;
  }
  if (!GenerateShortName (Img, ParentCluster, Name, NameLen, Short11, &NeedLfn)) {
    return FALSE;
  }

  OutIdx = 0;
  if (NeedLfn) {
    UINT8  Chk = LfnChecksum (Short11);
    UINT32 Seq;
    NumLfn = (UINT32)((NameLen + 12U) / 13U);
    for (Seq = NumLfn; Seq >= 1U; Seq--) {
      UINT8  *E = EntryBuf + ((UINTN)OutIdx * 32U);
      UINT16 Units[13];
      UINTN  BaseChar = (UINTN)(Seq - 1U) * 13U;
      UINTN  K;

      for (K = 0; K < 13U; K++) {
        UINTN Pos = BaseChar + K;
        if (Pos < NameLen) {
          Units[K] = Name[Pos];
        } else if (Pos == NameLen) {
          Units[K] = 0x0000U;
        } else {
          Units[K] = 0xFFFFU;
        }
      }

      DRIVER_DISK_ZERO_MEM (E, 32U);
      E[0]  = (UINT8)(Seq | ((Seq == NumLfn) ? 0x40U : 0U));
      for (K = 0; K < 5U; K++) PutLe16 (E + 1U + K * 2U, Units[K]);
      E[11] = 0x0FU;
      E[12] = 0x00U;
      E[13] = Chk;
      for (K = 0; K < 6U; K++) PutLe16 (E + 14U + K * 2U, Units[5U + K]);
      PutLe16 (E + 26U, 0U);
      PutLe16 (E + 28U, Units[11]);
      PutLe16 (E + 30U, Units[12]);
      OutIdx++;
    }
  }

  WriteDirEntry (EntryBuf + ((UINTN)OutIdx * 32U), Short11, Attr, FirstCluster, FileSize);
  OutIdx++;
  *OutNumEntries = OutIdx;
  return TRUE;
}

BOOLEAN
DriverDiskFat16Init (
  OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN  UINT8           *Buffer,
  IN  UINTN           BufferSize,
  IN  CONST CHAR8     *VolumeLabel
  )
{
  UINT32 TotalSecs;
  UINT32 PartSecs;
  UINT32 RootDirSecs;
  UINT32 FatSecs;
  UINT32 DataStartRel;
  UINT32 DataClusters;
  UINTN  Index;
  UINT8  *Vbr;

  if ((Img == NULL) || (Buffer == NULL) ||
      (BufferSize < DRIVER_DISK_FAT16_MIN_IMAGE_SIZE) ||
      (BufferSize > DRIVER_DISK_FAT16_MAX_IMAGE_SIZE) ||
      ((BufferSize & (DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL)) != 0ULL)) {
    return FALSE;
  }

  TotalSecs    = (UINT32)(BufferSize / DRIVER_DISK_FAT16_SECTOR_SIZE);
  PartSecs     = TotalSecs - DRIVER_DISK_FAT16_PART_START_LBA;
  RootDirSecs  = (DRIVER_DISK_FAT16_ROOT_ENTRIES * 32U) / DRIVER_DISK_FAT16_SECTOR_SIZE;
  FatSecs      = (PartSecs + 2U + 2047U) / 2048U;
  DataStartRel = DRIVER_DISK_FAT16_RESERVED_SECS + DRIVER_DISK_FAT16_NUM_FATS * FatSecs + RootDirSecs;
  if (PartSecs <= DataStartRel) {
    return FALSE;
  }
  DataClusters = PartSecs - DataStartRel;
  if ((DataClusters < 4085U) || (DataClusters > 65524U)) {
    return FALSE;
  }

  DRIVER_DISK_ZERO_MEM (Img, sizeof (*Img));
  DRIVER_DISK_ZERO_MEM (Buffer, BufferSize);
  Img->Buffer        = Buffer;
  Img->TotalBytes    = BufferSize;
  Img->TotalSecs     = TotalSecs;
  Img->PartSecs      = PartSecs;
  Img->FatSecs       = FatSecs;
  Img->DataStartRel  = DataStartRel;
  Img->DataClusters  = DataClusters;
  Img->RootEntryUsed = 0;
  Img->NextCluster   = 2;

  DRIVER_DISK_COPY_MEM (Img->VolumeLabel, "           ", 11);
  if (VolumeLabel != NULL) {
    for (Index = 0; (Index < 11U) && (VolumeLabel[Index] != '\0'); Index++) {
      Img->VolumeLabel[Index] = (UINT8)ToAsciiUpper ((UINT8)VolumeLabel[Index]);
    }
  } else {
    DRIVER_DISK_COPY_MEM (Img->VolumeLabel, "WOADRV     ", 11);
  }

  // 1. MBR at LBA 0
  PutLe32 (Buffer + 440, 0x54373050U); /* Disk signature "P07T" */
  Buffer[446 + 0] = 0x00;
  Buffer[446 + 1] = 0xFE; Buffer[446 + 2] = 0xFF; Buffer[446 + 3] = 0xFF;
  Buffer[446 + 4] = 0x0E; /* FAT16 LBA */
  Buffer[446 + 5] = 0xFE; Buffer[446 + 6] = 0xFF; Buffer[446 + 7] = 0xFF;
  PutLe32 (Buffer + 446 + 8,  DRIVER_DISK_FAT16_PART_START_LBA);
  PutLe32 (Buffer + 446 + 12, PartSecs);
  PutLe16 (Buffer + 510, 0xAA55U);

  // 2. FAT16 VBR at LBA PART_START_LBA (4096 bytes per sector)
  Vbr = Buffer + ((UINTN)DRIVER_DISK_FAT16_PART_START_LBA * DRIVER_DISK_FAT16_SECTOR_SIZE);
  Vbr[0] = 0xEB; Vbr[1] = 0x3C; Vbr[2] = 0x90;
  DRIVER_DISK_COPY_MEM (Vbr + 3, "MSDOS5.0", 8);
  PutLe16 (Vbr + 11, DRIVER_DISK_FAT16_SECTOR_SIZE);
  Vbr[13] = 1; /* SectorsPerCluster */
  PutLe16 (Vbr + 14, DRIVER_DISK_FAT16_RESERVED_SECS);
  Vbr[16] = DRIVER_DISK_FAT16_NUM_FATS;
  PutLe16 (Vbr + 17, DRIVER_DISK_FAT16_ROOT_ENTRIES);
  PutLe16 (Vbr + 19, (PartSecs < 65536U) ? (UINT16)PartSecs : 0U);
  Vbr[21] = 0xF8; /* Fixed disk media descriptor */
  PutLe16 (Vbr + 22, (UINT16)FatSecs);
  PutLe16 (Vbr + 24, 63U);
  PutLe16 (Vbr + 26, 255U);
  PutLe32 (Vbr + 28, DRIVER_DISK_FAT16_PART_START_LBA);
  PutLe32 (Vbr + 32, (PartSecs < 65536U) ? 0U : PartSecs);
  Vbr[36] = 0x80; /* Drive number */
  Vbr[38] = 0x29; /* Extended boot signature */
  PutLe32 (Vbr + 39, 0x20261210U);
  DRIVER_DISK_COPY_MEM (Vbr + 43, Img->VolumeLabel, 11);
  DRIVER_DISK_COPY_MEM (Vbr + 54, "FAT16   ", 8);
  PutLe16 (Vbr + 510, 0xAA55U);

  // 3. Initial FAT1 entries
  FatSet (Img, 0, 0xFFF8U);
  FatSet (Img, 1, 0xFFFFU);

  // 4. Root volume label entry
  WriteDirEntry (Buffer + RootDirOffset (Img), Img->VolumeLabel, 0x08U, 0, 0);
  Img->RootEntryUsed = 1;
  return TRUE;
}

STATIC BOOLEAN
CanAppendDirEntries (
  IN  CONST DRIVER_DISK_FAT16_IMAGE *Img,
  IN  UINT16                ParentCluster,
  IN  UINT32                NumEntries,
  OUT UINT32                *OutExtraClusters
  )
{
  UINT16 Cur;
  UINT32 Steps;
  UINT32 Slot;
  UINT32 FreeInCur;
  CONST UINT8 *ClusPtr;

  *OutExtraClusters = 0;
  if (ParentCluster == 0) {
    return ((Img->RootEntryUsed + NumEntries) <= DRIVER_DISK_FAT16_ROOT_ENTRIES);
  }

  Cur   = ParentCluster;
  Steps = 0;
  while (TRUE) {
    UINT16 Next;
    if ((Cur < 2U) || (Cur >= (Img->DataClusters + 2U)) || (Steps >= Img->DataClusters)) {
      return FALSE;
    }
    Next = FatGet (Img, Cur);
    if (Next >= 0xFFF8U) {
      break;
    }
    Cur = Next;
    Steps++;
  }

  Slot    = 0;
  ClusPtr = Img->Buffer + ClusterOffset (Img, Cur);
  while ((Slot < (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U)) && (ClusPtr[Slot * 32U] != 0x00U)) {
    Slot++;
  }

  FreeInCur = (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U) - Slot;
  if (NumEntries > FreeInCur) {
    UINT32 Rem = NumEntries - FreeInCur;
    *OutExtraClusters = (Rem + (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U) - 1U) / (DRIVER_DISK_FAT16_SECTOR_SIZE / 32U);
  }
  return TRUE;
}

BOOLEAN
DriverDiskFat16CreateDir (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT16          ParentCluster,
  IN     CONST CHAR16    *Name,
  OUT    UINT16          *OutCluster
  )
{
  UINT8  EntryBuf[21 * 32];
  UINT32 NumEntries;
  UINT32 DirExtra;
  UINT16 NewCluster;
  UINT8  *DirPtr;
  STATIC CONST UINT8 DotName[11]    = { '.',' ',' ',' ',' ',' ',' ',' ',' ',' ',' ' };
  STATIC CONST UINT8 DotDotName[11] = { '.','.',' ',' ',' ',' ',' ',' ',' ',' ',' ' };

  if ((Img == NULL) || (Img->Buffer == NULL) || (OutCluster == NULL)) {
    return FALSE;
  }
  if (Img->NextCluster >= (Img->DataClusters + 2U)) {
    return FALSE;
  }

  NewCluster = (UINT16)Img->NextCluster;
  if (!BuildEntryBlock (Img, ParentCluster, Name, 0x10U, NewCluster, 0, EntryBuf, &NumEntries)) {
    return FALSE;
  }
  if (!CanAppendDirEntries (Img, ParentCluster, NumEntries, &DirExtra)) {
    return FALSE;
  }
  if ((Img->NextCluster + 1U + DirExtra) > (Img->DataClusters + 2U)) {
    return FALSE;
  }

  if (!AllocOneCluster (Img, &NewCluster)) {
    return FALSE;
  }
  if (!AppendDirEntries (Img, ParentCluster, EntryBuf, NumEntries)) {
    return FALSE;
  }

  DirPtr = Img->Buffer + ClusterOffset (Img, NewCluster);
  WriteDirEntry (DirPtr + 0,  DotName,    0x10U, NewCluster,    0);
  WriteDirEntry (DirPtr + 32, DotDotName, 0x10U, ParentCluster, 0);

  *OutCluster = NewCluster;
  return TRUE;
}

BOOLEAN
DriverDiskFat16AddFile (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img,
  IN     UINT16          ParentCluster,
  IN     CONST CHAR16    *Name,
  IN     CONST UINT8     *Data,
  IN     UINT32          Size
  )
{
  UINT8  EntryBuf[21 * 32];
  UINT32 NumEntries;
  UINT32 NeedClusters;
  UINT32 DirExtra;
  UINT16 FirstCluster;
  UINT16 PrevCluster;
  UINT32 Remaining;
  UINT32 Offset;

  if ((Img == NULL) || (Img->Buffer == NULL) || ((Size > 0U) && (Data == NULL))) {
    return FALSE;
  }

  NeedClusters = (Size == 0U) ? 0U : ((Size + DRIVER_DISK_FAT16_SECTOR_SIZE - 1U) / DRIVER_DISK_FAT16_SECTOR_SIZE);
  FirstCluster = (NeedClusters > 0U) ? (UINT16)Img->NextCluster : 0U;
  if (!BuildEntryBlock (Img, ParentCluster, Name, 0x20U, FirstCluster, Size, EntryBuf, &NumEntries)) {
    return FALSE;
  }
  if (!CanAppendDirEntries (Img, ParentCluster, NumEntries, &DirExtra)) {
    return FALSE;
  }
  if ((Img->NextCluster + NeedClusters + DirExtra) > (Img->DataClusters + 2U)) {
    return FALSE;
  }

  PrevCluster = 0;
  Remaining   = Size;
  Offset      = 0;
  while (Remaining > 0U) {
    UINT16 Clus = 0;
    UINT32 Chunk = (Remaining > DRIVER_DISK_FAT16_SECTOR_SIZE) ? DRIVER_DISK_FAT16_SECTOR_SIZE : Remaining;
    if (!AllocOneCluster (Img, &Clus)) {
      return FALSE;
    }
    if (PrevCluster != 0U) {
      FatSet (Img, PrevCluster, Clus);
    } else if (Clus != FirstCluster) {
      return FALSE;
    }
    DRIVER_DISK_COPY_MEM (Img->Buffer + ClusterOffset (Img, Clus), Data + Offset, Chunk);
    PrevCluster = Clus;
    Offset     += Chunk;
    Remaining  -= Chunk;
  }

  if (!AppendDirEntries (Img, ParentCluster, EntryBuf, NumEntries)) {
    return FALSE;
  }
  return TRUE;
}

BOOLEAN
DriverDiskFat16Finalize (
  IN OUT DRIVER_DISK_FAT16_IMAGE *Img
  )
{
  UINTN FatBytes;
  UINTN Fat1Off;
  UINTN Fat2Off;

  if ((Img == NULL) || (Img->Buffer == NULL)) {
    return FALSE;
  }
  FatBytes = (UINTN)Img->FatSecs * DRIVER_DISK_FAT16_SECTOR_SIZE;
  Fat1Off  = Fat1Offset (Img);
  Fat2Off  = Fat1Off + FatBytes;
  DRIVER_DISK_COPY_MEM (Img->Buffer + Fat2Off, Img->Buffer + Fat1Off, FatBytes);
  return TRUE;
}
