// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// UEFI virtual driver disk DXE (ACPI NFIT + ACPI0012 SSDT).
//
// At ReadyToBoot, scans connected EFI filesystems for either:
//   1. \DriverDisk.img     (prebuilt 4K-native MBR+FAT16 image, 2..64 MiB), or
//   2. \$WinPEDriver$      (directory tree containing at least one *.inf file).
//
// When found, allocates a 2 MiB-aligned EfiReservedMemoryType RAM buffer,
// loads or dynamically packs a 4K-native FAT16 image with VFAT LFN support,
// flushes caches, and installs the Microsoft scmbus.sys/pmem.sys canonical
// 224-byte NFIT table plus the 111-byte ACPI0012 SSDT (\_SB.NVDR / NVD0).
//
// Unmodified stock Windows 11 ARM64 boot.wim automatically starts scmbus.sys
// and pmem.sys, mounts the RAM disk as C:\$WinPEDriver$, and stock setup.exe
// (PnPIBS) installs the boot-critical drivers into live WinPE before searching
// for sources\install.wim, while queueing all drivers for the offline OS.
//
// On normal daily boots where neither \DriverDisk.img nor \$WinPEDriver$ exists,
// this driver allocates zero memory and installs zero ACPI tables.

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/SimpleFileSystem.h>

#include "DriverDiskNfitCore.h"

#define DRIVER_DISK_MAX_SCAN_DEPTH   4U
#define DRIVER_DISK_MAX_SCAN_FILES   512U
#define DRIVER_DISK_MAX_PACK_BYTES   (56U * 1024U * 1024U)
#define DRIVER_DISK_READ_CHUNK_BYTES (1024U * 1024U)

STATIC EFI_EVENT mReadyToBootEvent = NULL;
STATIC BOOLEAN   mInstalled        = FALSE;

typedef struct {
  UINT64 TotalClusterBytes;
  UINT32 FileCount;
  UINT32 InfCount;
} DRIVER_DISK_SCAN_STATS;

STATIC BOOLEAN
ShouldSkipEntryName (
  IN CONST CHAR16 *Name
  )
{
  if ((Name == NULL) || (Name[0] == L'\0') || (Name[0] == L'.')) {
    return TRUE;
  }
  if (StrCmp (Name, L"System Volume Information") == 0) {
    return TRUE;
  }
  return FALSE;
}

STATIC BOOLEAN
HasInfExtension (
  IN CONST CHAR16 *Name
  )
{
  UINTN Len;

  if (Name == NULL) {
    return FALSE;
  }
  Len = StrLen (Name);
  if (Len < 4U) {
    return FALSE;
  }
  return (Name[Len - 4U] == L'.') &&
         ((Name[Len - 3U] == L'i') || (Name[Len - 3U] == L'I')) &&
         ((Name[Len - 2U] == L'n') || (Name[Len - 2U] == L'N')) &&
         ((Name[Len - 1U] == L'f') || (Name[Len - 1U] == L'F'));
}

STATIC EFI_STATUS
AllocAlignedReservedMemory (
  IN  UINT64               AlignedSize,
  OUT EFI_PHYSICAL_ADDRESS *OutBase
  )
{
  EFI_STATUS           Status;
  UINTN                TotalPages;
  EFI_PHYSICAL_ADDRESS RawBase;
  EFI_PHYSICAL_ADDRESS AlignedBase;
  EFI_PHYSICAL_ADDRESS RawEnd;
  EFI_PHYSICAL_ADDRESS AlignedEnd;

  if ((OutBase == NULL) || (AlignedSize == 0ULL) ||
      ((AlignedSize & (DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL)) != 0ULL)) {
    return EFI_INVALID_PARAMETER;
  }

  TotalPages = EFI_SIZE_TO_PAGES (AlignedSize + DRIVER_DISK_NFIT_ALIGN_BYTES);
  RawBase    = 0;
  Status     = gBS->AllocatePages (
                      AllocateAnyPages,
                      EfiReservedMemoryType,
                      TotalPages,
                      &RawBase
                      );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AlignedBase = (RawBase + DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL) & ~(DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL);
  RawEnd      = RawBase + ((UINT64)TotalPages * EFI_PAGE_SIZE);
  AlignedEnd  = AlignedBase + AlignedSize;

  if (AlignedBase > RawBase) {
    (VOID)gBS->FreePages (RawBase, EFI_SIZE_TO_PAGES (AlignedBase - RawBase));
  }
  if (RawEnd > AlignedEnd) {
    (VOID)gBS->FreePages (AlignedEnd, EFI_SIZE_TO_PAGES (RawEnd - AlignedEnd));
  }

  *OutBase = AlignedBase;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
GetFileInfoAlloc (
  IN  EFI_FILE_PROTOCOL *File,
  OUT EFI_FILE_INFO     **OutInfo
  )
{
  EFI_STATUS    Status;
  UINTN         BufSize;
  EFI_FILE_INFO *Info;

  *OutInfo = NULL;
  BufSize  = sizeof (EFI_FILE_INFO) + 256U;
  Info     = AllocateZeroPool (BufSize);
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &BufSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = AllocateZeroPool (BufSize);
    if (Info == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &BufSize, Info);
  }
  if (EFI_ERROR (Status)) {
    FreePool (Info);
    return Status;
  }

  *OutInfo = Info;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ReadNextDirEntry (
  IN  EFI_FILE_PROTOCOL *Dir,
  OUT EFI_FILE_INFO     **OutInfo
  )
{
  EFI_STATUS    Status;
  UINTN         BufSize;
  EFI_FILE_INFO *Info;

  *OutInfo = NULL;
  BufSize  = sizeof (EFI_FILE_INFO) + 512U;
  Info     = AllocateZeroPool (BufSize);
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = Dir->Read (Dir, &BufSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = AllocateZeroPool (BufSize);
    if (Info == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    Status = Dir->Read (Dir, &BufSize, Info);
  }
  if (EFI_ERROR (Status)) {
    FreePool (Info);
    return Status;
  }
  if (BufSize == 0U) {
    FreePool (Info);
    return EFI_NOT_FOUND;
  }

  *OutInfo = Info;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ReadEntireFile (
  IN  EFI_FILE_PROTOCOL *File,
  IN  UINT64            FileSize,
  OUT UINT8             *Dst
  )
{
  EFI_STATUS Status;
  UINT64     Remaining;
  UINT8      *Cursor;

  Remaining = FileSize;
  Cursor    = Dst;
  while (Remaining > 0ULL) {
    UINTN Chunk = (Remaining > DRIVER_DISK_READ_CHUNK_BYTES) ? DRIVER_DISK_READ_CHUNK_BYTES : (UINTN)Remaining;
    Status = File->Read (File, &Chunk, Cursor);
    if (EFI_ERROR (Status) || (Chunk == 0U)) {
      return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
    }
    Cursor    += Chunk;
    Remaining -= Chunk;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
PublishNfitAndSsdt (
  IN EFI_ACPI_TABLE_PROTOCOL *AcpiTable,
  IN EFI_PHYSICAL_ADDRESS    BaseAddr,
  IN UINT64                  ImageSize
  )
{
  EFI_STATUS     Status;
  DRIVER_DISK_NFIT_TABLE Nfit;
  UINT8          SsdtCopy[DRIVER_DISK_NFIT_SSDT_SIZE];
  UINTN          NfitKey;
  UINTN          SsdtKey;

  if (!DriverDiskBuildNfitTable (BaseAddr, ImageSize, &Nfit)) {
    return EFI_INVALID_PARAMETER;
  }

  WriteBackDataCacheRange ((VOID *)(UINTN)BaseAddr, (UINTN)ImageSize);
  MemoryFence ();

  NfitKey = 0;
  Status  = AcpiTable->InstallAcpiTable (AcpiTable, &Nfit, sizeof (Nfit), &NfitKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DriverDiskDxe: InstallAcpiTable(NFIT) failed: %r\n", Status));
    return Status;
  }

  CopyMem (SsdtCopy, gDriverDiskNfitSsdtAml, sizeof (SsdtCopy));
  SsdtKey = 0;
  Status  = AcpiTable->InstallAcpiTable (AcpiTable, SsdtCopy, sizeof (SsdtCopy), &SsdtKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DriverDiskDxe: InstallAcpiTable(SSDT) failed: %r\n", Status));
    (VOID)AcpiTable->UninstallAcpiTable (AcpiTable, NfitKey);
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "DriverDiskDxe: published NFIT + ACPI0012 SSDT at 0x%lx (%lu MiB)\n",
    (UINT64)BaseAddr,
    ImageSize >> 20
    ));
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
TryInstallPrebuiltImage (
  IN EFI_FILE_PROTOCOL       *Root,
  IN EFI_ACPI_TABLE_PROTOCOL *AcpiTable
  )
{
  EFI_STATUS           Status;
  EFI_FILE_PROTOCOL    *File;
  EFI_FILE_INFO        *Info;
  UINT64               FileSize;
  UINT64               AlignedSize;
  EFI_PHYSICAL_ADDRESS BaseAddr;

  File = NULL;
  Status = Root->Open (Root, &File, L"DriverDisk.img", EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Info   = NULL;
  Status = GetFileInfoAlloc (File, &Info);
  if (EFI_ERROR (Status)) {
    (VOID)File->Close (File);
    return Status;
  }

  if (((Info->Attribute & EFI_FILE_DIRECTORY) != 0ULL) ||
      (Info->FileSize < DRIVER_DISK_NFIT_ALIGN_BYTES) ||
      (Info->FileSize > DRIVER_DISK_FAT16_MAX_IMAGE_SIZE)) {
    FreePool (Info);
    (VOID)File->Close (File);
    return EFI_UNSUPPORTED;
  }

  FileSize = Info->FileSize;
  FreePool (Info);

  AlignedSize = (FileSize + DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL) & ~(DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL);
  BaseAddr    = 0;
  Status      = AllocAlignedReservedMemory (AlignedSize, &BaseAddr);
  if (EFI_ERROR (Status)) {
    (VOID)File->Close (File);
    return Status;
  }

  ZeroMem ((VOID *)(UINTN)BaseAddr, (UINTN)AlignedSize);
  Status = ReadEntireFile (File, FileSize, (UINT8 *)(UINTN)BaseAddr);
  (VOID)File->Close (File);
  if (EFI_ERROR (Status)) {
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (AlignedSize));
    return Status;
  }

  Status = PublishNfitAndSsdt (AcpiTable, BaseAddr, AlignedSize);
  if (EFI_ERROR (Status)) {
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (AlignedSize));
    return Status;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
MeasureDirTree (
  IN     EFI_FILE_PROTOCOL *Dir,
  IN     UINT32            Depth,
  IN OUT DRIVER_DISK_SCAN_STATS    *Stats
  )
{
  EFI_STATUS Status;

  if (Depth > DRIVER_DISK_MAX_SCAN_DEPTH) {
    return EFI_SUCCESS;
  }

  (VOID)Dir->SetPosition (Dir, 0);
  while (TRUE) {
    EFI_FILE_INFO *Info = NULL;
    Status = ReadNextDirEntry (Dir, &Info);
    if (Status == EFI_NOT_FOUND) {
      return EFI_SUCCESS;
    }
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (ShouldSkipEntryName (Info->FileName)) {
      FreePool (Info);
      continue;
    }

    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0ULL) {
      EFI_FILE_PROTOCOL *SubDir = NULL;
      Stats->TotalClusterBytes += DRIVER_DISK_FAT16_SECTOR_SIZE;
      Status = Dir->Open (Dir, &SubDir, Info->FileName, EFI_FILE_MODE_READ, 0);
      FreePool (Info);
      if (!EFI_ERROR (Status)) {
        Status = MeasureDirTree (SubDir, Depth + 1U, Stats);
        (VOID)SubDir->Close (SubDir);
        if (EFI_ERROR (Status)) {
          return Status;
        }
      }
      continue;
    }

    Stats->FileCount++;
    if (HasInfExtension (Info->FileName)) {
      Stats->InfCount++;
    }
    if (Info->FileSize > DRIVER_DISK_MAX_PACK_BYTES) {
      FreePool (Info);
      return EFI_VOLUME_FULL;
    }
    Stats->TotalClusterBytes +=
      ((Info->FileSize + DRIVER_DISK_FAT16_SECTOR_SIZE - 1ULL) / DRIVER_DISK_FAT16_SECTOR_SIZE) *
      DRIVER_DISK_FAT16_SECTOR_SIZE;
    FreePool (Info);

    if ((Stats->FileCount > DRIVER_DISK_MAX_SCAN_FILES) ||
        (Stats->TotalClusterBytes > DRIVER_DISK_MAX_PACK_BYTES)) {
      return EFI_VOLUME_FULL;
    }
  }
}

STATIC EFI_STATUS
PackDirTree (
  IN     EFI_FILE_PROTOCOL *Dir,
  IN OUT DRIVER_DISK_FAT16_IMAGE   *Img,
  IN     UINT16            ParentCluster,
  IN     UINT32            Depth
  )
{
  EFI_STATUS Status;

  if (Depth > DRIVER_DISK_MAX_SCAN_DEPTH) {
    return EFI_SUCCESS;
  }

  (VOID)Dir->SetPosition (Dir, 0);
  while (TRUE) {
    EFI_FILE_INFO *Info = NULL;
    Status = ReadNextDirEntry (Dir, &Info);
    if (Status == EFI_NOT_FOUND) {
      return EFI_SUCCESS;
    }
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (ShouldSkipEntryName (Info->FileName)) {
      FreePool (Info);
      continue;
    }

    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0ULL) {
      EFI_FILE_PROTOCOL *SubDir = NULL;
      UINT16            SubClus = 0;

      Status = Dir->Open (Dir, &SubDir, Info->FileName, EFI_FILE_MODE_READ, 0);
      if (EFI_ERROR (Status)) {
        FreePool (Info);
        return Status;
      }
      if (!DriverDiskFat16CreateDir (Img, ParentCluster, Info->FileName, &SubClus)) {
        (VOID)SubDir->Close (SubDir);
        FreePool (Info);
        return EFI_VOLUME_FULL;
      }
      FreePool (Info);
      Status = PackDirTree (SubDir, Img, SubClus, Depth + 1U);
      (VOID)SubDir->Close (SubDir);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      continue;
    }

    {
      EFI_FILE_PROTOCOL *File   = NULL;
      UINT8             *Buf    = NULL;
      UINT32            Size32  = (UINT32)Info->FileSize;
      BOOLEAN           Added;

      Status = Dir->Open (Dir, &File, Info->FileName, EFI_FILE_MODE_READ, 0);
      if (EFI_ERROR (Status)) {
        FreePool (Info);
        return Status;
      }
      if (Size32 > 0U) {
        Buf = AllocatePool (Size32);
        if (Buf == NULL) {
          (VOID)File->Close (File);
          FreePool (Info);
          return EFI_OUT_OF_RESOURCES;
        }
        Status = ReadEntireFile (File, Size32, Buf);
        if (EFI_ERROR (Status)) {
          FreePool (Buf);
          (VOID)File->Close (File);
          FreePool (Info);
          return Status;
        }
      }
      (VOID)File->Close (File);

      Added = DriverDiskFat16AddFile (Img, ParentCluster, Info->FileName, Buf, Size32);
      if (Buf != NULL) {
        FreePool (Buf);
      }
      FreePool (Info);
      if (!Added) {
        return EFI_VOLUME_FULL;
      }
    }
  }
}

STATIC EFI_STATUS
TryInstallDriverDir (
  IN EFI_FILE_PROTOCOL       *Root,
  IN EFI_ACPI_TABLE_PROTOCOL *AcpiTable
  )
{
  EFI_STATUS           Status;
  EFI_FILE_PROTOCOL    *DriverDir;
  EFI_FILE_INFO        *DirInfo;
  DRIVER_DISK_SCAN_STATS       Stats;
  UINT64               ImageSize;
  EFI_PHYSICAL_ADDRESS BaseAddr;
  DRIVER_DISK_FAT16_IMAGE      Img;
  UINT16               WinPeCluster;

  DriverDir = NULL;
  Status    = Root->Open (Root, &DriverDir, L"$WinPEDriver$", EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DirInfo = NULL;
  Status  = GetFileInfoAlloc (DriverDir, &DirInfo);
  if (EFI_ERROR (Status)) {
    (VOID)DriverDir->Close (DriverDir);
    return Status;
  }
  if ((DirInfo->Attribute & EFI_FILE_DIRECTORY) == 0ULL) {
    FreePool (DirInfo);
    (VOID)DriverDir->Close (DriverDir);
    return EFI_NOT_FOUND;
  }
  FreePool (DirInfo);

  ZeroMem (&Stats, sizeof (Stats));
  Status = MeasureDirTree (DriverDir, 0, &Stats);
  if (EFI_ERROR (Status) || (Stats.InfCount == 0U)) {
    (VOID)DriverDir->Close (DriverDir);
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  ImageSize = Stats.TotalClusterBytes + (4ULL * 1024ULL * 1024ULL);
  ImageSize = (ImageSize + DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL) & ~(DRIVER_DISK_NFIT_ALIGN_BYTES - 1ULL);
  if (ImageSize < DRIVER_DISK_FAT16_DEF_IMAGE_SIZE) {
    ImageSize = DRIVER_DISK_FAT16_DEF_IMAGE_SIZE;
  }
  if (ImageSize > DRIVER_DISK_FAT16_MAX_IMAGE_SIZE) {
    (VOID)DriverDir->Close (DriverDir);
    return EFI_VOLUME_FULL;
  }

  BaseAddr = 0;
  Status   = AllocAlignedReservedMemory (ImageSize, &BaseAddr);
  if (EFI_ERROR (Status)) {
    (VOID)DriverDir->Close (DriverDir);
    return Status;
  }

  if (!DriverDiskFat16Init (&Img, (UINT8 *)(UINTN)BaseAddr, (UINTN)ImageSize, "WOADRV")) {
    (VOID)DriverDir->Close (DriverDir);
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (ImageSize));
    return EFI_INVALID_PARAMETER;
  }

  WinPeCluster = 0;
  if (!DriverDiskFat16CreateDir (&Img, 0, L"$WinPEDriver$", &WinPeCluster)) {
    (VOID)DriverDir->Close (DriverDir);
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (ImageSize));
    return EFI_VOLUME_FULL;
  }

  Status = PackDirTree (DriverDir, &Img, WinPeCluster, 0);
  (VOID)DriverDir->Close (DriverDir);
  if (EFI_ERROR (Status) || !DriverDiskFat16Finalize (&Img)) {
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (ImageSize));
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Status = PublishNfitAndSsdt (AcpiTable, BaseAddr, ImageSize);
  if (EFI_ERROR (Status)) {
    (VOID)gBS->FreePages (BaseAddr, EFI_SIZE_TO_PAGES (ImageSize));
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "DriverDiskDxe: packed %u files (%u INF) from \\$WinPEDriver$\n",
    Stats.FileCount,
    Stats.InfCount
    ));
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI
OnReadyToBoot (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  EFI_STATUS                      Status;
  EFI_ACPI_TABLE_PROTOCOL         *AcpiTable;
  EFI_HANDLE                      *Handles;
  UINTN                           HandleCount;
  UINTN                           Index;
  UINTN                           Pass;

  (VOID)Event;
  (VOID)Context;

  if (mInstalled) {
    return;
  }

  AcpiTable = NULL;
  Status    = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status) || (AcpiTable == NULL)) {
    return;
  }

  Handles     = NULL;
  HandleCount = 0;
  Status      = gBS->LocateHandleBuffer (
                       ByProtocol,
                       &gEfiSimpleFileSystemProtocolGuid,
                       NULL,
                       &HandleCount,
                       &Handles
                       );
  if (EFI_ERROR (Status) || (HandleCount == 0U)) {
    return;
  }

  // Pass 0: check all volumes for prebuilt \DriverDisk.img first.
  // Pass 1: check all volumes for \$WinPEDriver$ directory.
  for (Pass = 0; (Pass < 2U) && !mInstalled; Pass++) {
    for (Index = 0; (Index < HandleCount) && !mInstalled; Index++) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs   = NULL;
      EFI_FILE_PROTOCOL               *Root = NULL;

      Status = gBS->HandleProtocol (
                      Handles[Index],
                      &gEfiSimpleFileSystemProtocolGuid,
                      (VOID **)&Fs
                      );
      if (EFI_ERROR (Status) || (Fs == NULL)) {
        continue;
      }
      Status = Fs->OpenVolume (Fs, &Root);
      if (EFI_ERROR (Status) || (Root == NULL)) {
        continue;
      }

      if (Pass == 0U) {
        Status = TryInstallPrebuiltImage (Root, AcpiTable);
      } else {
        Status = TryInstallDriverDir (Root, AcpiTable);
      }
      (VOID)Root->Close (Root);

      if (!EFI_ERROR (Status)) {
        mInstalled = TRUE;
      }
    }
  }

  FreePool (Handles);
}

EFI_STATUS EFIAPI
DriverDiskDxeEntryPoint (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  (VOID)ImageHandle;
  (VOID)SystemTable;

  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_CALLBACK,
                OnReadyToBoot,
                NULL,
                &gEfiEventReadyToBootGuid,
                &mReadyToBootEvent
                );
}
