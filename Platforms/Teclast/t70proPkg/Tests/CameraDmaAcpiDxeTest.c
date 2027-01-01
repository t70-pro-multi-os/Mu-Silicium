// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host regression test for the PEI camera DMA HOB reader and dynamic SSDT.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <IndustryStandard/Acpi.h>
#include <Pi/PiBootMode.h>
#include <Pi/PiHob.h>
#include <Library/HobLib.h>
#include <Protocol/AcpiTable.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  return (UINT8)(0U - Sum);
}

#include "../Drivers/CameraDmaAcpiDxe/CameraDmaAcpiDxe.c"

#define CHECK(Condition) do { \
  ++Checks; \
  if (!(Condition)) { \
    fprintf (stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #Condition); \
    abort (); \
  } \
} while (0)

EFI_GUID gEfiEndOfDxeEventGroupGuid = EFI_END_OF_DXE_EVENT_GROUP_GUID;
EFI_GUID gEfiAcpiTableProtocolGuid = EFI_ACPI_TABLE_PROTOCOL_GUID;
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;

typedef struct {
  EFI_HOB_GUID_TYPE          Hob;
  T70_CAMERA_DMA_MEMORY_HOB Record;
} TEST_CAMERA_DMA_HOB;

static unsigned Checks;
static unsigned CreateCalls, CloseCalls, HobLookups, LocateCalls, InstallCalls;
static EFI_EVENT_NOTIFY Notify;
static VOID *NotifyContext;
static EFI_EVENT const TestEvent = (EFI_EVENT)(UINTN)0xCD4A;
static EFI_STATUS CreateStatus, LocateStatus, InstallStatus;
static BOOLEAN HobPresent, NullProtocol;
static TEST_CAMERA_DMA_HOB TestHob;
static UINT8 Installed[CAMERA_DMA_SSDT_BYTES];
static UINTN InstalledBytes;

VOID *EFIAPI
GetFirstGuidHob (IN CONST EFI_GUID *Guid)
{
  HobLookups++;
  CHECK (Guid != NULL && CompareMem (Guid, &mT70CameraDmaHobGuid, sizeof (*Guid)) == 0);
  return HobPresent ? &TestHob.Hob : NULL;
}

static VOID
SetHob (EFI_PHYSICAL_ADDRESS Base, UINT64 Bytes)
{
  memset (&TestHob, 0, sizeof (TestHob));
  TestHob.Hob.Header.HobType = EFI_HOB_TYPE_GUID_EXTENSION;
  TestHob.Hob.Header.HobLength = sizeof (TestHob);
  TestHob.Hob.Name = mT70CameraDmaHobGuid;
  TestHob.Record.Signature = T70_CAMERA_DMA_HOB_SIGNATURE;
  TestHob.Record.Version = T70_CAMERA_DMA_HOB_VERSION;
  TestHob.Record.RecordBytes = sizeof (TestHob.Record);
  TestHob.Record.Base = Base;
  TestHob.Record.Bytes = Bytes;
  HobPresent = TRUE;
}

static EFI_STATUS EFIAPI
InstallAcpiTable (
  IN EFI_ACPI_TABLE_PROTOCOL *This,
  IN VOID                    *Table,
  IN UINTN                   TableSize,
  OUT UINTN                  *TableKey
  )
{
  (VOID)This;
  InstallCalls++;
  CHECK (TableKey != NULL && TableSize <= sizeof (Installed));
  if (EFI_ERROR (InstallStatus)) return InstallStatus;
  memcpy (Installed, Table, TableSize);
  InstalledBytes = TableSize;
  *TableKey = 0xCD4A;
  return EFI_SUCCESS;
}

static EFI_ACPI_TABLE_PROTOCOL AcpiTable = { InstallAcpiTable, NULL };

static EFI_STATUS EFIAPI
MockCreateEventEx (
  IN UINT32             Type,
  IN EFI_TPL            NotifyTpl,
  IN EFI_EVENT_NOTIFY   Function,
  IN CONST VOID         *Context,
  IN CONST EFI_GUID     *EventGroup,
  OUT EFI_EVENT         *Event
  )
{
  CreateCalls++;
  CHECK (Type == EVT_NOTIFY_SIGNAL && NotifyTpl == TPL_CALLBACK);
  CHECK (Function != NULL && EventGroup == &gEfiEndOfDxeEventGroupGuid && Event != NULL);
  Notify = Function;
  NotifyContext = (VOID *)Context;
  *Event = TestEvent;
  return CreateStatus;
}

static EFI_STATUS EFIAPI
MockCloseEvent (IN EFI_EVENT Event)
{
  CloseCalls++;
  CHECK (Event == TestEvent);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
MockLocateProtocol (
  IN EFI_GUID *Protocol,
  IN VOID     *Registration,
  OUT VOID    **Interface
  )
{
  LocateCalls++;
  CHECK (Protocol == &gEfiAcpiTableProtocolGuid && Registration == NULL);
  *Interface = NullProtocol ? NULL : &AcpiTable;
  return LocateStatus;
}

static VOID
ResetMocks (VOID)
{
  CreateCalls = CloseCalls = HobLookups = LocateCalls = InstallCalls = 0;
  Notify = NULL;
  NotifyContext = (VOID *)(UINTN)1;
  CreateStatus = LocateStatus = InstallStatus = EFI_SUCCESS;
  NullProtocol = FALSE;
  InstalledBytes = 0;
  memset (Installed, 0, sizeof (Installed));
  SetHob (T70_CAMERA_DMA_MIN_BASE, T70_CAMERA_DMA_BYTES);
}

static VOID
RunEndOfDxe (VOID)
{
  CHECK (CameraDmaAcpiDxeEntry (NULL, NULL) == EFI_SUCCESS);
  CHECK (CreateCalls == 1 && Notify != NULL && NotifyContext == NULL);
  Notify (TestEvent, NotifyContext);
  CHECK (CloseCalls == 1);
}

static UINTN
FindResource (IN CONST UINT8 *Bytes, IN UINTN Length, IN UINT32 ExpectedBase)
{
  UINTN At, Found = 0, FoundAt = 0;
  for (At = sizeof (EFI_ACPI_DESCRIPTION_HEADER); At + CAMERA_DMA_RESOURCE_BYTES <= Length; At++) {
    if ((Bytes[At] == 0x86) && (Bytes[At + 1] == 9) && (Bytes[At + 2] == 0) &&
        (Bytes[At + 3] == 1) &&
        (CameraDmaReadLe32 (Bytes + At + 4) == ExpectedBase) &&
        (CameraDmaReadLe32 (Bytes + At + 8) == T70_CAMERA_DMA_BYTES) &&
        (Bytes[At + 12] == 0x79))
    {
      UINT8 Sum = 0;
      for (UINTN Index = 0; Index < CAMERA_DMA_RESOURCE_BYTES; Index++)
        Sum = (UINT8)(Sum + Bytes[At + Index]);
      CHECK (Sum == 0);
      FoundAt = At;
      Found++;
    }
  }
  CHECK (Found == 1);
  return FoundAt;
}

static VOID
CheckInstalled (UINT32 ExpectedBase)
{
  UINT8 Sum = 0;
  UINT32 TableLength;
  CHECK (InstallCalls == 1 && InstalledBytes >= sizeof (EFI_ACPI_DESCRIPTION_HEADER));
  CHECK (CameraDmaReadLe32 (Installed) == EFI_ACPI_6_5_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE);
  TableLength = CameraDmaReadLe32 (Installed + OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Length));
  CHECK (TableLength == InstalledBytes);
  CHECK (memcmp (Installed + 16, "T70CDMR", 7) == 0);
  (VOID)FindResource (Installed, InstalledBytes, ExpectedBase);
  for (UINTN Index = 0; Index < InstalledBytes; Index++) Sum = (UINT8)(Sum + Installed[Index]);
  CHECK (Sum == 0);
}

static VOID
TestHobSuccess (VOID)
{
  ResetMocks ();
  RunEndOfDxe ();
  CHECK (HobLookups == 1 && LocateCalls == 1 && InstallCalls == 1);
  CheckInstalled ((UINT32)T70_CAMERA_DMA_MIN_BASE);

  ResetMocks ();
  SetHob (T70_CAMERA_DMA_LIMIT - T70_CAMERA_DMA_BYTES, T70_CAMERA_DMA_BYTES);
  RunEndOfDxe ();
  CHECK (HobLookups == 1 && InstallCalls == 1);
  CheckInstalled ((UINT32)(T70_CAMERA_DMA_LIMIT - T70_CAMERA_DMA_BYTES));
}

static VOID
TestHobRefusals (VOID)
{
  ResetMocks ();
  HobPresent = FALSE;
  RunEndOfDxe ();
  CHECK (HobLookups == 1 && LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Signature ^= 1U;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Version++;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.RecordBytes--;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Bytes = 0x00800000ULL;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Base = T70_CAMERA_DMA_MIN_BASE + 1ULL;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Base = T70_CAMERA_DMA_MIN_BASE - EFI_PAGE_SIZE;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Hob.Name.Data1 ^= 1U;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Record.Base = T70_CAMERA_DMA_LIMIT;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  CHECK (CameraDmaValidateRange (~(UINT64)0 - 0xFFFULL, T70_CAMERA_DMA_BYTES) == EFI_COMPROMISED_DATA);
  TestHob.Record.Base = ~(UINT64)0 - 0xFFFULL;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Hob.Header.HobLength--;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);

  ResetMocks ();
  TestHob.Hob.Header.HobType = EFI_HOB_TYPE_MEMORY_ALLOCATION;
  RunEndOfDxe ();
  CHECK (LocateCalls == 0 && InstallCalls == 0);
}

static VOID
TestPublishFailures (VOID)
{
  ResetMocks ();
  LocateStatus = EFI_NOT_FOUND;
  RunEndOfDxe ();
  CHECK (HobLookups == 1 && LocateCalls == 1 && InstallCalls == 0);

  ResetMocks ();
  NullProtocol = TRUE;
  RunEndOfDxe ();
  CHECK (LocateCalls == 1 && InstallCalls == 0);

  ResetMocks ();
  InstallStatus = EFI_OUT_OF_RESOURCES;
  RunEndOfDxe ();
  CHECK (LocateCalls == 1 && InstallCalls == 1 && InstalledBytes == 0);

  ResetMocks ();
  CreateStatus = EFI_OUT_OF_RESOURCES;
  CHECK (CameraDmaAcpiDxeEntry (NULL, NULL) == EFI_OUT_OF_RESOURCES);
  CHECK (CreateCalls == 1 && HobLookups == 0 && InstallCalls == 0);
}

static VOID
TestTemplateRefusals (VOID)
{
  UINT8 Bad[CAMERA_DMA_SSDT_BYTES];
  UINT8 Out[CAMERA_DMA_SSDT_BYTES];
  UINT32 Length = 0;
  UINT32 TemplateLength = CameraDmaReadLe32 (cameradmassdt_aml_code + 4);
  UINTN At, Found = 0;

  CHECK (TemplateLength <= sizeof (Bad));
  CHECK (CameraDmaBuildSsdt (cameradmassdt_aml_code, T70_CAMERA_DMA_MIN_BASE,
                             Out, sizeof (Out), &Length) == EFI_SUCCESS);
  CHECK (Length == TemplateLength);

  memcpy (Bad, cameradmassdt_aml_code, TemplateLength);
  for (At = sizeof (EFI_ACPI_DESCRIPTION_HEADER); At + CAMERA_DMA_RESOURCE_BYTES <= TemplateLength; At++) {
    if ((Bad[At] == 0x86) && (Bad[At + 1] == 9) && (Bad[At + 3] == 1) &&
        (CameraDmaReadLe32 (Bad + At + 4) == 0xA5A5A5A5U))
    {
      Found++;
      Bad[At + 4] ^= 1;
    }
  }
  CHECK (Found == 1);
  CHECK (CameraDmaBuildSsdt (Bad, T70_CAMERA_DMA_MIN_BASE, Out, sizeof (Out), &Length) == EFI_COMPROMISED_DATA);
  CHECK (Length == 0);
  CHECK (CameraDmaBuildSsdt (cameradmassdt_aml_code, T70_CAMERA_DMA_MIN_BASE,
                             Out, TemplateLength - 1U, &Length) == EFI_COMPROMISED_DATA);
  CHECK (CameraDmaBuildSsdt (cameradmassdt_aml_code, T70_CAMERA_DMA_MIN_BASE + 1,
                             Out, sizeof (Out), &Length) == EFI_COMPROMISED_DATA);
}

int
main (VOID)
{
  Services.CreateEventEx = MockCreateEventEx;
  Services.CloseEvent = MockCloseEvent;
  Services.LocateProtocol = MockLocateProtocol;

  TestHobSuccess ();
  TestHobRefusals ();
  TestPublishFailures ();
  TestTemplateRefusals ();
  printf ("CameraDmaAcpiDxeTest checks: %u\n", Checks);
  return 0;
}
