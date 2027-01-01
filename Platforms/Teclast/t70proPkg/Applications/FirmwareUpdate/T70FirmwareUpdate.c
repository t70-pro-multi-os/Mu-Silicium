// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <IndustryStandard/Scsi.h>
#include <Library/BaseCryptLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MtkPmic.h>
#include <Protocol/MtkPmicGauge.h>
#include <Protocol/ScsiIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/StockPowerReadOnly.h>
#include <Protocol/T70UfsReadOnlyBlockIoDiagnostics.h>

#include "../../Library/T70SdEsp.h"

#define UPDATE_DIR        L"\\EFI\\T70BootB"
#define UPDATE_IMAGE      UPDATE_DIR L"\\boot_b.img"
#define UPDATE_HASHES     UPDATE_DIR L"\\BootB.sha256"
#define UPDATE_BACKUP     UPDATE_DIR L"\\BootB.previous.img"
#define UFS_BLOCK_BYTES   4096U
#define BOOT_BYTES        0x4000000U
#define BOOT_A_LBA        (0x2AA00000U / UFS_BLOCK_BYTES)
#define BOOT_B_LBA        (0x4CA00000U / UFS_BLOCK_BYTES)
#define BOOT_BLOCKS       (BOOT_BYTES / UFS_BLOCK_BYTES)
#define TRANSFER_BYTES    (128U * 1024U)
#define HASH_BYTES        32U
#define HASH_TEXT_BYTES   (2U * HASH_BYTES)
#define HASH_FILE_BYTES   (2U * (HASH_TEXT_BYTES + 1U))

typedef struct {
  EFI_BLOCK_IO_PROTOCOL *Block;
  EFI_SCSI_IO_PROTOCOL  *Scsi;
  UINT8                 *Transfer;
  UINT8                 *Sense;
} UPDATE_TARGET;

STATIC CONST EFI_GUID mUfsDiagnosticsGuid = T70_UFS_READ_ONLY_BLOCK_IO_DIAGNOSTICS_GUID;
// Exact readback of the installed development slot on the recovery target.
STATIC CONST UINT8 mDevelopmentRecoveryBase[HASH_BYTES] = {
  0x5a, 0xc6, 0xa1, 0x70, 0x3e, 0x2a, 0x05, 0x53,
  0x9b, 0x55, 0x31, 0x66, 0xb9, 0xda, 0x75, 0x0b,
  0xcf, 0x92, 0x80, 0xe6, 0x2c, 0x1b, 0xe2, 0x02,
  0xac, 0x0c, 0x7e, 0x83, 0xe4, 0x75, 0x3c, 0x09
};


STATIC
EFI_HANDLE
FindPartition (
  IN EFI_HANDLE  Parent,
  IN CHAR16      *Name,
  IN EFI_LBA     Start
  )
{
  EFI_HANDLE                  *Handles;
  EFI_HANDLE                  Found;
  EFI_HANDLE                  CandidateParent;
  EFI_PARTITION_INFO_PROTOCOL *Info;
  EFI_DEVICE_PATH_PROTOCOL    *Path;
  HARDDRIVE_DEVICE_PATH       *Hd;
  UINTN                       Count;
  UINTN                       Index;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  Found = NULL;
  for (Index = 0; Index < Count; Index++) {
    Path = DevicePathFromHandle (Handles[Index]);
    if (Path == NULL ||
        EFI_ERROR (gBS->LocateDevicePath (&gEfiScsiIoProtocolGuid, &Path, &CandidateParent)) ||
        CandidateParent != Parent) {
      continue;
    }

    if (!T70EspPathNode (Path, MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP, sizeof (*Hd)) ||
        !IsDevicePathEnd (NextDevicePathNode (Path))) {
      continue;
    }

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
        Info->Type != PARTITION_TYPE_GPT ||
        StrnCmp (Info->Info.Gpt.PartitionName, Name, ARRAY_SIZE (Info->Info.Gpt.PartitionName)) != 0) {
      continue;
    }

    Hd = (HARDDRIVE_DEVICE_PATH *)Path;
    if (Found != NULL || Info->Info.Gpt.StartingLBA != Start ||
        Info->Info.Gpt.EndingLBA != Start + BOOT_BLOCKS - 1 ||
        Hd->PartitionStart != Start || Hd->PartitionSize != BOOT_BLOCKS ||
        Hd->MBRType != MBR_TYPE_EFI_PARTITION_TABLE_HEADER || Hd->SignatureType != SIGNATURE_TYPE_GUID ||
        !CompareGuid ((EFI_GUID *)Hd->Signature, &Info->Info.Gpt.UniquePartitionGUID)) {
      Found = NULL;
      break;
    }
    Found = Handles[Index];
  }

  FreePool (Handles);
  return Found;
}

STATIC
EFI_STATUS
OpenTarget (
  OUT UPDATE_TARGET *Target
  )
{
  T70_UFS_READ_ONLY_BLOCK_IO_DIAGNOSTICS *Diagnostics;
  EFI_HANDLE                            Parent;
  EFI_HANDLE                            Partition;
  UINTN                                 Index;
  UINTN                                 Align;
  EFI_GUID                              Guid = mUfsDiagnosticsGuid;

  if (EFI_ERROR (gBS->LocateProtocol (&Guid, NULL, (VOID **)&Diagnostics)) ||
      Diagnostics->Version != T70_UFS_READ_ONLY_BLOCK_IO_DIAGNOSTICS_VERSION ||
      Diagnostics->Count > ARRAY_SIZE (Diagnostics->Records) || Diagnostics->Dropped != 0) {
    return EFI_UNSUPPORTED;
  }

  Parent = NULL;
  for (Index = 0; Index < Diagnostics->Count; Index++) {
    CONST T70_UFS_READ_ONLY_BLOCK_IO_DIAGNOSTIC_RECORD *Record = &Diagnostics->Records[Index];

    if (Record->StartStage != T70UfsDiagStageReady || Record->Lun != 2 ||
        Record->BlockSize != UFS_BLOCK_BYTES || Record->LastBlock < BOOT_B_LBA + BOOT_BLOCKS - 1) {
      continue;
    }
    if (Parent != NULL) {
      return EFI_DEVICE_ERROR;
    }
    Parent = Record->Controller;
  }

  if (Parent == NULL || FindPartition (Parent, L"boot_a", BOOT_A_LBA) == NULL) {
    return EFI_NOT_FOUND;
  }
  Partition = FindPartition (Parent, L"boot_b", BOOT_B_LBA);
  if (Partition == NULL ||
      EFI_ERROR (gBS->HandleProtocol (Partition, &gEfiBlockIoProtocolGuid, (VOID **)&Target->Block)) ||
      EFI_ERROR (gBS->HandleProtocol (Parent, &gEfiScsiIoProtocolGuid, (VOID **)&Target->Scsi))) {
    return EFI_NOT_FOUND;
  }

  if (!Target->Block->Media->MediaPresent || !Target->Block->Media->LogicalPartition ||
      !Target->Block->Media->ReadOnly || Target->Block->Media->BlockSize != UFS_BLOCK_BYTES ||
      Target->Block->Media->LastBlock != BOOT_BLOCKS - 1) {
    return EFI_UNSUPPORTED;
  }

  Align = MAX (Target->Scsi->IoAlign, Target->Block->Media->IoAlign);
  if (Align > EFI_PAGE_SIZE || (Align != 0 && (Align & (Align - 1)) != 0)) {
    return EFI_UNSUPPORTED;
  }
  Target->Transfer = AllocatePages (EFI_SIZE_TO_PAGES (TRANSFER_BYTES));
  Target->Sense = AllocatePages (1);
  return Target->Transfer != NULL && Target->Sense != NULL ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}

STATIC
EFI_STATUS
WriteTarget (
  IN UPDATE_TARGET *Target,
  IN UINTN         Offset,
  IN UINTN         Bytes,
  IN CONST UINT8   *Data
  )
{
  UINT8                           Cdb[16];
  EFI_SCSI_IO_SCSI_REQUEST_PACKET Packet;
  EFI_STATUS                      Status;

  if (Offset >= BOOT_BYTES || Offset % UFS_BLOCK_BYTES != 0 || Bytes == 0 ||
      Bytes % UFS_BLOCK_BYTES != 0 || Bytes > BOOT_BYTES - Offset ||
      (Data != NULL && Bytes > TRANSFER_BYTES)) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (Cdb, sizeof (Cdb));
  ZeroMem (&Packet, sizeof (Packet));
  Packet.Timeout = 5U * 1000U * 1000U * 10U;
  Packet.SenseData = Target->Sense;
  Packet.SenseDataLength = 32;
  Packet.Cdb = Cdb;
  if (Data == NULL) {
    // Flush only the fixed boot_b range without flushing unrelated writes.
    Cdb[0] = 0x35; // SYNCHRONIZE CACHE (10)
    WriteUnaligned32 ((UINT32 *)(Cdb + 2), SwapBytes32 (BOOT_B_LBA));
    WriteUnaligned16 ((UINT16 *)(Cdb + 7), SwapBytes16 ((UINT16)(Bytes / UFS_BLOCK_BYTES)));
    Packet.CdbLength = 10;
    Packet.DataDirection = EFI_SCSI_IO_DATA_DIRECTION_READ;
  } else {
    Cdb[0] = EFI_SCSI_OP_WRITE16;
    WriteUnaligned64 ((UINT64 *)(Cdb + 2), SwapBytes64 (BOOT_B_LBA + Offset / UFS_BLOCK_BYTES));
    WriteUnaligned32 ((UINT32 *)(Cdb + 10), SwapBytes32 ((UINT32)(Bytes / UFS_BLOCK_BYTES)));
    CopyMem (Target->Transfer, Data, Bytes);
    Packet.CdbLength = sizeof (Cdb);
    Packet.DataDirection = EFI_SCSI_IO_DATA_DIRECTION_WRITE;
    Packet.OutDataBuffer = Target->Transfer;
    Packet.OutTransferLength = (UINT32)Bytes;
  }

  Status = Target->Scsi->ExecuteScsiCommand (Target->Scsi, &Packet, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Packet.HostAdapterStatus != EFI_SCSI_IO_STATUS_HOST_ADAPTER_OK ||
      Packet.TargetStatus != EFI_SCSI_IO_STATUS_TARGET_GOOD ||
      (Data != NULL && Packet.OutTransferLength != Bytes)) {
    return EFI_DEVICE_ERROR;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadTarget (
  IN UPDATE_TARGET *Target,
  IN UINTN         Offset,
  IN UINTN         Bytes
  )
{
  if (Offset >= BOOT_BYTES || Offset % UFS_BLOCK_BYTES != 0 || Bytes == 0 ||
      Bytes % UFS_BLOCK_BYTES != 0 || Bytes > TRANSFER_BYTES || Bytes > BOOT_BYTES - Offset) {
    return EFI_INVALID_PARAMETER;
  }
  return Target->Block->ReadBlocks (Target->Block, Target->Block->Media->MediaId,
                                   Offset / UFS_BLOCK_BYTES, Bytes, Target->Transfer);
}

STATIC
EFI_STATUS
ImageFileSize (
  IN  EFI_FILE_PROTOCOL *File,
  OUT UINTN             *Bytes
  )
{
  UINT64        Buffer[128];
  EFI_FILE_INFO *Info = (EFI_FILE_INFO *)Buffer;
  EFI_STATUS    Status;
  UINTN         InfoSize = sizeof (Buffer);

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Info->FileSize < 3U * UFS_BLOCK_BYTES || Info->FileSize > BOOT_BYTES ||
      Info->FileSize % UFS_BLOCK_BYTES != 0 || (Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  *Bytes = (UINTN)Info->FileSize;
  return EFI_SUCCESS;
}

// A NULL file selects the already identified boot_b partition.
STATIC
EFI_STATUS
ReadImageBlock (
  IN  EFI_FILE_PROTOCOL *File OPTIONAL,
  IN  UPDATE_TARGET     *Target,
  IN  UINTN             Offset,
  IN  UINTN             Bytes,
  OUT UINT8             *Buffer
  )
{
  EFI_STATUS Status;
  UINTN      ReadSize = Bytes;

  if (File == NULL) {
    Status = ReadTarget (Target, Offset, Bytes);
    if (!EFI_ERROR (Status)) {
      CopyMem (Buffer, Target->Transfer, Bytes);
    }
    return Status;
  }
  Status = File->SetPosition (File, Offset);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = File->Read (File, &ReadSize, Buffer);
  return !EFI_ERROR (Status) && ReadSize != Bytes ? EFI_BAD_BUFFER_SIZE : Status;
}

STATIC
EFI_STATUS
HashImage (
  IN  EFI_FILE_PROTOCOL *File OPTIONAL,
  IN  UPDATE_TARGET     *Target,
  IN  UINTN             ImageBytes,
  IN  UINT8             *Scratch,
  OUT UINT8             *Digest
  )
{
  VOID       *Context;
  EFI_STATUS Status;
  UINTN      Offset;
  UINTN      Bytes;

  Context = AllocatePool (Sha256GetContextSize ());
  if (Context == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = EFI_DEVICE_ERROR;
  if (Sha256Init (Context)) {
    for (Offset = 0; Offset < ImageBytes; Offset += Bytes) {
      Bytes = MIN (TRANSFER_BYTES, ImageBytes - Offset);
      Status = ReadImageBlock (File, Target, Offset, Bytes, Scratch);
      if (EFI_ERROR (Status)) {
        break;
      }
      if (!Sha256Update (Context, Scratch, Bytes)) {
        Status = EFI_DEVICE_ERROR;
        break;
      }
    }
    if (!EFI_ERROR (Status) && !Sha256Final (Context, Digest)) {
      Status = EFI_DEVICE_ERROR;
    }
  }
  FreePool (Context);
  return Status;
}

STATIC
EFI_STATUS
VerifyImageHash (
  IN EFI_FILE_PROTOCOL *File OPTIONAL,
  IN UPDATE_TARGET     *Target,
  IN UINTN             ImageBytes,
  IN UINT8             *Scratch,
  IN CONST UINT8       *ExpectedHash
  )
{
  UINT8      Digest[HASH_BYTES];
  EFI_STATUS Status;

  Status = HashImage (File, Target, ImageBytes, Scratch, Digest);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return CompareMem (Digest, ExpectedHash, HASH_BYTES) == 0 ? EFI_SUCCESS : EFI_COMPROMISED_DATA;
}

STATIC
EFI_STATUS
CheckPartitionTail (
  IN UPDATE_TARGET  *Target,
  IN UINTN          ImageBytes
  )
{
  UINTN      Offset;
  UINTN      Index;
  UINTN      Bytes;
  EFI_STATUS Status;

  // A raw development image can be updated only when the rest of boot_b is erased.
  for (Offset = ImageBytes; Offset < BOOT_BYTES; Offset += Bytes) {
    Bytes = MIN (TRANSFER_BYTES, BOOT_BYTES - Offset);
    Status = ReadTarget (Target, Offset, Bytes);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    for (Index = 0; Index < Bytes; Index++) {
      if (Target->Transfer[Index] != 0 && Target->Transfer[Index] != 0xFF) {
        return EFI_INCOMPATIBLE_VERSION;
      }
    }
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadExactFile (
  IN  EFI_FILE_PROTOCOL *Root,
  IN  CHAR16            *Path,
  OUT VOID              *Buffer,
  IN  UINTN             Expected
  )
{
  EFI_FILE_PROTOCOL *File;
  EFI_STATUS        Status;
  UINTN             ReadSize;
  UINT8             Extra;

  Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  ReadSize = Expected;
  Status = File->Read (File, &ReadSize, Buffer);
  if (!EFI_ERROR (Status)) {
    if (ReadSize != Expected) {
      Status = EFI_BAD_BUFFER_SIZE;
    } else {
      ReadSize = sizeof (Extra);
      Status = File->Read (File, &ReadSize, &Extra);
      if (!EFI_ERROR (Status) && ReadSize != 0) {
        Status = EFI_BAD_BUFFER_SIZE;
      }
    }
  }
  File->Close (File);
  return Status;
}

STATIC
BOOLEAN
ParseHash (
  IN  CONST UINT8 *Text,
  OUT UINT8       *Hash
  )
{
  UINTN Index;

  ZeroMem (Hash, HASH_BYTES);
  for (Index = 0; Index < HASH_TEXT_BYTES; Index++) {
    UINT8 Character = Text[Index];
    UINT8 Digit;

    if (Character >= '0' && Character <= '9') {
      Digit = Character - '0';
    } else if (Character >= 'a' && Character <= 'f') {
      Digit = Character - 'a' + 10;
    } else {
      return FALSE;
    }
    Hash[Index / 2] = (UINT8)(Hash[Index / 2] * 16 + Digit);
  }
  return Text[HASH_TEXT_BYTES] == '\n';
}

STATIC
BOOLEAN
HasDevelopmentFooter (
  IN     EFI_FILE_PROTOCOL *File OPTIONAL,
  IN     UPDATE_TARGET     *Target,
  IN     UINTN             PayloadBytes,
  IN OUT UINT8             *Scratch
  )
{
  CONST UINT8 *Footer = Scratch + UFS_BLOCK_BYTES - 64U;
  UINT64      Offset;
  UINT64      Size;

  if (EFI_ERROR (ReadImageBlock (File, Target, BOOT_BYTES - UFS_BLOCK_BYTES, UFS_BLOCK_BYTES, Scratch)) ||
      CompareMem (Footer, "AVBf", 4) != 0 ||
      SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)(Footer + 4))) != 1 ||
      ReadUnaligned32 ((CONST UINT32 *)(Footer + 8)) != 0 ||
      SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)(Footer + 12))) != PayloadBytes) {
    return FALSE;
  }

  Offset = SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)(Footer + 20)));
  Size = SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)(Footer + 28)));
  if (Offset < PayloadBytes || Offset % UFS_BLOCK_BYTES != 0 || Offset > BOOT_BYTES - UFS_BLOCK_BYTES ||
      Size < 256 || Size > 65536 || Size > BOOT_BYTES - 64U - Offset ||
      EFI_ERROR (ReadImageBlock (File, Target, (UINTN)Offset, UFS_BLOCK_BYTES, Scratch))) {
    return FALSE;
  }

  return CompareMem (Scratch, "AVB0", 4) == 0 &&
         ReadUnaligned64 ((CONST UINT64 *)(Scratch + 12)) == 0 &&
         SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)(Scratch + 20))) == Size - 256 &&
         ReadUnaligned32 ((CONST UINT32 *)(Scratch + 28)) == 0 &&
         ReadUnaligned64 ((CONST UINT64 *)(Scratch + 112)) == 0 &&
         ReadUnaligned32 ((CONST UINT32 *)(Scratch + 120)) == 0 &&
         ReadUnaligned32 ((CONST UINT32 *)(Scratch + 124)) == 0;
}

STATIC
BOOLEAN
IsExpectedLayout (
  IN     EFI_FILE_PROTOCOL *File OPTIONAL,
  IN     UPDATE_TARGET     *Target,
  IN     UINTN             ImageBytes,
  IN OUT UINT8             *Scratch
  )
{
  UINT32 KernelBytes;
  UINTN  PayloadBytes;

  if (EFI_ERROR (ReadImageBlock (File, Target, 0, UFS_BLOCK_BYTES, Scratch)) ||
      CompareMem (Scratch, "ANDROID!", 8) != 0 ||
      ReadUnaligned32 ((CONST UINT32 *)(Scratch + 12)) != 0 ||
      ReadUnaligned32 ((CONST UINT32 *)(Scratch + 20)) != 1584 ||
      ReadUnaligned32 ((CONST UINT32 *)(Scratch + 40)) != 4 ||
      ReadUnaligned32 ((CONST UINT32 *)(Scratch + 1580)) != UFS_BLOCK_BYTES) {
    return FALSE;
  }
  KernelBytes = ReadUnaligned32 ((CONST UINT32 *)(Scratch + 8));
  if (KernelBytes == 0) {
    return FALSE;
  }
  PayloadBytes = ALIGN_VALUE ((UINTN)KernelBytes, UFS_BLOCK_BYTES) + 2U * UFS_BLOCK_BYTES;
  return ImageBytes == BOOT_BYTES
         ? HasDevelopmentFooter (File, Target, PayloadBytes, Scratch)
         : PayloadBytes == ImageBytes;
}

STATIC
EFI_STATUS
BackupTarget (
  IN  EFI_FILE_PROTOCOL *Root,
  IN  UPDATE_TARGET     *Target,
  IN  UINTN             ImageBytes,
  IN  CONST UINT8       *OldHash,
  IN  UINT8             *Scratch,
  OUT EFI_FILE_PROTOCOL **Backup
  )
{
  EFI_FILE_PROTOCOL *File;
  EFI_STATUS        Status;
  UINTN             Bytes;
  UINTN             Offset;
  UINTN             Size;

  Status = Root->Open (Root, &File, UPDATE_BACKUP, EFI_FILE_MODE_READ, 0);
  if (Status == EFI_NOT_FOUND) {
    Status = Root->Open (Root, &File, UPDATE_BACKUP,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    for (Offset = 0; Offset < ImageBytes; Offset += Bytes) {
      UINTN Expected = MIN (TRANSFER_BYTES, ImageBytes - Offset);

      Bytes = Expected;
      Status = ReadTarget (Target, Offset, Bytes);
      if (!EFI_ERROR (Status)) {
        Status = File->Write (File, &Bytes, Target->Transfer);
      }
      if (EFI_ERROR (Status) || Bytes != Expected) {
        File->Delete (File);
        return EFI_ERROR (Status) ? Status : EFI_VOLUME_FULL;
      }
    }
    Status = File->Flush (File);
    if (EFI_ERROR (Status)) {
      File->Delete (File);
      return Status;
    }
    File->Close (File);
    Status = Root->Open (Root, &File, UPDATE_BACKUP, EFI_FILE_MODE_READ, 0);
  }
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ImageFileSize (File, &Size);
  if (!EFI_ERROR (Status)) {
    Status = Size == ImageBytes ? VerifyImageHash (File, Target, ImageBytes, Scratch, OldHash)
                               : EFI_COMPROMISED_DATA;
  }
  if (EFI_ERROR (Status)) {
    File->Close (File);
    return Status;
  }
  *Backup = File;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ProgramAndVerify (
  IN UPDATE_TARGET     *Target,
  IN EFI_FILE_PROTOCOL *File,
  IN UINTN             ImageBytes,
  IN UINT8             *Scratch,
  IN CONST UINT8       *ExpectedHash
  )
{
  EFI_STATUS Status;
  UINTN      Offset;
  UINTN      Bytes;
  UINTN      Index;
  UINTN      Chunks = (ImageBytes + TRANSFER_BYTES - 1) / TRANSFER_BYTES;

  // Program the header last. The previous image has already been backed up.
  for (Index = 1; Index <= Chunks; Index++) {
    Offset = (Index % Chunks) * TRANSFER_BYTES;
    Bytes = MIN (TRANSFER_BYTES, ImageBytes - Offset);
    Status = ReadImageBlock (File, Target, Offset, Bytes, Scratch);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = ReadTarget (Target, Offset, Bytes);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    if (CompareMem (Target->Transfer, Scratch, Bytes) != 0) {
      Status = WriteTarget (Target, Offset, Bytes, Scratch);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }
    Print (L"\rWriting boot_b... %3u%%", (UINT32)(Index * 100 / Chunks));
  }
  Print (L"\nVerifying boot_b...\n");
  Status = WriteTarget (Target, 0, ImageBytes, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return VerifyImageHash (NULL, Target, ImageBytes, Scratch, ExpectedHash);
}

STATIC
BOOLEAN
PowerReady (
  VOID
  )
{
  STOCK_POWER_READ_ONLY_PROTOCOL *Supply;
  MTK_PMIC_BATTERY_ADC_PROTOCOL   *Adc;
  SP_SC8989X_CHARGE_STATE         State;
  UINT16                         Millivolts;

  return !EFI_ERROR (gBS->LocateProtocol (&gStockPowerReadOnlyProtocolGuid, NULL, (VOID **)&Supply)) &&
         Supply->Revision >= STOCK_POWER_READ_ONLY_CHARGE_STATE_REVISION &&
         Supply->GetSc8989xChargeState != NULL &&
         !EFI_ERROR (Supply->GetSc8989xChargeState (Supply, &State)) && State.PowerGood != 0 &&
         State.VbusStateCode != 0 && State.VbusStateCode != 7 &&
         !EFI_ERROR (gBS->LocateProtocol (&gMediaTekPmicBatteryAdcProtocolGuid, NULL, (VOID **)&Adc)) &&
         !EFI_ERROR (Adc->Read (MtkPmicBatteryAdcCalibratedVoltage, &Millivolts)) &&
         Millivolts >= 3700 && Millivolts <= 4600;
}

STATIC
BOOLEAN
ReadConfirmation (
  VOID
  )
{
  EFI_INPUT_KEY Key;
  UINTN        EventIndex;

  gST->ConIn->Reset (gST->ConIn, FALSE);
  Print (L"\nPress Enter (short press of Power) to update boot_b, or Esc to cancel.\n");
  for (;;) {
    if (EFI_ERROR (gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex))) {
      return FALSE;
    }
    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
        return TRUE;
      }
      if (Key.ScanCode == SCAN_ESC) {
        return FALSE;
      }
    }
  }
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_LOADED_IMAGE_PROTOCOL       *Loaded;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL               *Root;
  UPDATE_TARGET                   Target;
  EFI_STATUS                      Status;
  EFI_STATUS                      RestoreStatus;
  EFI_FILE_PROTOCOL               *Image;
  EFI_FILE_PROTOCOL               *Backup;
  UINT8                           *Scratch;
  UINT8                           HashText[HASH_FILE_BYTES];
  UINT8                           OldHash[HASH_BYTES];
  UINT8                           NewHash[HASH_BYTES];
  UINT8                           InstalledHash[HASH_BYTES];
  UINTN                           ImageBytes;

  Print (L"\nT70 Pro Firmware Update\n\n");
  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded)) ||
      !T70IsSdEsp (Loaded->DeviceHandle) ||
      EFI_ERROR (gBS->HandleProtocol (Loaded->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
    Print (L"Start this application from the built-in SD card's Windows EFI system partition.\n");
    return EFI_UNSUPPORTED;
  }
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&Target, sizeof (Target));
  Image = NULL;
  Backup = NULL;
  ImageBytes = 0;
  Scratch = AllocatePages (EFI_SIZE_TO_PAGES (TRANSFER_BYTES));
  if (Scratch == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Print (L"Checking the staged image...\n");
  Status = ReadExactFile (Root, UPDATE_HASHES, HashText, sizeof (HashText));
  if (EFI_ERROR (Status) || !ParseHash (HashText, OldHash) ||
      !ParseHash (HashText + HASH_TEXT_BYTES + 1, NewHash)) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  Status = Root->Open (Root, &Image, UPDATE_IMAGE, EFI_FILE_MODE_READ, 0);
  if (!EFI_ERROR (Status)) {
    Status = ImageFileSize (Image, &ImageBytes);
  }
  if (EFI_ERROR (Status)) {
    Print (L"Could not read the staged firmware image.\n");
    goto Done;
  }
  if (!IsExpectedLayout (Image, &Target, ImageBytes, Scratch)) {
    Print (L"The staged firmware layout differs.\n");
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  Status = VerifyImageHash (Image, &Target, ImageBytes, Scratch, NewHash);
  if (EFI_ERROR (Status)) {
    Print (L"The staged firmware SHA-256 could not be verified.\n");
    goto Done;
  }
  Status = OpenTarget (&Target);
  if (EFI_ERROR (Status)) {
    Print (L"The T70 Pro UFS boot partitions could not be identified.\n");
    goto Done;
  }

  Print (L"Reading the installed boot_b image...\n");
  Status = HashImage (NULL, &Target, ImageBytes, Scratch, InstalledHash);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  if (CompareMem (InstalledHash, NewHash, HASH_BYTES) == 0) {
    Print (L"This firmware image is already installed.\n");
    goto Done;
  }
  if (CompareMem (InstalledHash, OldHash, HASH_BYTES) != 0 ||
      (!IsExpectedLayout (NULL, &Target, ImageBytes, Scratch) &&
       (ImageBytes != BOOT_BYTES || CompareMem (InstalledHash, mDevelopmentRecoveryBase, HASH_BYTES) != 0))) {
    // The recovery release can replace only the exact recorded development
    // image whose footer was damaged. All other baselines require a valid layout.
    Print (L"The installed boot_b does not match this update's previous image.\n");
    Status = EFI_INCOMPATIBLE_VERSION;
    goto Done;
  }
  Status = CheckPartitionTail (&Target, ImageBytes);
  if (EFI_ERROR (Status)) {
    Print (L"The boot_b partition has a different layout or could not be read.\n");
    goto Done;
  }
  if (!PowerReady ()) {
    Print (L"Connect a charger and charge the battery above 3.70 V before updating.\n");
    Status = EFI_NOT_READY;
    goto Done;
  }
  if (!ReadConfirmation ()) {
    Status = EFI_ABORTED;
    goto Done;
  }

  Print (L"Saving and verifying the previous boot_b on the SD card...\n");
  Status = BackupTarget (Root, &Target, ImageBytes, OldHash, Scratch, &Backup);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  if (!PowerReady ()) {
    Print (L"External power or the battery reading changed.\n");
    Status = EFI_NOT_READY;
    goto Done;
  }

  Status = ProgramAndVerify (&Target, Image, ImageBytes, Scratch, NewHash);
  if (EFI_ERROR (Status)) {
    Print (L"\nUpdate failed (%r). Restoring the previous boot_b...\n", Status);
    RestoreStatus = VerifyImageHash (Backup, &Target, ImageBytes, Scratch, OldHash);
    if (!EFI_ERROR (RestoreStatus)) {
      RestoreStatus = ProgramAndVerify (&Target, Backup, ImageBytes, Scratch, OldHash);
    }
    if (EFI_ERROR (RestoreStatus)) {
      Print (L"Restore failed (%r). Keep the SD backup and use the existing recovery procedure.\n", RestoreStatus);
    } else {
      Print (L"The previous boot_b was restored and verified.\n");
    }
  } else {
    Print (L"Firmware verified. You can restart the tablet.\n");
  }

Done:
  if (EFI_ERROR (Status)) {
    Print (L"Update stopped (%r).\n", Status);
  }
  if (Target.Sense != NULL) {
    FreePages (Target.Sense, 1);
  }
  if (Target.Transfer != NULL) {
    FreePages (Target.Transfer, EFI_SIZE_TO_PAGES (TRANSFER_BYTES));
  }
  if (Scratch != NULL) {
    FreePages (Scratch, EFI_SIZE_TO_PAGES (TRANSFER_BYTES));
  }
  if (Backup != NULL) {
    Backup->Close (Backup);
  }
  if (Image != NULL) {
    Image->Close (Image);
  }
  Root->Close (Root);
  return Status;
}
