// SPDX-License-Identifier: BSD-2-Clause-Patent
// Execute the production launcher with firmware services replaced, never a real kernel.
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "../Applications/XnuBoot/XnuBoot.c"

EFI_BOOT_SERVICES Services;EFI_BOOT_SERVICES *gBS=&Services;
EFI_SYSTEM_TABLE System;EFI_SYSTEM_TABLE *gST=&System;
EFI_GUID gFdtTableGuid,gEfiLoadedImageProtocolGuid,gEfiBlockIoProtocolGuid;
EFI_GUID gEfiSimpleFileSystemProtocolGuid,gUniXNULoaderProtocolGuid,gEfiEventExitBootServicesGuid,gEfiGraphicsOutputProtocolGuid;
EFI_GUID gEfiDevicePathProtocolGuid,gEfiUsbIoProtocolGuid;
static EFI_LOADED_IMAGE_PROTOCOL Own;
static EFI_BLOCK_IO_PROTOCOL Block;static EFI_BLOCK_IO_MEDIA Media;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL Fs;static EFI_SIMPLE_TEXT_INPUT_PROTOCOL Console;
static UNIXNU_LOADER_PROTOCOL Loader;
static EFI_BLOCK_IO_PROTOCOL RawCard;
static EFI_BLOCK_IO_MEDIA RawMedia;
static struct {
  VENDOR_DEVICE_PATH Host;
  union { SD_DEVICE_PATH Sd; USB_DEVICE_PATH Usb; } Slot;
  HARDDRIVE_DEVICE_PATH Partition;
  EFI_DEVICE_PATH_PROTOCOL End;
} VolumePath;
static EFI_USB_IO_PROTOCOL UsbIo;
static unsigned RawReads;
static unsigned UsbProbes;
static UINTN PathPrefix;
static UINT8 VolumePathBytes[sizeof(VolumePath)];
static EFI_DEVICE_PATH_PROTOCOL EndPath={END_DEVICE_PATH_TYPE,END_ENTIRE_DEVICE_PATH_SUBTYPE,{4,0}};
static UINT8 Tree[256];
static EFI_EVENT_NOTIFY Notify;
static VOID *LastAllocation;
static unsigned Loads,Starts,Boots,Unloads,Creates,Closes,Allocations,LiveAllocations;
static EFI_EVENT const PollEvent = (EFI_EVENT)6;
static BOOLEAN PollOpen;
static EFI_STATUS PollSetupStatus;
static unsigned PollOpens, PollCloses, PollWaits, EmptyPolls;
static unsigned StartMessages, FailureMessages, MapReads;
static BOOLEAN Exited,Halted;
static jmp_buf HaltJump;
enum {
  OK, BAD_MAGIC, BAD_HANDOFF, WRONG_TREE, BAD_SIZE, BAD_FDT,
  BAD_RESERVATIONS, BAD_SEC_MARKER, BAD_MAP_VERSION, GROW_MAP,
  NO_OWN, INTERNAL_MEDIA, NO_MEDIA, NO_FS, NO_KERNEL_FILE, OPEN_VOLUME_ERROR,
  NO_PRELINK, NO_IMAGE4, NO_AMFI, MALFORMED_COMMAND, TRUNCATED_PRELINK,
  FOREIGN_REMOVABLE, SD_NOT_READY, BAD_SD_GEOMETRY, WRONG_SD_PARENT,
  SD_READ_ERROR, SD_MEDIA_CHANGED, USB_FIXED, USB_BAD_CLASS, USB_4K,
  DATA_OK, DATA_SHORT, DATA_BIG, DATA_BAD, DATA_IO_ERROR, DATA_WRONG_SIZE,
  EXISTING_LOADER, LOCATE_ERROR,
  NO_PATH_MEMORY, LOAD_ERROR, LOAD_SECURITY, EVENT_ERROR, START_ERROR,
  NO_PROTOCOL, OLD_REVISION, NO_BOOT, WATCHDOG_ERROR, BOOT_RETURNS_SUCCESS,
  BOOT_RETURNS_AFTER_EXIT, START_RETURNS_AFTER_EXIT, CLOSE_EVENT_ERROR, UNLOAD_ERROR, NO_GOP, BAD_PLATFORM
};
static int Fault;
EFI_STATUS Mt6789OpenInitrd(CONST VOID *Fdt, EFI_HANDLE *Volume, EFI_SIMPLE_FILE_SYSTEM_PROTOCOL **FileSystem) {
  assert(Fdt && Volume && FileSystem);
  return EFI_NOT_FOUND;
}
EFI_STATUS Mt6789CloseInitrd(VOID) { return EFI_SUCCESS; }
UINTN EFIAPI ArmReadMpidr(VOID) { return 0; }
UINTN EFIAPI ArmGenericTimerGetTimerFreq(VOID) { return 13000000; }
EFI_STATUS T70XnuValidatePlatform(CONST VOID *P,UINTN N,CONST VOID *Map,UINTN Bytes,
  UINTN Stride,CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *G,UINT64 M,UINT32 F) {
  assert(P==Tree && N==sizeof(Tree) && Map && Bytes==sizeof(EFI_MEMORY_DESCRIPTOR));
  assert(Stride==sizeof(EFI_MEMORY_DESCRIPTOR) && G && M==0 && F==13000000);
  return Fault==BAD_PLATFORM?EFI_UNSUPPORTED:EFI_SUCCESS;
}
UINT32 Mt6789AdcTrim(CONST VOID *P) {
  assert(P == Tree);
  return 0x180200;
}
BOOLEAN T70XnuHasSdController(CONST VOID *P) {
  assert(P == Tree);
  return TRUE;
}
BOOLEAN T70XnuHasUsbController(CONST VOID *P) {
  assert(P == Tree);
  return TRUE;
}
static BOOLEAN UsesUsb(void) {
  return Fault == USB_FIXED || Fault == USB_BAD_CLASS || Fault == USB_4K;
}
static BOOLEAN Same16(CONST CHAR16 *A,CONST CHAR16 *B) {
  while (*A && *A==*B) { A++;B++; }return *A==*B;
}
static VOID Active(VOID) { assert(!Exited); }

VOID *EFIAPI CopyMem(VOID *Destination, CONST VOID *Source, UINTN Length) {
  Active();
  return memmove(Destination, Source, Length);
}

VOID *EFIAPI ZeroMem(VOID *Buffer, UINTN Length) {
  Active();
  return memset(Buffer, 0, Length);
}
UINT32 EFIAPI ReadUnaligned32(CONST VOID *Pointer) {
  UINT32 Value;
  memcpy(&Value, Pointer, sizeof(Value));
  return Value;
}
UINT16 EFIAPI ReadUnaligned16(CONST VOID *Pointer) {
  UINT16 Value;
  memcpy(&Value, Pointer, sizeof(Value));
  return Value;
}
UINT64 EFIAPI ReadUnaligned64(CONST VOID *Pointer) {
  UINT64 Value;
  memcpy(&Value, Pointer, sizeof(Value));
  return Value;
}
INTN EFIAPI CompareMem(CONST VOID *A, CONST VOID *B, UINTN Bytes) {
  return memcmp(A, B, Bytes);
}

static EFI_FILE_PROTOCOL KernelFile, RootDirectory, DataFile;
static unsigned DataCloses;
static EFI_STATUS EFIAPI DataClose(EFI_FILE_PROTOCOL *This) {
  Active(); assert(This == &DataFile); DataCloses++; return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI DataSeek(EFI_FILE_PROTOCOL *This, UINT64 Position) {
  Active(); assert(This == &DataFile && (Position == MAX_UINT64 || !Position)); return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI DataPosition(EFI_FILE_PROTOCOL *This, UINT64 *Position) {
  Active(); assert(This == &DataFile);
  *Position = Fault == DATA_BIG ? SIZE_32MB + 1 : 32;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI DataRead(EFI_FILE_PROTOCOL *This, UINTN *Bytes, VOID *Buffer) {
  Active(); assert(This == &DataFile && *Bytes == 32);
  if (Fault == DATA_IO_ERROR) return EFI_DEVICE_ERROR;
  UINT64 Header[4] = {0, 1 | ((UINT64)4096 << 32), Fault == DATA_WRONG_SIZE ? SIZE_1MB : SIZE_1GB, 0};
  if (Fault != DATA_BAD) memcpy(Header, "DBRDISK1", 8);
  if (Fault == DATA_SHORT) --*Bytes;
  memcpy(Buffer, Header, *Bytes);
  return EFI_SUCCESS;
}
static UINT8 KernelImage[512];
static FILE *DiskKernel;
static UINTN KernelSize, KernelPosition;
static unsigned KernelCloses, RootCloses;

static EFI_STATUS EFIAPI CloseFixture(EFI_FILE_PROTOCOL *This) {
  Active();
  assert(This == &KernelFile || This == &RootDirectory);
  if (This == &KernelFile) KernelCloses++;
  else RootCloses++;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI OpenFixture(EFI_FILE_PROTOCOL *This, EFI_FILE_PROTOCOL **File,
                                    CHAR16 *Name, UINT64 Mode, UINT64 Attributes) {
  Active();
  assert(This == &RootDirectory);
  if (Same16(Name, L"\\xnu\\data.dbr")) {
    assert(Mode == EFI_FILE_MODE_READ && Attributes == 0);
    if (Fault < DATA_OK || Fault > DATA_WRONG_SIZE) return EFI_NOT_FOUND;
    *File = &DataFile;
    return EFI_SUCCESS;
  }
  assert(Same16(Name, L"\\xnu\\kernel.macho"));
  assert(Mode == EFI_FILE_MODE_READ && Attributes == 0);
  if (Fault == NO_KERNEL_FILE) return EFI_NOT_FOUND;
  *File = &KernelFile;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI OpenFixtureVolume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *This, EFI_FILE_PROTOCOL **Root) {
  Active();
  assert(This == &Fs);
  if (Fault == OPEN_VOLUME_ERROR) return EFI_DEVICE_ERROR;
  *Root = &RootDirectory;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ReadFixture(EFI_FILE_PROTOCOL *This, UINTN *Bytes, VOID *Buffer) {
  Active();
  assert(This == &KernelFile && KernelPosition <= KernelSize);
  if (DiskKernel != NULL) {
    *Bytes = fread(Buffer, 1, *Bytes, DiskKernel);
    return ferror(DiskKernel) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
  }
  if (*Bytes > KernelSize - KernelPosition) *Bytes = KernelSize - KernelPosition;
  memcpy(Buffer, KernelImage + KernelPosition, *Bytes);
  KernelPosition += *Bytes;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI SeekFixture(EFI_FILE_PROTOCOL *This, UINT64 Position) {
  Active();
  assert(This == &KernelFile);
  if (DiskKernel != NULL) {
    return fseek(DiskKernel, (long)Position, SEEK_SET) == 0 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
  }
  if (Position > KernelSize) return EFI_DEVICE_ERROR;
  KernelPosition = (UINTN)Position;
  return EFI_SUCCESS;
}

static void Put32(UINTN Offset, UINT32 Value) {
  memcpy(KernelImage + Offset, &Value, sizeof(Value));
}

static void Put64(UINTN Offset, UINT64 Value) {
  memcpy(KernelImage + Offset, &Value, sizeof(Value));
}

static void SetKernelFixture(void) {
  static const char Image4[] = "<string>com.apple.security.AppleImage4</string>";
  static const char Amfi[] = "<string>com.apple.driver.AppleMobileFileIntegrity</string>";
  const UINTN Data = 32 + 72;
  memset(KernelImage, 0, sizeof(KernelImage));
  KernelPosition = 0;
  KernelCloses = RootCloses = 0;
  Put32(0, 0xfeedfacf);
  Put32(4, 0x0100000c);
  Put32(12, 2);
  Put32(16, 1);
  Put32(20, 72);
  Put32(32, 0x19);
  Put32(36, Fault == MALFORMED_COMMAND ? 4 : 72);
  memcpy(KernelImage + 40, "__PRELINK_INFO", sizeof("__PRELINK_INFO"));
  Put64(32 + 40, Data);
  KernelSize = Data;
  if (Fault != NO_PRELINK) {
    if (Fault != NO_IMAGE4) {
      memcpy(KernelImage + KernelSize, Image4, sizeof(Image4) - 1);
      KernelSize += sizeof(Image4) - 1;
    }
    if (Fault != NO_AMFI) {
      memcpy(KernelImage + KernelSize, Amfi, sizeof(Amfi) - 1);
      KernelSize += sizeof(Amfi) - 1;
    }
    Put64(32 + 48, KernelSize - Data);
    if (Fault == TRUNCATED_PRELINK) KernelSize--;
  }

  Fs.OpenVolume = OpenFixtureVolume;
  RootDirectory.Open = OpenFixture;
  RootDirectory.Close = CloseFixture;
  KernelFile.Close = CloseFixture;
  KernelFile.Read = ReadFixture;
  KernelFile.SetPosition = SeekFixture;
  DataCloses = 0;
  DataFile.Close = DataClose;
  DataFile.Read = DataRead;
  DataFile.SetPosition = DataSeek;
  DataFile.GetPosition = DataPosition;
}

VOID *EFIAPI AllocatePool(UINTN N) {
  Active();if (Fault==NO_PATH_MEMORY && N==sizeof(EndPath)) return NULL;
  VOID *P=malloc(N);assert(P);Allocations++;LiveAllocations++;LastAllocation=P;return P;
}
VOID EFIAPI FreePool(VOID *P) { Active();assert(P && LiveAllocations);LiveAllocations--;free(P); }
UINTN EFIAPI Print(CONST CHAR16 *Format,...) {
  Active();
  if (Same16(Format, L"Checking XNU boot files...\r\n")) StartMessages++;
  if (Same16(Format, L"XNU stopped at %s: %r\r\n")) FailureMessages++;
  return 0;
}
VOID EFIAPI CpuDeadLoop(VOID) { Halted=TRUE;longjmp(HaltJump,1); }
UINT64 EFIAPI MmioRead64(UINTN Address) {
  Active();
  if (Address == T70_CCCI_MEMORY_MAP_STATE_ADDRESS) {
    return Fault == BAD_SEC_MARKER ? T70_CCCI_MEMORY_MAP_STATE_FAILED : T70_CCCI_MEMORY_MAP_STATE_VALID;
  }
  switch (Address-HANDOFF_BASE) {
    case 0:return Fault==BAD_MAGIC?0:HANDOFF_MAGIC;
    case 0x58:return Fault==BAD_HANDOFF?EFI_NOT_READY:EFI_SUCCESS;
    case 0x48:return (UINTN)Tree;
    case 0x50:return Fault==BAD_SIZE?MAX_DTB_SIZE+1:sizeof(Tree);
  }
  assert(0);return 0;
}
UINT32 EFIAPI Fdt32ToCpu(UINT32 N) { return __builtin_bswap32(N); }
INT32 EFIAPI FdtCheckFull(CONST VOID *P,UINTN N) {
  Active();assert(P==Tree && N==sizeof(Tree));return Fault==BAD_FDT?-1:0;
}
static EFI_STATUS EFIAPI PublishedMap(UINTN *Bytes, EFI_MEMORY_DESCRIPTOR *Map,
                                        UINTN *Key, UINTN *Stride, UINT32 *Version) {
  Active();
  if (Fault == BAD_RESERVATIONS) return EFI_COMPROMISED_DATA;
  *Stride = sizeof(EFI_MEMORY_DESCRIPTOR);
  *Version = Fault == BAD_MAP_VERSION ? 0 : EFI_MEMORY_DESCRIPTOR_VERSION;
  *Key = 0;
  if (Map == NULL) {
    assert(*Bytes == 0);
    *Bytes = *Stride;
    return EFI_BUFFER_TOO_SMALL;
  }
  MapReads++;
  if (Fault == GROW_MAP && MapReads == 1) {
    *Bytes = 4 * *Stride;
    return EFI_BUFFER_TOO_SMALL;
  }
  assert(*Bytes >= *Stride);
  memset(Map, 0, *Stride);
  *Bytes = *Stride;
  return EFI_SUCCESS;
}
EFI_STATUS EFIAPI EfiGetSystemConfigurationTable(EFI_GUID *Guid,VOID **Out) {
  Active();assert(Guid==&gFdtTableGuid);*Out=Fault==WRONG_TREE?Tree+4:Tree;return EFI_SUCCESS;
}
EFI_DEVICE_PATH_PROTOCOL *EFIAPI FileDevicePath(EFI_HANDLE Device,CONST CHAR16 *Path) {
  Active();assert(Device==(EFI_HANDLE)2 && Same16(Path,L"\\EFI\\Teclast\\DarwinBoot.efi"));
  VOID *P=AllocatePool(sizeof(EndPath));if (P) memcpy(P,&EndPath,sizeof(EndPath));return P;
}
static EFI_STATUS EFIAPI Protocol(EFI_HANDLE Handle,EFI_GUID *Guid,VOID **Out) {
  Active();
  if (Guid==&gEfiGraphicsOutputProtocolGuid) {
    *Out=(VOID *)5;return Fault==NO_GOP?EFI_NOT_FOUND:EFI_SUCCESS;
  }
  if (Handle==(EFI_HANDLE)1 && Guid==&gEfiLoadedImageProtocolGuid) {
    if (Fault==NO_OWN) { return EFI_NOT_FOUND; }*Out=&Own;return EFI_SUCCESS;
  }
  if (Handle==(EFI_HANDLE)2 && Guid==&gEfiBlockIoProtocolGuid) { *Out=&Block;return EFI_SUCCESS; }
  if (Handle==(EFI_HANDLE)2 && Guid==&gEfiDevicePathProtocolGuid) { *Out=VolumePathBytes;return EFI_SUCCESS; }
  if (Handle==(EFI_HANDLE)8 && Guid==&gEfiUsbIoProtocolGuid) { *Out=&UsbIo;return EFI_SUCCESS; }
  if (Handle==(EFI_HANDLE)7 && Guid==&gEfiBlockIoProtocolGuid) { *Out=&RawCard;return EFI_SUCCESS; }
  if (Handle==(EFI_HANDLE)2 && Guid==&gEfiSimpleFileSystemProtocolGuid) {
    if (Fault==NO_FS) { return EFI_NOT_FOUND; }*Out=&Fs;return EFI_SUCCESS;
  }
  if (Handle==(EFI_HANDLE)3 && Guid==&gUniXNULoaderProtocolGuid) {
    if (Fault==NO_PROTOCOL) { return EFI_NOT_FOUND; }*Out=&Loader;return EFI_SUCCESS;
  }
  assert(0);return EFI_NOT_FOUND;
}
static EFI_STATUS EFIAPI LocateSdCard(EFI_GUID *Guid, EFI_DEVICE_PATH_PROTOCOL **Path,
                                         EFI_HANDLE *Card) {
  Active();
  assert(!memcmp(*Path, VolumePathBytes, PathPrefix));
  if (Guid == &gEfiUsbIoProtocolGuid) {
    assert(UsesUsb());
    *Path = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)*Path + PathPrefix);
    *Card = (EFI_HANDLE)8;
    return EFI_SUCCESS;
  }
  assert(Guid == &gEfiBlockIoProtocolGuid);
  if (Fault != WRONG_SD_PARENT)
    *Path = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)*Path + PathPrefix);
  assert(Fault == WRONG_SD_PARENT || IsPathNode(*Path, END_DEVICE_PATH_TYPE,
                                               END_ENTIRE_DEVICE_PATH_SUBTYPE, sizeof(**Path)));
  *Card = (EFI_HANDLE)7;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ReadSdBlock(EFI_BLOCK_IO_PROTOCOL *Io, UINT32 Id, EFI_LBA Lba,
                                       UINTN Bytes, VOID *Buffer) {
  Active();
  assert(Io == &RawCard && Id == 9 && Lba == 2048 && Bytes == RawMedia.BlockSize);
  RawReads++;
  if (Fault == SD_READ_ERROR) return EFI_DEVICE_ERROR;
  if (Fault == SD_MEDIA_CHANGED) RawMedia.MediaId++;
  memset(Buffer, 0x70, Bytes);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Crc32(VOID *Buffer, UINTN Bytes, UINT32 *Crc) {
  Active();
  assert(RawReads == 1 && Bytes == RawMedia.BlockSize);
  for (UINTN I = 0; I < Bytes; I++) assert(((UINT8 *)Buffer)[I] == 0x70);
  *Crc = 0xa1020304;
  return EFI_SUCCESS;
}

EFI_STATUS T70RunUsbProbe(EFI_HANDLE Image, CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
                          CONST T70_EXTERNAL_MEDIA *Media) {
  Active();
  assert(Image == (EFI_HANDLE)1 && Gop && Media->Io == &RawCard);
  assert(Media->Kind == T70_DISK_USB && Media->LastBlock == 0x12345678U &&
         Media->ProbeLba == 2048 && Media->ProbeCrc == 0xa1020304 &&
         Media->Interface == 2 && Media->BlockSize == 512);
  UsbProbes++;
  return EFI_LOAD_ERROR;
}

static EFI_STATUS EFIAPI UsbDescriptor(EFI_USB_IO_PROTOCOL *Io, EFI_USB_INTERFACE_DESCRIPTOR *Desc) {
  Active();
  assert(UsesUsb() && Io == &UsbIo);
  *Desc = (EFI_USB_INTERFACE_DESCRIPTOR){.InterfaceNumber = 2, .InterfaceClass = 8,
    .InterfaceSubClass = 6, .InterfaceProtocol = Fault == USB_BAD_CLASS ? 0x62 : 0x50};
  return EFI_SUCCESS;
}

UINTN EFIAPI UnicodeSPrint(CHAR16 *Buffer, UINTN BufferSize, CONST CHAR16 *Format, ...) {
  char Format8[224], Text8[224];
  UINTN Index = 0, Capacity = BufferSize / sizeof(CHAR16);
  int Written;
  va_list Arguments;
  va_start(Arguments, Format);
  assert(Format[0] == '%' && Format[1] == 's');
  CONST CHAR16 *Prefix = va_arg(Arguments, CONST CHAR16 *);
  while (Prefix[Index]) {
    assert(Index + 1 < sizeof(Format8) && Prefix[Index] <= 0x7f);
    Format8[Index] = (char)Prefix[Index];
    Index++;
  }
  Format += 2;
  for (; *Format; Format++, Index++) {
    assert(Index + 1 < sizeof(Format8) && *Format <= 0x7f);
    Format8[Index] = (char)*Format;
  }
  Format8[Index] = 0;
  Written = vsnprintf(Text8, sizeof(Text8), Format8, Arguments);
  va_end(Arguments);
  if (Written < 0 || (UINTN)Written >= Capacity || (UINTN)Written >= sizeof(Text8)) return 0;
  for (Index = 0; Index < (UINTN)Written; Index++) Buffer[Index] = (UINT8)Text8[Index];
  Buffer[Written] = 0;
  return (UINTN)Written;
}

static EFI_STATUS EFIAPI Locate(EFI_GUID *Guid,VOID *Registration,VOID **Out) {
  Active();
  if (Guid==&gEfiGraphicsOutputProtocolGuid) {
    *Out=(VOID *)5;return Fault==NO_GOP?EFI_NOT_FOUND:EFI_SUCCESS;
  }
  assert(Guid==&gUniXNULoaderProtocolGuid && !Registration);
  if (Fault==EXISTING_LOADER) { *Out=&Loader;return EFI_SUCCESS; }
  return Fault==LOCATE_ERROR?EFI_DEVICE_ERROR:EFI_NOT_FOUND;
}
static EFI_STATUS EFIAPI Load(BOOLEAN Policy,EFI_HANDLE Parent,EFI_DEVICE_PATH_PROTOCOL *Path,
                              VOID *Image,UINTN Bytes,EFI_HANDLE *Out) {
  Active();assert(!PollOpen && !Policy && Parent==(EFI_HANDLE)1 && Path && !Image && !Bytes);Loads++;
  if (Fault==LOAD_ERROR) return EFI_LOAD_ERROR;
  *Out=(EFI_HANDLE)3;return Fault==LOAD_SECURITY?EFI_SECURITY_VIOLATION:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Event(UINT32 Type,EFI_TPL Tpl,EFI_EVENT_NOTIFY Callback,CONST VOID *Context,
                               CONST EFI_GUID *Group,EFI_EVENT *Out) {
  Active();Creates++;assert(Type==EVT_NOTIFY_SIGNAL && Tpl==TPL_NOTIFY && !Context &&
                           Group==&gEfiEventExitBootServicesGuid && Callback);
  if (Fault==EVENT_ERROR) return EFI_OUT_OF_RESOURCES;
  Notify=Callback;*Out=(EFI_EVENT)4;return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Close(EFI_EVENT Handle) {
  Active();
  if (Handle == PollEvent) {
    assert(PollOpen);
    PollOpen = FALSE;
    PollCloses++;
    return EFI_SUCCESS;
  }
  Closes++;assert(Handle==(EFI_EVENT)4);
  if (Fault==CLOSE_EVENT_ERROR) return EFI_DEVICE_ERROR;
  Notify=NULL;return EFI_SUCCESS;
}
static VOID SimulateExit(VOID) {
  assert(Notify);Notify((EFI_EVENT)4,NULL);Exited=TRUE;
}
static EFI_STATUS EFIAPI Start(EFI_HANDLE Handle,UINTN *Bytes,CHAR16 **Data) {
  Active();Starts++;assert(Handle==(EFI_HANDLE)3 && !Bytes && !Data);
  if (Fault==START_RETURNS_AFTER_EXIT) SimulateExit();
  return Fault==START_ERROR?EFI_LOAD_ERROR:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Unload(EFI_HANDLE Handle) {
  Active();assert(Handle==(EFI_HANDLE)3);Unloads++;
  return Fault==UNLOAD_ERROR?EFI_DEVICE_ERROR:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Watchdog(UINTN Timeout,UINT64 Code,UINTN Bytes,CHAR16 *Data) {
  Active();assert(!Timeout && !Code && !Bytes && !Data);
  return Fault==WATCHDOG_ERROR?EFI_DEVICE_ERROR:EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Boot(UNIXNU_LOADER_PROTOCOL *This,CONST UNIXNU_LOADER_BOOT_REQUEST *Request) {
  Active();Boots++;
  assert(This==&Loader && Request && Request->Volume==(EFI_HANDLE)2);
  assert(Same16(Request->KernelPath,L"\\xnu\\kernel.macho"));
  if (Fault == FOREIGN_REMOVABLE) {
    assert(!RawReads && Same16(Request->BootArgs, mBootArgs));
  } else {
    assert(RawReads == 1);
    CONST CHAR16 *Expected = Fault == USB_4K
      ? L"-v keepsyms=1 debug=0x14e maxcpus=6 t70-media=2 t70-last=0x12345678 t70-lba=0x00000800 t70-crc=0xa1020304 t70-bs=4096 t70-port=0 t70-if=2 mt6789-adc=0x00180200"
      : UsesUsb()
        ? L"-v keepsyms=1 debug=0x14e maxcpus=6 t70-media=2 t70-last=0x12345678 t70-lba=0x00000800 t70-crc=0xa1020304 t70-bs=512 t70-port=0 t70-if=2 mt6789-adc=0x00180200"
        : L"-v keepsyms=1 debug=0x14e maxcpus=6 t70-media=1 t70-last=0x12345678 t70-lba=0x00000800 t70-crc=0xa1020304 t70-bs=512 t70-port=0 t70-if=0 mt6789-adc=0x00180200";
    assert(Same16(Request->BootArgs, Expected));
  }
  assert(!Request->DeviceTree && !Request->DeviceTreeSize && !Request->Kexts && !Request->KextCount);
  if (Fault == DATA_OK) {
    assert(Request->Ramdisk && Request->RamdiskSize == 32 && !memcmp(Request->Ramdisk, "DBRDISK1", 8));
  } else {
    assert(!Request->Ramdisk && !Request->RamdiskSize);
  }
  if (Fault==BOOT_RETURNS_AFTER_EXIT) SimulateExit();
  return Fault==BOOT_RETURNS_SUCCESS?EFI_SUCCESS:EFI_LOAD_ERROR;
}
static EFI_STATUS EFIAPI CreatePoll(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY NotifyFn,
                                      VOID *Context, EFI_EVENT *Handle) {
  Active();
  assert(Type == EVT_TIMER && Tpl == TPL_APPLICATION && !NotifyFn && !Context && !PollOpen);
  PollOpen = TRUE;
  PollOpens++;
  *Handle = PollEvent;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetPoll(EFI_EVENT Handle, EFI_TIMER_DELAY Delay, UINT64 Period) {
  Active();
  assert(PollOpen && Handle == PollEvent && Delay == TimerPeriodic && Period == 500000);
  return PollSetupStatus;
}
static EFI_STATUS EFIAPI Wait(UINTN Count, EFI_EVENT *Events, UINTN *Index) {
  Active();
  assert(PollOpen && Count == 1 && Events[0] == PollEvent);
  PollWaits++;
  *Index = 0;
  return EFI_SUCCESS;
}
static EFI_INPUT_KEY Keys[4];static unsigned KeyCount,KeyIndex;
static VOID PushKey(UINT16 ScanCode,CHAR16 UnicodeChar) {
  assert(KeyCount<sizeof(Keys)/sizeof(Keys[0]));
  Keys[KeyCount].ScanCode=ScanCode;Keys[KeyCount++].UnicodeChar=UnicodeChar;
}
static EFI_STATUS EFIAPI ReadKey(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This,EFI_INPUT_KEY *Key) {
  assert(This == &Console && PollOpen);
  if (EmptyPolls != 0) {
    EmptyPolls--;
    return EFI_NOT_READY;
  }
  assert(KeyIndex < KeyCount);
  *Key = Keys[KeyIndex++];
  return EFI_SUCCESS;
}
static VOID Reset(int Scenario) {
  Fault=Scenario;Loads=Starts=Boots=Unloads=Creates=Closes=Allocations=LiveAllocations=0;
  Exited=Halted=FALSE;Notify=NULL;KeyCount=KeyIndex=0;PushKey(SCAN_ESC,0);
  PollOpen = FALSE;
  PollSetupStatus = EFI_SUCCESS;
  PollOpens = PollCloses = PollWaits = EmptyPolls = StartMessages = FailureMessages = MapReads = 0;
  memset(&Services,0,sizeof(Services));memset(&System,0,sizeof(System));
  memset(&Own,0,sizeof(Own));memset(&Media,0,sizeof(Media));
  memset(Tree,0,sizeof(Tree));((FDT_HEADER *)Tree)->TotalSize=__builtin_bswap32(sizeof(Tree));
  Own.DeviceHandle=(EFI_HANDLE)2;Media.MediaPresent=Scenario!=NO_MEDIA;
  Media.RemovableMedia=Scenario!=INTERNAL_MEDIA;Block.Media=&Media;
  Loader.Revision=Scenario==OLD_REVISION?UNIXNU_LOADER_REVISION_1:UNIXNU_LOADER_REVISION;
  Loader.Boot=Scenario==NO_BOOT?NULL:Boot;
  VolumePath.Host = (VENDOR_DEVICE_PATH){
    {HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof(VENDOR_DEVICE_PATH), 0}},
    {0xb615f1f5, 0x5088, 0x43cd, {0x80, 0x9c, 0xa1, 0x6e, 0x52, 0x48, 0x7d, 1}}
  };
  if (Fault == FOREIGN_REMOVABLE) VolumePath.Host.Guid.Data4[7] = 0;
  VolumePath.Slot.Sd = (SD_DEVICE_PATH){{MESSAGING_DEVICE_PATH, MSG_SD_DP, {sizeof(SD_DEVICE_PATH), 0}}, 0};
  if (UsesUsb()) {
    const EFI_GUID Guid = MTK_MUSB_HOST_PLATFORM_READY_PROTOCOL_GUID;
    VolumePath.Host.Guid = Guid;
    VolumePath.Slot.Usb = (USB_DEVICE_PATH){{MESSAGING_DEVICE_PATH, MSG_USB_DP, {sizeof(USB_DEVICE_PATH), 0}}, 0, 2};
    UsbIo.UsbGetInterfaceDescriptor = UsbDescriptor;
    Media.RemovableMedia = FALSE;
  }
  VolumePath.Partition = (HARDDRIVE_DEVICE_PATH){
    .Header = {MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP, {sizeof(HARDDRIVE_DEVICE_PATH), 0}},
    .PartitionNumber = 1,
    .PartitionStart = 2048,
    .PartitionSize = Fault == BAD_SD_GEOMETRY ? 0 : 0x8000,
  };
  VolumePath.End = EndPath;
  const UINTN SlotBytes = UsesUsb() ? sizeof(VolumePath.Slot.Usb) : sizeof(VolumePath.Slot.Sd);
  PathPrefix = sizeof(VolumePath.Host) + SlotBytes;
  memcpy(VolumePathBytes, &VolumePath.Host, sizeof(VolumePath.Host));
  memcpy(VolumePathBytes + sizeof(VolumePath.Host), &VolumePath.Slot, SlotBytes);
  memcpy(VolumePathBytes + PathPrefix, &VolumePath.Partition, sizeof(VolumePath.Partition));
  memcpy(VolumePathBytes + PathPrefix + sizeof(VolumePath.Partition), &VolumePath.End, sizeof(VolumePath.End));
  Media.LogicalPartition = TRUE;
  Media.LastBlock = 0x7fff;
  Media.BlockSize = Fault == USB_4K ? T70_DISK_MAX_BLOCK_BYTES : T70_SD_BLOCK_BYTES;
  RawMedia = (EFI_BLOCK_IO_MEDIA){
    .MediaId = 9, .RemovableMedia = !UsesUsb(), .MediaPresent = Fault != SD_NOT_READY,
    .BlockSize = Media.BlockSize, .LastBlock = 0x12345678U
  };
  RawCard.Media = &RawMedia;
  RawCard.ReadBlocks = ReadSdBlock;
  RawReads = UsbProbes = 0;
  Services.LocateDevicePath = LocateSdCard;
  Services.CalculateCrc32 = Crc32;
  Services.HandleProtocol=Protocol;Services.LocateProtocol=Locate;Services.LoadImage=Load;
  Services.StartImage=Start;Services.UnloadImage=Unload;Services.CreateEventEx=Event;
  Services.CloseEvent=Close;Services.SetWatchdogTimer=Watchdog;Services.WaitForEvent=Wait;
  Services.GetMemoryMap = PublishedMap;
  Services.CreateEvent = CreatePoll;
  Services.SetTimer = SetPoll;
  SetKernelFixture();
  Console.ReadKeyStroke=ReadKey;System.ConIn=&Console;
}
int main(int Argc, char **Argv) {
  if (Argc == 3) {
    EFI_STATUS Expected, Actual;
    if (strcmp(Argv[1], "--kernel-only") == 0) Expected = EFI_NOT_FOUND;
    else if (strcmp(Argv[1], "--with-providers") == 0) Expected = EFI_SUCCESS;
    else return 2;
    Reset(OK);
    DiskKernel = fopen(Argv[2], "rb");
    assert(DiskKernel != NULL);
    Actual = CheckKernelComponents(&Fs, mKernelPath);
    assert(fclose(DiskKernel) == 0);
    DiskKernel = NULL;
    assert(Actual == Expected && !LiveAllocations && KernelCloses == 1 && RootCloses == 1);
    puts(Expected == EFI_SUCCESS ? "PASS: preflight found both providers in the linked kernel"
                                 : "PASS: preflight refused the actual kernel-only stage");
    return 0;
  }
  assert(Argc == 1);
  static CONST struct { int Scenario;EFI_STATUS Status;unsigned Load,Start,Boot,Unload,Create,Close; } Cases[]={
    {OK,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {BAD_MAGIC,EFI_NOT_READY,0,0,0,0,0,0},
    {BAD_HANDOFF,EFI_NOT_READY,0,0,0,0,0,0},
    {WRONG_TREE,EFI_NOT_READY,0,0,0,0,0,0},
    {BAD_SIZE,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {BAD_FDT,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {BAD_RESERVATIONS,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {BAD_SEC_MARKER,EFI_NOT_READY,0,0,0,0,0,0},
    {BAD_MAP_VERSION,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {GROW_MAP,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {NO_OWN,EFI_NOT_FOUND,0,0,0,0,0,0},
    {INTERNAL_MEDIA,EFI_ACCESS_DENIED,0,0,0,0,0,0},
    {NO_MEDIA,EFI_ACCESS_DENIED,0,0,0,0,0,0},
    {NO_FS,EFI_NOT_FOUND,0,0,0,0,0,0},
    {NO_KERNEL_FILE,EFI_NOT_FOUND,0,0,0,0,0,0},
    {OPEN_VOLUME_ERROR,EFI_DEVICE_ERROR,0,0,0,0,0,0},
    {NO_PRELINK,EFI_NOT_FOUND,0,0,0,0,0,0},
    {NO_IMAGE4,EFI_NOT_FOUND,0,0,0,0,0,0},
    {NO_AMFI,EFI_NOT_FOUND,0,0,0,0,0,0},
    {MALFORMED_COMMAND,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {TRUNCATED_PRELINK,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {FOREIGN_REMOVABLE,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {SD_NOT_READY,EFI_NO_MEDIA,0,0,0,0,0,0},
    {BAD_SD_GEOMETRY,EFI_COMPROMISED_DATA,0,0,0,0,0,0},
    {WRONG_SD_PARENT,EFI_NOT_READY,0,0,0,0,0,0},
    {SD_READ_ERROR,EFI_DEVICE_ERROR,0,0,0,0,0,0},
    {SD_MEDIA_CHANGED,EFI_MEDIA_CHANGED,0,0,0,0,0,0},
    {DATA_OK,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {DATA_BIG,EFI_BAD_BUFFER_SIZE,1,1,0,1,1,1},
    {DATA_SHORT,EFI_COMPROMISED_DATA,1,1,0,1,1,1},
    {DATA_BAD,EFI_COMPROMISED_DATA,1,1,0,1,1,1},
    {DATA_IO_ERROR,EFI_DEVICE_ERROR,1,1,0,1,1,1},
    {DATA_WRONG_SIZE,EFI_COMPROMISED_DATA,1,1,0,1,1,1},
    {USB_FIXED,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {USB_BAD_CLASS,EFI_UNSUPPORTED,0,0,0,0,0,0},
    {USB_4K,EFI_LOAD_ERROR,1,1,1,1,1,1},
    {EXISTING_LOADER,EFI_ALREADY_STARTED,0,0,0,0,0,0},
    {LOCATE_ERROR,EFI_DEVICE_ERROR,0,0,0,0,0,0},
    {NO_PATH_MEMORY,EFI_OUT_OF_RESOURCES,0,0,0,0,0,0},
    {LOAD_ERROR,EFI_LOAD_ERROR,1,0,0,0,0,0},
    {LOAD_SECURITY,EFI_SECURITY_VIOLATION,1,0,0,1,0,0},
    {EVENT_ERROR,EFI_OUT_OF_RESOURCES,1,0,0,1,1,0},
    {START_ERROR,EFI_LOAD_ERROR,1,1,0,0,1,1},
    {NO_PROTOCOL,EFI_NOT_FOUND,1,1,0,1,1,1},
    {OLD_REVISION,EFI_UNSUPPORTED,1,1,0,1,1,1},
    {NO_BOOT,EFI_UNSUPPORTED,1,1,0,1,1,1},
    {WATCHDOG_ERROR,EFI_DEVICE_ERROR,1,1,0,1,1,1},
    {BOOT_RETURNS_SUCCESS,EFI_ABORTED,1,1,1,1,1,1},
    {UNLOAD_ERROR,EFI_DEVICE_ERROR,1,1,1,1,1,1},
    {NO_GOP,EFI_NOT_FOUND,0,0,0,0,0,0},
    {BAD_PLATFORM,EFI_UNSUPPORTED,0,0,0,0,0,0}
  };
  for (unsigned I=0;I<sizeof(Cases)/sizeof(Cases[0]);I++) {
    CONST CHAR16 *Step;
    Reset(Cases[I].Scenario);EFI_STATUS S=BootXnu((EFI_HANDLE)1, &Step, FALSE);
    assert(Step != NULL);
    if (Fault >= DATA_OK && Fault <= DATA_WRONG_SIZE) {
      assert(DataCloses == 1 && RootCloses == 2 && KernelCloses == 1);
    }
    if (Cases[I].Scenario == GROW_MAP) assert(MapReads == 2);
    if (Cases[I].Scenario >= NO_KERNEL_FILE && Cases[I].Scenario <= TRUNCATED_PRELINK) {
      assert(Same16(Step, L"BSD dependencies (Image4 and AMFI)"));
      assert(RootCloses == (Cases[I].Scenario == OPEN_VOLUME_ERROR ? 0U : 1U));
      assert(KernelCloses == (Cases[I].Scenario <= OPEN_VOLUME_ERROR ? 0U : 1U));
    }
    assert(S==Cases[I].Status && !Halted && !LiveAllocations && !Notify);
    assert(Loads==Cases[I].Load && Starts==Cases[I].Start && Boots==Cases[I].Boot &&
           Unloads==Cases[I].Unload && Creates==Cases[I].Create && Closes==Cases[I].Close);
  }
  // A failed event close must retain application code; an exited firmware must not be called again.
  for (int I=BOOT_RETURNS_AFTER_EXIT;I<=CLOSE_EVENT_ERROR;I++) {
    Reset(I);
    if (setjmp(HaltJump)==0) {
      CONST CHAR16 *Step;
      (void)BootXnu((EFI_HANDLE)1, &Step, FALSE);
      assert(0);
    }
    assert(Halted && Notify && !Unloads && LiveAllocations==1);
    assert(Closes==(I==CLOSE_EVENT_ERROR?1U:0U));
    // Simulate teardown of the isolated test process; production intentionally keeps these alive.
    Exited=FALSE;Notify=NULL;FreePool(LastAllocation);assert(!LiveAllocations);
  }
  Reset(OK);assert(UefiMain((EFI_HANDLE)1,&System)==EFI_ABORTED && Loads==0);
  System.ConIn=NULL;assert(UefiMain((EFI_HANDLE)1,&System)==EFI_NOT_READY && Loads==0);
  // A keyboard X/x and the tablet's short power press (Enter) start the launcher.
  static CONST EFI_INPUT_KEY StartKeys[]={{SCAN_NULL,L'x'},{SCAN_NULL,L'X'},{SCAN_NULL,CHAR_CARRIAGE_RETURN}};
  for (unsigned I=0;I<sizeof(StartKeys)/sizeof(StartKeys[0]);I++) {
    Reset(OK);
    KeyCount = KeyIndex = 0;
    PushKey(StartKeys[I].ScanCode, StartKeys[I].UnicodeChar);
    PushKey(SCAN_NULL, CHAR_CARRIAGE_RETURN);
    PushKey(SCAN_ESC, 0);
    assert(UefiMain((EFI_HANDLE)1, &System) == EFI_LOAD_ERROR);
    assert(Loads == 1 && Starts == 1 && Boots == 1 && !LiveAllocations);
    assert(KeyIndex == KeyCount && PollOpens == 2 && PollCloses == 2);
    assert(StartMessages == 1 && FailureMessages == 1);
  }
  // Volume down leaves the boot menu idle; volume up selects only the USB test.
  Reset(OK);KeyCount=KeyIndex=0;PushKey(SCAN_DOWN,0);PushKey(SCAN_ESC,0);
  assert(UefiMain((EFI_HANDLE)1,&System)==EFI_ABORTED && Loads==0 && UsbProbes==0);
  Reset(USB_FIXED);KeyCount=KeyIndex=0;PushKey(SCAN_UP,0);PushKey(SCAN_ESC,0);
  assert(UefiMain((EFI_HANDLE)1,&System)==EFI_LOAD_ERROR && Loads==0 &&
         RawReads==1 && UsbProbes==1 && KernelCloses==0);
  Reset(OK);KeyCount=KeyIndex=0;PushKey(SCAN_NULL,L'u');PushKey(SCAN_ESC,0);
  assert(UefiMain((EFI_HANDLE)1,&System)==EFI_UNSUPPORTED && Loads==0 && UsbProbes==0);
  // Input arrives on a later poll even without a WaitForKey event.
  Reset(BAD_HANDOFF);
  Console.WaitForKey = NULL;
  KeyCount = KeyIndex = 0;
  EmptyPolls = 2;
  PushKey(SCAN_NULL, CHAR_CARRIAGE_RETURN);
  PushKey(SCAN_NULL, 0x1b);
  assert(UefiMain((EFI_HANDLE)1, &System) == EFI_NOT_READY && Loads == 0);
  assert(PollWaits == 4 && KeyIndex == KeyCount && PollCloses == 2);
  assert(StartMessages == 1 && FailureMessages == 1);

  Reset(OK);
  PollSetupStatus = EFI_DEVICE_ERROR;
  assert(UefiMain((EFI_HANDLE)1, &System) == EFI_DEVICE_ERROR && Loads == 0);
  assert(PollOpens == 1 && PollCloses == 1 && PollWaits == 0);
  puts("PASS: 64 launcher cases (Data seed, runtime DT, external volume, USB and SD handoff, loader lifecycle, exit guard, console polling, visible failure)");
  return 0;
}
