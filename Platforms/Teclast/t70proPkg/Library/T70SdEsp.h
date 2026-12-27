// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>
#include <Guid/Gpt.h>
#include <Protocol/DevicePath.h>
#include <Protocol/PartitionInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

/* The T70 has one SD slot. Match the path produced by MsdcDxe, SdDxe and
 * PartitionDxe, plus the GPT partition type. A FAT volume on USB or UFS
 * cannot supply a Windows policy or a TPM instance. */
STATIC BOOLEAN
T70EspPathNode (
  IN CONST EFI_DEVICE_PATH_PROTOCOL *Node,
  IN UINT8 Type,
  IN UINT8 SubType,
  IN UINTN Length
  )
{
  return Node->Type == Type && Node->SubType == SubType &&
         ReadUnaligned16 ((CONST UINT16 *)Node->Length) == Length;
}

STATIC BOOLEAN
T70IsSdEsp (
  IN EFI_HANDLE Handle
  )
{
  EFI_PARTITION_INFO_PROTOCOL *Info;
  VENDOR_DEVICE_PATH          *Host;
  SD_DEVICE_PATH              *Sd;
  HARDDRIVE_DEVICE_PATH       *Hd;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
      Info == NULL || Info->Type != PARTITION_TYPE_GPT || !Info->System ||
      !CompareGuid (&Info->Info.Gpt.PartitionTypeGUID, &gEfiPartTypeSystemPartGuid)) {
    return FALSE;
  }
  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Host)) ||
      Host == NULL || !T70EspPathNode (&Host->Header, HARDWARE_DEVICE_PATH, HW_VENDOR_DP, sizeof (*Host))) {
    return FALSE;
  }
  Sd = (SD_DEVICE_PATH *)(Host + 1);
  if (!T70EspPathNode (&Sd->Header, MESSAGING_DEVICE_PATH, MSG_SD_DP, sizeof (*Sd)) || Sd->SlotNumber != 0) {
    return FALSE;
  }
  Hd = (HARDDRIVE_DEVICE_PATH *)(Sd + 1);
  return T70EspPathNode (&Hd->Header, MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP, sizeof (*Hd)) &&
         Hd->MBRType == MBR_TYPE_EFI_PARTITION_TABLE_HEADER && Hd->SignatureType == SIGNATURE_TYPE_GUID &&
         T70EspPathNode ((EFI_DEVICE_PATH_PROTOCOL *)(Hd + 1), END_DEVICE_PATH_TYPE,
                   END_ENTIRE_DEVICE_PATH_SUBTYPE, sizeof (EFI_DEVICE_PATH_PROTOCOL));
}
