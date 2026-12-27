/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Starts the firmware TPM from its stored state.
 *
 * Runs once file systems are connected. It reads the NV image the Windows
 * helper saved on the SD card ESP (\EFI\EmuTpm\nv-a.bin and nv-b.bin, two slots of
 * the crash-safe store) and the copy left in the reserved RAM slots, picks
 * one by EmuTpmNvChoose(), and starts the engine from it, or manufactures a
 * new TPM when neither is valid. It then sends TPM2_Startup, carries out a
 * pending physical-presence request, and installs the ready protocol that
 * lets Tcg2Dxe start. The helper is the only writer of TPM files.
 *
 * Once Tcg2Dxe is up it measures the S-CRTM version and the main firmware
 * volume into PCR0. At ReadyToBoot the platform hierarchy gets a random
 * authorization value, as firmware with a hardware TPM does, or is disabled
 * when that fails.
 */
#include <PiDxe.h>
#include <IndustryStandard/Tpm20.h>
#include <IndustryStandard/UefiTcgPlatform.h>
#include <Guid/FileInfo.h>
#include "../../../Library/T70SdEsp.h"
#include <Protocol/EmuTpmEngine.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/Tcg2Protocol.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/ReportStatusCodeLib.h>
#include <Library/Tpm2CommandLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <EmuTpm/Layout.h>
#include <EmuTpm/Measurements.h>
#include <EmuTpm/NvImage.h>

#define STORE_DIRECTORY  L"\\EFI\\EmuTpm"
#define PPI_SUCCESS      0x00000000U
#define PPI_FAILURE      0xFFFFFFF1U

/* TCG Physical Presence Interface operations carried out here. */
#define PPI_CLEAR                    5U
#define PPI_ENABLE_ACTIVATE_CLEAR    14U
#define PPI_CLEAR_ENABLE_ACTIVATE    21U
#define PPI_EN_ACT_CLEAR_EN_ACT      22U
#define PPI_SET_PCR_BANKS            23U
#define PPI_CHANGE_EPS               24U

STATIC CONST CHAR16  *mSlotNames[2] = { STORE_DIRECTORY L"\\nv-a.bin", STORE_DIRECTORY L"\\nv-b.bin" };

STATIC EMU_TPM_ENGINE_PROTOCOL  *mEngine;
STATIC VOID                     *mTcg2Registration;
STATIC BOOLEAN                  mMeasured;
STATIC BOOLEAN                  mPlatformClosed;
STATIC EFI_HANDLE               mReadyHandle;

/* ---- ESP files ---------------------------------------------------------- */

typedef struct {
  EFI_FILE_PROTOCOL    *File[2];
} FILE_SLOTS;

STATIC
int
FileRead (
  void      *Context,
  unsigned  Slot,
  uint32_t  Offset,
  void      *Buffer,
  uint32_t  Size
  )
{
  FILE_SLOTS  *Files = Context;
  UINTN       Done   = Size;

  ZeroMem (Buffer, Size);
  if ((Slot > 1) || (Files->File[Slot] == NULL)) {
    return 0;   /* a missing file reads as an empty slot */
  }

  if (EFI_ERROR (Files->File[Slot]->SetPosition (Files->File[Slot], Offset)) ||
      EFI_ERROR (Files->File[Slot]->Read (Files->File[Slot], &Done, Buffer)) ||
      (Done != Size))
  {
    ZeroMem (Buffer, Size);
  }

  return 0;
}

STATIC
int
FileRefuse (
  void        *Context,
  unsigned    Slot,
  uint32_t    Offset,
  const void  *Buffer,
  uint32_t    Size
  )
{
  (VOID)Context;
  (VOID)Slot;
  (VOID)Offset;
  (VOID)Buffer;
  (VOID)Size;
  return -1;
}

STATIC
int
FileFlush (
  void      *Context,
  unsigned  Slot
  )
{
  (VOID)Context;
  (VOID)Slot;
  return -1;
}

/* Newest valid image on one volume, or FALSE. */
STATIC
BOOLEAN
ReadVolume (
  IN  EFI_HANDLE  Handle,
  OUT UINT8       *Image,
  IN  UINT8       *Scratch
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
  EFI_FILE_PROTOCOL                *Root;
  FILE_SLOTS                       Files;
  EMU_TPM_NV_SLOTS                 Slots = { &Files, FileRead, FileRefuse, FileFlush };
  UINTN                            Index;
  int                              Found;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem)) ||
      EFI_ERROR (FileSystem->OpenVolume (FileSystem, &Root)))
  {
    return FALSE;
  }

  ZeroMem (&Files, sizeof (Files));
  for (Index = 0; Index < 2; Index++) {
    if (EFI_ERROR (Root->Open (Root, &Files.File[Index], (CHAR16 *)mSlotNames[Index], EFI_FILE_MODE_READ, 0))) {
      Files.File[Index] = NULL;
    }
  }

  Found = (Files.File[0] != NULL || Files.File[1] != NULL) ? EmuTpmNvSlotsLoad (&Slots, Image, Scratch) : -1;
  for (Index = 0; Index < 2; Index++) {
    if (Files.File[Index] != NULL) {
      Files.File[Index]->Close (Files.File[Index]);
    }
  }

  Root->Close (Root);
  return Found >= 0;
}

/*
 * The stored image to start from. With more than one volume holding a
 * store, the one continuing the RAM copy's instance wins, then the newest.
 */
STATIC
BOOLEAN
ReadDisk (
  OUT UINT8        *Disk,
  IN  CONST UINT8  *Ram OPTIONAL
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;
  UINT8       *Candidate;
  UINT8       *Scratch;
  BOOLEAN     Have = FALSE;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }

  Candidate = AllocatePool (EMU_TPM_NV_IMAGE_SIZE);
  Scratch   = AllocatePool (EMU_TPM_NV_IMAGE_SIZE);
  for (Index = 0; Candidate != NULL && Scratch != NULL && Index < Count; Index++) {
    BOOLEAN  Better;
    if (!T70IsSdEsp (Handles[Index]) || !ReadVolume (Handles[Index], Candidate, Scratch)) {
      continue;
    }

    if (!Have) {
      Better = TRUE;
    } else if ((Ram != NULL) && (EmuTpmNvSameInstance (Candidate, Ram) != EmuTpmNvSameInstance (Disk, Ram))) {
      Better = EmuTpmNvSameInstance (Candidate, Ram);
    } else {
      Better = EmuTpmNvSequence (Candidate) > EmuTpmNvSequence (Disk);
    }

    if (Better) {
      CopyMem (Disk, Candidate, EMU_TPM_NV_IMAGE_SIZE);
      Have = TRUE;
    }
  }

  if (Candidate != NULL) {
    FreePool (Candidate);
  }

  if (Scratch != NULL) {
    FreePool (Scratch);
  }

  FreePool (Handles);
  return Have;
}

/* ---- Physical presence -------------------------------------------------- */

STATIC
VOID
PlatformSession (
  OUT TPMS_AUTH_COMMAND  *Session
  )
{
  /* The platform hierarchy still has its empty authorization at this point. */
  ZeroMem (Session, sizeof (*Session));
  Session->sessionHandle = TPM_RS_PW;
}

STATIC
EFI_STATUS
RunPpiOperation (
  IN UINT32  Operation,
  IN UINT32  Parameter
  )
{
  TPMS_AUTH_COMMAND   Session;
  TPML_PCR_SELECTION  Selection;
  TPMI_YES_NO         Success;
  UINT32              MaxPcr;
  UINT32              Needed;
  UINT32              Available;
  EFI_STATUS          Status;
  UINT32              Index;
  /* The banks Tcg2Dxe extends and logs (PcdTpm2HashMask in t70pro.dsc). */
  STATIC CONST struct {
    UINT32           Bit;
    TPMI_ALG_HASH    Alg;
  } Banks[] = {
    { EFI_TCG2_BOOT_HASH_ALG_SHA1,   TPM_ALG_SHA1   },
    { EFI_TCG2_BOOT_HASH_ALG_SHA256, TPM_ALG_SHA256 },
  };

  PlatformSession (&Session);
  switch (Operation) {
    case PPI_CLEAR:
    case PPI_ENABLE_ACTIVATE_CLEAR:
    case PPI_CLEAR_ENABLE_ACTIVATE:
    case PPI_EN_ACT_CLEAR_EN_ACT:
      Status = Tpm2ClearControl (TPM_RH_PLATFORM, &Session, NO);
      if (!EFI_ERROR (Status)) {
        Status = Tpm2Clear (TPM_RH_PLATFORM, &Session);
      }

      return Status;

    case PPI_SET_PCR_BANKS:
      /* Takes effect at the next start of the engine, i.e. the next boot. */
      if ((Parameter & ~(UINT32)(EFI_TCG2_BOOT_HASH_ALG_SHA1 | EFI_TCG2_BOOT_HASH_ALG_SHA256)) != 0) {
        return EFI_INVALID_PARAMETER;
      }

      ZeroMem (&Selection, sizeof (Selection));
      Available = 0;
      for (Index = 0; Index < ARRAY_SIZE (Banks); Index++) {
        Selection.pcrSelections[Index].hash         = Banks[Index].Alg;
        Selection.pcrSelections[Index].sizeofSelect = PCR_SELECT_MAX;
        if ((Parameter & Banks[Index].Bit) != 0) {
          SetMem (Selection.pcrSelections[Index].pcrSelect, PCR_SELECT_MAX, 0xFF);
          Available++;
        }
      }

      if (Available == 0) {
        return EFI_INVALID_PARAMETER;
      }

      Selection.count = ARRAY_SIZE (Banks);
      Status          = Tpm2PcrAllocate (TPM_RH_PLATFORM, &Session, &Selection, &Success, &MaxPcr, &Needed, &Available);
      return (!EFI_ERROR (Status) && (Success == YES)) ? EFI_SUCCESS : EFI_DEVICE_ERROR;

    case PPI_CHANGE_EPS:
      return Tpm2ChangeEPS (TPM_RH_PLATFORM, &Session);

    default:
      return EFI_UNSUPPORTED;
  }
}

/*
 * The request is retired and committed before the operation runs, with a
 * failure response until it completes. A reset or a failed commit can then
 * at worst lose an operation, never run it twice: a second clear or EPS
 * change after the OS has provisioned the TPM again would destroy its keys.
 * When the request cannot be retired the operation does not run, and it
 * stays pending for the next boot.
 */
STATIC
VOID
RunPendingPpi (
  VOID
  )
{
  EMU_TPM_NV_PLATFORM  Platform;
  UINT32               Operation;
  UINT32               Parameter;
  EFI_STATUS           Status;

  if (EFI_ERROR (mEngine->GetPlatform (mEngine, &Platform)) || (Platform.PpiRequest == 0)) {
    return;
  }

  Operation               = Platform.PpiRequest;
  Parameter               = Platform.PpiParameter;
  Platform.PpiLastRequest = Operation;
  Platform.PpiResponse    = PPI_FAILURE;
  Platform.PpiRequest     = 0;
  Platform.PpiParameter   = 0;
  Status                  = mEngine->SetPlatform (mEngine, &Platform);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "EmuTpm: PPI %u not run, request not retired: %r\n", Operation, Status));
    return;
  }

  Status = RunPpiOperation (Operation, Parameter);
  DEBUG ((DEBUG_INFO, "EmuTpm: PPI %u: %r\n", Operation, Status));
  if (EFI_ERROR (Status) || EFI_ERROR (mEngine->GetPlatform (mEngine, &Platform))) {
    return;
  }

  Platform.PpiResponse = PPI_SUCCESS;
  Status               = mEngine->SetPlatform (mEngine, &Platform);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "EmuTpm: PPI %u ran, success not recorded: %r\n", Operation, Status));
  }
}

/*
 * Memory overwrite request: the OS asked for memory to be cleared before
 * the next OS starts. Free memory is all that can still hold its secrets
 * at this point; everything firmware allocated so far is its own.
 */
STATIC
VOID
ClearFreeMemory (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map = NULL;
  EFI_MEMORY_DESCRIPTOR  *Entry;
  UINTN                  Size = 0;
  UINTN                  Key;
  UINTN                  DescriptorSize;
  UINT32                 Version;
  EFI_STATUS             Status;

  Status = gBS->GetMemoryMap (&Size, Map, &Key, &DescriptorSize, &Version);
  while (Status == EFI_BUFFER_TOO_SMALL) {
    if (Map != NULL) {
      FreePool (Map);
    }

    Size += 8 * DescriptorSize;
    Map   = AllocatePool (Size);
    if (Map == NULL) {
      return;
    }

    Status = gBS->GetMemoryMap (&Size, Map, &Key, &DescriptorSize, &Version);
  }

  if (EFI_ERROR (Status)) {
    if (Map != NULL) {
      FreePool (Map);
    }

    return;
  }

  for (Entry = Map; (UINT8 *)Entry < (UINT8 *)Map + Size; Entry = NEXT_MEMORY_DESCRIPTOR (Entry, DescriptorSize)) {
    if (Entry->Type == EfiConventionalMemory) {
      ZeroMem ((VOID *)(UINTN)Entry->PhysicalStart, EFI_PAGES_TO_SIZE ((UINTN)Entry->NumberOfPages));
    }
  }

  FreePool (Map);
}

/* ---- Measurements ------------------------------------------------------- */

/* Event data that fits the stack buffer of Measure(); larger events use pool. */
#define MEASURE_LOCAL_EVENT_SIZE  128U

STATIC_ASSERT (EMU_TPM_FV_BLOB2_SIZE <= MEASURE_LOCAL_EVENT_SIZE, "firmware blob event needs no allocation");

/*
 * Hash Data into PCR0 and log the event. Tcg2 returns EFI_VOLUME_FULL when
 * the PCR was extended but the log could not take the entry; it then reports
 * the log as truncated itself, and the measurement counts as made.
 */
STATIC
EFI_STATUS
Measure (
  IN EFI_TCG2_PROTOCOL  *Tcg2,
  IN UINT32             EventType,
  IN CONST VOID         *EventData,
  IN UINT32             EventSize,
  IN CONST VOID         *Data,
  IN UINT64             DataSize
  )
{
  UINT8           Local[OFFSET_OF (EFI_TCG2_EVENT, Event) + MEASURE_LOCAL_EVENT_SIZE];
  EFI_TCG2_EVENT  *Event;
  EFI_STATUS      Status;
  UINT32          Total = (UINT32)OFFSET_OF (EFI_TCG2_EVENT, Event) + EventSize;

  Event = (EFI_TCG2_EVENT *)Local;
  if (Total > sizeof (Local)) {
    Event = AllocatePool (Total);
    if (Event == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  ZeroMem (Event, OFFSET_OF (EFI_TCG2_EVENT, Event));
  Event->Size                 = Total;
  Event->Header.HeaderSize    = sizeof (EFI_TCG2_EVENT_HEADER);
  Event->Header.HeaderVersion = EFI_TCG2_EVENT_HEADER_VERSION;
  Event->Header.PCRIndex      = 0;
  Event->Header.EventType     = EventType;
  CopyMem (Event->Event, EventData, EventSize);
  Status = Tcg2->HashLogExtendEvent (Tcg2, 0, (EFI_PHYSICAL_ADDRESS)(UINTN)Data, DataSize, Event);
  if (Event != (EFI_TCG2_EVENT *)Local) {
    FreePool (Event);
  }

  return (Status == EFI_VOLUME_FULL) ? EFI_SUCCESS : Status;
}

/* A PCR0 event that is missing: logged and reported as a TPM device error. */
STATIC
VOID
MeasureFailed (
  IN CONST CHAR8  *What,
  IN EFI_STATUS   Status
  )
{
  DEBUG ((DEBUG_ERROR, "EmuTpm: PCR0 %a not measured: %r\n", What, Status));
  REPORT_STATUS_CODE (
    EFI_ERROR_CODE | EFI_ERROR_MINOR,
    PcdGet32 (PcdStatusCodeSubClassTpmDevice) | EFI_P_EC_INTERFACE_ERROR
    );
}

/* The main firmware volume as SEC decompressed it, or NULL. */
STATIC
CONST EFI_FIRMWARE_VOLUME_HEADER *
FindMainFv (
  VOID
  )
{
  STATIC CONST EFI_GUID                 FileName = EMU_TPM_FV_MAIN_FILE;
  STATIC CONST EFI_GUID                 FvName   = EMU_TPM_FV_MAIN_NAME;
  EFI_PEI_HOB_POINTERS                  Hob;
  CONST EFI_FIRMWARE_VOLUME_HEADER      *Fv;
  CONST EFI_FIRMWARE_VOLUME_EXT_HEADER  *Ext;

  for (Hob.Raw = GetFirstHob (EFI_HOB_TYPE_FV2); Hob.Raw != NULL; Hob.Raw = GetNextHob (EFI_HOB_TYPE_FV2, GET_NEXT_HOB (Hob))) {
    if (!CompareGuid (&Hob.FirmwareVolume2->FileName, &FileName)) {
      continue;
    }

    Fv = (CONST EFI_FIRMWARE_VOLUME_HEADER *)(UINTN)Hob.FirmwareVolume2->BaseAddress;
    if ((Fv->Signature != EFI_FVH_SIGNATURE) || (Fv->FvLength != Hob.FirmwareVolume2->Length) ||
        (Fv->ExtHeaderOffset == 0) || (Fv->ExtHeaderOffset + sizeof (*Ext) > Fv->FvLength))
    {
      return NULL;
    }

    Ext = (CONST EFI_FIRMWARE_VOLUME_EXT_HEADER *)((CONST UINT8 *)Fv + Fv->ExtHeaderOffset);
    return CompareGuid (&Ext->FvName, &FvName) ? Fv : NULL;
  }

  return NULL;
}

/*
 * PCR0: what a hardware root of trust would have measured before DXE. Here
 * the measurer is the firmware itself, so PCR0 attests the firmware image
 * only as far as that firmware is honest.
 *
 * Tcg2 is installed once, so this runs once. A measurement that fails is
 * reported, not redone later: Tcg2Dxe extends the PCR0-7 separators at
 * ReadyToBoot, and an event after them would not give the value of a normal
 * boot either. Without either event PCR0 differs from every normal boot, so
 * nothing sealed to it is released. The events are built without allocating
 * memory, so what can fail is the TPM itself (Tcg2 then disables it) or a
 * missing main volume.
 */
STATIC
VOID
EFIAPI
OnTcg2 (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_TCG2_PROTOCOL                 *Tcg2;
  CONST CHAR16                      *Version;
  CONST EFI_FIRMWARE_VOLUME_HEADER  *Fv;
  UINT8                             Blob[EMU_TPM_FV_BLOB2_SIZE];
  EFI_STATUS                        Status;

  (VOID)Context;
  if (mMeasured || EFI_ERROR (gBS->LocateProtocol (&gEfiTcg2ProtocolGuid, NULL, (VOID **)&Tcg2))) {
    return;
  }

  mMeasured = TRUE;
  gBS->CloseEvent (Event);
  Version = (CONST CHAR16 *)PcdGetPtr (PcdFirmwareVersionString);
  Status  = Measure (Tcg2, EV_S_CRTM_VERSION, Version, (UINT32)StrSize (Version), Version, StrSize (Version));
  if (EFI_ERROR (Status)) {
    MeasureFailed ("S-CRTM version", Status);
  }

  Fv = FindMainFv ();
  if (Fv == NULL) {
    MeasureFailed ("firmware blob (main volume not found)", EFI_NOT_FOUND);
    return;
  }

  EmuTpmFvBlob2 (Blob, (UINTN)Fv, Fv->FvLength);
  Status = Measure (Tcg2, EV_EFI_PLATFORM_FIRMWARE_BLOB2, Blob, sizeof (Blob), Fv, (UINTN)Fv->FvLength);
  if (EFI_ERROR (Status)) {
    MeasureFailed ("firmware blob", Status);
  }
}

/* ---- ReadyToBoot -------------------------------------------------------- */

/*
  TPM2_GetRandom through the engine. SecurityPkg's Tpm2CommandLib has no
  wrapper for it.
*/
STATIC
EFI_STATUS
GetRandom (
  OUT TPM2B_DIGEST  *Random
  )
{
  UINT8       Command[12];
  UINT8       Response[sizeof (TPM2_RESPONSE_HEADER) + sizeof (TPM2B_DIGEST)];
  UINT32      ResponseSize;
  UINT16      Size;
  EFI_STATUS  Status;

  WriteUnaligned16 ((UINT16 *)&Command[0], SwapBytes16 (TPM_ST_NO_SESSIONS));
  WriteUnaligned32 ((UINT32 *)&Command[2], SwapBytes32 (sizeof (Command)));
  WriteUnaligned32 ((UINT32 *)&Command[6], SwapBytes32 (TPM_CC_GetRandom));
  WriteUnaligned16 ((UINT16 *)&Command[10], SwapBytes16 (SHA256_DIGEST_SIZE));
  ResponseSize = sizeof (Response);
  Status       = mEngine->Submit (mEngine, Command, sizeof (Command), Response, &ResponseSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((ResponseSize < sizeof (TPM2_RESPONSE_HEADER) + sizeof (UINT16)) ||
      (SwapBytes32 (ReadUnaligned32 ((UINT32 *)&Response[6])) != TPM_RC_SUCCESS))
  {
    return EFI_DEVICE_ERROR;
  }

  Size = SwapBytes16 (ReadUnaligned16 ((UINT16 *)&Response[10]));
  if ((Size == 0) || (Size > sizeof (Random->buffer)) ||
      (ResponseSize < sizeof (TPM2_RESPONSE_HEADER) + sizeof (UINT16) + Size))
  {
    return EFI_DEVICE_ERROR;
  }

  Random->size = Size;
  CopyMem (Random->buffer, &Response[12], Size);
  ZeroMem (Response, sizeof (Response));
  return EFI_SUCCESS;
}

/*
 * Keep the OS away from the empty platform authorization: a random value, as
 * firmware with a hardware TPM sets, or, when that fails, the platform
 * hierarchy disabled (phEnable NO). TPM2_Startup(CLEAR) at the next boot
 * restores both for the physical-presence operations.
 */
STATIC
EFI_STATUS
ClosePlatformHierarchy (
  VOID
  )
{
  TPMS_AUTH_COMMAND  Session;
  TPM2B_AUTH         NewAuth;
  TPM2B_DIGEST       Random;
  EFI_STATUS         Status;

  Status = GetRandom (&Random);
  if (!EFI_ERROR (Status)) {
    NewAuth.size = Random.size;
    CopyMem (NewAuth.buffer, Random.buffer, Random.size);
    PlatformSession (&Session);
    Status = Tpm2HierarchyChangeAuth (TPM_RH_PLATFORM, &Session, &NewAuth);
    ZeroMem (&NewAuth, sizeof (NewAuth));
    ZeroMem (&Random, sizeof (Random));
    if (!EFI_ERROR (Status)) {
      return EFI_SUCCESS;
    }
  }

  DEBUG ((DEBUG_ERROR, "EmuTpm: no random platform auth (%r), disabling the platform hierarchy\n", Status));
  PlatformSession (&Session);
  return Tpm2HierarchyControl (TPM_RH_PLATFORM, &Session, TPM_RH_PLATFORM, NO);
}

/*
 * Done once it has worked. When neither step reached the engine (its lock
 * was taken, see EngineSubmit), the next ReadyToBoot tries again.
 */
STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS  Status;

  (VOID)Event;
  (VOID)Context;
  if (mPlatformClosed) {
    return;
  }

  Status          = ClosePlatformHierarchy ();
  mPlatformClosed = !EFI_ERROR (Status);
  DEBUG ((EFI_ERROR (Status) ? DEBUG_ERROR : DEBUG_INFO, "EmuTpm: platform hierarchy closed: %r\n", Status));
}

/* ---- Entry -------------------------------------------------------------- */

EFI_STATUS
EFIAPI
EmuTpmStoreDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS           Status;
  UINT8                *Ram;
  UINT8                *Disk;
  BOOLEAN              HaveRam;
  BOOLEAN              HaveDisk;
  INT32                Choice;
  EMU_TPM_NV_PLATFORM  Platform;
  EFI_EVENT            Event;

  (VOID)ImageHandle;
  (VOID)SystemTable;
  Status = gBS->LocateProtocol (&gEmuTpmEngineProtocolGuid, NULL, (VOID **)&mEngine);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Ram  = AllocatePool (EMU_TPM_NV_IMAGE_SIZE);
  Disk = AllocatePool (EMU_TPM_NV_IMAGE_SIZE);
  if ((Ram == NULL) || (Disk == NULL)) {
    if (Ram != NULL) {
      FreePool (Ram);
    }

    if (Disk != NULL) {
      FreePool (Disk);
    }

    return EFI_OUT_OF_RESOURCES;
  }

  HaveRam  = !EFI_ERROR (mEngine->ReadRamImage (mEngine, Ram));
  HaveDisk = ReadDisk (Disk, HaveRam ? Ram : NULL);
  Choice   = EmuTpmNvChoose (HaveDisk ? Disk : NULL, HaveRam ? Ram : NULL);
  DEBUG ((DEBUG_INFO, "EmuTpm: RAM %d, disk %d, using %d\n", HaveRam, HaveDisk, Choice));
  switch (Choice) {
    case EMU_TPM_NV_USE_DISK:
      Status = mEngine->PowerOn (mEngine, Disk, NULL, EMU_TPM_SOURCE_DISK);
      break;
    case EMU_TPM_NV_USE_RAM:
      Status = mEngine->PowerOn (mEngine, Ram, NULL, EMU_TPM_SOURCE_RAM);
      break;
    default:
      Status = mEngine->PowerOn (mEngine, NULL, NULL, EMU_TPM_SOURCE_NONE);
      break;
  }

  ZeroMem (Ram, EMU_TPM_NV_IMAGE_SIZE);
  ZeroMem (Disk, EMU_TPM_NV_IMAGE_SIZE);
  FreePool (Ram);
  FreePool (Disk);
  if (!EFI_ERROR (Status)) {
    Status = Tpm2Startup (TPM_SU_CLEAR);
    if (!EFI_ERROR (Status)) {
      (VOID)Tpm2SelfTest (NO);
      RunPendingPpi ();
      if (!EFI_ERROR (mEngine->GetPlatform (mEngine, &Platform)) && ((Platform.MorControl & 1U) != 0)) {
        ClearFreeMemory ();
      }

      (VOID)EfiCreateProtocolNotifyEvent (&gEfiTcg2ProtocolGuid, TPL_CALLBACK, OnTcg2, NULL, &mTcg2Registration);
      (VOID)EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &Event);
    }

    DEBUG ((DEBUG_INFO, "EmuTpm: startup %r\n", Status));
  }

  /*
   * Installed whatever happened: Tcg2Dxe then starts and finds either a
   * working TPM or none (Tpm2RequestUseTpm fails and it stays quiet).
   */
  return gBS->InstallProtocolInterface (&mReadyHandle, &gEmuTpmReadyProtocolGuid, EFI_NATIVE_INTERFACE, NULL);
}
