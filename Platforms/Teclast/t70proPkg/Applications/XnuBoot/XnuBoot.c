// SPDX-License-Identifier: BSD-2-Clause-Patent
// Explicit early-XNU launch from this application's removable volume.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/ArmLib.h>
#include <Library/ArmGenericTimerCounterLib.h>
#include "XnuPlatform.h"
#include <Library/DevicePathLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MtkCcciMemoryHandoff.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UniXNULoader.h>

#define HANDOFF_BASE 0x43F7F000U
#define HANDOFF_MAGIC 0x0000000148303754ULL
#define MAX_DTB_SIZE 0x200000U
#define MAX_MEMORY_MAP_BYTES (2U * 1024U * 1024U)

STATIC BOOLEAN mExited;
STATIC CHAR16 mDriverPath[]=L"\\EFI\\Teclast\\DarwinBoot.efi";
STATIC CONST CHAR16 mKernelPath[]=L"\\xnu\\kernel.macho";
STATIC CONST CHAR16 mBootArgs[]=L"-v keepsyms=1 debug=0x14e maxcpus=6";

STATIC VOID EFIAPI ExitBoot(EFI_EVENT Event,VOID *Context) {
  (VOID)Event;(VOID)Context;mExited=TRUE;
}
STATIC EFI_STATUS ValidatePublishedMap(
  CONST VOID *Tree, UINTN Bytes, CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop
  )
{
  UINTN MapBytes = 0, MapKey, Stride = 0;
  UINT32 Version;
  EFI_STATUS Status;

  Status = gBS->GetMemoryMap(&MapBytes, NULL, &MapKey, &Stride, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return EFI_ERROR(Status) ? Status : EFI_COMPROMISED_DATA;
  }

  for (UINTN Attempt = 0; Attempt < 3; Attempt++) {
    if (Stride < sizeof(EFI_MEMORY_DESCRIPTOR) || Stride > MAX_MEMORY_MAP_BYTES / 2 ||
        MapBytes > MAX_MEMORY_MAP_BYTES - 2 * Stride) {
      return EFI_COMPROMISED_DATA;
    }
    // Allow for the map's own pool allocation to add or split descriptors.
    UINTN Capacity = MapBytes + 2 * Stride;
    EFI_MEMORY_DESCRIPTOR *Map = AllocatePool(Capacity);
    if (Map == NULL) return EFI_OUT_OF_RESOURCES;
    MapBytes = Capacity;

    Status = gBS->GetMemoryMap(&MapBytes, Map, &MapKey, &Stride, &Version);
    if (!EFI_ERROR(Status)) {
      if (Version != EFI_MEMORY_DESCRIPTOR_VERSION || MapBytes > Capacity) {
        Status = EFI_COMPROMISED_DATA;
      } else {
        Status = T70XnuValidatePlatform(Tree, Bytes, Map, MapBytes, Stride, Gop,
                                       ArmReadMpidr(), ArmGenericTimerGetTimerFreq());
      }
    }
    FreePool(Map);
    if (Status != EFI_BUFFER_TOO_SMALL) return Status;
  }
  return EFI_OUT_OF_RESOURCES;
}

STATIC EFI_STATUS ValidateRuntimeTree(CONST CHAR16 **Step) {
  VOID *Tree = NULL;
  UINT64 Bytes;
  EFI_STATUS Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = NULL;

  *Step = L"BootShim handoff";
  if (MmioRead64(HANDOFF_BASE) != HANDOFF_MAGIC) return EFI_NOT_READY;

  *Step = L"runtime FDT";
  Status = (EFI_STATUS)MmioRead64(HANDOFF_BASE + 0x58);
  if (Status != EFI_SUCCESS) return EFI_ERROR(Status) ? Status : EFI_NOT_READY;
  Status = EfiGetSystemConfigurationTable(&gFdtTableGuid, &Tree);
  if (EFI_ERROR(Status) || Tree == NULL || (UINTN)Tree != MmioRead64(HANDOFF_BASE + 0x48)) {
    return EFI_NOT_READY;
  }
  Bytes = MmioRead64(HANDOFF_BASE + 0x50);
  if (Bytes < sizeof(FDT_HEADER) || Bytes > MAX_DTB_SIZE ||
      FdtCheckFull(Tree, (UINTN)Bytes) != 0 || FdtTotalSize(Tree) != Bytes) {
    return EFI_COMPROMISED_DATA;
  }

  // SEC completed the modem/RAM reservation pass before the MMU was enabled.
  // Inspect the published record and DXE map without rereading physical tags.
  *Step = L"firmware RAM reservations";
  if (MmioRead64(T70_CCCI_MEMORY_MAP_STATE_ADDRESS) != T70_CCCI_MEMORY_MAP_STATE_VALID) {
    return EFI_NOT_READY;
  }

  *Step = L"firmware GOP";
  Status = gBS->HandleProtocol(gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop);
  if (EFI_ERROR(Status)) {
    Status = gBS->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  }
  if (EFI_ERROR(Status)) return Status;

  *Step = L"platform and framebuffer map";
  return ValidatePublishedMap(Tree, (UINTN)Bytes, Gop);
}


// Accept MH_EXECUTE and MH_FILESET kernels, then require their Image4 and AMFI providers.
// DarwinBoot and XNU remain responsible for validating the boot image.
#define MACHO_HEADER_BYTES 32U
#define MACHO_SEGMENT_BYTES 72U
#define MAX_MACHO_COMMAND_BYTES (64U * 1024U)
#define MAX_PRELINK_INFO_BYTES (4U * 1024U * 1024U)
#define MAX_KERNEL_IMAGE_BYTES (256U * 1024U * 1024U)

STATIC EFI_STATUS ReadKernelExactly(EFI_FILE_PROTOCOL *File, VOID *Buffer, UINTN Bytes) {
  UINTN Read = Bytes;
  EFI_STATUS Status = File->Read(File, &Read, Buffer);
  if (EFI_ERROR(Status)) return Status;
  return Read == Bytes ? EFI_SUCCESS : EFI_COMPROMISED_DATA;
}

STATIC BOOLEAN ContainsComponent(CONST UINT8 *Info, UINTN Bytes, CONST CHAR8 *Component, UINTN Length) {
  if (Length > Bytes) return FALSE;
  for (UINTN Offset = 0; Offset <= Bytes - Length; Offset++) {
    if (CompareMem(Info + Offset, Component, Length) == 0) return TRUE;
  }
  return FALSE;
}

STATIC EFI_STATUS CheckKernelComponents(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs) {
  STATIC CONST CHAR8 PrelinkInfo[16] = "__PRELINK_INFO";
  STATIC CONST CHAR8 Image4[] = "<string>com.apple.security.AppleImage4</string>";
  STATIC CONST CHAR8 Amfi[] = "<string>com.apple.driver.AppleMobileFileIntegrity</string>";
  EFI_FILE_PROTOCOL *Root = NULL, *File = NULL;
  UINT8 Header[MACHO_HEADER_BYTES];
  UINT8 *Buffer = NULL;
  UINT32 Count, CommandBytes;
  UINTN Offset = 0;
  UINT64 MetaOffset = 0, MetaBytes = 0;
  BOOLEAN FoundInfo = FALSE;
  EFI_STATUS Status, CloseStatus;

  Status = Fs->OpenVolume(Fs, &Root);
  if (EFI_ERROR(Status)) return Status;
  Status = Root->Open(Root, &File, (CHAR16 *)mKernelPath, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR(Status)) goto Done;
  Status = ReadKernelExactly(File, Header, sizeof(Header));
  if (EFI_ERROR(Status)) goto Done;

  Status = EFI_COMPROMISED_DATA;
  if (ReadUnaligned32((Header + 0)) != 0xfeedfacf ||
      ReadUnaligned32((Header + 4)) != 0x0100000c ||
      (ReadUnaligned32((Header + 12)) != 2 && ReadUnaligned32((Header + 12)) != 12)) goto Done;
  Count = ReadUnaligned32((Header + 16));
  CommandBytes = ReadUnaligned32((Header + 20));
  if (Count == 0 || Count > CommandBytes / 8 || CommandBytes > MAX_MACHO_COMMAND_BYTES) goto Done;

  Buffer = AllocatePool(CommandBytes);
  if (Buffer == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
  Status = ReadKernelExactly(File, Buffer, CommandBytes);
  if (EFI_ERROR(Status)) goto Done;

  Status = EFI_COMPROMISED_DATA;
  for (UINT32 Index = 0; Index < Count; Index++) {
    UINT32 Kind, Length;
    if (CommandBytes - Offset < 8) goto Done;
    Kind = ReadUnaligned32((Buffer + Offset));
    Length = ReadUnaligned32((Buffer + Offset + 4));
    if (Length < 8 || (Length & 7) != 0 || Length > CommandBytes - Offset) goto Done;
    if (Kind == 0x19) {
      if (Length < MACHO_SEGMENT_BYTES) goto Done;
      if (CompareMem(Buffer + Offset + 8, PrelinkInfo, sizeof(PrelinkInfo)) == 0) {
        if (FoundInfo) goto Done;
        FoundInfo = TRUE;
        MetaOffset = ReadUnaligned64((Buffer + Offset + 40));
        MetaBytes = ReadUnaligned64((Buffer + Offset + 48));
      }
    }
    Offset += Length;
  }
  if (Offset != CommandBytes) goto Done;
  if (!FoundInfo || MetaBytes == 0) { Status = EFI_NOT_FOUND; goto Done; }
  if (MetaBytes > MAX_PRELINK_INFO_BYTES || MetaOffset < sizeof(Header) + CommandBytes ||
      MetaOffset > MAX_KERNEL_IMAGE_BYTES || MetaBytes > MAX_KERNEL_IMAGE_BYTES - MetaOffset) goto Done;

  FreePool(Buffer);
  Buffer = AllocatePool((UINTN)MetaBytes);
  if (Buffer == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
  Status = File->SetPosition(File, MetaOffset);
  if (EFI_ERROR(Status)) goto Done;
  Status = ReadKernelExactly(File, Buffer, (UINTN)MetaBytes);
  if (EFI_ERROR(Status)) goto Done;
  if (!ContainsComponent(Buffer, (UINTN)MetaBytes, Image4, sizeof(Image4) - 1) ||
      !ContainsComponent(Buffer, (UINTN)MetaBytes, Amfi, sizeof(Amfi) - 1)) {
    Status = EFI_NOT_FOUND;
  }
Done:
  if (Buffer != NULL) FreePool(Buffer);
  if (File != NULL) {
    CloseStatus = File->Close(File);
    if (!EFI_ERROR(Status) && EFI_ERROR(CloseStatus)) Status = CloseStatus;
  }
  CloseStatus = Root->Close(Root);
  if (!EFI_ERROR(Status) && EFI_ERROR(CloseStatus)) Status = CloseStatus;
  return Status;
}

STATIC EFI_STATUS BootXnu(EFI_HANDLE ImageHandle, CONST CHAR16 **Step) {
  EFI_LOADED_IMAGE_PROTOCOL *Own=NULL;
  EFI_BLOCK_IO_PROTOCOL *Block=NULL;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs=NULL;
  UNIXNU_LOADER_PROTOCOL *Loader=NULL;
  EFI_DEVICE_PATH_PROTOCOL *Path=NULL;
  EFI_HANDLE Driver=NULL;
  EFI_EVENT Event=NULL;
  VOID *Existing=NULL;
  EFI_STATUS Status,Cleanup;
  UNIXNU_LOADER_BOOT_REQUEST Request={0};

  mExited=FALSE;
  Status=ValidateRuntimeTree(Step);if (EFI_ERROR(Status)) return Status;
  *Step=L"boot volume";
  Status=gBS->HandleProtocol(ImageHandle,&gEfiLoadedImageProtocolGuid,(VOID **)&Own);
  if (EFI_ERROR(Status) || !Own || !Own->DeviceHandle) return EFI_NOT_FOUND;
  Status=gBS->HandleProtocol(Own->DeviceHandle,&gEfiBlockIoProtocolGuid,(VOID **)&Block);
  if (EFI_ERROR(Status) || !Block || !Block->Media || !Block->Media->MediaPresent ||
      !Block->Media->RemovableMedia) return EFI_ACCESS_DENIED;
  Status=gBS->HandleProtocol(Own->DeviceHandle,&gEfiSimpleFileSystemProtocolGuid,(VOID **)&Fs);
  if (EFI_ERROR(Status) || !Fs) return EFI_NOT_FOUND;
  *Step=L"BSD dependencies (Image4 and AMFI)";
  Status=CheckKernelComponents(Fs);if (EFI_ERROR(Status)) return Status;
  *Step=L"DarwinBoot.efi";
  // Use only the driver we load here, never an unrelated installed loader.
  Status=gBS->LocateProtocol(&gUniXNULoaderProtocolGuid,NULL,&Existing);
  if (!EFI_ERROR(Status)) return EFI_ALREADY_STARTED;
  if (Status!=EFI_NOT_FOUND) return Status;
  Path=FileDevicePath(Own->DeviceHandle,mDriverPath);
  if (!Path) return EFI_OUT_OF_RESOURCES;
  Status=gBS->LoadImage(FALSE,ImageHandle,Path,NULL,0,&Driver);
  if (EFI_ERROR(Status)) goto Done;
  Status=gBS->CreateEventEx(EVT_NOTIFY_SIGNAL,TPL_NOTIFY,ExitBoot,NULL,
                           &gEfiEventExitBootServicesGuid,&Event);
  if (EFI_ERROR(Status)) goto Done;
  Status=gBS->StartImage(Driver,NULL,NULL);
  if (mExited) CpuDeadLoop();
  // UEFI unloads an unsuccessful driver during StartImage.
  if (EFI_ERROR(Status)) { Driver=NULL;goto Done; }
  Status=gBS->HandleProtocol(Driver,&gUniXNULoaderProtocolGuid,(VOID **)&Loader);
  if (EFI_ERROR(Status)) goto Done;
  if (!Loader || Loader->Revision!=UNIXNU_LOADER_REVISION || !Loader->Boot) {
    Status=EFI_UNSUPPORTED;goto Done;
  }
  *Step=L"kernel handoff";
  Request.Volume=Own->DeviceHandle;
  Request.KernelPath=mKernelPath;
  Request.BootArgs=mBootArgs;
  // DarwinBoot reads the staged ADT and allocates its entire RAM window from free UEFI memory.
  // The first milestone has no Data ramdisk, kext injection or root-volume setup.
  Status=gBS->SetWatchdogTimer(0,0,0,NULL);if (EFI_ERROR(Status)) goto Done;
  Status=Loader->Boot(Loader,&Request);
  if (mExited) CpuDeadLoop(); // Firmware calls are invalid after ExitBootServices.
  if (!EFI_ERROR(Status)) Status=EFI_ABORTED; // A boot operation must not return success.
Done:
  if (Event) {
    Cleanup=gBS->CloseEvent(Event);
    if (EFI_ERROR(Cleanup)) CpuDeadLoop(); // Keep the callback code resident.
  }
  if (Driver) {
    // Includes a live image returned by LoadImage with EFI_SECURITY_VIOLATION.
    Cleanup=gBS->UnloadImage(Driver);
    if (EFI_ERROR(Cleanup)) {
      *Step=L"DarwinBoot cleanup";
      Status=Cleanup;
    }
  }
  if (Path) FreePool(Path);
  return Status;
}

STATIC EFI_STATUS WaitForCommand(BOOLEAN AllowStart) {
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL *Console = gST->ConIn;
  EFI_EVENT Poll;
  EFI_INPUT_KEY Key;
  EFI_STATUS Status, CloseStatus;
  UINTN Index;

  if (Console == NULL || Console->ReadKeyStroke == NULL) return EFI_NOT_READY;
  Status = gBS->CreateEvent(EVT_TIMER, TPL_APPLICATION, NULL, NULL, &Poll);
  if (EFI_ERROR(Status)) return Status;

  // Read the console even if its WaitForKey event does not signal.
  Status = gBS->SetTimer(Poll, TimerPeriodic, 500000); // 50 ms in 100 ns units.
  while (!EFI_ERROR(Status)) {
    Status = gBS->WaitForEvent(1, &Poll, &Index);
    if (EFI_ERROR(Status)) break;

    Status = Console->ReadKeyStroke(Console, &Key);
    if (Status == EFI_NOT_READY) {
      Status = EFI_SUCCESS;
      continue;
    }
    if (EFI_ERROR(Status)) break;

    if (Key.ScanCode == SCAN_ESC || Key.UnicodeChar == 0x1b) {
      Status = EFI_ABORTED;
      break;
    }
    if (AllowStart && Key.ScanCode == SCAN_NULL &&
        (Key.UnicodeChar == L'x' || Key.UnicodeChar == L'X' ||
         Key.UnicodeChar == CHAR_CARRIAGE_RETURN)) {
      Status = EFI_SUCCESS;
      break;
    }
  }

  CloseStatus = gBS->CloseEvent(Poll);
  return EFI_ERROR(CloseStatus) ? CloseStatus : Status;
}

EFI_STATUS EFIAPI UefiMain(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
  CONST CHAR16 *Step;
  EFI_STATUS Status;

  (VOID)SystemTable;
  Print(L"T70Pro XNU bring-up\r\n"
        L"X, Enter or tap Power: Start prepared kernel\r\n"
        L"Esc or hold Power: Return\r\n");
  Status = WaitForCommand(TRUE);
  if (EFI_ERROR(Status)) {
    if (Status != EFI_ABORTED) Print(L"Console input error: %r\r\n", Status);
    return Status;
  }

  Print(L"Checking XNU boot files...\r\n");
  Status = BootXnu(ImageHandle, &Step);
  Print(L"XNU stopped at %s: %r\r\n", Step, Status);
  Print(L"Esc or hold Power to return.\r\n");
  // Keep the error visible. Relaunch the app to try again after cleanup.
  (VOID)WaitForCommand(FALSE);
  return Status;
}
