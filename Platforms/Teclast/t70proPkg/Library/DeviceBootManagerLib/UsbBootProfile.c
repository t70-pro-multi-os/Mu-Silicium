// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "UsbBootProfile.h"

#ifdef T70_WINDOWS_URS_AUTO
#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#define COPY_CHECK_CHUNK  (32U * 1024U)
#define COPY_CHECK_LIMIT  (32U * 1024U * 1024U)

STATIC CONST CHAR16 mWindowsLoader[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
STATIC CONST CHAR16 mFallbackLoader[] = L"\\EFI\\Boot\\BOOTAA64.EFI";
STATIC CONST CHAR16 mProfilePath[] = L"\\EFI\\Microsoft\\Boot\\T70USB.BIN";
STATIC CONST CHAR8 mProfileValue[] = "T70URS1\n";

STATIC VOID *mImageRegistration;
STATIC CONST EFI_GUID *mBootMenuFile;
STATIC BOOLEAN mBootAttempt;

STATIC
VOID
SetUsbProfile (
  IN BOOLEAN Urs
  )
{
  MmioWrite32 (T70_USB_PROFILE_ADDRESS, Urs ? T70_USB_PROFILE_URS : 0U);
  WriteBackDataCacheRange ((VOID *)(UINTN)T70_USB_PROFILE_ADDRESS, sizeof (UINT32));
}

VOID
T70UsbBootProfileFinish (
  VOID
  )
{
  mBootAttempt = FALSE;
  SetUsbProfile (FALSE);
}

STATIC
VOID
EFIAPI
BeforeBoot (
  IN EFI_EVENT Event,
  IN VOID *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  SetUsbProfile (FALSE);
  mBootAttempt = TRUE;
}

STATIC
BOOLEAN
LoaderPathIs (
  IN CONST EFI_DEVICE_PATH_PROTOCOL *Node,
  IN CONST CHAR16 *Expected,
  IN UINTN Bytes
  )
{
  if (IsDevicePathEnd (Node) ||
      (DevicePathType (Node) != MEDIA_DEVICE_PATH) ||
      (DevicePathSubType (Node) != MEDIA_FILEPATH_DP) ||
      (DevicePathNodeLength (Node) != OFFSET_OF (FILEPATH_DEVICE_PATH, PathName) + Bytes) ||
      !IsDevicePathEnd (NextDevicePathNode (Node))) {
    return FALSE;
  }

  CONST UINT8 *Actual = (CONST UINT8 *)Node + OFFSET_OF (FILEPATH_DEVICE_PATH, PathName);
  for (UINTN Index = 0; Index < Bytes / sizeof (CHAR16); Index++) {
    CHAR16 Left = ReadUnaligned16 ((CONST UINT16 *)(Actual + Index * sizeof (CHAR16)));
    CHAR16 Right = Expected[Index];
    if ((Left >= L'A') && (Left <= L'Z')) {
      Left += L'a' - L'A';
    }
    if ((Right >= L'A') && (Right <= L'Z')) {
      Right += L'a' - L'A';
    }
    if (Left != Right) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
HasProfileMarker (
  IN EFI_FILE_PROTOCOL *Volume
  )
{
  EFI_FILE_PROTOCOL *Marker;
  CHAR8 Data[sizeof (mProfileValue)];
  UINTN Bytes = sizeof (Data);
  EFI_STATUS Status = Volume->Open (Volume, &Marker, (CHAR16 *)mProfilePath, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  Status = Marker->Read (Marker, &Bytes, Data);
  Marker->Close (Marker);
  return !EFI_ERROR (Status) && (Bytes == sizeof (mProfileValue) - 1) &&
         (CompareMem (Data, mProfileValue, Bytes) == 0);
}

/* A removable-path boot on the marked ESP can also name another OS loader.
 * Accept the Windows fallback only when it matches bootmgfw on that volume. */
STATIC
BOOLEAN
IsWindowsFallback (
  IN EFI_FILE_PROTOCOL *Volume
  )
{
  EFI_FILE_PROTOCOL *Fallback;
  EFI_FILE_PROTOCOL *Windows;
  EFI_STATUS Status = Volume->Open (Volume, &Fallback, (CHAR16 *)mFallbackLoader, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  Status = Volume->Open (Volume, &Windows, (CHAR16 *)mWindowsLoader, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    Fallback->Close (Fallback);
    return FALSE;
  }

  BOOLEAN Same = FALSE;
  UINT8 *Buffers = AllocatePool (2U * COPY_CHECK_CHUNK);
  if (Buffers != NULL) {
    for (UINTN Total = 0; Total < COPY_CHECK_LIMIT;) {
      UINTN Left = COPY_CHECK_CHUNK;
      UINTN Right = COPY_CHECK_CHUNK;

      if (EFI_ERROR (Fallback->Read (Fallback, &Left, Buffers)) ||
          EFI_ERROR (Windows->Read (Windows, &Right, Buffers + COPY_CHECK_CHUNK)) ||
          (Left != Right) || (Left > COPY_CHECK_CHUNK) ||
          (CompareMem (Buffers, Buffers + COPY_CHECK_CHUNK, Left) != 0)) {
        break;
      }

      if (Left == 0) {
        Same = Total != 0;
        break;
      }
      Total += Left;
    }
    FreePool (Buffers);
  }

  Windows->Close (Windows);
  Fallback->Close (Fallback);
  return Same;
}

STATIC
BOOLEAN
ImageRequestsUrs (
  IN EFI_HANDLE ImageHandle,
  IN CONST EFI_LOADED_IMAGE_PROTOCOL *Image
  )
{
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_HANDLE VolumeHandle;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
  EFI_FILE_PROTOCOL *Volume;

  if ((Image->DeviceHandle == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageDevicePathProtocolGuid, (VOID **)&Path)) ||
      (Path == NULL) ||
      EFI_ERROR (gBS->LocateDevicePath (&gEfiSimpleFileSystemProtocolGuid, &Path, &VolumeHandle)) ||
      (VolumeHandle != Image->DeviceHandle)) {
    return FALSE;
  }

  BOOLEAN Windows = LoaderPathIs (Path, mWindowsLoader, sizeof (mWindowsLoader));
  if (!Windows && !LoaderPathIs (Path, mFallbackLoader, sizeof (mFallbackLoader))) {
    return FALSE;
  }

  if (EFI_ERROR (gBS->HandleProtocol (VolumeHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem)) ||
      EFI_ERROR (FileSystem->OpenVolume (FileSystem, &Volume))) {
    return FALSE;
  }

  BOOLEAN Urs = HasProfileMarker (Volume) && (Windows || IsWindowsFallback (Volume));
  Volume->Close (Volume);
  return Urs;
}

STATIC
BOOLEAN
IsBootManagerParent (
  IN EFI_HANDLE ParentHandle
  )
{
  if (ParentHandle == gImageHandle) {
    return TRUE;
  }

  EFI_LOADED_IMAGE_PROTOCOL *Parent;
  VOID *FirmwareVolume;
  if ((mBootMenuFile == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (ParentHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Parent)) ||
      (Parent->FilePath == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (Parent->DeviceHandle, &gEfiFirmwareVolume2ProtocolGuid, &FirmwareVolume))) {
    return FALSE;
  }

  CONST EFI_DEVICE_PATH_PROTOCOL *Path = Parent->FilePath;
  return (DevicePathType (Path) == MEDIA_DEVICE_PATH) &&
         (DevicePathSubType (Path) == MEDIA_PIWG_FW_FILE_DP) &&
         (DevicePathNodeLength (Path) == sizeof (MEDIA_FW_VOL_FILEPATH_DEVICE_PATH)) &&
         IsDevicePathEnd (NextDevicePathNode (Path)) &&
         (CompareMem ((CONST UINT8 *)Path + OFFSET_OF (MEDIA_FW_VOL_FILEPATH_DEVICE_PATH, FvFileName),
                      mBootMenuFile, sizeof (*mBootMenuFile)) == 0);
}

STATIC
VOID
EFIAPI
ImageLoaded (
  IN EFI_EVENT Event,
  IN VOID *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  EFI_HANDLE Handle;
  UINTN Bytes = sizeof (Handle);

  // This protocol is installed after PE loading with the path BDS resolved.
  while (!EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, mImageRegistration, &Bytes, &Handle))) {
    EFI_LOADED_IMAGE_PROTOCOL *Image;
    if (mBootAttempt &&
        !EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image)) &&
        (Image->ImageCodeType == EfiLoaderCode) && IsBootManagerParent (Image->ParentHandle)) {
      SetUsbProfile (ImageRequestsUrs (Handle, Image));
    }
    Bytes = sizeof (Handle);
  }
}

VOID
T70UsbBootProfileInitialize (
  IN CONST EFI_GUID *BootMenuFile
  )
{
  EFI_EVENT Event;
  EFI_EVENT Before;
  mBootMenuFile = BootMenuFile;
  T70UsbBootProfileFinish ();
  EFI_STATUS Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ImageLoaded, NULL, &Event);
  if (EFI_ERROR (Status)) {
    return;
  }
  Status = gBS->RegisterProtocolNotify (&gEfiLoadedImageDevicePathProtocolGuid, Event, &mImageRegistration);
  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEventEx (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    BeforeBoot,
                    NULL,
                    &gEfiEventPreReadyToBootGuid,
                    &Before
                    );
  }
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (Event);
  }
}
#endif
