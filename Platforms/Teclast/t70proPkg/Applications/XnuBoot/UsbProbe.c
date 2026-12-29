// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "UsbProbe.h"
#include "../../Xnu/Drivers/T70ExternalStorage/T70UsbDisk.h"
#include <Library/ArmGenericTimerCounterLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Uefi/UefiGpt.h>

#define PROBE_GPT_ENTRIES 128U
#define PROBE_BYTES (PROBE_GPT_ENTRIES * sizeof(EFI_PARTITION_ENTRY) + T70_DISK_MAX_BLOCK_BYTES)
#define MAX_MAP_BYTES (2U * 1024U * 1024U)
#define TIMER_TICKS_PER_US 13U

typedef struct {
  UINT32 FirstLba;
  UINT32 Blocks;
  UINT32 Crc;
} PROBE_RANGE;

typedef struct {
  volatile UINT32 *Pixels;
  UINT32 Width;
  UINT32 Height;
  UINT32 Pitch;
} PROBE_DISPLAY;

typedef enum {
  ProbeExit, ProbeHandoff, ProbeDisk, ProbeEfi, ProbeOs, ProbeSystemOs, ProbeCount
} PROBE_STEP;

STATIC VOID MarkStep(CONST PROBE_DISPLAY *Display, PROBE_STEP Step, UINT32 Color)
{
  const UINT32 Size = 46;
  const UINT32 Pitch = 60;
  const UINT32 StartX = (Display->Width - ProbeCount * Pitch) / 2 + Step * Pitch;
  const UINT32 StartY = Display->Height - 104;
  for (UINT32 Y = 0; Y < Size; ++Y) {
    volatile UINT32 *Row = Display->Pixels + (StartY + Y) * Display->Pitch + StartX;
    for (UINT32 X = 0; X < Size; ++X) {
      Row[X] = Color;
    }
  }
  ArmDataSynchronizationBarrier();
}

STATIC VOID FinishStep(CONST PROBE_DISPLAY *Display, PROBE_STEP Step, BOOLEAN Passed)
{
  MarkStep(Display, Step, Passed ? 0xff20ff20U : 0xffffffffU);
  if (!Passed) {
    // Draw a black X so the failed step is visible in a grayscale photo as well.
    const UINT32 Size = 46;
    const UINT32 X = (Display->Width - ProbeCount * 60) / 2 + Step * 60;
    const UINT32 Y = Display->Height - 104;
    for (UINT32 I = 4; I < Size - 4; ++I) {
      volatile UINT32 *Row = Display->Pixels + (Y + I) * Display->Pitch + X;
      Row[I - 1] = Row[I] = Row[I + 1] = 0;
      Row[Size - I - 2] = Row[Size - I - 1] = Row[Size - I] = 0;
    }
    ArmDataSynchronizationBarrier();
    CpuDeadLoop();
  }
}

STATIC EFI_STATUS ReadBeforeExit(CONST T70_EXTERNAL_MEDIA *Media, UINT32 FirstLba, UINT32 Blocks, VOID *Data)
{
  EFI_BLOCK_IO_MEDIA *Live = Media->Io->Media;
  if (!Live->MediaPresent || Live->MediaId != Media->MediaId ||
      Live->BlockSize != Media->BlockSize || Live->LastBlock != Media->LastBlock) {
    return EFI_MEDIA_CHANGED;
  }
  if (Blocks == 0 || FirstLba > Media->LastBlock ||
      Blocks - 1 > Media->LastBlock - FirstLba || Blocks > PROBE_BYTES / Media->BlockSize) {
    return EFI_COMPROMISED_DATA;
  }
  return Media->Io->ReadBlocks(Media->Io, Media->MediaId, FirstLba,
                               Blocks * Media->BlockSize, Data);
}

STATIC EFI_STATUS PrepareRanges(CONST T70_EXTERNAL_MEDIA *Media, VOID *Buffer, PROBE_RANGE Ranges[3])
{
  STATIC CONST EFI_GUID Apfs = {0x7c3457ef, 0x0000, 0x11aa, {0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac}};
  EFI_PARTITION_TABLE_HEADER *Header = Buffer;
  EFI_STATUS Status = ReadBeforeExit(Media, 1, 1, Header);
  if (EFI_ERROR(Status)) return Status;

  if (Header->Header.Signature != EFI_PTAB_HEADER_ID ||
      Header->Header.HeaderSize < sizeof(*Header) || Header->Header.HeaderSize > Media->BlockSize ||
      Header->MyLBA != 1 || Header->AlternateLBA != Media->LastBlock ||
      Header->FirstUsableLBA > Header->LastUsableLBA || Header->LastUsableLBA >= Header->AlternateLBA ||
      Header->PartitionEntryLBA < 2 || Header->PartitionEntryLBA >= Header->FirstUsableLBA ||
      Header->NumberOfPartitionEntries == 0 || Header->NumberOfPartitionEntries > PROBE_GPT_ENTRIES ||
      Header->SizeOfPartitionEntry != sizeof(EFI_PARTITION_ENTRY)) {
    return EFI_COMPROMISED_DATA;
  }
  const UINT32 HeaderCrc = Header->Header.CRC32;
  Header->Header.CRC32 = 0;
  if (CalculateCrc32(Header, Header->Header.HeaderSize) != HeaderCrc) return EFI_CRC_ERROR;

  const UINT32 EntryCount = Header->NumberOfPartitionEntries;
  const UINT32 TableCrc = Header->PartitionEntryArrayCRC32;
  const UINT32 TableBytes = EntryCount * sizeof(EFI_PARTITION_ENTRY);
  const UINT32 TableBlocks = (TableBytes + Media->BlockSize - 1) / Media->BlockSize;
  const EFI_LBA First = Header->FirstUsableLBA, Last = Header->LastUsableLBA;
  if (TableBlocks > First - Header->PartitionEntryLBA) return EFI_COMPROMISED_DATA;
  Status = ReadBeforeExit(Media, (UINT32)Header->PartitionEntryLBA, TableBlocks, Buffer);
  if (EFI_ERROR(Status)) return Status;
  if (CalculateCrc32(Buffer, TableBytes) != TableCrc) return EFI_CRC_ERROR;

  const EFI_PARTITION_ENTRY *Entries = Buffer;
  Ranges[0] = (PROBE_RANGE){Media->ProbeLba, 1, Media->ProbeCrc};
  for (UINT32 I = 0; I < EntryCount; ++I) {
    const EFI_PARTITION_ENTRY *Entry = &Entries[I];
    if (CompareMem(&Entry->PartitionTypeGUID, &Apfs, sizeof(Apfs)) != 0) continue;
    UINT32 Index;
    if (CompareMem(Entry->PartitionName, L"OS", sizeof(L"OS")) == 0) {
      Index = 1;
    } else if (CompareMem(Entry->PartitionName, L"SystemOS", sizeof(L"SystemOS")) == 0) {
      Index = 2;
    } else {
      continue;
    }
    const UINT32 Blocks = T70_DISK_MAX_BLOCK_BYTES / Media->BlockSize;
    if (Ranges[Index].Blocks != 0 || Entry->StartingLBA < First || Entry->EndingLBA > Last ||
        Entry->EndingLBA < Entry->StartingLBA ||
        Blocks - 1 > Entry->EndingLBA - Entry->StartingLBA) return EFI_COMPROMISED_DATA;
    Ranges[Index].FirstLba = (UINT32)Entry->StartingLBA;
    Ranges[Index].Blocks = Blocks;
  }

  for (UINT32 I = 1; I <= 2; ++I) {
    if (Ranges[I].Blocks == 0) return EFI_NOT_FOUND;
    Status = ReadBeforeExit(Media, Ranges[I].FirstLba, Ranges[I].Blocks, Buffer);
    if (EFI_ERROR(Status)) return Status;
    if (CompareMem((UINT8 *)Buffer + 32, "NXSB", 4) != 0) return EFI_COMPROMISED_DATA;
    Ranges[I].Crc = CalculateCrc32(Buffer, T70_DISK_MAX_BLOCK_BYTES);
  }
  if (Media->Io->Media->MediaId != Media->MediaId) return EFI_MEDIA_CHANGED;
  return EFI_SUCCESS;
}

STATIC int Read8(void *P, uint32_t Offset, uint8_t *Value)
{
  *Value = MmioRead8((UINTN)P + Offset);
  return 1;
}

STATIC int Read16(void *P, uint32_t Offset, uint16_t *Value)
{
  *Value = MmioRead16((UINTN)P + Offset);
  return 1;
}

STATIC int Read32(void *P, uint32_t Offset, uint32_t *Value)
{
  *Value = MmioRead32((UINTN)P + Offset);
  return 1;
}

STATIC int Write8(void *P, uint32_t Offset, uint8_t Value)
{
  MmioWrite8((UINTN)P + Offset, Value);
  return 1;
}

STATIC int Write16(void *P, uint32_t Offset, uint16_t Value)
{
  MmioWrite16((UINTN)P + Offset, Value);
  return 1;
}

STATIC int Write32(void *P, uint32_t Offset, uint32_t Value)
{
  MmioWrite32((UINTN)P + Offset, Value);
  return 1;
}

STATIC uint64_t Now(void *P)
{
  (VOID)P;
  return ArmGenericTimerGetSystemCount() / TIMER_TICKS_PER_US;
}

STATIC void Delay(void *P, uint32_t Us)
{
  (VOID)P;
  const UINT64 Start = ArmGenericTimerGetSystemCount();
  while (ArmGenericTimerGetSystemCount() - Start < (UINT64)Us * TIMER_TICKS_PER_US) {
    CpuPause();
  }
}

STATIC int Lock(void *P) { (VOID)P; return 1; }
STATIC void Unlock(void *P) { (VOID)P; }

STATIC VOID RunAfterExit(CONST PROBE_DISPLAY *Display, CONST T70_EXTERNAL_MEDIA *Media,
                         CONST PROBE_RANGE Ranges[3], VOID *Buffer)
{
  ArmDisableInterrupts();
  FinishStep(Display, ProbeExit, TRUE);

  MUSB_HOST_CONFIG Config;
  UINT16 Port, Changes;
  uint32_t Words[T70_USB_HANDOFF_WORDS];
  const UINTN Address = T70_USB_HANDOFF_PAGE + T70_USB_HANDOFF_OFFSET;
  const UINT64 Magic = MmioRead64(T70_USB_HANDOFF_PAGE);
  for (UINT32 I = 0; I < T70_USB_HANDOFF_WORDS; ++I) {
    Words[I] = MmioRead32(Address + I * sizeof(UINT32));
  }
  FinishStep(Display, ProbeHandoff, Magic == T70_USB_HANDOFF_MAGIC && MmioRead32(Address) == Words[0] &&
    T70UsbDecodeFirmwareRecord(Words, &Config, &Port, &Changes));

  MUSB_HOST Host = {0};
  T70_USB_DISK Disk = {0};
  const MUSB_HOST_IO Io = {(VOID *)(UINTN)T70_USB_MUSB_BASE, T70_USB_MUSB_SIZE,
    Read8, Read16, Read32, Write8, Write16, Write32, Now, Delay, Lock, Unlock, NULL};
  MUSB_STATUS Status = MusbHostInitialize(&Host, &Io, &Config);
  if (Status == MusbOk) Status = MusbHostAdoptPortState(&Host, Port, Changes);
  if (Status == MusbOk) Status = MusbHostSetState(&Host, MUSB_HOST_STATE_OPERATIONAL);
  if (Status == MusbOk) {
    Status = T70UsbDiskAttach(&Disk, &Host, (UINT8)Media->HubPort, (UINT8)Media->Interface, Buffer);
  }
  FinishStep(Display, ProbeDisk, Status == MusbOk && Disk.LastLba == Media->LastBlock &&
                                     Disk.BlockBytes == Media->BlockSize);

  for (UINT32 I = 0; I < 3; ++I) {
    const PROBE_RANGE *Range = &Ranges[I];
    Status = T70UsbDiskRead(&Disk, Range->FirstLba, (UINT16)Range->Blocks, Buffer, PROBE_BYTES);
    FinishStep(Display, (PROBE_STEP)(ProbeEfi + I),
      Status == MusbOk && CalculateCrc32(Buffer, Range->Blocks * Media->BlockSize) == Range->Crc);
  }

  CpuDeadLoop();
}

EFI_STATUS T70RunUsbProbe(EFI_HANDLE Image, CONST EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
                          CONST T70_EXTERNAL_MEDIA *Media)
{
  if (!Gop || !Gop->Mode || !Gop->Mode->Info || !Media || Media->Kind != T70_DISK_USB ||
      (Media->BlockSize != 512 && Media->BlockSize != 4096)) return EFI_UNSUPPORTED;

  // The caller already validated these GOP dimensions and the reserved framebuffer.
  const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info = Gop->Mode->Info;
  const PROBE_DISPLAY Display = {(VOID *)(UINTN)Gop->Mode->FrameBufferBase,
    Info->HorizontalResolution, Info->VerticalResolution, Info->PixelsPerScanLine};
  if (Display.Width < 400 || Display.Height < 320) return EFI_UNSUPPORTED;

  VOID *Buffer = AllocatePool(PROBE_BYTES);
  if (!Buffer) return EFI_OUT_OF_RESOURCES;
  PROBE_RANGE Ranges[3] = {0};
  EFI_STATUS Status = PrepareRanges(Media, Buffer, Ranges);
  EFI_MEMORY_DESCRIPTOR *Map = NULL;
  if (EFI_ERROR(Status)) goto BeforeExitFailure;

  Print(L"UEFI read test passed. Testing the same USB after ExitBootServices.\r\n"
        L"Six boxes, left to right: exit, handoff, disk, EFI, OS, SystemOS.\r\n"
        L"Green = passed. X = failed. Hold Power to restart after the result.\r\n");
  for (PROBE_STEP Step = ProbeExit; Step < ProbeCount; ++Step) {
    MarkStep(&Display, Step, 0xff4a4a4aU);
  }
  Status = gBS->SetWatchdogTimer(0, 0, 0, NULL);
  if (EFI_ERROR(Status)) goto BeforeExitFailure;

  UINTN Bytes = 0, Key, Stride = 0;
  UINT32 Version;
  Status = gBS->GetMemoryMap(&Bytes, NULL, &Key, &Stride, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL || Stride < sizeof(EFI_MEMORY_DESCRIPTOR) ||
      Stride > MAX_MAP_BYTES / 16 || Bytes > MAX_MAP_BYTES - Stride * 16) {
    Status = EFI_COMPROMISED_DATA;
    goto BeforeExitFailure;
  }

  const UINTN Capacity = Bytes + Stride * 16;
  Map = AllocatePool(Capacity);
  if (!Map) {
    Status = EFI_OUT_OF_RESOURCES;
    goto BeforeExitFailure;
  }
  for (UINT32 Attempt = 0; Attempt < 2; ++Attempt) {
    Bytes = Capacity;
    Status = gBS->GetMemoryMap(&Bytes, Map, &Key, &Stride, &Version);
    if (EFI_ERROR(Status)) {
      if (Attempt == 0) goto BeforeExitFailure;
      break;
    }
    Status = gBS->ExitBootServices(Image, Key);
    if (!EFI_ERROR(Status)) {
      RunAfterExit(&Display, Media, Ranges, Buffer);
      CpuDeadLoop();
    }
    if (Status != EFI_INVALID_PARAMETER) break;
  }
  // Following an ExitBootServices attempt, the firmware may already be partially shut down.
  FinishStep(&Display, ProbeExit, FALSE);
  CpuDeadLoop();

BeforeExitFailure:
  if (Map) FreePool(Map);
  FreePool(Buffer);
  return Status;
}
