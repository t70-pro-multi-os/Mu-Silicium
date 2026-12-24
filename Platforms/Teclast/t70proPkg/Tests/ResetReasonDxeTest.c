// SPDX-License-Identifier: BSD-2-Clause-Patent
// ResetReasonDxe: the SMBIOS type 11 record it adds for LK's bootconfig block
// and the TOPRGU registers, that it names every missing or damaged source
// instead, and that NONRST_REG and the secure crash code in NONRST_REG2 are
// cleared only after the record was accepted.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Protocol/Smbios.h>
#include <libfdt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Native BaseLib/BaseMemoryLib/PrintLib shims for the included production C. */
INTN EFIAPI
CompareMem (IN CONST VOID *First, IN CONST VOID *Second, IN UINTN Length)
{
  return (INTN)memcmp (First, Second, Length);
}

VOID *EFIAPI
ZeroMem (OUT VOID *Buffer, IN UINTN Length)
{
  return memset (Buffer, 0, Length);
}

/* The three formats the driver uses. */
UINTN EFIAPI
AsciiSPrint (OUT CHAR8 *Buffer, IN UINTN Size, IN CONST CHAR8 *Format, ...)
{
  va_list List;
  int Length;
  va_start (List, Format);
  if (strcmp (Format, "?%r") == 0) {
    Length = snprintf (Buffer, Size, "?%u", (unsigned)(va_arg (List, UINTN) & 0xFFFF));
  } else if (strcmp (Format, "T70ResetReason=%a") == 0) {
    Length = snprintf (Buffer, Size, "T70ResetReason=%s", va_arg (List, char *));
  } else {
    if (strcmp (Format, "T70ResetStatus=%08x,%08x") != 0) abort ();
    unsigned First = va_arg (List, unsigned), Second = va_arg (List, unsigned);
    Length = snprintf (Buffer, Size, "T70ResetStatus=%08x,%08x", First, Second);
  }
  va_end (List);
  if (Length < 0 || (UINTN)Length >= Size) abort ();
  return (UINTN)Length;
}

#include "../Drivers/ResetReasonDxe/ResetReasonDxe.c"

#define CHECK(Condition) do { \
  ++Checks; \
  if (!(Condition)) { \
    fprintf (stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #Condition); \
    abort (); \
  } \
} while (0)
#define CODE(Status) ((unsigned)((Status) & 0xFFFF))

EFI_GUID gFdtTableGuid = FDT_TABLE_GUID;
EFI_GUID gEfiEndOfDxeEventGroupGuid = EFI_END_OF_DXE_EVENT_GROUP_GUID;
EFI_GUID gEfiSmbiosProtocolGuid = EFI_SMBIOS_PROTOCOL_GUID;
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;

static unsigned Checks, CreateCalls, CloseCalls, Allocations, Frees, AddCalls, Clears, SecureClears;
static EFI_EVENT_NOTIFY Notify;
static EFI_EVENT const Event = (EFI_EVENT)(UINTN)0x7E1E7;
static CONST VOID *Published;
static EFI_STATUS ConfigStatus, LocateStatus, AddStatus, AllocateStatus;
static BOOLEAN NullProtocol;
static UINT64 Handoff[4]; /* magic, tree, bytes, status at 0x00, 0x48, 0x50, 0x58 */
static UINT32 NonReset, NonReset2;
static char Reason[128], Status1[128];

/* The end of the ramdisk: RAM_BYTES of guest memory from RAM_BASE. */
#define RAM_BASE   0x66F00000U
#define RAM_BYTES  0x4000U
static UINT8 *Ram;
static UINT64 AskedBase;
static UINTN AskedPages;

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

UINT32 EFIAPI
MmioRead32 (IN UINTN Address)
{
  CHECK (Address == 0x10007020 || Address == 0x10007024);
  return Address == 0x10007020 ? NonReset : NonReset2;
}

UINT32 EFIAPI
MmioWrite32 (IN UINTN Address, IN UINT32 Value)
{
  CHECK (Address == 0x10007020 && Value == 0 && AddCalls == 1);
  Clears++;
  NonReset = Value;
  return Value;
}

UINT32 EFIAPI
MmioAnd32 (IN UINTN Address, IN UINT32 AndData)
{
  CHECK (Address == 0x10007024 && AndData == 0xFFFFF80FU && AddCalls == 1);
  SecureClears++;
  return NonReset2 &= AndData;
}

static EFI_STATUS EFIAPI
AllocatePages (IN EFI_ALLOCATE_TYPE Type, IN EFI_MEMORY_TYPE MemoryType, IN UINTN Pages,
               IN OUT EFI_PHYSICAL_ADDRESS *Memory)
{
  CHECK (Type == AllocateAddress && MemoryType == EfiBootServicesData && (*Memory & 0xFFF) == 0);
  AskedBase = *Memory; AskedPages = Pages;
  if (EFI_ERROR (AllocateStatus)) return AllocateStatus;
  CHECK (*Memory >= RAM_BASE && *Memory + Pages * 4096U <= RAM_BASE + RAM_BYTES);
  Allocations++;
  *Memory = (UINTN)Ram + (*Memory - RAM_BASE);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
FreePages (IN EFI_PHYSICAL_ADDRESS Memory, IN UINTN Pages)
{
  CHECK (Memory == (UINTN)Ram + (AskedBase - RAM_BASE) && Pages == AskedPages);
  Frees++;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
Add (IN CONST EFI_SMBIOS_PROTOCOL *This, IN EFI_HANDLE Producer, IN OUT EFI_SMBIOS_HANDLE *Handle,
     IN EFI_SMBIOS_TABLE_HEADER *Record)
{
  CONST UINT8 *Bytes = (CONST UINT8 *)Record;
  (VOID)This;
  AddCalls++;
  CHECK (Producer == NULL && *Handle == 0xFFFE);
  CHECK (Bytes[0] == 11 && Bytes[1] == 5 && Bytes[4] == 2);
  strcpy (Reason, (CONST char *)Bytes + 5);
  strcpy (Status1, (CONST char *)Bytes + 5 + strlen (Reason) + 1);
  /* Two strings of at most 64 characters, then the closing NUL. */
  CHECK (strlen (Reason) <= 64 && strlen (Status1) <= 64);
  CHECK (Bytes[5 + strlen (Reason) + 1 + strlen (Status1) + 1] == 0);
  return AddStatus;
}
static EFI_SMBIOS_PROTOCOL Smbios = { Add, NULL, NULL, NULL, 3, 8 };

static EFI_STATUS EFIAPI
LocateProtocol (IN EFI_GUID *Protocol, IN VOID *Registration, OUT VOID **Interface)
{
  CHECK (Protocol == &gEfiSmbiosProtocolGuid && Registration == NULL);
  *Interface = NullProtocol ? NULL : &Smbios;
  return LocateStatus;
}

static EFI_STATUS EFIAPI
CreateEventEx (IN UINT32 Type, IN EFI_TPL Tpl, IN EFI_EVENT_NOTIFY Function,
               IN CONST VOID *Context, IN CONST EFI_GUID *Group, OUT EFI_EVENT *Out)
{
  CreateCalls++;
  CHECK (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && Function != NULL && Context == NULL);
  CHECK (Group == &gEfiEndOfDxeEventGroupGuid);
  Notify = Function;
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

static VOID
PutLe32 (UINT8 *P, UINT32 V)
{
  P[0] = (UINT8)V; P[1] = (UINT8)(V >> 8); P[2] = (UINT8)(V >> 16); P[3] = (UINT8)(V >> 24);
}

static VOID *Tree;
static UINTN TreeBytes;

static VOID
SetEdge (CONST char *Name, UINT32 Value)
{
  fdt32_t Cell = cpu_to_fdt32 (Value);
  CHECK (fdt_setprop (Tree, fdt_path_offset (Tree, "/chosen"), Name, &Cell, 4) == 0);
}

/* LK 0xde48: the text and its NUL, padding to 4 bytes, size, sum, magic. The
   ramdisk before it is filler, and the block may start at any byte. */
static UINT32
PutBlock (CONST char *Text, UINT32 At)
{
  UINT32 Bytes = (UINT32)strlen (Text) + 1, Size, Index, Sum = 0;
  memset (Ram, 0x5A, RAM_BYTES);
  Size = ((Bytes + 20 + 3) & ~3U) - 20;
  CHECK (At + Size + 20 <= RAM_BYTES);
  memset (Ram + At, 0, Size);
  memcpy (Ram + At, Text, Bytes);
  for (Index = 0; Index < Bytes; Index++) Sum += Ram[At + Index];
  PutLe32 (Ram + At + Size, Size);
  PutLe32 (Ram + At + Size + 4, Sum);
  memcpy (Ram + At + Size + 8, "#BOOTCONFIG\n", 12);
  SetEdge ("linux,initrd-start", RAM_BASE - 0x100000U);
  SetEdge ("linux,initrd-end", RAM_BASE + At + Size + 20);
  return At + Size + 20;
}

static VOID
Reset (VOID)
{
  CreateCalls = CloseCalls = Allocations = Frees = AddCalls = Clears = SecureClears = 0;
  ConfigStatus = LocateStatus = AddStatus = AllocateStatus = EFI_SUCCESS;
  NullProtocol = FALSE; Notify = NULL;
  Published = Tree;
  Handoff[0] = HANDOFF_MAGIC; Handoff[1] = (UINTN)Tree; Handoff[2] = TreeBytes; Handoff[3] = EFI_SUCCESS;
  NonReset = 0x80000000U; NonReset2 = 0x440020B0U; /* GenieZone panic, code 0xB */
  Reason[0] = Status1[0] = '\0';
}

static VOID
Run (VOID)
{
  CHECK (ResetReasonDxeEntry (NULL, NULL) == EFI_SUCCESS && CreateCalls == 1 && AddCalls == 0 && Clears == 0 &&
         SecureClears == 0);
  Notify (Event, NULL);
  CHECK (CloseCalls == 1 && Allocations == Frees);
}

static VOID
Expect (CONST char *Value)
{
  char Line[128];
  snprintf (Line, sizeof (Line), "T70ResetReason=%s", Value);
  Run ();
  CHECK (AddCalls == 1 && strcmp (Reason, Line) == 0);
  CHECK (strcmp (Status1, "T70ResetStatus=80000000,440020b0") == 0);
  CHECK (Clears == 1 && NonReset == 0 && SecureClears == 1 && NonReset2 == 0x44002000U);
}

static VOID
ExpectError (EFI_STATUS Status)
{
  char Value[16];
  snprintf (Value, sizeof (Value), "?%u", CODE (Status));
  Expect (Value);
}

#define TEXT "\nandroidboot.serialno=PRIVATE0123456789\nandroidboot.xandroidboot.bootreason=no" \
             "\nandroidboot.bootreason=PowerKey\nandroidboot.bootreason=second\nandroidboot.slot_suffix=_a"

int
main (int Argc, char **Argv)
{
  FILE *File;
  long Size;
  VOID *Original;
  UINT32 End, At;
  char Long[1024];

  CHECK (Argc == 2);
  File = fopen (Argv[1], "rb");
  CHECK (File != NULL && fseek (File, 0, SEEK_END) == 0);
  Size = ftell (File);
  CHECK (Size > 0 && Size <= (long)MAX_FDT_BYTES);
  rewind (File);
  Original = malloc ((size_t)Size);
  Ram = aligned_alloc (4096, RAM_BYTES);
  Tree = malloc ((size_t)Size + 8192U);
  CHECK (Original != NULL && Ram != NULL && Tree != NULL && fread (Original, 1, (size_t)Size, File) == (size_t)Size);
  fclose (File);
  CHECK (fdt_open_into (Original, Tree, (int)Size + 8192) == 0);
  free (Original);
  TreeBytes = fdt_totalsize (Tree);
  Services.CreateEventEx = CreateEventEx;
  Services.CloseEvent = CloseEvent;
  Services.LocateProtocol = LocateProtocol;
  Services.AllocatePages = AllocatePages;
  Services.FreePages = FreePages;

  /* The tree of this checkout has no ramdisk range. */
  Reset (); ExpectError (EFI_NO_MEDIA); CHECK (Allocations == 0);

  /* Any start and page offset of the block; never anything but the reason. */
  for (At = 0x1000; At < 0x3000; At += 0x3FD) {
    PutBlock (TEXT, At);
    Reset (); Expect ("PowerKey"); CHECK (Allocations == 1);
    CHECK (AskedBase + AskedPages * 4096U >= RAM_BASE + At && AskedPages <= 3);
  }
  PutBlock ("androidboot.bootreason=HW_reboot", 0x1F00);
  Reset (); Expect ("HW_reboot");
  PutBlock ("\nandroidboot.bootreason=reboot", 0x2FF9);
  Reset (); Expect ("reboot");
  /* A ramdisk smaller than the window: reading starts at its first byte. */
  End = PutBlock (TEXT, 0x1010);
  SetEdge ("linux,initrd-start", RAM_BASE + 0x1008);
  Reset (); Expect ("PowerKey"); CHECK (AskedBase == RAM_BASE + 0x1000 && AskedPages == 1);
  SetEdge ("linux,initrd-start", RAM_BASE + End - 20);
  Reset (); ExpectError (EFI_NOT_FOUND);

  /* Absent, empty or oversized reasons. */
  PutBlock ("\nandroidboot.boot_devices=x\nandroidboot.bootreasonX=y", 0x1800);
  Reset (); ExpectError (EFI_NOT_FOUND);
  PutBlock ("\nandroidboot.bootreason=\nandroidboot.mode=normal", 0x1800);
  Reset (); ExpectError (EFI_NOT_FOUND);
  PutBlock ("\nandroidboot.bootreason=", 0x1800);
  Reset (); ExpectError (EFI_NOT_FOUND);
  strcpy (Long, "\nandroidboot.bootreason=");
  memset (Long + strlen (Long), 'a', 39); Long[strlen ("\nandroidboot.bootreason=") + 39] = '\0';
  PutBlock (Long, 0x1800);
  Reset (); Expect (Long + strlen ("\nandroidboot.bootreason="));
  strcat (Long, "a"); PutBlock (Long, 0x1800);
  Reset (); ExpectError (EFI_BAD_BUFFER_SIZE);

  /* A damaged block. */
  End = PutBlock (TEXT, 0x1800); Ram[End - 1] ^= 1; Reset (); ExpectError (EFI_NOT_FOUND);
  End = PutBlock (TEXT, 0x1800); Ram[End - 16] ^= 1; Reset (); ExpectError (EFI_CRC_ERROR);
  PutBlock (TEXT, 0x1800); Ram[0x1810] ^= 1; Reset (); ExpectError (EFI_CRC_ERROR);
  End = PutBlock (TEXT, 0x1800); PutLe32 (Ram + End - 20, 0x1001); Reset (); ExpectError (EFI_COMPROMISED_DATA);
  End = PutBlock (TEXT, 0x1800); PutLe32 (Ram + End - 20, 0xFFFFFFFFU); Reset (); ExpectError (EFI_COMPROMISED_DATA);

  /* Memory that is not free is not read. */
  End = PutBlock (TEXT, 0x1800);
  Reset (); AllocateStatus = EFI_NOT_FOUND; ExpectError (EFI_NOT_FOUND); CHECK (Allocations == 0);

  /* A range that LK does not write. */
  SetEdge ("linux,initrd-start", RAM_BASE + End); Reset (); ExpectError (EFI_NO_MEDIA);
  SetEdge ("linux,initrd-start", RAM_BASE + End + 1); Reset (); ExpectError (EFI_NO_MEDIA);
  End = PutBlock (TEXT, 0x1800);
  CHECK (fdt_setprop (Tree, fdt_path_offset (Tree, "/chosen"), "linux,initrd-end", "\0\0\0\0\x66\xF0\x18\0", 8) == 0);
  Reset (); ExpectError (EFI_NO_MEDIA);

  /* The handoff record must name this published copy; LK's other node name. */
  PutBlock (TEXT, 0x1800);
  Reset (); ConfigStatus = EFI_NOT_FOUND; ExpectError (EFI_NO_MAPPING);
  Reset (); Published = NULL; ExpectError (EFI_NO_MAPPING);
  Reset (); Handoff[0] = 0; ExpectError (EFI_NO_MAPPING);
  Reset (); Handoff[1] += 8; ExpectError (EFI_NO_MAPPING);
  Reset (); Handoff[2] -= 4; ExpectError (EFI_NO_MAPPING);
  Reset (); Handoff[2] = MAX_FDT_BYTES + 1; ExpectError (EFI_NO_MAPPING);
  Reset (); Handoff[3] = EFI_NOT_READY; ExpectError (EFI_NO_MAPPING);
  CHECK (fdt_set_name (Tree, fdt_path_offset (Tree, "/chosen"), "chosen@0") == 0);
  Reset (); Expect ("PowerKey");
  CHECK (fdt_set_name (Tree, fdt_path_offset (Tree, "/chosen@0"), "gone") == 0);
  Reset (); ExpectError (EFI_NO_MAPPING);
  CHECK (fdt_set_name (Tree, fdt_path_offset (Tree, "/gone"), "chosen") == 0);

  /* Without an accepted record both registers keep their values. */
  Reset (); LocateStatus = EFI_NOT_FOUND; Run (); CHECK (AddCalls == 0 && Clears == 0 && NonReset == 0x80000000U);
  CHECK (SecureClears == 0 && NonReset2 == 0x440020B0U);
  Reset (); NullProtocol = TRUE; Run (); CHECK (AddCalls == 0 && Clears == 0 && SecureClears == 0);
  Reset (); AddStatus = EFI_OUT_OF_RESOURCES; Run (); CHECK (AddCalls == 1 && Clears == 0 && NonReset == 0x80000000U);
  CHECK (SecureClears == 0 && NonReset2 == 0x440020B0U);

  free (Tree); free (Ram);
  printf ("ResetReasonDxeTest checks: %u\n", Checks);
  return 0;
}
