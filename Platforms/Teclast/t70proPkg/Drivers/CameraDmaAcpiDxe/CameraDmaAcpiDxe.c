// SPDX-License-Identifier: BSD-2-Clause-Patent
// Publish the PEI-reserved T70 Pro camera DMA pool before ExitBootServices.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <IndustryStandard/Acpi.h>
#include <Pi/PiBootMode.h>
#include <Pi/PiHob.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include "../../Library/MemoryMapLib/CameraDmaHob.h"

#define CAMERA_DMA_SSDT_BYTES     1024U
#define CAMERA_DMA_RESOURCE_BYTES 14U
#define CAMERA_DMA_FILL           0xA5U

// CameraDmaSsdt.asl, compiled by iasl and converted by AmlToC.
extern UINT8 cameradmassdt_aml_code[];

STATIC EFI_EVENT mEndOfDxeEvent;
STATIC CONST EFI_GUID mT70CameraDmaHobGuid = T70_CAMERA_DMA_HOB_GUID;

STATIC UINT32
CameraDmaReadLe32 (
  IN CONST UINT8 *Bytes
  )
{
  return (UINT32)Bytes[0] | ((UINT32)Bytes[1] << 8) |
         ((UINT32)Bytes[2] << 16) | ((UINT32)Bytes[3] << 24);
}

STATIC VOID
CameraDmaWriteLe32 (
  OUT UINT8 *Bytes,
  IN  UINT32 Value
  )
{
  Bytes[0] = (UINT8)Value;
  Bytes[1] = (UINT8)(Value >> 8);
  Bytes[2] = (UINT8)(Value >> 16);
  Bytes[3] = (UINT8)(Value >> 24);
}

STATIC EFI_STATUS
CameraDmaValidateRange (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINT64               Bytes
  )
{
  if ((Bytes != T70_CAMERA_DMA_BYTES) ||
      ((Base & (EFI_PAGE_SIZE - 1ULL)) != 0ULL))
  {
    return EFI_COMPROMISED_DATA;
  }

  if ((Base < T70_CAMERA_DMA_MIN_BASE) ||
      (Base > (~(UINT64)0 - Bytes)) ||
      (Base > (T70_CAMERA_DMA_LIMIT - Bytes)))
  {
    return EFI_COMPROMISED_DATA;
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
CameraDmaReadHob (
  OUT EFI_PHYSICAL_ADDRESS *Base,
  OUT UINT64               *Bytes
  )
{
  EFI_HOB_GUID_TYPE        *Hob;
  T70_CAMERA_DMA_MEMORY_HOB Handoff;
  EFI_STATUS                Status;

  if ((Base == NULL) || (Bytes == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *Base  = 0;
  *Bytes = 0;

  Hob = (EFI_HOB_GUID_TYPE *)GetFirstGuidHob (&mT70CameraDmaHobGuid);
  if (Hob == NULL) {
    return EFI_NOT_FOUND;
  }
  if ((GET_HOB_TYPE (Hob) != EFI_HOB_TYPE_GUID_EXTENSION) ||
      (GET_HOB_LENGTH (Hob) < sizeof (EFI_HOB_GUID_TYPE)) ||
      (Hob->Header.Reserved != 0) ||
      (CompareMem (&Hob->Name, &mT70CameraDmaHobGuid, sizeof (Hob->Name)) != 0) ||
      (GET_GUID_HOB_DATA_SIZE (Hob) != sizeof (Handoff)))
  {
    return EFI_COMPROMISED_DATA;
  }

  CopyMem (&Handoff, GET_GUID_HOB_DATA (Hob), sizeof (Handoff));
  if ((Handoff.Signature != T70_CAMERA_DMA_HOB_SIGNATURE) ||
      (Handoff.Version != T70_CAMERA_DMA_HOB_VERSION) ||
      (Handoff.RecordBytes != sizeof (Handoff)))
  {
    return EFI_COMPROMISED_DATA;
  }

  Status = CameraDmaValidateRange (Handoff.Base, Handoff.Bytes);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  *Base  = Handoff.Base;
  *Bytes = Handoff.Bytes;
  return EFI_SUCCESS;
}

// Patch exactly one Memory32Fixed(ReadWrite, marker, 16 MiB, EndTag) in the
// compiled AML. Recompute both the ResourceTemplate EndTag checksum and SSDT
// checksum after changing the base address.
STATIC EFI_STATUS
CameraDmaBuildSsdt (
  IN  CONST UINT8          *Template,
  IN  EFI_PHYSICAL_ADDRESS Base,
  OUT UINT8                *Table,
  IN  UINTN                TableBytes,
  OUT UINT32               *Length
  )
{
  STATIC CONST UINT8 Resource[] = {
    0x86, 0x09, 0x00, 0x01,
    CAMERA_DMA_FILL, CAMERA_DMA_FILL, CAMERA_DMA_FILL, CAMERA_DMA_FILL,
    0x00, 0x00, 0x00, 0x01,
    0x79, 0x00
  };
  UINT32 Size;
  UINTN  At;
  UINTN  ResourceAt;
  UINTN  Found;
  UINTN  Index;
  UINT8  Sum;
  EFI_STATUS Status;

  if ((Template == NULL) || (Table == NULL) || (Length == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Length = 0;
  Status  = CameraDmaValidateRange (Base, T70_CAMERA_DMA_BYTES);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size = CameraDmaReadLe32 (Template + OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Length));
  if ((CameraDmaReadLe32 (Template) != EFI_ACPI_6_5_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) ||
      (Size < sizeof (EFI_ACPI_DESCRIPTION_HEADER) + sizeof (Resource)) ||
      (Size > TableBytes))
  {
    return EFI_COMPROMISED_DATA;
  }

  ResourceAt = 0;
  Found      = 0;
  for (At = sizeof (EFI_ACPI_DESCRIPTION_HEADER);
       At + sizeof (Resource) <= Size;
       At++)
  {
    if (CompareMem (Template + At, Resource, sizeof (Resource)) == 0) {
      ResourceAt = At;
      Found++;
    }
  }

  if (Found != 1) {
    return EFI_COMPROMISED_DATA;
  }

  CopyMem (Table, Template, Size);
  CameraDmaWriteLe32 (Table + ResourceAt + 4U, (UINT32)Base);

  Sum = 0;
  for (Index = 0; Index < CAMERA_DMA_RESOURCE_BYTES - 1U; Index++) {
    Sum = (UINT8)(Sum + Table[ResourceAt + Index]);
  }
  Table[ResourceAt + CAMERA_DMA_RESOURCE_BYTES - 1U] = (UINT8)(0U - Sum);

  Table[OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Checksum)] = 0;
  Table[OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Checksum)] = CalculateCheckSum8 (Table, Size);
  *Length = Size;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
CameraDmaPublishSsdt (
  VOID
  )
{
  STATIC UINT8 Table[CAMERA_DMA_SSDT_BYTES];
  EFI_PHYSICAL_ADDRESS     Base;
  UINT64                   Bytes;
  EFI_ACPI_TABLE_PROTOCOL *AcpiTable;
  EFI_STATUS               Status;
  UINT32                   Length;
  UINTN                    Key;

  Base  = 0;
  Bytes = 0;
  Status = CameraDmaReadHob (&Base, &Bytes);
  if (EFI_ERROR (Status)) return Status;

  Length = 0;
  Status = CameraDmaBuildSsdt (cameradmassdt_aml_code, Base, Table, sizeof (Table), &Length);
  if (EFI_ERROR (Status)) return Status;

  AcpiTable = NULL;
  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status) || (AcpiTable == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  Key = 0;
  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Length, &Key);
  if (EFI_ERROR (Status)) return Status;

  DEBUG ((
    DEBUG_INFO,
    "CameraDmaAcpiDxe: HOB range 0x%lx+0x%lx published as \\_SB.CDMR; \\_SB.CAMS.CDMA ready\n",
    (UINT64)Base,
    Bytes
    ));
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI
CameraDmaEndOfDxe (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  EFI_STATUS Status;

  (VOID)Context;
  gBS->CloseEvent (Event);
  Status = CameraDmaPublishSsdt ();
  DEBUG ((EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
          "CameraDmaAcpiDxe: EndOfDxe HOB/SSDT publication %r\n", Status));
}

EFI_STATUS
EFIAPI
CameraDmaAcpiDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  (VOID)ImageHandle;
  (VOID)SystemTable;
  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_CALLBACK,
                CameraDmaEndOfDxe,
                NULL,
                &gEfiEndOfDxeEventGroupGuid,
                &mEndOfDxeEvent
                );
}
