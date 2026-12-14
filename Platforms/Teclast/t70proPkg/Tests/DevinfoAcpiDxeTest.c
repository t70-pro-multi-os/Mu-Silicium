// SPDX-License-Identifier: BSD-2-Clause-Patent
// DevinfoAcpiDxe with the SSDT template as the firmware build makes it (iasl,
// then AmlToC): the table it installs for a published boot tree that carries
// LK's /chosen atag,devinfo, and that it installs nothing for any other tree,
// property, handoff record or template.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/Fdt.h>
#include <IndustryStandard/Acpi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Protocol/AcpiTable.h>
#include <libfdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Native BaseLib/BaseMemoryLib shims for the included production C. */
VOID *EFIAPI
CopyMem (OUT VOID *Destination, IN CONST VOID *Source, IN UINTN Length)
{
  return memmove (Destination, Source, Length);
}

INTN EFIAPI
CompareMem (IN CONST VOID *First, IN CONST VOID *Second, IN UINTN Length)
{
  return (INTN)memcmp (First, Second, Length);
}

UINT8 EFIAPI
CalculateCheckSum8 (IN CONST UINT8 *Buffer, IN UINTN Length)
{
  UINT8 Sum = 0;
  while (Length-- > 0) Sum = (UINT8)(Sum + *Buffer++);
  return (UINT8)(0x100 - Sum);
}

#include "../Drivers/DevinfoAcpiDxe/DevinfoAcpiDxe.c"

#define CHECK(Condition) do { \
  ++Checks; \
  if (!(Condition)) { \
    fprintf (stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #Condition); \
    abort (); \
  } \
} while (0)

EFI_GUID gFdtTableGuid = FDT_TABLE_GUID;
EFI_GUID gEfiEndOfDxeEventGroupGuid = EFI_END_OF_DXE_EVENT_GROUP_GUID;
EFI_GUID gEfiAcpiTableProtocolGuid = EFI_ACPI_TABLE_PROTOCOL_GUID;
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;

static unsigned Checks;
static unsigned CreateCalls, CloseCalls, LocateCalls, InstallCalls;
static EFI_EVENT_NOTIFY Notify;
static VOID *NotifyContext;
static EFI_EVENT const Event = (EFI_EVENT)(UINTN)0x7E1E7;
static CONST VOID *Published;
static EFI_STATUS ConfigStatus, LocateStatus, InstallStatus;
static BOOLEAN NullProtocol;
static UINT64 Handoff[4]; /* magic, tree, bytes, status at 0x00, 0x48, 0x50, 0x58 */
static UINT8 Installed[DEVINFO_SSDT_BYTES * 2];
static UINTN InstalledBytes;

EFI_STATUS EFIAPI
EfiGetSystemConfigurationTable (IN EFI_GUID *Guid, OUT VOID **Table)
{
  CHECK (Guid == &gFdtTableGuid);
  *Table = (VOID *)Published;
  return ConfigStatus;
}

UINT64 EFIAPI
MmioRead64 (IN UINTN Address)
{
  if (Address == 0x43F7F000) return Handoff[0];
  if (Address == 0x43F7F048) return Handoff[1];
  if (Address == 0x43F7F050) return Handoff[2];
  CHECK (Address == 0x43F7F058);
  return Handoff[3];
}

static EFI_STATUS EFIAPI
Install (IN EFI_ACPI_TABLE_PROTOCOL *This, IN VOID *Table, IN UINTN Size, OUT UINTN *Key)
{
  (VOID)This;
  InstallCalls++;
  CHECK (Key != NULL && Size >= sizeof (EFI_ACPI_DESCRIPTION_HEADER) && Size <= sizeof (Installed));
  CHECK (ReadLe32 ((CONST UINT8 *)Table + 4) == Size);
  memcpy (Installed, Table, Size);
  InstalledBytes = Size;
  *Key = 1;
  return InstallStatus;
}

static EFI_ACPI_TABLE_PROTOCOL AcpiTableProtocol = { Install, NULL };

static EFI_STATUS EFIAPI
CreateEventEx (IN UINT32 Type, IN EFI_TPL Tpl, IN EFI_EVENT_NOTIFY Function,
               IN CONST VOID *Context, IN CONST EFI_GUID *Group, OUT EFI_EVENT *Out)
{
  CreateCalls++;
  CHECK (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Function != NULL);
  CHECK (Group == &gEfiEndOfDxeEventGroupGuid && Out != NULL);
  Notify = Function;
  NotifyContext = (VOID *)Context;
  *Out = Event;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
CloseEvent (IN EFI_EVENT Closed)
{
  CloseCalls++;
  CHECK (Closed == Event);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
LocateProtocol (IN EFI_GUID *Protocol, IN VOID *Registration, OUT VOID **Interface)
{
  LocateCalls++;
  CHECK (Protocol == &gEfiAcpiTableProtocolGuid && Registration == NULL);
  *Interface = NullProtocol ? NULL : &AcpiTableProtocol;
  return LocateStatus;
}

static VOID
PutLe32 (UINT8 *P, UINT32 V)
{
  P[0] = (UINT8)V; P[1] = (UINT8)(V >> 8); P[2] = (UINT8)(V >> 16); P[3] = (UINT8)(V >> 24);
}

/* LK's layout with distinct words, so a shifted or partial copy shows. */
static UINT8 Words[DEVINFO_BYTES + 16];

static VOID
FillWords (VOID)
{
  UINT32 Index;
  PutLe32 (Words, DEVINFO_COUNT);
  for (Index = 0; Index < DEVINFO_COUNT; Index++)
    PutLe32 (Words + 4 + Index * 4, 0x11C10000U ^ (Index * 0x9E3779B9U));
  for (Index = DEVINFO_BYTES; Index < sizeof (Words); Index++) Words[Index] = (UINT8)Index;
}

static VOID *
OpenTree (CONST VOID *Original, UINTN OriginalBytes, UINTN *Bytes)
{
  VOID *Tree = malloc (OriginalBytes + 8192U);
  CHECK (Tree != NULL);
  CHECK (fdt_open_into (Original, Tree, (int)(OriginalBytes + 8192U)) == 0);
  *Bytes = fdt_totalsize (Tree);
  return Tree;
}

static VOID
Publish (CONST VOID *Tree, UINTN Bytes)
{
  CreateCalls = CloseCalls = LocateCalls = InstallCalls = 0;
  Notify = NULL; NotifyContext = (VOID *)1;
  ConfigStatus = LocateStatus = InstallStatus = EFI_SUCCESS;
  NullProtocol = FALSE;
  Published = Tree;
  Handoff[0] = HANDOFF_MAGIC; Handoff[1] = (UINTN)Tree; Handoff[2] = Bytes; Handoff[3] = EFI_SUCCESS;
  memset (Installed, 0, sizeof (Installed)); InstalledBytes = 0;
}

/* Entry, then EndOfDxe; returns the number of tables installed. */
static unsigned
Run (VOID)
{
  CHECK (DevinfoAcpiDxeEntry (NULL, NULL) == EFI_SUCCESS);
  CHECK (CreateCalls == 1 && Notify != NULL && NotifyContext == NULL && InstallCalls == 0);
  Notify (Event, NotifyContext);
  CHECK (CloseCalls == 1 && CreateCalls == 1);
  return InstallCalls;
}

/* The template: an SSDT whose only fill run is DVIF's 884 bytes. */
static UINTN TemplateBytes, TemplateFill;

static VOID
CheckTemplate (VOID)
{
  CONST UINT8 *T = devinfossdt_aml_code;
  UINTN At, Runs = 0, Index;
  UINT8 Sum = 0;
  TemplateBytes = ReadLe32 (T + 4);
  CHECK (memcmp (T, "SSDT", 4) == 0 && TemplateBytes <= DEVINFO_SSDT_BYTES);
  CHECK (memcmp (T + 10, "T70PRO", 6) == 0 && memcmp (T + 16, "T70DVINF", 8) == 0);
  for (Index = 0; Index < TemplateBytes; Index++) Sum = (UINT8)(Sum + T[Index]);
  CHECK (Sum == 0);
  for (At = 36; At + 3 + DEVINFO_BYTES <= TemplateBytes; At++) {
    if (T[At] != 0x0B || T[At + 1] != 0x74 || T[At + 2] != 0x03) continue;
    for (Index = 0; Index < DEVINFO_BYTES && T[At + 3 + Index] == DEVINFO_FILL; Index++) {}
    if (Index == DEVINFO_BYTES) { Runs++; TemplateFill = At + 3; }
  }
  CHECK (Runs == 1);
  /* NameOp "DVIF", BufferOp, two-byte PkgLength, then the size. */
  CHECK (memcmp (T + TemplateFill - 11, "\x08" "DVIF" "\x11", 6) == 0);
  CHECK (TemplateFill + DEVINFO_BYTES == TemplateBytes);
}

/* Exactly the template, the words over the fill and a fixed checksum. */
static VOID
CheckInstalled (VOID)
{
  UINTN Index;
  UINT8 Sum = 0;
  CHECK (InstallCalls == 1 && InstalledBytes == TemplateBytes);
  CHECK (memcmp (Installed + TemplateFill, Words, DEVINFO_BYTES) == 0);
  for (Index = 0; Index < TemplateBytes; Index++) {
    Sum = (UINT8)(Sum + Installed[Index]);
    if (Index != 9 && (Index < TemplateFill || Index >= TemplateFill + DEVINFO_BYTES))
      CHECK (Installed[Index] == devinfossdt_aml_code[Index]);
  }
  CHECK (Sum == 0);
}

static VOID
SetDevinfo (VOID *Tree, CONST VOID *Value, int Length)
{
  INT32 Chosen = fdt_path_offset (Tree, "/chosen");
  if (Chosen < 0) Chosen = fdt_path_offset (Tree, "/chosen@0");
  CHECK (Chosen >= 0);
  CHECK (fdt_setprop (Tree, Chosen, "atag,devinfo", Value, Length) == 0);
}

static VOID
CheckTree (CONST VOID *Original, UINTN OriginalBytes)
{
  UINTN Bytes, Index;
  VOID *Tree = OpenTree (Original, OriginalBytes, &Bytes);
  static CONST int BadLengths[] = { 0, 3, 4, 880, 883, 885, 888, 4 + 400 * 4 };
  static CONST UINT32 BadCounts[] = { 0, 219, 221, 400, 0xDC000000U, 0xFFFFFFFFU };
  INT32 Chosen = fdt_path_offset (Tree, "/chosen");
  UINT8 Saved;

  CHECK (Chosen >= 0);
  /* The stock tree of this checkout does not carry the property. */
  CHECK (fdt_getprop (Tree, Chosen, "atag,devinfo", NULL) == NULL);
  Publish (Tree, Bytes); CHECK (Run () == 0 && LocateCalls == 0);

  SetDevinfo (Tree, Words, DEVINFO_BYTES);
  Publish (Tree, Bytes); CHECK (Run () == 1 && LocateCalls == 1); CheckInstalled ();

  /* LK's other node name. */
  CHECK (fdt_set_name (Tree, Chosen, "chosen@0") == 0);
  Publish (Tree, Bytes); CHECK (Run () == 1); CheckInstalled ();
  CHECK (fdt_set_name (Tree, fdt_path_offset (Tree, "/chosen@0"), "chosen") == 0);
  Chosen = fdt_path_offset (Tree, "/chosen");
  CHECK (Chosen >= 0);

  /* Any other length or count. */
  for (Index = 0; Index < sizeof (BadLengths) / sizeof (BadLengths[0]); Index++) {
    int Length = BadLengths[Index];
    UINT8 *Value = calloc (1, (size_t)Length + 1U);
    CHECK (Value != NULL);
    memcpy (Value, Words, Length < (int)DEVINFO_BYTES ? (size_t)Length : DEVINFO_BYTES);
    SetDevinfo (Tree, Value, Length);
    free (Value);
    Publish (Tree, Bytes); CHECK (Run () == 0 && LocateCalls == 0);
  }
  for (Index = 0; Index < sizeof (BadCounts) / sizeof (BadCounts[0]); Index++) {
    UINT8 Changed[DEVINFO_BYTES];
    memcpy (Changed, Words, DEVINFO_BYTES);
    PutLe32 (Changed, BadCounts[Index]);
    SetDevinfo (Tree, Changed, DEVINFO_BYTES);
    Publish (Tree, Bytes); CHECK (Run () == 0 && LocateCalls == 0);
  }
  SetDevinfo (Tree, Words, DEVINFO_BYTES);

  /* The handoff record must name this published copy. */
  for (Index = 0; Index < 9; Index++) {
    Publish (Tree, Bytes);
    switch (Index) {
      case 0: ConfigStatus = EFI_NOT_FOUND; break;
      case 1: Published = NULL; break;
      case 2: Handoff[0] = 0; break;
      case 3: Handoff[1] += 8; break;
      case 4: Handoff[2] -= 4; break;
      case 5: Handoff[3] = EFI_NOT_READY; break;
      case 6: Handoff[2] = sizeof (FDT_HEADER) - 1; break;
      case 7: Handoff[2] = MAX_FDT_BYTES + 1; break;
      default: Published = Words; break;
    }
    CHECK (Run () == 0 && LocateCalls == 0);
  }

  /* A copy that no longer parses. */
  Saved = ((UINT8 *)Tree)[fdt_off_dt_struct (Tree) + 3];
  ((UINT8 *)Tree)[fdt_off_dt_struct (Tree) + 3] = 0xFF;
  Publish (Tree, Bytes); CHECK (Run () == 0 && LocateCalls == 0);
  ((UINT8 *)Tree)[fdt_off_dt_struct (Tree) + 3] = Saved;

  /* No /chosen at all. */
  {
    UINTN Copy;
    VOID *Without = OpenTree (Tree, Bytes, &Copy);
    CHECK (fdt_del_node (Without, fdt_path_offset (Without, "/chosen")) == 0);
    Publish (Without, Copy); CHECK (Run () == 0 && LocateCalls == 0);
    free (Without);
  }

  /* No ACPI table protocol, or an install failure: nothing else happens. */
  Publish (Tree, Bytes); LocateStatus = EFI_NOT_FOUND; CHECK (Run () == 0 && LocateCalls == 1);
  Publish (Tree, Bytes); NullProtocol = TRUE; CHECK (Run () == 0 && LocateCalls == 1);
  Publish (Tree, Bytes); InstallStatus = EFI_OUT_OF_RESOURCES; CHECK (Run () == 1);

  /* The tree is only read. */
  Publish (Tree, Bytes); CHECK (Run () == 1); CheckInstalled ();
  CHECK (memcmp (fdt_getprop (Tree, Chosen, "atag,devinfo", NULL), Words, DEVINFO_BYTES) == 0);
  free (Tree);
}

/* A template whose fill is not exactly one intact run is refused. */
static VOID
CheckTemplateRefusals (VOID)
{
  static UINT8 Bad[DEVINFO_SSDT_BYTES * 2];
  static UINT8 Out[DEVINFO_SSDT_BYTES * 2];
  UINT32 Length;

  memcpy (Bad, devinfossdt_aml_code, TemplateBytes);
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, DEVINFO_SSDT_BYTES, &Length) == EFI_SUCCESS && Length == TemplateBytes);
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, TemplateBytes - 1, &Length) == EFI_COMPROMISED_DATA && Length == 0);
  Bad[TemplateFill + DEVINFO_BYTES / 2] ^= 1;
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, DEVINFO_SSDT_BYTES, &Length) == EFI_COMPROMISED_DATA);
  memcpy (Bad, devinfossdt_aml_code, TemplateBytes);
  Bad[TemplateFill - 2] = 0x75;
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, DEVINFO_SSDT_BYTES, &Length) == EFI_COMPROMISED_DATA);
  memcpy (Bad, devinfossdt_aml_code, TemplateBytes);
  Bad[0] = 'D';
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, DEVINFO_SSDT_BYTES, &Length) == EFI_COMPROMISED_DATA);
  memcpy (Bad, devinfossdt_aml_code, TemplateBytes);
  PutLe32 (Bad + 4, (UINT32)(TemplateFill + DEVINFO_BYTES - 1));
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, DEVINFO_SSDT_BYTES, &Length) == EFI_COMPROMISED_DATA);
  /* Two runs. */
  memcpy (Bad, devinfossdt_aml_code, TemplateBytes);
  memcpy (Bad + TemplateBytes, Bad + TemplateFill - 3, 3 + DEVINFO_BYTES);
  PutLe32 (Bad + 4, (UINT32)(TemplateBytes + 3 + DEVINFO_BYTES));
  CHECK (DevinfoBuildSsdt (Bad, Words, Out, sizeof (Out), &Length) == EFI_COMPROMISED_DATA);
}

int
main (int Argc, char **Argv)
{
  FILE *File;
  long Size;
  VOID *Original;

  CHECK (Argc == 2);
  File = fopen (Argv[1], "rb");
  CHECK (File != NULL);
  CHECK (fseek (File, 0, SEEK_END) == 0);
  Size = ftell (File);
  CHECK (Size > 0 && Size <= (long)MAX_FDT_BYTES);
  rewind (File);
  Original = malloc ((size_t)Size);
  CHECK (Original != NULL && fread (Original, 1, (size_t)Size, File) == (size_t)Size);
  fclose (File);
  CHECK (fdt_check_full (Original, (size_t)Size) == 0);
  Services.CreateEventEx = CreateEventEx;
  Services.CloseEvent = CloseEvent;
  Services.LocateProtocol = LocateProtocol;

  FillWords ();
  CheckTemplate ();
  CheckTree (Original, (UINTN)Size);
  CheckTemplateRefusals ();
  free (Original);
  printf ("DevinfoAcpiDxeTest checks: %u; SSDT %zu bytes, words at offset %zu\n",
          Checks, (size_t)TemplateBytes, (size_t)TemplateFill);
  return 0;
}
