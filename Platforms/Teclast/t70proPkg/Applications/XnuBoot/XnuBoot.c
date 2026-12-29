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
#include "UsbProbe.h"
#include "../../Library/T70ExternalBootMedia.h"
#include <Library/DevicePathLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/MtkCcciMemoryHandoff.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MtkMusbHostPlatformReady.h>
#include <Protocol/UsbIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UniXNULoader.h>

#define HANDOFF_BASE 0x43F7F000U
#define HANDOFF_MAGIC 0x0000000148303754ULL
#define MAX_DTB_SIZE 0x200000U
#define MAX_MEMORY_MAP_BYTES (2U * 1024U * 1024U)

EFI_STATUS Mt6789OpenInitrd(CONST VOID *, EFI_HANDLE *, EFI_SIMPLE_FILE_SYSTEM_PROTOCOL **);
EFI_STATUS Mt6789CloseInitrd(VOID);
STATIC CONST CHAR16 mPayloadKernel[]=L"\\EFI\\UniXNU\\Payloads\\kernel.macho";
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

STATIC EFI_STATUS ValidateRuntimeTree(CONST CHAR16 **Step, CONST VOID **ValidatedTree,
                                      CONST EFI_GRAPHICS_OUTPUT_PROTOCOL **ValidatedGop) {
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
  Status = ValidatePublishedMap(Tree, (UINTN)Bytes, Gop);
  if (!EFI_ERROR(Status)) {
    *ValidatedTree = Tree;
    *ValidatedGop = Gop;
  }
  return Status;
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

// The ADT and DarwinBoot require a consistent pair. Diagnostics without a
// PackedRAMDisk property may omit the file. Never load from another volume.
STATIC EFI_STATUS LoadDataSeed(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs,
                               UNIXNU_LOADER_BOOT_REQUEST *Request, BOOLEAN FromInitrd) {
  EFI_FILE_PROTOCOL *Root = NULL, *File = NULL;
  EFI_STATUS Status, Cleanup;
  UINT64 Size = 0;
  VOID *Buffer = NULL;

  Status = Fs->OpenVolume(Fs, &Root);
  if (EFI_ERROR(Status)) return Status;
  Status = Root->Open(Root, &File, FromInitrd ? L"\\EFI\\UniXNU\\Payloads\\scratch-data.img" :
                       L"\\xnu\\data.dbr", EFI_FILE_MODE_READ, 0);
  if (Status == EFI_NOT_FOUND && !FromInitrd) {
    Status = EFI_SUCCESS;
    goto Done;
  }
  if (EFI_ERROR(Status)) goto Done;
  Status = File->SetPosition(File, MAX_UINT64);
  if (EFI_ERROR(Status)) goto Done;
  Status = File->GetPosition(File, &Size);
  if (EFI_ERROR(Status)) goto Done;
  if (Size < 32 || Size > SIZE_32MB) {
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }
  Status = File->SetPosition(File, 0);
  if (EFI_ERROR(Status)) goto Done;
  Buffer = AllocatePool((UINTN)Size);
  if (Buffer == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }
  Status = ReadKernelExactly(File, Buffer, (UINTN)Size);
  if (EFI_ERROR(Status)) goto Done;
  // DarwinBoot also checks the complete sparse extent table and memory bounds.
  if (CompareMem(Buffer, "DBRDISK1", 8) != 0 ||
      ReadUnaligned64((CONST UINT64 *)((CONST UINT8 *)Buffer + 16)) != SIZE_1GB) {
    Status = EFI_COMPROMISED_DATA;
  }
Done:
  if (File != NULL) {
    Cleanup = File->Close(File);
    if (!EFI_ERROR(Status) && EFI_ERROR(Cleanup)) Status = Cleanup;
  }
  Cleanup = Root->Close(Root);
  if (!EFI_ERROR(Status) && EFI_ERROR(Cleanup)) Status = Cleanup;
  if (EFI_ERROR(Status)) {
    if (Buffer != NULL) FreePool(Buffer);
  } else {
    Request->Ramdisk = Buffer;
    Request->RamdiskSize = (UINTN)Size;
  }
  return Status;
}

STATIC BOOLEAN ContainsComponent(CONST UINT8 *Info, UINTN Bytes, CONST CHAR8 *Component, UINTN Length) {
  if (Length > Bytes) return FALSE;
  for (UINTN Offset = 0; Offset <= Bytes - Length; Offset++) {
    if (CompareMem(Info + Offset, Component, Length) == 0) return TRUE;
  }
  return FALSE;
}

STATIC EFI_STATUS CheckKernelComponents(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs, CONST CHAR16 *KernelPath) {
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
  Status = Root->Open(Root, &File, (CHAR16 *)KernelPath, EFI_FILE_MODE_READ, 0);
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

STATIC BOOLEAN IsPathNode(CONST EFI_DEVICE_PATH_PROTOCOL *Node, UINT8 Type,
                          UINT8 SubType, UINTN Length) {
  return Node->Type == Type && Node->SubType == SubType &&
         ReadUnaligned16((CONST UINT16 *)Node->Length) == Length;
}

STATIC UINT32 GetBootPath(EFI_HANDLE Volume, EFI_DEVICE_PATH_PROTOCOL **Path) {
  STATIC CONST EFI_GUID Msdc1 = {
    0xb615f1f5, 0x5088, 0x43cd, {0x80, 0x9c, 0xa1, 0x6e, 0x52, 0x48, 0x7d, 1}
  };
  STATIC CONST EFI_GUID Musb = MTK_MUSB_HOST_PLATFORM_READY_PROTOCOL_GUID;

  if (EFI_ERROR(gBS->HandleProtocol(Volume, &gEfiDevicePathProtocolGuid, (VOID **)Path)) ||
      *Path == NULL || !IsPathNode(*Path, HARDWARE_DEVICE_PATH, HW_VENDOR_DP, sizeof(VENDOR_DEVICE_PATH))) {
    return 0;
  }
  CONST EFI_GUID *Id = &((CONST VENDOR_DEVICE_PATH *)*Path)->Guid;
  if (CompareMem(Id, &Musb, sizeof(Musb)) == 0) return T70_DISK_USB;
  if (CompareMem(Id, &Msdc1, sizeof(Msdc1)) == 0) return T70_DISK_SD;
  return 0;
}

STATIC EFI_STATUS ParseUsbBootPath(EFI_DEVICE_PATH_PROTOCOL *Path,
                                  EFI_DEVICE_PATH_PROTOCOL **Suffix,
                                  UINT32 *HubPort, UINT32 *Interface) {
  CONST USB_DEVICE_PATH *Usb = (CONST USB_DEVICE_PATH *)((UINT8 *)Path + sizeof(VENDOR_DEVICE_PATH));
  EFI_HANDLE Handle = NULL;
  EFI_USB_IO_PROTOCOL *Io = NULL;
  EFI_USB_INTERFACE_DESCRIPTOR Desc;
  EFI_DEVICE_PATH_PROTOCOL *IoPath = Path;

  if (!IsPathNode(&Usb->Header, MESSAGING_DEVICE_PATH, MSG_USB_DP, sizeof(*Usb)) ||
      Usb->ParentPortNumber != 0) return EFI_UNSUPPORTED;
  *Suffix = (EFI_DEVICE_PATH_PROTOCOL *)((CONST UINT8 *)Usb + sizeof(*Usb));
  if (IsPathNode(*Suffix, MESSAGING_DEVICE_PATH, MSG_USB_DP, sizeof(*Usb))) {
    Usb = (CONST USB_DEVICE_PATH *)*Suffix;
    *HubPort = (UINT32)Usb->ParentPortNumber + 1;
    if (*HubPort > T70_USB_HUB_MAX_PORTS) return EFI_UNSUPPORTED;
    *Suffix = (EFI_DEVICE_PATH_PROTOCOL *)((CONST UINT8 *)Usb + sizeof(*Usb));
  }
  *Interface = Usb->InterfaceNumber;
  if (EFI_ERROR(gBS->LocateDevicePath(&gEfiUsbIoProtocolGuid, &IoPath, &Handle)) ||
      Handle == NULL || IoPath != *Suffix ||
      EFI_ERROR(gBS->HandleProtocol(Handle, &gEfiUsbIoProtocolGuid, (VOID **)&Io)) ||
      Io == NULL || Io->UsbGetInterfaceDescriptor == NULL ||
      EFI_ERROR(Io->UsbGetInterfaceDescriptor(Io, &Desc))) return EFI_NOT_READY;
  if (Desc.InterfaceNumber != *Interface || Desc.AlternateSetting != 0 ||
      Desc.InterfaceClass != 0x08 || Desc.InterfaceSubClass != 0x06 ||
      Desc.InterfaceProtocol != 0x50) return EFI_UNSUPPORTED;
  if (IsPathNode(*Suffix, MESSAGING_DEVICE_PATH, MSG_DEVICE_LOGICAL_UNIT_DP,
                 sizeof(DEVICE_LOGICAL_UNIT_DEVICE_PATH))) {
    if (((CONST DEVICE_LOGICAL_UNIT_DEVICE_PATH *)*Suffix)->Lun != 0) return EFI_UNSUPPORTED;
    *Suffix = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)*Suffix + sizeof(DEVICE_LOGICAL_UNIT_DEVICE_PATH));
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS GetExternalMedia(
  EFI_HANDLE Volume, CONST EFI_BLOCK_IO_MEDIA *BootMedia, CONST VOID *Tree,
  EFI_DEVICE_PATH_PROTOCOL *BootPath, UINT32 Kind, T70_EXTERNAL_MEDIA *Result
  ) {
  EFI_DEVICE_PATH_PROTOCOL *Path, *Suffix;
  UINT8 RawPath[sizeof(VENDOR_DEVICE_PATH) + 2 * sizeof(USB_DEVICE_PATH) +
                sizeof(DEVICE_LOGICAL_UNIT_DEVICE_PATH) + sizeof(EFI_DEVICE_PATH_PROTOCOL)];
  CONST EFI_DEVICE_PATH_PROTOCOL EndPath = {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {4, 0}};
  EFI_HANDLE Disk = NULL;
  EFI_BLOCK_IO_PROTOCOL *Io = NULL;
  CONST EFI_BLOCK_IO_MEDIA *Media;
  UINT64 ProbeLba = 0, LastBlock, PartitionBlocks;
  UINT64 Sector[T70_DISK_MAX_BLOCK_BYTES / sizeof(UINT64)];
  UINT32 Crc, MediaId, BlockSize, HubPort = 0, Interface = 0;
  UINTN PrefixBytes;
  EFI_STATUS Status;

  if (Kind == T70_DISK_SD) {
    CONST SD_DEVICE_PATH *Sd = (CONST SD_DEVICE_PATH *)((UINT8 *)BootPath + sizeof(VENDOR_DEVICE_PATH));
    if (!IsPathNode(&Sd->Header, MESSAGING_DEVICE_PATH, MSG_SD_DP, sizeof(*Sd)) ||
        Sd->SlotNumber != 0) return EFI_COMPROMISED_DATA;
    if (!T70XnuHasSdController(Tree)) return EFI_UNSUPPORTED;
    Path = (EFI_DEVICE_PATH_PROTOCOL *)((CONST UINT8 *)Sd + sizeof(*Sd));
  } else {
    if (!T70XnuHasUsbController(Tree)) return EFI_UNSUPPORTED;
    Status = ParseUsbBootPath(BootPath, &Path, &HubPort, &Interface);
    if (EFI_ERROR(Status)) return Status;
  }

  // The loaded image's BlockIo can refer just to the FAT partition.
  PrefixBytes = (UINTN)((UINT8 *)Path - (UINT8 *)BootPath);
  if (PrefixBytes > sizeof(RawPath) - sizeof(EndPath)) return EFI_COMPROMISED_DATA;
  CopyMem(RawPath, BootPath, PrefixBytes);
  CopyMem(RawPath + PrefixBytes, &EndPath, sizeof(EndPath));
  Suffix = (EFI_DEVICE_PATH_PROTOCOL *)RawPath;
  Status = gBS->LocateDevicePath(&gEfiBlockIoProtocolGuid, &Suffix, &Disk);
  if (EFI_ERROR(Status) || Disk == NULL || Suffix != (VOID *)(RawPath + PrefixBytes)) return EFI_NOT_READY;
  Status = gBS->HandleProtocol(Disk, &gEfiBlockIoProtocolGuid, (VOID **)&Io);
  if (EFI_ERROR(Status) || Io == NULL || Io->Media == NULL || Io->ReadBlocks == NULL) return EFI_NOT_READY;
  Media = Io->Media;
  if (!Media->MediaPresent) return EFI_NO_MEDIA;
  BlockSize = Media->BlockSize;
  if (Media->LogicalPartition || Media->IoAlign > sizeof(UINT64) ||
      (BlockSize != T70_SD_BLOCK_BYTES && BlockSize != T70_DISK_MAX_BLOCK_BYTES)) return EFI_UNSUPPORTED;
  if (Kind == T70_DISK_SD && (!Media->RemovableMedia || BlockSize != T70_SD_BLOCK_BYTES)) return EFI_UNSUPPORTED;
  LastBlock = Media->LastBlock;
  if (Kind == T70_DISK_SD && LastBlock <= T70_SD_MAX_BYTE_ADDRESSED_LBA) return EFI_NOT_FOUND;
  if (LastBlock == 0 || LastBlock > MAX_UINT32) return EFI_UNSUPPORTED;

  if (BootMedia->LogicalPartition) {
    CONST HARDDRIVE_DEVICE_PATH *Partition = (CONST HARDDRIVE_DEVICE_PATH *)Path;
    if (Disk == Volume || !IsPathNode(Path, MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP, sizeof(*Partition))) {
      return EFI_COMPROMISED_DATA;
    }
    ProbeLba = ReadUnaligned64((CONST UINT64 *)((CONST UINT8 *)Partition +
                                                  OFFSET_OF(HARDDRIVE_DEVICE_PATH, PartitionStart)));
    PartitionBlocks = ReadUnaligned64((CONST UINT64 *)((CONST UINT8 *)Partition +
                                                         OFFSET_OF(HARDDRIVE_DEVICE_PATH, PartitionSize)));
    if (ProbeLba == 0 || ProbeLba > LastBlock || PartitionBlocks == 0 ||
        PartitionBlocks - 1 > LastBlock - ProbeLba || BootMedia->LastBlock != PartitionBlocks - 1 ||
        BootMedia->BlockSize != BlockSize) return EFI_COMPROMISED_DATA;
    Path = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)Path + sizeof(*Partition));
  } else if (Disk != Volume) {
    return EFI_COMPROMISED_DATA;
  }
  if (!IsPathNode(Path, END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
                  sizeof(EFI_DEVICE_PATH_PROTOCOL))) return EFI_COMPROMISED_DATA;

  MediaId = Media->MediaId;
  Status = Io->ReadBlocks(Io, MediaId, ProbeLba, BlockSize, Sector);
  if (EFI_ERROR(Status)) return Status;
  if (Io->Media != Media || !Media->MediaPresent || Media->MediaId != MediaId ||
      Media->LastBlock != LastBlock || Media->BlockSize != BlockSize) return EFI_MEDIA_CHANGED;
  Status = gBS->CalculateCrc32(Sector, BlockSize, &Crc);
  if (EFI_ERROR(Status)) return Status;

  *Result = (T70_EXTERNAL_MEDIA){
    Io, MediaId, Kind, (UINT32)LastBlock, (UINT32)ProbeLba, Crc, BlockSize, HubPort, Interface
  };
  return EFI_SUCCESS;
}

STATIC EFI_STATUS BuildExternalBootArgs(CONST T70_EXTERNAL_MEDIA *Media, CONST VOID *Tree,
                                        CHAR16 *BootArgs, UINTN BootArgsBytes) {
  UINTN Written = UnicodeSPrint(BootArgs, BootArgsBytes,
      L"%s t70-media=%u t70-last=0x%08x t70-lba=0x%08x t70-crc=0x%08x t70-bs=%u t70-port=%u t70-if=%u mt6789-adc=0x%08x",
      mBootArgs, Media->Kind, Media->LastBlock, Media->ProbeLba, Media->ProbeCrc,
      Media->BlockSize, Media->HubPort, Media->Interface, Mt6789AdcTrim(Tree));
  if (Written == 0 || Written + 1 >= BootArgsBytes / sizeof(CHAR16)) return EFI_BUFFER_TOO_SMALL;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS BootXnu(EFI_HANDLE ImageHandle, CONST CHAR16 **Step, BOOLEAN UsbProbe) {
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
  CONST VOID *Tree = NULL;
  CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = NULL;
  T70_EXTERNAL_MEDIA External;
  EFI_DEVICE_PATH_PROTOCOL *BootPath = NULL;
  UINT32 Kind;
  CHAR16 BootArgs[224];
  BOOLEAN FromInitrd=FALSE;

  mExited=FALSE;
  Status=ValidateRuntimeTree(Step, &Tree, &Gop);if (EFI_ERROR(Status)) return Status;
  *Step=L"boot volume";
  Status=gBS->HandleProtocol(ImageHandle,&gEfiLoadedImageProtocolGuid,(VOID **)&Own);
  if (EFI_ERROR(Status) || !Own || !Own->DeviceHandle) return EFI_NOT_FOUND;
  Status=gBS->HandleProtocol(Own->DeviceHandle,&gEfiBlockIoProtocolGuid,(VOID **)&Block);
  if (EFI_ERROR(Status) || !Block || !Block->Media || !Block->Media->MediaPresent) return EFI_ACCESS_DENIED;
  Kind = GetBootPath(Own->DeviceHandle, &BootPath);
  if (!Block->Media->RemovableMedia && Kind != T70_DISK_USB) return EFI_ACCESS_DENIED;
  if (UsbProbe) {
    *Step = L"USB storage handoff";
    if (Kind != T70_DISK_USB) return EFI_UNSUPPORTED;
    Status = GetExternalMedia(Own->DeviceHandle, Block->Media, Tree, BootPath, Kind, &External);
    if (EFI_ERROR(Status)) return Status;
    *Step = L"USB read test";
    return T70RunUsbProbe(ImageHandle, Gop, &External);
  }
  Status=gBS->HandleProtocol(Own->DeviceHandle,&gEfiSimpleFileSystemProtocolGuid,(VOID **)&Fs);
  if (EFI_ERROR(Status) || !Fs) return EFI_NOT_FOUND;
  Request.Volume=Own->DeviceHandle;
  Request.KernelPath=mKernelPath;
  *Step=L"UniXNU FAT initrd";
  Status=Mt6789OpenInitrd(Tree, &Request.Volume, &Fs);
  if (!EFI_ERROR(Status)) {
    FromInitrd=TRUE;
    Request.KernelPath=mPayloadKernel;
    Print(L"MT6789: UniXNU FAT initrd, external userdata\r\n");
  } else if (Status == EFI_NOT_FOUND) {
    Status=Mt6789CloseInitrd();
    if (EFI_ERROR(Status)) goto Done;
  } else goto Done;
  *Step=L"BSD dependencies (Image4 and AMFI)";
  Status=CheckKernelComponents(Fs, Request.KernelPath);if (EFI_ERROR(Status)) goto Done;
  Request.BootArgs = mBootArgs;
  if (Kind != 0) {
    *Step = Kind == T70_DISK_USB ? L"USB storage handoff" : L"SD card handoff";
    Status = GetExternalMedia(Own->DeviceHandle, Block->Media, Tree, BootPath, Kind, &External);
    if (!EFI_ERROR(Status)) {
      Status = BuildExternalBootArgs(&External, Tree, BootArgs, sizeof(BootArgs));
      if (EFI_ERROR(Status)) goto Done;
      Request.BootArgs = BootArgs;
    } else if (Status != EFI_NOT_FOUND) {
      goto Done;
    }
  }
  *Step=L"DarwinBoot.efi";
  // Use only the driver we load here, never an unrelated installed loader.
  Status=gBS->LocateProtocol(&gUniXNULoaderProtocolGuid,NULL,&Existing);
  if (!EFI_ERROR(Status)) { Status=EFI_ALREADY_STARTED; goto Done; }
  if (Status!=EFI_NOT_FOUND) goto Done;
  Path=FileDevicePath(Request.Volume, FromInitrd ? L"\\EFI\\UniXNU\\Payloads\\DarwinBoot.efi" : mDriverPath);
  if (!Path) { Status=EFI_OUT_OF_RESOURCES; goto Done; }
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
  *Step=L"APFS Data seed";
  Status=LoadDataSeed(Fs, &Request, FromInitrd);if (EFI_ERROR(Status)) goto Done;
  *Step=L"kernel handoff";
  // DarwinBoot reads the staged ADT and allocates its entire RAM window from free UEFI memory.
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
  if (EFI_ERROR(Mt6789CloseInitrd())) CpuDeadLoop(); // Do not unload active BlockIo callbacks.
  if (Request.Ramdisk != NULL) FreePool(Request.Ramdisk);
  if (Path) FreePool(Path);
  return Status;
}

STATIC EFI_STATUS WaitForCommand(BOOLEAN *UsbProbe) {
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
    if (UsbProbe != NULL && (Key.ScanCode == SCAN_UP ||
        (Key.ScanCode == SCAN_NULL && (Key.UnicodeChar == L'u' || Key.UnicodeChar == L'U')))) {
      *UsbProbe = TRUE;
      Status = EFI_SUCCESS;
      break;
    }
    if (UsbProbe != NULL && Key.ScanCode == SCAN_NULL &&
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
  BOOLEAN UsbProbe = FALSE;

  (VOID)SystemTable;
  Print(L"MT6789 XNU bring-up\r\n"
        L"X, Enter or tap Power: Start prepared kernel\r\n"
        L"Volume Up or U: Test USB after firmware exit\r\n"
        L"Esc or hold Power: Return\r\n");
  Status = WaitForCommand(&UsbProbe);
  if (EFI_ERROR(Status)) {
    if (Status != EFI_ABORTED) Print(L"Console input error: %r\r\n", Status);
    return Status;
  }

  Print(UsbProbe ? L"Checking USB storage...\r\n" : L"Checking XNU boot files...\r\n");
  Status = BootXnu(ImageHandle, &Step, UsbProbe);
  Print(UsbProbe ? L"USB test stopped at %s: %r\r\n" : L"XNU stopped at %s: %r\r\n", Step, Status);
  Print(L"Esc or hold Power to return.\r\n");
  // Keep the error visible. Relaunch the app to try again after cleanup.
  (VOID)WaitForCommand(NULL);
  return Status;
}
