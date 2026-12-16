// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Host fixture for the board's production UEFI boot attempt and load callbacks. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef NULL
#include "../Library/DeviceBootManagerLib/UsbBootProfile.c"

STATIC EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;
STATIC UINT8 Parent, OtherParent, Application, Disk, OtherDisk, Menu, Fv;
EFI_HANDLE gImageHandle = &Parent;
EFI_GUID gEfiEventPreReadyToBootGuid = {.Data1 = 1};
EFI_GUID gEfiLoadedImageProtocolGuid = {.Data1 = 2};
EFI_GUID gEfiLoadedImageDevicePathProtocolGuid = {.Data1 = 3};
EFI_GUID gEfiSimpleFileSystemProtocolGuid = {.Data1 = 4};
EFI_GUID gEfiFirmwareVolume2ProtocolGuid = {.Data1 = 5};
STATIC CONST EFI_GUID BootMenuFile = {.Data1 = 9};
STATIC EFI_LOADED_IMAGE_PROTOCOL MenuImage;
STATIC struct {
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH File;
  EFI_DEVICE_PATH_PROTOCOL End;
} MenuPath;

STATIC EFI_EVENT_NOTIFY BeforeNotify, ImageNotify;
STATIC BOOLEAN ImagePending, AllocationFails;
STATIC EFI_LOADED_IMAGE_PROTOCOL Loaded;
STATIC EFI_HANDLE ResolvedVolume;
STATIC UINT32 HandOff;
STATIC UINTN Writes, Flushes, RootOpens, RootCloses;
STATIC UINTN Allocations;
STATIC struct {
  EFI_DEVICE_PATH_PROTOCOL Prefix;
  EFI_DEVICE_PATH_PROTOCOL File;
  CHAR16 NameAndEnd[128];
} ImagePath;

typedef struct {
  EFI_FILE_PROTOCOL Protocol;
  CONST CHAR8 *Data;
  UINTN Size, Offset;
  BOOLEAN Open;
} TEST_FILE;

STATIC TEST_FILE Marker, Fallback, Windows;
STATIC EFI_FILE_PROTOCOL Root;
STATIC EFI_SIMPLE_FILE_SYSTEM_PROTOCOL Fs;

UINT32
EFIAPI
MmioWrite32 (UINTN Address, UINT32 Value)
{
  assert (Address == T70_USB_PROFILE_ADDRESS);
  HandOff = Value;
  Writes++;
  return Value;
}

VOID *
EFIAPI
WriteBackDataCacheRange (VOID *Address, UINTN Length)
{
  assert (Address == (VOID *)(UINTN)T70_USB_PROFILE_ADDRESS && Length == sizeof (HandOff));
  Flushes++;
  return Address;
}

VOID *
EFIAPI
AllocatePool (UINTN Size)
{
  if (AllocationFails) {
    return NULL;
  }
  VOID *Result = malloc (Size);
  assert (Result != NULL);
  Allocations++;
  return Result;
}

VOID
EFIAPI
FreePool (VOID *Buffer)
{
  assert (Buffer != NULL && Allocations != 0);
  Allocations--;
  free (Buffer);
}

INTN
EFIAPI
CompareMem (CONST VOID *First, CONST VOID *Second, UINTN Size)
{
  return memcmp (First, Second, Size);
}

UINT16
EFIAPI
ReadUnaligned16 (CONST VOID *Address)
{
  UINT16 Value;
  memcpy (&Value, Address, sizeof (Value));
  return Value;
}

UINT8 EFIAPI DevicePathType (CONST VOID *Node)
{
  return ((CONST EFI_DEVICE_PATH_PROTOCOL *)Node)->Type;
}

UINT8 EFIAPI DevicePathSubType (CONST VOID *Node)
{
  return ((CONST EFI_DEVICE_PATH_PROTOCOL *)Node)->SubType;
}

UINTN
EFIAPI
DevicePathNodeLength (CONST VOID *Node)
{
  CONST EFI_DEVICE_PATH_PROTOCOL *Path = Node;
  return Path->Length[0] | ((UINTN)Path->Length[1] << 8);
}

EFI_DEVICE_PATH_PROTOCOL *
EFIAPI
NextDevicePathNode (CONST VOID *Node)
{
  return (EFI_DEVICE_PATH_PROTOCOL *)((CONST UINT8 *)Node + DevicePathNodeLength (Node));
}

BOOLEAN
EFIAPI
IsDevicePathEnd (CONST VOID *Node)
{
  return DevicePathType (Node) == END_DEVICE_PATH_TYPE && DevicePathSubType (Node) == END_ENTIRE_DEVICE_PATH_SUBTYPE;
}

STATIC BOOLEAN
StringIs (CONST CHAR16 *A, CONST CHAR16 *B)
{
  while ((*A != 0) && (*A == *B)) {
    ++A;
    ++B;
  }
  return *A == *B;
}

STATIC EFI_STATUS EFIAPI
ReadTestFile (EFI_FILE_PROTOCOL *This, UINTN *Bytes, VOID *Buffer)
{
  TEST_FILE *File = (TEST_FILE *)This;
  assert (File->Open);
  if (*Bytes > File->Size - File->Offset) {
    *Bytes = File->Size - File->Offset;
  }
  memcpy (Buffer, File->Data + File->Offset, *Bytes);
  File->Offset += *Bytes;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
CloseTestFile (EFI_FILE_PROTOCOL *This)
{
  TEST_FILE *File = (TEST_FILE *)This;
  assert (File->Open);
  File->Open = FALSE;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
CloseTestRoot (EFI_FILE_PROTOCOL *This)
{
  assert (This == &Root && RootCloses < RootOpens);
  RootCloses++;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
OpenTestFile (
  EFI_FILE_PROTOCOL *This,
  EFI_FILE_PROTOCOL **Output,
  CHAR16 *Path,
  UINT64 Mode,
  UINT64 Attributes
  )
{
  assert (This == &Root && Mode == EFI_FILE_MODE_READ && Attributes == 0);
  TEST_FILE *File = StringIs (Path, mProfilePath) ? &Marker :
                    StringIs (Path, mWindowsLoader) ? &Windows :
                    StringIs (Path, mFallbackLoader) ? &Fallback : NULL;
  if ((File == NULL) || (File->Data == NULL)) {
    return EFI_NOT_FOUND;
  }
  assert (!File->Open);
  File->Protocol.Read = ReadTestFile;
  File->Protocol.Close = CloseTestFile;
  File->Offset = 0;
  File->Open = TRUE;
  *Output = &File->Protocol;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
OpenTestVolume (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *This, EFI_FILE_PROTOCOL **Output)
{
  assert (This == &Fs);
  RootOpens++;
  *Output = &Root;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
HandleProtocol (EFI_HANDLE Handle, EFI_GUID *Guid, VOID **Output)
{
  if ((Handle == &Application) && (Guid == &gEfiLoadedImageProtocolGuid)) {
    *Output = &Loaded;
  } else if ((Handle == &Application) && (Guid == &gEfiLoadedImageDevicePathProtocolGuid)) {
    *Output = &ImagePath.Prefix;
  } else if ((Handle == &Menu) && (Guid == &gEfiLoadedImageProtocolGuid)) {
    *Output = &MenuImage;
  } else if ((Handle == &Fv) && (Guid == &gEfiFirmwareVolume2ProtocolGuid)) {
    *Output = &Fv;
  } else if ((Handle == &Disk) && (Guid == &gEfiSimpleFileSystemProtocolGuid)) {
    *Output = &Fs;
  } else {
    return EFI_NOT_FOUND;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
LocateDevicePath (EFI_GUID *Guid, EFI_DEVICE_PATH_PROTOCOL **Path, EFI_HANDLE *Handle)
{
  assert (Guid == &gEfiSimpleFileSystemProtocolGuid && *Path == &ImagePath.Prefix);
  if (ResolvedVolume == NULL) {
    return EFI_NOT_FOUND;
  }
  *Path = &ImagePath.File;
  *Handle = ResolvedVolume;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
LocateHandle (EFI_LOCATE_SEARCH_TYPE SearchType, EFI_GUID *Guid, VOID *Key, UINTN *Bytes, EFI_HANDLE *Handle)
{
  assert (SearchType == ByRegisterNotify && Guid == NULL && Key == &ImageNotify && *Bytes == sizeof (*Handle));
  if (!ImagePending) {
    return EFI_NOT_FOUND;
  }
  ImagePending = FALSE;
  *Handle = &Application;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
CreateEvent (UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Callback, VOID *Context, EFI_EVENT *Event)
{
  assert (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Context == NULL);
  ImageNotify = Callback;
  *Event = &ImageNotify;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
RegisterNotify (EFI_GUID *Guid, EFI_EVENT Event, VOID **Key)
{
  assert (Guid == &gEfiLoadedImageDevicePathProtocolGuid && Event == &ImageNotify);
  *Key = &ImageNotify;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
CreateEventEx (UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Callback, CONST VOID *Context,
               CONST EFI_GUID *Guid, EFI_EVENT *Event)
{
  assert (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Context == NULL);
  assert (Guid == &gEfiEventPreReadyToBootGuid);
  BeforeNotify = Callback;
  *Event = &BeforeNotify;
  return EFI_SUCCESS;
}

STATIC VOID
NotifyLoad (CONST CHAR16 *Name)
{
  UINTN Index = 0;
  do {
    ImagePath.NameAndEnd[Index] = Name[Index];
  } while (Name[Index++] != 0);
  ImagePath.File.Type = MEDIA_DEVICE_PATH;
  ImagePath.File.SubType = MEDIA_FILEPATH_DP;
  ImagePath.File.Length[0] = (UINT8)(sizeof (ImagePath.File) + Index * sizeof (CHAR16));
  ImagePath.File.Length[1] = 0;
  EFI_DEVICE_PATH_PROTOCOL *End = (EFI_DEVICE_PATH_PROTOCOL *)&ImagePath.NameAndEnd[Index];
  *End = (EFI_DEVICE_PATH_PROTOCOL){END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {4, 0}};
  ImagePending = TRUE;
  ImageNotify (&ImageNotify, NULL);
  assert (!ImagePending && RootOpens == RootCloses && Allocations == 0);
}

int main (void)
{
  Services.HandleProtocol = HandleProtocol;
  Services.LocateDevicePath = LocateDevicePath;
  Services.LocateHandle = LocateHandle;
  Services.CreateEvent = CreateEvent;
  Services.CreateEventEx = CreateEventEx;
  Services.RegisterProtocolNotify = RegisterNotify;
  Root.Open = OpenTestFile;
  Root.Close = CloseTestRoot;
  Fs.OpenVolume = OpenTestVolume;
  Loaded.ParentHandle = gImageHandle;
  Loaded.ImageCodeType = EfiLoaderCode;
  Loaded.DeviceHandle = &Disk;
  ResolvedVolume = &Disk;
  Marker.Data = mProfileValue;
  Marker.Size = sizeof (mProfileValue) - 1;

  T70UsbBootProfileInitialize (&BootMenuFile);
  NotifyLoad (mWindowsLoader);
  assert (HandOff == 0 && RootOpens == 0);

  BeforeNotify (&BeforeNotify, NULL);
  NotifyLoad (L"\\eFi\\microsoft\\boot\\BOOTMGFW.EFI");
  assert (HandOff == T70_USB_PROFILE_URS && RootOpens == 1);

  Loaded.ParentHandle = &OtherParent;
  NotifyLoad (mFallbackLoader);
  assert (HandOff == T70_USB_PROFILE_URS && RootOpens == 1);
  MenuPath.File.Header = (EFI_DEVICE_PATH_PROTOCOL){
    MEDIA_DEVICE_PATH, MEDIA_PIWG_FW_FILE_DP, {sizeof (MenuPath.File), 0}
  };
  MenuPath.File.FvFileName = BootMenuFile;
  MenuPath.End = (EFI_DEVICE_PATH_PROTOCOL){END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {4, 0}};
  MenuImage.FilePath = &MenuPath.File.Header;
  MenuImage.DeviceHandle = &Fv;
  BeforeNotify (&BeforeNotify, NULL);
  Loaded.ParentHandle = &Menu;
  NotifyLoad (mWindowsLoader);
  assert (HandOff == T70_USB_PROFILE_URS && RootOpens == 2);
  Loaded.ParentHandle = gImageHandle;

  BeforeNotify (&BeforeNotify, NULL);
  assert (HandOff == 0);
  ResolvedVolume = &OtherDisk;
  NotifyLoad (mWindowsLoader);
  assert (HandOff == 0 && RootOpens == 2);
  ResolvedVolume = &Disk;
  NotifyLoad (L"\\EFI\\ubuntu\\grubaa64.efi");
  assert (HandOff == 0 && RootOpens == 2);

  Marker.Size++;
  NotifyLoad (mWindowsLoader);
  assert (HandOff == 0 && RootOpens == 3);
  Marker.Size--;
  Marker.Data = "BADBIND\n";
  NotifyLoad (mWindowsLoader);
  assert (HandOff == 0);
  Marker.Data = mProfileValue;

  static CONST CHAR8 LoaderData[] = "a fixture for byte comparison";
  Fallback.Data = LoaderData;
  Fallback.Size = sizeof (LoaderData);
  Windows.Data = LoaderData;
  Windows.Size = sizeof (LoaderData);
  NotifyLoad (mFallbackLoader);
  assert (HandOff == T70_USB_PROFILE_URS);
  Windows.Data = "a fixture for phase mismatch";
  NotifyLoad (mFallbackLoader);
  assert (HandOff == 0);
  Windows.Data = LoaderData;
  Windows.Size--;
  NotifyLoad (mFallbackLoader);
  assert (HandOff == 0);
  Windows.Size++;
  AllocationFails = TRUE;
  NotifyLoad (mFallbackLoader);
  assert (HandOff == 0);
  AllocationFails = FALSE;

  NotifyLoad (mWindowsLoader);
  assert (HandOff == T70_USB_PROFILE_URS);
  T70UsbBootProfileFinish ();
  UINTN Opens = RootOpens;
  NotifyLoad (mWindowsLoader);
  assert (HandOff == 0 && RootOpens == Opens && Writes == Flushes);
  puts ("T70: loaded EFI volume, exact marker, Windows fallback and retry checks passed");
  return 0;
}
