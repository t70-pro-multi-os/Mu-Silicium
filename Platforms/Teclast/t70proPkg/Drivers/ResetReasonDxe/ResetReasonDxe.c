// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Why the tablet started, for Windows. A power loss, a PMIC shutdown, a held
// power key or a SoC reset leaves Windows no time to write anything: the next
// boot only logs Kernel-Power 41 with bugcheck 0. The boot chain knows more,
// and two of its records are still there when UEFI runs:
//  - LK's androidboot.bootreason. The preloader reads and clears the PMIC
//    power-off status and the TOPRGU status, and LK names the result. LK moves
//    all androidboot.* words to a bootconfig block at the end of the ramdisk
//    (/chosen linux,initrd-end).
//  - TOPRGU NONRST_REG. The preloader adds the reset causes of each boot to
//    it, without the software reset bit. No stock boot stage clears it.
//  - TOPRGU NONRST_REG2 bits 10:4. TF-A stores why the secure side restarted
//    the SoC (BL31 0x48215934: 1 watchdog, 4 mrdump, 9 TF-A panic, 0xB
//    GenieZone panic). TF-A keeps some codes only while the field is 0.
// Both go to the strings of one SMBIOS type 11 record. Windows reads the
// SMBIOS table at every boot, so no driver is needed to see them:
//   (Get-CimInstance Win32_ComputerSystem).OEMStringArray
// NONRST_REG and that field are cleared once the record is published; otherwise
// every later warm boot would report the same cause again. The other bits of
// NONRST_REG2 belong to the boot chain and stay. Only the reason is taken from
// the bootconfig block, which also holds serial numbers.
//
// The WDAT cannot carry this. Windows (ntoskrnl 26100.9457) reports the WDAT
// status only for a watchdog it uses, and uses a WDAT watchdog only when its
// longest period is 300 s or more; TOPRGU reaches 31 s.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/Fdt.h>
#include <IndustryStandard/SmBios.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/Smbios.h>

#define HANDOFF_PAGE      0x43F7F000ULL
#define HANDOFF_MAGIC     0x0000000148303754ULL
#define MAX_FDT_BYTES     0x200000U
#define RGU_NONRST        0x10007020ULL
#define RGU_NONRST2       0x10007024ULL
#define NONRST2_SECURE    0x000007F0U
#define BOOTCONFIG_MAGIC  "#BOOTCONFIG\n"
// After the text: LE32 text size, LE32 sum of its bytes, the 12-byte magic.
#define BOOTCONFIG_TAIL   20U
// LK builds the text in a 1 KiB buffer.
#define BOOTCONFIG_MAX    (0x1000U + BOOTCONFIG_TAIL)
#define REASON_KEY        "androidboot.bootreason="
#define REASON_BYTES      40U

#pragma pack(1)
typedef struct {
  SMBIOS_TABLE_TYPE11    Table;
  CHAR8                  Strings[2 * SMBIOS_STRING_MAX_LENGTH + 3];
} RESET_RECORD;
#pragma pack()

STATIC EFI_EVENT  mEndOfDxeEvent;

STATIC UINT32
ReadLe32 (
  IN CONST UINT8  *Bytes
  )
{
  return (UINT32)Bytes[0] | ((UINT32)Bytes[1] << 8) |
         ((UINT32)Bytes[2] << 16) | ((UINT32)Bytes[3] << 24);
}

// The reason in a bootconfig block that ends at Block + Bytes.
STATIC EFI_STATUS
ReasonFromBootConfig (
  IN  CONST UINT8  *Block,
  IN  UINTN        Bytes,
  OUT CHAR8        *Reason
  )
{
  CONST UINT8  *Tail;
  CONST UINT8  *Text;
  UINTN        Size;
  UINTN        Index;
  UINTN        Length;
  UINT32       Sum;

  if (Bytes <= BOOTCONFIG_TAIL) {
    return EFI_NOT_FOUND;
  }

  Tail = Block + Bytes - BOOTCONFIG_TAIL;
  if (CompareMem (Tail + 8, BOOTCONFIG_MAGIC, sizeof (BOOTCONFIG_MAGIC) - 1) != 0) {
    return EFI_NOT_FOUND;
  }

  Size = ReadLe32 (Tail);
  if (Size > Bytes - BOOTCONFIG_TAIL) {
    return EFI_COMPROMISED_DATA;
  }

  Text = Tail - Size;
  Sum  = 0;
  for (Index = 0; Index < Size; Index++) {
    Sum += Text[Index];
  }

  if (Sum != ReadLe32 (Tail + 4)) {
    return EFI_CRC_ERROR;
  }

  for (Index = 0; Index + sizeof (REASON_KEY) - 1 < Size; Index++) {
    if (((Index != 0) && (Text[Index - 1] != '\n')) ||
        (CompareMem (Text + Index, REASON_KEY, sizeof (REASON_KEY) - 1) != 0))
    {
      continue;
    }

    Index += sizeof (REASON_KEY) - 1;
    for (Length = 0; (Index < Size) && (Text[Index] > ' ') && (Text[Index] < 0x7F); Index++) {
      if (Length == REASON_BYTES - 1) {
        return EFI_BAD_BUFFER_SIZE;
      }

      Reason[Length++] = (CHAR8)Text[Index];
    }

    Reason[Length] = '\0';
    return (Length != 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
  }

  return EFI_NOT_FOUND;
}

// linux,initrd-start or -end as LK writes them: one big-endian cell.
STATIC UINT64
InitrdEdge (
  IN CONST VOID   *Fdt,
  IN INT32        Chosen,
  IN CONST CHAR8  *Name
  )
{
  CONST UINT8  *Cell;
  INT32        Length;

  Cell = FdtGetProp (Fdt, Chosen, Name, &Length);
  if ((Cell == NULL) || (Length != sizeof (UINT32))) {
    return 0;
  }

  return ((UINT64)Cell[0] << 24) | ((UINT64)Cell[1] << 16) | ((UINT64)Cell[2] << 8) | Cell[3];
}

STATIC EFI_STATUS
LkBootReason (
  OUT CHAR8  *Reason
  )
{
  VOID                  *Fdt;
  UINT64                FdtBytes;
  UINT64                Start;
  UINT64                End;
  UINTN                 Offset;
  UINTN                 Pages;
  INT32                 Chosen;
  EFI_PHYSICAL_ADDRESS  Memory;
  EFI_STATUS            Status;

  // The tree BootStatusDxe published, with the checks of DevinfoAcpiDxe.
  Fdt = NULL;
  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) || (Fdt == NULL)) {
    return EFI_NO_MAPPING;
  }

  FdtBytes = MmioRead64 (HANDOFF_PAGE + 0x50);
  if ((MmioRead64 (HANDOFF_PAGE) != HANDOFF_MAGIC) ||
      (MmioRead64 (HANDOFF_PAGE + 0x48) != (UINT64)(UINTN)Fdt) ||
      (MmioRead64 (HANDOFF_PAGE + 0x58) != EFI_SUCCESS) ||
      (FdtBytes < sizeof (FDT_HEADER)) || (FdtBytes > MAX_FDT_BYTES) ||
      (FdtCheckFull (Fdt, (UINTN)FdtBytes) != 0) || (FdtTotalSize (Fdt) != FdtBytes))
  {
    return EFI_NO_MAPPING;
  }

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    Chosen = FdtPathOffset (Fdt, "/chosen@0");
  }

  if (Chosen < 0) {
    return EFI_NO_MAPPING;
  }

  Start = InitrdEdge (Fdt, Chosen, "linux,initrd-start");
  End   = InitrdEdge (Fdt, Chosen, "linux,initrd-end");
  if ((Start == 0) || (End <= Start)) {
    return EFI_NO_MEDIA;
  }

  if (End - Start > BOOTCONFIG_MAX) {
    Start = End - BOOTCONFIG_MAX;
  }

  // Own the pages while reading: this fails, without any access, unless the
  // whole range is memory that nobody has taken since LK filled it.
  Offset = (UINTN)Start & EFI_PAGE_MASK;
  Memory = Start - Offset;
  Pages  = EFI_SIZE_TO_PAGES ((UINTN)(End - Start) + Offset);
  Status = gBS->AllocatePages (AllocateAddress, EfiBootServicesData, Pages, &Memory);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReasonFromBootConfig ((CONST UINT8 *)(UINTN)Memory + Offset, (UINTN)(End - Start), Reason);
  gBS->FreePages (Memory, Pages);
  return Status;
}

STATIC VOID EFIAPI
ResetReasonEndOfDxe (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  RESET_RECORD         Record;
  CHAR8                Reason[REASON_BYTES];
  EFI_SMBIOS_PROTOCOL  *Smbios;
  EFI_SMBIOS_HANDLE    Handle;
  UINTN                Used;
  EFI_STATUS           Status;

  (VOID)Context;
  gBS->CloseEvent (Event);
  Status = LkBootReason (Reason);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Reason, sizeof (Reason), "?%r", Status);
  }

  // Zeroed, so the two strings end in the required double NUL.
  ZeroMem (&Record, sizeof (Record));
  Record.Table.Hdr.Type    = SMBIOS_TYPE_OEM_STRINGS;
  Record.Table.Hdr.Length  = sizeof (Record.Table);
  Record.Table.StringCount = 2;
  Used                     = AsciiSPrint (Record.Strings, sizeof (Record.Strings), "T70ResetReason=%a", Reason) + 1;
  AsciiSPrint (
    Record.Strings + Used,
    sizeof (Record.Strings) - Used,
    "T70ResetStatus=%08x,%08x",
    MmioRead32 (RGU_NONRST),
    MmioRead32 (RGU_NONRST2)
    );
  DEBUG ((DEBUG_INFO, "ResetReasonDxe: %a %a\n", Record.Strings, Record.Strings + Used));

  Smbios = NULL;
  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (!EFI_ERROR (Status) && (Smbios != NULL)) {
    Handle = SMBIOS_HANDLE_PI_RESERVED;
    Status = Smbios->Add (Smbios, NULL, &Handle, &Record.Table.Hdr);
    if (!EFI_ERROR (Status)) {
      MmioWrite32 (RGU_NONRST, 0);
      MmioAnd32 (RGU_NONRST2, ~NONRST2_SECURE);
    }
  }

  DEBUG ((EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO, "ResetReasonDxe: SMBIOS type 11 %r\n", Status));
}

EFI_STATUS
EFIAPI
ResetReasonDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  (VOID)ImageHandle;
  (VOID)SystemTable;
  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_CALLBACK,
                ResetReasonEndOfDxe,
                NULL,
                &gEfiEndOfDxeEventGroupGuid,
                &mEndOfDxeEvent
                );
}
