// SPDX-License-Identifier: BSD-2-Clause-Patent
// G3D1 LK exposes the initrd via the validated FDT, not an entry-argument HOB.
// Reuse UniXNU's read-only BlockIo protocol and its vendor device path.
#include <PiDxe.h>
#include <Protocol/SimpleFileSystem.h>
#include <UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.c>

#define PAYLOAD_BYTES (56U * SIZE_1MB)
STATIC EFI_PHYSICAL_ADDRESS mPages;
STATIC UINTN mCount;
STATIC EFI_HANDLE mDisk;

STATIC UINT64 InitrdEdge(CONST VOID *Fdt, INT32 Chosen, CONST CHAR8 *Name) {
  INT32 Size = 0;
  CONST VOID *Value = FdtGetProp(Fdt, Chosen, Name, &Size);
  if (Value == NULL || (Size != 4 && Size != 8)) return 0;
  return ReadCells(Value, Size / 4);
}

EFI_STATUS Mt6789CloseInitrd(VOID) {
  EFI_STATUS Status;
  if (mDisk != NULL) {
    Status = gBS->DisconnectController(mDisk, NULL, NULL);
    if (EFI_ERROR(Status) && Status != EFI_NOT_FOUND) return Status;
    Status = gBS->UninstallMultipleProtocolInterfaces(mDisk, &gEfiDevicePathProtocolGuid,
        &mDevicePath, &gEfiBlockIoProtocolGuid, &mBlockIo, NULL);
    if (EFI_ERROR(Status)) return Status;
    mDisk = NULL;
  }
  if (mCount) {
    Status = gBS->FreePages(mPages, mCount);
    if (EFI_ERROR(Status)) return Status;
    mCount = 0;
  }
  mRamBase = NULL;
  return EFI_SUCCESS;
}

EFI_STATUS Mt6789OpenInitrd(CONST VOID *Fdt, EFI_HANDLE *Volume, EFI_SIMPLE_FILE_SYSTEM_PROTOCOL **Fs) {
  INT32 Chosen = FdtPathOffset(Fdt, "/chosen");
  if (Chosen < 0) Chosen = FdtPathOffset(Fdt, "/chosen@0");
  if (Chosen < 0) return EFI_NOT_FOUND;
  UINT64 Start = InitrdEdge(Fdt, Chosen, "linux,initrd-start");
  UINT64 End = InitrdEdge(Fdt, Chosen, "linux,initrd-end");
  if (Start < 0x48080000ULL || End > 0x100000000ULL || End <= Start ||
      End - Start < PAYLOAD_BYTES || End - Start > SIZE_256MB) return EFI_NOT_FOUND;
  if (mDisk || mCount) return EFI_ALREADY_STARTED;
  // No direct access unless all candidate pages still belong to free memory.
  mPages = Start & ~((UINT64)EFI_PAGE_MASK);
  UINTN Count = EFI_SIZE_TO_PAGES((UINTN)(End - mPages));
  EFI_STATUS Status = gBS->AllocatePages(AllocateAddress, EfiBootServicesData, Count, &mPages);
  if (EFI_ERROR(Status)) return EFI_NOT_FOUND;
  mCount = Count;
  // Android boot header v4 may place vendor ramdisks before the generic image.
  // Accept a single explicitly labelled FAT32 payload within the owned range.
  for (UINT64 At = Start; At <= End - PAYLOAD_BYTES; At += RAM_BLOCK_SIZE) {
    UINT8 *Fat = (UINT8 *)(UINTN)At;
    if (Fat[510] != 0x55 || Fat[511] != 0xaa || CompareMem(Fat + 71, "UNIXNU     ", 11) ||
        CompareMem(Fat + 82, "FAT32   ", 8) ||
        ReadUnaligned16((CONST UINT16 *)(Fat + 11)) != RAM_BLOCK_SIZE ||
        ReadUnaligned32((CONST UINT32 *)(Fat + 32)) != PAYLOAD_BYTES / RAM_BLOCK_SIZE) continue;
    if (mRamBase != NULL) return EFI_COMPROMISED_DATA;
    mRamBase = Fat;
  }
  if (mRamBase == NULL) return EFI_NOT_FOUND;
  mMedia.MediaId = 1;
  mMedia.MediaPresent = TRUE;
  mMedia.ReadOnly = TRUE;
  mMedia.BlockSize = RAM_BLOCK_SIZE;
  mMedia.IoAlign = 1;
  mMedia.LastBlock = PAYLOAD_BYTES / RAM_BLOCK_SIZE - 1;
  Status = gBS->InstallMultipleProtocolInterfaces(&mDisk, &gEfiDevicePathProtocolGuid, &mDevicePath,
                                                 &gEfiBlockIoProtocolGuid, &mBlockIo, NULL);
  if (EFI_ERROR(Status)) return Status;
  Status = gBS->ConnectController(mDisk, NULL, NULL, TRUE);
  if (EFI_ERROR(Status)) return EFI_DEVICE_ERROR;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Payload = NULL;
  Status = gBS->HandleProtocol(mDisk, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Payload);
  if (EFI_ERROR(Status) || !Payload) return EFI_UNSUPPORTED;
  *Fs = Payload;
  *Volume = mDisk;
  return EFI_SUCCESS;
}
