// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// LK's eFuse words for Windows. LK copies them into its device tree as
// /chosen atag,devinfo: a little-endian word count (220), then the words.
// BootStatusDxe keeps that tree and publishes a validated copy. At EndOfDxe
// this driver installs one SSDT, built from DevinfoSsdt.asl, that defines
// \_SB.DVIF as those 884 bytes unchanged; VCU0, GPU0 and NTC0 return it
// from DVIN.
// When the published copy or the property is not exactly what LK writes, no
// table is installed and DVIN returns an empty buffer.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/Fdt.h>
#include <IndustryStandard/Acpi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/AcpiTable.h>

#define HANDOFF_PAGE       0x43F7F000ULL
#define HANDOFF_MAGIC      0x0000000148303754ULL
#define MAX_FDT_BYTES      0x200000U
#define DEVINFO_COUNT      220U
#define DEVINFO_BYTES      (4U + DEVINFO_COUNT * 4U)
#define DEVINFO_FILL       0xA5
#define DEVINFO_SSDT_BYTES 1024U

// DevinfoSsdt.asl, compiled by iasl and converted by AmlToC at build time.
extern UINT8  devinfossdt_aml_code[];

STATIC EFI_EVENT  mEndOfDxeEvent;

STATIC UINT32
ReadLe32 (
  IN CONST UINT8  *Bytes
  )
{
  return (UINT32)Bytes[0] | ((UINT32)Bytes[1] << 8) |
         ((UINT32)Bytes[2] << 16) | ((UINT32)Bytes[3] << 24);
}

// The property from the tree BootStatusDxe published, with the checks of
// ReadBootIntrCal (MtkUsbPhyPlatformLib) and LK's exact size and count.
STATIC EFI_STATUS
DevinfoFromBootFdt (
  OUT CONST UINT8  **Words
  )
{
  VOID         *Fdt;
  UINT64       FdtBytes;
  CONST UINT8  *Tag;
  INT32        Chosen;
  INT32        Length;

  *Words = NULL;
  Fdt    = NULL;
  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) || (Fdt == NULL)) {
    return EFI_NOT_FOUND;
  }

  FdtBytes = MmioRead64 (HANDOFF_PAGE + 0x50);
  if ((MmioRead64 (HANDOFF_PAGE) != HANDOFF_MAGIC) ||
      (MmioRead64 (HANDOFF_PAGE + 0x48) != (UINT64)(UINTN)Fdt) ||
      (MmioRead64 (HANDOFF_PAGE + 0x58) != EFI_SUCCESS) ||
      (FdtBytes < sizeof (FDT_HEADER)) || (FdtBytes > MAX_FDT_BYTES))
  {
    return EFI_NOT_FOUND;
  }

  if ((FdtCheckFull (Fdt, (UINTN)FdtBytes) != 0) || (FdtTotalSize (Fdt) != FdtBytes)) {
    return EFI_COMPROMISED_DATA;
  }

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    Chosen = FdtPathOffset (Fdt, "/chosen@0");
  }

  if (Chosen < 0) {
    return EFI_NOT_FOUND;
  }

  Tag = FdtGetProp (Fdt, Chosen, "atag,devinfo", &Length);
  if (Tag == NULL) {
    return EFI_NOT_FOUND;
  }

  if ((Length != (INT32)DEVINFO_BYTES) || (ReadLe32 (Tag) != DEVINFO_COUNT)) {
    return EFI_COMPROMISED_DATA;
  }

  *Words = Tag;
  return EFI_SUCCESS;
}

// The template with the words over its fill: the one run of DEVINFO_BYTES
// fill bytes right after the AML encoding of the buffer's size (WordPrefix,
// 884). The checksum is recomputed.
STATIC EFI_STATUS
DevinfoBuildSsdt (
  IN  CONST UINT8  *Template,
  IN  CONST UINT8  *Words,
  OUT UINT8        *Table,
  IN  UINTN        TableBytes,
  OUT UINT32       *Length
  )
{
  STATIC CONST UINT8  SizePrefix[] = { 0x0B, DEVINFO_BYTES & 0xFF, DEVINFO_BYTES >> 8 };
  UINT32              Size;
  UINTN               At;
  UINTN               Index;
  UINTN               Fill;
  UINTN               Found;

  *Length = 0;
  Size    = ReadLe32 (Template + OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Length));
  if ((ReadLe32 (Template) != EFI_ACPI_6_5_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) ||
      (Size < sizeof (EFI_ACPI_DESCRIPTION_HEADER) + sizeof (SizePrefix) + DEVINFO_BYTES) ||
      (Size > TableBytes))
  {
    return EFI_COMPROMISED_DATA;
  }

  Fill  = 0;
  Found = 0;
  for (At = sizeof (EFI_ACPI_DESCRIPTION_HEADER); At + sizeof (SizePrefix) + DEVINFO_BYTES <= Size; At++) {
    if (CompareMem (Template + At, SizePrefix, sizeof (SizePrefix)) != 0) {
      continue;
    }

    for (Index = 0; Index < DEVINFO_BYTES; Index++) {
      if (Template[At + sizeof (SizePrefix) + Index] != DEVINFO_FILL) {
        break;
      }
    }

    if (Index == DEVINFO_BYTES) {
      Fill = At + sizeof (SizePrefix);
      Found++;
    }
  }

  if (Found != 1) {
    return EFI_COMPROMISED_DATA;
  }

  CopyMem (Table, Template, Size);
  CopyMem (Table + Fill, Words, DEVINFO_BYTES);
  Table[OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Checksum)] = 0;
  Table[OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Checksum)] = CalculateCheckSum8 (Table, Size);
  *Length = Size;
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI
DevinfoEndOfDxe (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  STATIC UINT8             Table[DEVINFO_SSDT_BYTES];
  EFI_ACPI_TABLE_PROTOCOL  *AcpiTable;
  CONST UINT8              *Words;
  UINT32                   Length;
  UINTN                    Key;
  EFI_STATUS               Status;

  (VOID)Context;
  AcpiTable = NULL;
  Length    = 0;
  gBS->CloseEvent (Event);
  Status = DevinfoFromBootFdt (&Words);
  if (!EFI_ERROR (Status)) {
    Status = DevinfoBuildSsdt (devinfossdt_aml_code, Words, Table, sizeof (Table), &Length);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
    if (!EFI_ERROR (Status) && (AcpiTable == NULL)) {
      Status = EFI_NOT_FOUND;
    }
  }

  if (!EFI_ERROR (Status)) {
    Key    = 0;
    Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Length, &Key);
  }

  DEBUG ((EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO, "DevinfoAcpiDxe: \\_SB.DVIF %r\n", Status));
}

EFI_STATUS
EFIAPI
DevinfoAcpiDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  (VOID)ImageHandle;
  (VOID)SystemTable;
  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_CALLBACK,
                DevinfoEndOfDxe,
                NULL,
                &gEfiEndOfDxeEventGroupGuid,
                &mEndOfDxeEvent
                );
}
