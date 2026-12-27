/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host test of the actual EmuTpmStoreDxe with fake boot services, engine,
 * Tcg2 protocol and TPM commands: start-up allocation, physical-presence
 * request retirement, the PCR0 measurements and the platform hierarchy at
 * ReadyToBoot.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _PCD_GET_MODE_PTR_PcdFirmwareVersionString     ((VOID *)L"4.1")
#define _PCD_GET_MODE_32_PcdStatusCodeSubClassTpmDevice  0x010E0000U

#include "../../Drivers/EmuTpmStoreDxe/EmuTpmStoreDxe.c"

static unsigned  Checks;
#define CHECK(x)  do { Checks++; if (!(x)) { fprintf (stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort (); } } while (0)

EFI_GUID  gEfiPartitionInfoProtocolGuid   = { 0x5, 0, 0, { 0 } };
EFI_GUID  gEfiDevicePathProtocolGuid      = { 0x6, 0, 0, { 0 } };
EFI_GUID  gEfiPartTypeSystemPartGuid      = { 0x7, 0, 0, { 0 } };
EFI_GUID  gEmuTpmEngineProtocolGuid        = { 0x1, 0, 0, { 0 } };
EFI_GUID  gEmuTpmReadyProtocolGuid         = { 0x2, 0, 0, { 0 } };
EFI_GUID  gEfiSimpleFileSystemProtocolGuid = { 0x3, 0, 0, { 0 } };
EFI_GUID  gEfiTcg2ProtocolGuid             = { 0x4, 0, 0, { 0 } };

/* ---- Library fakes ------------------------------------------------------- */

VOID *EFIAPI ZeroMem (VOID *B, UINTN L) { return memset (B, 0, L); }
VOID *EFIAPI SetMem (VOID *B, UINTN L, UINT8 V) { return memset (B, V, L); }
VOID *EFIAPI CopyMem (VOID *D, CONST VOID *S, UINTN L) { return memmove (D, S, L); }
BOOLEAN EFIAPI CompareGuid (CONST GUID *A, CONST GUID *B) { return memcmp (A, B, sizeof (*A)) == 0; }
UINT16 EFIAPI SwapBytes16 (UINT16 V) { return (UINT16)((V << 8) | (V >> 8)); }
UINT32 EFIAPI SwapBytes32 (UINT32 V) { return __builtin_bswap32 (V); }
UINT16 EFIAPI ReadUnaligned16 (CONST VOID *P) { UINT16 V; memcpy (&V, P, 2); return V; }
UINT32 EFIAPI ReadUnaligned32 (CONST VOID *P) { UINT32 V; memcpy (&V, P, 4); return V; }
UINT16 EFIAPI WriteUnaligned16 (VOID *P, UINT16 V) { memcpy (P, &V, 2); return V; }
UINT32 EFIAPI WriteUnaligned32 (VOID *P, UINT32 V) { memcpy (P, &V, 4); return V; }
UINTN EFIAPI StrSize (CONST CHAR16 *S) { UINTN N = 0; while (S[N] != 0) { N++; } return (N + 1) * sizeof (CHAR16); }
VOID EFIAPI DebugPrint (UINTN Level, CONST CHAR8 *Format, ...) { (void)Level; (void)Format; }
BOOLEAN EFIAPI DebugPrintEnabled (VOID) { return FALSE; }
BOOLEAN EFIAPI DebugPrintLevelEnabled (CONST UINTN Level) { (void)Level; return FALSE; }
BOOLEAN EFIAPI DebugAssertEnabled (VOID) { return FALSE; }
VOID EFIAPI DebugAssert (CONST CHAR8 *File, UINTN Line, CONST CHAR8 *Text) { (void)File; (void)Line; (void)Text; abort (); }

/* Pool with failure injection and a count of blocks still held. */
static int       AllocFailFrom = -1;   /* index of the first failing allocation, -1 none */
static unsigned  AllocCalls, Outstanding;

VOID *EFIAPI AllocatePool (UINTN Size)
{
  unsigned  Index = AllocCalls++;

  if ((AllocFailFrom >= 0) && (Index >= (unsigned)AllocFailFrom)) {
    return NULL;
  }

  Outstanding++;
  return malloc (Size);
}

VOID *EFIAPI AllocateZeroPool (UINTN Size) { VOID *P = AllocatePool (Size); return P == NULL ? NULL : memset (P, 0, Size); }
VOID EFIAPI FreePool (VOID *P) { CHECK (Outstanding > 0); Outstanding--; free (P); }

static unsigned  ErrorCodes;
BOOLEAN EFIAPI ReportProgressCodeEnabled (VOID) { return FALSE; }
BOOLEAN EFIAPI ReportErrorCodeEnabled (VOID) { return TRUE; }
BOOLEAN EFIAPI ReportDebugCodeEnabled (VOID) { return FALSE; }
EFI_STATUS EFIAPI ReportStatusCode (EFI_STATUS_CODE_TYPE Type, EFI_STATUS_CODE_VALUE Value)
{
  CHECK ((Type & EFI_STATUS_CODE_TYPE_MASK) == EFI_ERROR_CODE);
  CHECK (Value == (0x010E0000U | EFI_P_EC_INTERFACE_ERROR));
  ErrorCodes++;
  return EFI_SUCCESS;
}

/* ---- Firmware volume and HOBs -------------------------------------------- */

static union {
  EFI_FIRMWARE_VOLUME_HEADER  Header;
  UINT8                       Bytes[0x1000];
} Fv;
static struct {
  EFI_HOB_FIRMWARE_VOLUME2    Fv2;
  EFI_HOB_GENERIC_HEADER      End;
} Hobs;
static BOOLEAN  HaveFvHob;

static void BuildFv (void)
{
  STATIC CONST EFI_GUID           Name = EMU_TPM_FV_MAIN_NAME;
  STATIC CONST EFI_GUID           File = EMU_TPM_FV_MAIN_FILE;
  EFI_FIRMWARE_VOLUME_EXT_HEADER  *Ext;

  memset (&Fv, 0x5A, sizeof (Fv));
  Fv.Header.Signature       = EFI_FVH_SIGNATURE;
  Fv.Header.FvLength        = sizeof (Fv);
  Fv.Header.ExtHeaderOffset = 0x100;
  Ext                       = (EFI_FIRMWARE_VOLUME_EXT_HEADER *)&Fv.Bytes[0x100];
  Ext->FvName               = Name;
  Ext->ExtHeaderSize        = sizeof (*Ext);
  memset (&Hobs, 0, sizeof (Hobs));
  Hobs.Fv2.Header.HobType   = EFI_HOB_TYPE_FV2;
  Hobs.Fv2.Header.HobLength = sizeof (Hobs.Fv2);
  Hobs.Fv2.BaseAddress      = (EFI_PHYSICAL_ADDRESS)(UINTN)&Fv;
  Hobs.Fv2.Length           = sizeof (Fv);
  Hobs.Fv2.FileName         = File;
  Hobs.End.HobType          = EFI_HOB_TYPE_END_OF_HOB_LIST;
  Hobs.End.HobLength        = sizeof (Hobs.End);
}

VOID *EFIAPI GetNextHob (UINT16 Type, CONST VOID *Start)
{
  CONST EFI_HOB_GENERIC_HEADER  *Hob = Start;

  for ( ; Hob->HobType != EFI_HOB_TYPE_END_OF_HOB_LIST; Hob = (CONST VOID *)((CONST UINT8 *)Hob + Hob->HobLength)) {
    if (Hob->HobType == Type) {
      return (VOID *)Hob;
    }
  }

  return NULL;
}

VOID *EFIAPI GetFirstHob (UINT16 Type) { return HaveFvHob ? GetNextHob (Type, &Hobs) : NULL; }

/* ---- Engine -------------------------------------------------------------- */

static EMU_TPM_NV_PLATFORM  Running, Committed;
static EFI_STATUS           SetPlatformFail[4];   /* result of the n-th SetPlatform */
static unsigned             SetPlatformCalls, Commands;
static EFI_STATUS           SubmitFail[4];        /* result of the n-th GetRandom */
static unsigned             RandomCalls;

static EFI_STATUS EFIAPI FakeReadRam (EMU_TPM_ENGINE_PROTOCOL *This, UINT8 *Image) { (void)This; (void)Image; return EFI_NOT_FOUND; }

static EFI_STATUS EFIAPI FakePowerOn (EMU_TPM_ENGINE_PROTOCOL *This, CONST UINT8 *Image, CONST UINT8 *Id, UINT32 Source)
{
  (void)This; (void)Image; (void)Id;
  CHECK (Source == EMU_TPM_SOURCE_NONE);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI FakeSubmit (EMU_TPM_ENGINE_PROTOCOL *This, CONST UINT8 *Command, UINT32 CommandSize,
                                     UINT8 *Response, UINT32 *ResponseSize)
{
  EFI_STATUS  Status;
  UINT8       Out[12 + 32];

  (void)This;
  CHECK (CommandSize == 12 && SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)&Command[6])) == TPM_CC_GetRandom);
  Status = RandomCalls < 4 ? SubmitFail[RandomCalls] : EFI_SUCCESS;
  RandomCalls++;
  if (EFI_ERROR (Status)) {
    return Status;
  }

  memset (Out, 0xA5, sizeof (Out));
  WriteUnaligned16 ((UINT16 *)&Out[0], SwapBytes16 (TPM_ST_NO_SESSIONS));
  WriteUnaligned32 ((UINT32 *)&Out[2], SwapBytes32 (sizeof (Out)));
  WriteUnaligned32 ((UINT32 *)&Out[6], 0);
  WriteUnaligned16 ((UINT16 *)&Out[10], SwapBytes16 (32));
  CHECK (*ResponseSize >= sizeof (Out));
  memcpy (Response, Out, sizeof (Out));
  *ResponseSize = sizeof (Out);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI FakeGetPlatform (EMU_TPM_ENGINE_PROTOCOL *This, EMU_TPM_NV_PLATFORM *Platform)
{
  (void)This;
  *Platform = Running;
  return EFI_SUCCESS;
}

/* EFI_NOT_READY: lock taken, nothing changes. EFI_DEVICE_ERROR: the words
   change in the running image but the commit fails. */
static EFI_STATUS EFIAPI FakeSetPlatform (EMU_TPM_ENGINE_PROTOCOL *This, CONST EMU_TPM_NV_PLATFORM *Platform)
{
  EFI_STATUS  Status = SetPlatformCalls < 4 ? SetPlatformFail[SetPlatformCalls] : EFI_SUCCESS;

  (void)This;
  SetPlatformCalls++;
  if (Status == EFI_NOT_READY) {
    return Status;
  }

  Running = *Platform;
  if (!EFI_ERROR (Status)) {
    Committed = Running;
  }

  return Status;
}

static EMU_TPM_ENGINE_PROTOCOL  Engine = { 1, FakeReadRam, FakePowerOn, FakeSubmit, FakeGetPlatform, FakeSetPlatform };

/* Every TPM command commits the running image, platform words included,
   as _plat__NvCommit does. */
static void EngineCommand (void) { Commands++; Committed = Running; }

/* ---- TPM commands -------------------------------------------------------- */

static EFI_STATUS           ClearResult, ChangeAuthResult, ControlResult;
static unsigned             ClearCalls, EpsCalls, ChangeAuthCalls, ControlCalls;
static EMU_TPM_NV_PLATFORM  CommittedAtOperation;

EFI_STATUS EFIAPI Tpm2Startup (TPM_SU Type) { CHECK (Type == TPM_SU_CLEAR); return EFI_SUCCESS; }
EFI_STATUS EFIAPI Tpm2SelfTest (TPMI_YES_NO Full) { (void)Full; return EFI_SUCCESS; }

EFI_STATUS EFIAPI Tpm2ClearControl (TPMI_RH_CLEAR Auth, TPMS_AUTH_COMMAND *Session, TPMI_YES_NO Disable)
{
  CHECK (Auth == TPM_RH_PLATFORM && Session != NULL && Disable == NO);
  CommittedAtOperation = Committed;
  EngineCommand ();
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI Tpm2Clear (TPMI_RH_CLEAR Auth, TPMS_AUTH_COMMAND *Session)
{
  CHECK (Auth == TPM_RH_PLATFORM && Session != NULL);
  ClearCalls++;
  EngineCommand ();
  return ClearResult;
}

EFI_STATUS EFIAPI Tpm2ChangeEPS (TPMI_RH_PLATFORM Auth, TPMS_AUTH_COMMAND *Session)
{
  CHECK (Auth == TPM_RH_PLATFORM && Session != NULL);
  CommittedAtOperation = Committed;
  EpsCalls++;
  EngineCommand ();
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI Tpm2PcrAllocate (TPMI_RH_PLATFORM Auth, TPMS_AUTH_COMMAND *Session, TPML_PCR_SELECTION *Sel,
                                   TPMI_YES_NO *Ok, UINT32 *Max, UINT32 *Needed, UINT32 *Available)
{
  (void)Auth; (void)Session; (void)Sel; (void)Max; (void)Needed; (void)Available;
  *Ok = YES;
  EngineCommand ();
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI Tpm2HierarchyChangeAuth (TPMI_RH_HIERARCHY_AUTH Auth, TPMS_AUTH_COMMAND *Session, TPM2B_AUTH *NewAuth)
{
  CHECK (Auth == TPM_RH_PLATFORM && Session != NULL && Session->sessionHandle == TPM_RS_PW);
  CHECK (NewAuth->size == 32 && NewAuth->buffer[0] == 0xA5);
  ChangeAuthCalls++;
  EngineCommand ();
  return ChangeAuthResult;
}

EFI_STATUS EFIAPI Tpm2HierarchyControl (TPMI_RH_HIERARCHY Auth, TPMS_AUTH_COMMAND *Session, TPMI_RH_HIERARCHY Hierarchy,
                                        TPMI_YES_NO State)
{
  CHECK (Auth == TPM_RH_PLATFORM && Session != NULL && Hierarchy == TPM_RH_PLATFORM && State == NO);
  ControlCalls++;
  EngineCommand ();
  return ControlResult;
}

/* ---- Tcg2 ---------------------------------------------------------------- */

static UINT32      Extended[4];
static unsigned    ExtendCalls;
static EFI_STATUS  ExtendResult[4];

static EFI_STATUS EFIAPI FakeExtend (EFI_TCG2_PROTOCOL *This, UINT64 Flags, EFI_PHYSICAL_ADDRESS Data, UINT64 Size,
                                     EFI_TCG2_EVENT *Event)
{
  UINT8   Blob[EMU_TPM_FV_BLOB2_SIZE];
  UINT32  EventSize = Event->Size - (UINT32)OFFSET_OF (EFI_TCG2_EVENT, Event);

  (void)This;
  CHECK (Flags == 0 && Event->Header.HeaderSize == sizeof (EFI_TCG2_EVENT_HEADER));
  CHECK (Event->Header.HeaderVersion == EFI_TCG2_EVENT_HEADER_VERSION && Event->Header.PCRIndex == 0);
  if (Event->Header.EventType == EV_S_CRTM_VERSION) {
    CHECK (EventSize == sizeof (L"4.1") && memcmp (Event->Event, L"4.1", EventSize) == 0);
    CHECK (Size == EventSize && memcmp ((VOID *)(UINTN)Data, L"4.1", EventSize) == 0);
  } else {
    CHECK (Event->Header.EventType == EV_EFI_PLATFORM_FIRMWARE_BLOB2);
    EmuTpmFvBlob2 (Blob, (UINTN)&Fv, sizeof (Fv));
    CHECK (EventSize == sizeof (Blob) && memcmp (Event->Event, Blob, sizeof (Blob)) == 0);
    CHECK (Data == (UINTN)&Fv && Size == sizeof (Fv));
  }

  CHECK (ExtendCalls < 4);
  Extended[ExtendCalls] = Event->Header.EventType;
  return ExtendResult[ExtendCalls++];
}

static EFI_TCG2_PROTOCOL  Tcg2 = { .HashLogExtendEvent = FakeExtend };
static BOOLEAN            Tcg2Installed;

/* ---- Boot services and UefiLib --------------------------------------------- */

#define NOTIFY_EVENT  ((EFI_EVENT)(UINTN)0x7001)
#define READY_EVENT   ((EFI_EVENT)(UINTN)0x7002)

static EFI_BOOT_SERVICES  Services;
EFI_BOOT_SERVICES         *gBS = &Services;
static EFI_EVENT_NOTIFY   Tcg2Notify, ReadyNotify;
static unsigned           Closed, Installed;

static EFI_STATUS EFIAPI FakeLocateProtocol (EFI_GUID *Guid, VOID *Registration, VOID **Interface)
{
  (void)Registration;
  if (CompareGuid (Guid, &gEmuTpmEngineProtocolGuid)) {
    *Interface = &Engine;
    return EFI_SUCCESS;
  }

  if (CompareGuid (Guid, &gEfiTcg2ProtocolGuid) && Tcg2Installed) {
    *Interface = &Tcg2;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI FakeLocateHandleBuffer (EFI_LOCATE_SEARCH_TYPE Type, EFI_GUID *Guid, VOID *Key, UINTN *Count,
                                                 EFI_HANDLE **Buffer)
{
  (void)Type; (void)Guid; (void)Key; (void)Count; (void)Buffer;
  return EFI_NOT_FOUND;
}

static EFI_PARTITION_INFO_PROTOCOL  Partition;
static struct {
  VENDOR_DEVICE_PATH Host;
  SD_DEVICE_PATH Sd;
  HARDDRIVE_DEVICE_PATH Hd;
  EFI_DEVICE_PATH_PROTOCOL End;
} CardPath;

static EFI_STATUS EFIAPI FakeVolumeProtocol (EFI_HANDLE Handle, EFI_GUID *Guid, VOID **Out)
{
  if (!Handle) return EFI_NOT_FOUND;
  if (CompareGuid (Guid, &gEfiPartitionInfoProtocolGuid)) {
    *Out = &Partition;
    return EFI_SUCCESS;
  }
  if (CompareGuid (Guid, &gEfiDevicePathProtocolGuid)) {
    *Out = &CardPath;
    return EFI_SUCCESS;
  }
  return EFI_UNSUPPORTED;
}

static void TestSdEsp (void)
{
  EFI_HANDLE Volume = &CardPath;
  CHECK (sizeof (CardPath) == sizeof (VENDOR_DEVICE_PATH) + sizeof (SD_DEVICE_PATH) +
         sizeof (HARDDRIVE_DEVICE_PATH) + sizeof (EFI_DEVICE_PATH_PROTOCOL));
  Services.HandleProtocol = FakeVolumeProtocol;
  Partition.Type = PARTITION_TYPE_GPT;
  Partition.System = 1;
  Partition.Info.Gpt.PartitionTypeGUID = gEfiPartTypeSystemPartGuid;
  CardPath.Host.Header = (EFI_DEVICE_PATH_PROTOCOL){HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (CardPath.Host), 0}};
  CardPath.Sd.Header = (EFI_DEVICE_PATH_PROTOCOL){MESSAGING_DEVICE_PATH, MSG_SD_DP, {sizeof (CardPath.Sd), 0}};
  CardPath.Hd.Header = (EFI_DEVICE_PATH_PROTOCOL){MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP, {sizeof (CardPath.Hd), 0}};
  CardPath.Hd.MBRType = MBR_TYPE_EFI_PARTITION_TABLE_HEADER;
  CardPath.Hd.SignatureType = SIGNATURE_TYPE_GUID;
  CardPath.End = (EFI_DEVICE_PATH_PROTOCOL){END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {4, 0}};
  CHECK (T70IsSdEsp (Volume));
  CHECK (!T70IsSdEsp (NULL));
  Partition.System = 0;
  CHECK (!T70IsSdEsp (Volume));
  Partition.System = 1;
  Partition.Info.Gpt.PartitionTypeGUID.Data1++;
  CHECK (!T70IsSdEsp (Volume));
  Partition.Info.Gpt.PartitionTypeGUID = gEfiPartTypeSystemPartGuid;
  Partition.Type = PARTITION_TYPE_MBR;
  CHECK (!T70IsSdEsp (Volume));
  Partition.Type = PARTITION_TYPE_GPT;
  CardPath.Sd.Header.SubType = MSG_USB_DP;
  CHECK (!T70IsSdEsp (Volume));
  CardPath.Sd.Header.SubType = MSG_UFS_DP;
  CHECK (!T70IsSdEsp (Volume));
  CardPath.Sd.Header.SubType = MSG_SD_DP;
  CardPath.Hd.Header.Length[0]--;
  CHECK (!T70IsSdEsp (Volume));
  CardPath.Hd.Header.Length[0]++;
  CardPath.End.SubType = END_INSTANCE_DEVICE_PATH_SUBTYPE;
  CHECK (!T70IsSdEsp (Volume));
}

static EFI_STATUS EFIAPI FakeClose (EFI_EVENT Event) { CHECK (Event == NOTIFY_EVENT); Closed++; return EFI_SUCCESS; }

static EFI_STATUS EFIAPI FakeInstall (EFI_HANDLE *Handle, EFI_GUID *Guid, EFI_INTERFACE_TYPE Type, VOID *Interface)
{
  (void)Type; (void)Interface;
  CHECK (CompareGuid (Guid, &gEmuTpmReadyProtocolGuid));
  *Handle = (EFI_HANDLE)(UINTN)0x7100;
  Installed++;
  return EFI_SUCCESS;
}

EFI_EVENT EFIAPI EfiCreateProtocolNotifyEvent (EFI_GUID *Guid, EFI_TPL Tpl, EFI_EVENT_NOTIFY Function, VOID *Context,
                                               VOID **Registration)
{
  (void)Tpl; (void)Context;
  CHECK (CompareGuid (Guid, &gEfiTcg2ProtocolGuid));
  Tcg2Notify    = Function;
  *Registration = (VOID *)(UINTN)0x7200;
  Function (NOTIFY_EVENT, Context);   /* signalled once on creation, as UefiLib does */
  return NOTIFY_EVENT;
}

EFI_STATUS EFIAPI EfiCreateEventReadyToBootEx (EFI_TPL Tpl, EFI_EVENT_NOTIFY Function, VOID *Context, EFI_EVENT *Event)
{
  (void)Tpl; (void)Context;
  ReadyNotify = Function;
  *Event      = READY_EVENT;
  return EFI_SUCCESS;
}

/* ---- Scenarios ------------------------------------------------------------- */

static void Reset (void)
{
  memset (&Running, 0, sizeof (Running));
  memset (&Committed, 0, sizeof (Committed));
  memset (&CommittedAtOperation, 0xEE, sizeof (CommittedAtOperation));
  memset (SetPlatformFail, 0, sizeof (SetPlatformFail));
  memset (SubmitFail, 0, sizeof (SubmitFail));
  memset (ExtendResult, 0, sizeof (ExtendResult));
  memset (Extended, 0, sizeof (Extended));
  SetPlatformCalls = Commands = RandomCalls = ClearCalls = EpsCalls = ChangeAuthCalls = ControlCalls = 0;
  ClearResult = ChangeAuthResult = ControlResult = EFI_SUCCESS;
  ExtendCalls = ErrorCodes = Closed = Installed = 0;
  AllocFailFrom = -1;
  AllocCalls    = 0;
  Tcg2Installed = FALSE;
  HaveFvHob     = TRUE;
  Tcg2Notify    = ReadyNotify = NULL;
  mEngine           = NULL;
  mTcg2Registration = NULL;
  mMeasured         = FALSE;
  mPlatformClosed   = FALSE;
  mReadyHandle      = NULL;
  memset (&Services, 0, sizeof (Services));
  Services.LocateProtocol          = FakeLocateProtocol;
  Services.LocateHandleBuffer      = FakeLocateHandleBuffer;
  Services.CloseEvent              = FakeClose;
  Services.InstallProtocolInterface = FakeInstall;
}

static EFI_STATUS Start (void)
{
  EFI_STATUS  Status = EmuTpmStoreDxeInitialize (NULL, NULL);

  CHECK (Outstanding == 0);
  return Status;
}

/* Finding: a failed start-up allocation must not leak the other buffer. */
static void StartAllocation (void)
{
  int  From;

  for (From = 0; From < 2; From++) {
    Reset ();
    AllocFailFrom = From;
    CHECK (Start () == EFI_OUT_OF_RESOURCES);
    CHECK (Installed == 0 && Outstanding == 0);
  }

  Reset ();
  CHECK (Start () == EFI_SUCCESS && Installed == 1 && Outstanding == 0);
}

/* Finding: a PPI request is retired before the operation runs. */
static void PhysicalPresence (void)
{
  /* Clear: by the time the TPM is cleared the request is already retired
     in the committed image, so a reset after the clear cannot repeat it. */
  Reset ();
  Running.PpiRequest = PPI_CLEAR;
  Committed          = Running;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (ClearCalls == 1);
  CHECK (CommittedAtOperation.PpiRequest == 0 && CommittedAtOperation.PpiLastRequest == PPI_CLEAR);
  CHECK (CommittedAtOperation.PpiResponse == PPI_FAILURE);
  CHECK (Committed.PpiRequest == 0 && Committed.PpiLastRequest == PPI_CLEAR && Committed.PpiResponse == PPI_SUCCESS);

  /* Change EPS, same order. */
  Reset ();
  Running.PpiRequest = PPI_CHANGE_EPS;
  Committed          = Running;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (EpsCalls == 1 && CommittedAtOperation.PpiRequest == 0);
  CHECK (Committed.PpiLastRequest == PPI_CHANGE_EPS && Committed.PpiResponse == PPI_SUCCESS);

  /* The request cannot be retired (engine lock taken): the operation does
     not run and stays pending for the next boot. */
  Reset ();
  Running.PpiRequest = PPI_CLEAR;
  Committed          = Running;
  SetPlatformFail[0] = EFI_NOT_READY;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (ClearCalls == 0 && Committed.PpiRequest == PPI_CLEAR && Running.PpiRequest == PPI_CLEAR);

  /* The retiring commit fails: not run; the running image no longer asks
     for it, so it is reported failed rather than run later. */
  Reset ();
  Running.PpiRequest = PPI_CLEAR;
  Committed          = Running;
  SetPlatformFail[0] = EFI_DEVICE_ERROR;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (ClearCalls == 0 && Running.PpiRequest == 0 && Running.PpiResponse == PPI_FAILURE);

  /* The operation fails: retired, reported as failure. */
  Reset ();
  Running.PpiRequest = PPI_CLEAR;
  Committed          = Running;
  ClearResult        = EFI_DEVICE_ERROR;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (ClearCalls == 1 && SetPlatformCalls == 1);
  CHECK (Committed.PpiRequest == 0 && Committed.PpiLastRequest == PPI_CLEAR && Committed.PpiResponse == PPI_FAILURE);

  /* The success cannot be recorded: still retired, never run twice. */
  Reset ();
  Running.PpiRequest = PPI_CLEAR;
  Committed          = Running;
  SetPlatformFail[1] = EFI_NOT_READY;
  CHECK (Start () == EFI_SUCCESS);
  CHECK (ClearCalls == 1 && Committed.PpiRequest == 0 && Committed.PpiResponse == PPI_FAILURE);
}

/* Finding: PCR0 measurements are checked and need no allocation. */
static void Measurements (void)
{
  /* Normal: nothing before Tcg2, then both events once, in order. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS && Tcg2Notify != NULL);
  CHECK (ExtendCalls == 0 && Closed == 0);
  Tcg2Installed = TRUE;
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 2 && Extended[0] == EV_S_CRTM_VERSION && Extended[1] == EV_EFI_PLATFORM_FIRMWARE_BLOB2);
  CHECK (Closed == 1 && ErrorCodes == 0);
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 2 && Closed == 1);

  /* No pool left: both events are still measured. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  AllocFailFrom = 0;
  AllocCalls    = 0;
  Tcg2Installed = TRUE;
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 2 && ErrorCodes == 0);

  /* Log full: the PCR was extended, so it counts as measured and the next
     event still follows; nothing is extended twice. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  ExtendResult[0] = EFI_VOLUME_FULL;
  Tcg2Installed   = TRUE;
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 2 && ErrorCodes == 0);

  /* TPM failure: each missing event is reported. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  ExtendResult[0] = ExtendResult[1] = EFI_DEVICE_ERROR;
  Tcg2Installed   = TRUE;
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 2 && ErrorCodes == 2);

  /* No main volume: the version is measured, the missing blob reported. */
  Reset ();
  HaveFvHob = FALSE;
  CHECK (Start () == EFI_SUCCESS);
  Tcg2Installed = TRUE;
  Tcg2Notify (NOTIFY_EVENT, NULL);
  CHECK (ExtendCalls == 1 && Extended[0] == EV_S_CRTM_VERSION && ErrorCodes == 1);
}

/* Finding: the platform hierarchy never reaches the OS with empty auth. */
static void PlatformHierarchy (void)
{
  /* Random auth set: done, nothing more at a later ReadyToBoot. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS && ReadyNotify != NULL);
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 1 && ChangeAuthCalls == 1 && ControlCalls == 0);
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 1 && ChangeAuthCalls == 1 && ControlCalls == 0);

  /* No random number (engine lock taken): the hierarchy is disabled. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  SubmitFail[0] = EFI_NOT_READY;
  ReadyNotify (READY_EVENT, NULL);
  CHECK (ChangeAuthCalls == 0 && ControlCalls == 1);
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 1 && ControlCalls == 1);

  /* The auth change is refused: the hierarchy is disabled. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  ChangeAuthResult = EFI_DEVICE_ERROR;
  ReadyNotify (READY_EVENT, NULL);
  CHECK (ChangeAuthCalls == 1 && ControlCalls == 1);

  /* Neither works: tried again at the next ReadyToBoot. */
  Reset ();
  CHECK (Start () == EFI_SUCCESS);
  SubmitFail[0]  = EFI_NOT_READY;
  ControlResult  = EFI_NOT_READY;
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 1 && ControlCalls == 1);
  ControlResult = EFI_SUCCESS;
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 2 && ChangeAuthCalls == 1 && ControlCalls == 1);
  ReadyNotify (READY_EVENT, NULL);
  CHECK (RandomCalls == 2 && ChangeAuthCalls == 1);
}

int main (int argc, char **argv)
{
  static const struct { const char *Name; void (*Run) (void); } Cases[] = {
    { "sd-esp", TestSdEsp }, { "start-allocation", StartAllocation }, { "physical-presence", PhysicalPresence },
    { "measurements", Measurements }, { "platform-hierarchy", PlatformHierarchy },
  };
  unsigned  Index;

  BuildFv ();
  for (Index = 0; Index < sizeof (Cases) / sizeof (Cases[0]); Index++) {
    if ((argc < 2) || (strcmp (argv[1], Cases[Index].Name) == 0)) {
      Cases[Index].Run ();
    }
  }

  printf ("store driver: %u checks passed\n", Checks);
  return Checks == 0;
}
