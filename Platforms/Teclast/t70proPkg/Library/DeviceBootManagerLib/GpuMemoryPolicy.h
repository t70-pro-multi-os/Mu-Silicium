// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared by the boot manager (read only) and Device Manager.
#pragma once
#include <Uefi.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "../T70SdEsp.h"

#define T70_GPU_CONFIG_FILE  L"\\EFI\\T70GPU.CFG"
#define T70_WINDOWS_LOADER   L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi"
#define T70_GPHR             0x43F7F500UL
#define T70_GPU_CONFIG       0x4D473754U  // T7GM

// Little-endian DWORDs. 0 means leave the driver's own setting alone.
// An explicit 1 asks for automatic sizing, even over a registry override.
typedef struct {
  UINT32 Signature;
  UINT32 Revision;
  UINT32 LimitMiB;
  UINT32 Inverse;
} T70_GPU_POLICY;

STATIC BOOLEAN
T70GpuPolicyValid (IN CONST T70_GPU_POLICY *Policy)
{
  UINT32 Value = Policy->LimitMiB;
  return Policy->Signature == T70_GPU_CONFIG && Policy->Revision == 1 &&
         Policy->Inverse == ~Value &&
         (Value == 0 || Value == 1 || Value == 1024 || Value == 1536 || Value == 2048);
}

// Only the Windows boot ESP on the board's SD slot is eligible. Refuse an
// ambiguous choice instead of using firmware enumeration order.
STATIC EFI_STATUS
T70GpuOpenEsp (OUT EFI_FILE_PROTOCOL **Esp)
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0;
  EFI_STATUS Status;
  *Esp = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) return Status;
  for (UINTN Index = 0; Index < Count; Index++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
    EFI_FILE_PROTOCOL *Root, *Loader;
    if (!T70IsSdEsp (Handles[Index])) continue;
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status)) break;
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) break;
    Status = Root->Open (Root, &Loader, T70_WINDOWS_LOADER, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      Root->Close (Root);
      if (Status != EFI_NOT_FOUND) break;
      Status = EFI_SUCCESS;
      continue;
    }
    Loader->Close (Loader);
    if (*Esp != NULL) {
      Root->Close (Root);
      Status = EFI_NO_MAPPING;
      break;
    }
    *Esp = Root;
  }
  if (Handles != NULL) FreePool (Handles);
  if (EFI_ERROR (Status) && *Esp != NULL) {
    (*Esp)->Close (*Esp);
    *Esp = NULL;
  }
  if (EFI_ERROR (Status)) return Status;
  return (*Esp == NULL) ? EFI_NOT_FOUND : EFI_SUCCESS;
}

STATIC EFI_STATUS
T70GpuRead (IN EFI_FILE_PROTOCOL *Esp, OUT UINT32 *Limit)
{
  EFI_FILE_PROTOCOL *File;
  union {
    T70_GPU_POLICY Policy;
    UINT8 Bytes[sizeof (T70_GPU_POLICY) + 1];
  } Data;
  UINTN Length = sizeof (Data.Bytes);
  EFI_STATUS Status = Esp->Open (Esp, &File, T70_GPU_CONFIG_FILE, EFI_FILE_MODE_READ, 0);
  *Limit = 0;
  if (Status == EFI_NOT_FOUND) return EFI_SUCCESS;
  if (EFI_ERROR (Status)) return Status;
  Status = File->Read (File, &Length, Data.Bytes);
  File->Close (File);
  if (EFI_ERROR (Status)) return Status;
  if (Length != sizeof (Data.Policy) || !T70GpuPolicyValid (&Data.Policy)) return EFI_COMPROMISED_DATA;
  *Limit = Data.Policy.LimitMiB;
  return EFI_SUCCESS;
}

STATIC BOOLEAN
T70GpuRecordAvailable (VOID)
{
  return MmioRead32 (T70_GPHR) == 0x47303754U && (MmioRead32 (T70_GPHR + 4) & 0xFFU) == 1;
}

// GPU0.GPHD already returns 96 bytes. Only its last four DWORDs are ours.
// Publish the signature last. Old consumers keep reading the power fields.
STATIC VOID
T70GpuPublish (IN UINT32 Limit)
{
  T70_GPU_POLICY Policy = { T70_GPU_CONFIG, 1, Limit, ~Limit };
  UINTN Address = T70_GPHR + 0x50;
  if (!T70GpuRecordAvailable ()) return;
  if (!T70GpuPolicyValid (&Policy)) Limit = 0;
  MmioWrite32 (Address, 0);
  MmioWrite32 (Address + 4, Limit ? Policy.Revision : 0);
  MmioWrite32 (Address + 8, Limit);
  MmioWrite32 (Address + 12, Limit ? Policy.Inverse : 0);
  if (Limit != 0) MmioWrite32 (Address, Policy.Signature);
  WriteBackDataCacheRange ((VOID *)Address, sizeof (Policy));
}

// Called with consoles and file systems connected. No file writes during boot.
STATIC EFI_STATUS
T70GpuLoadPolicy (OUT UINT32 *Limit, OUT EFI_FILE_PROTOCOL **Retain OPTIONAL)
{
  EFI_FILE_PROTOCOL *Esp;
  EFI_STATUS Status = T70GpuOpenEsp (&Esp);
  *Limit = 0;
  if (Retain != NULL) *Retain = NULL;
  if (!EFI_ERROR (Status)) {
    Status = T70GpuRead (Esp, Limit);
    if (Retain == NULL || EFI_ERROR (Status)) Esp->Close (Esp);
    else *Retain = Esp;
  }
  if (Retain == NULL) T70GpuPublish (*Limit);
  return Status;
}
