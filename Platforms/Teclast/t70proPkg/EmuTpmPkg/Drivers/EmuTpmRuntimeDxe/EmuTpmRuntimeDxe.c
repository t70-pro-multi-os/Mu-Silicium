/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Firmware TPM runtime driver.
 *
 * Holds the TPM reference engine and its state for the whole life of the
 * system. At boot EmuTpmStoreDxe starts it through EMU_TPM_ENGINE_PROTOCOL;
 * Windows reaches it through the ACPI start method: tpm.sys writes the
 * command into the CRB buffer, sets Start and evaluates _DSM, whose AML
 * invokes the START PRM handler below through the PlatformRtMechanism
 * region. Every NV commit is copied into the RAM slots of the shared
 * region; the Windows helper saves those to the ESP.
 *
 * The shared region is uncached and the OS maps it as device memory, so it
 * is only touched with aligned 32-bit accesses.
 *
 * This is an emulation in non-secure firmware: the OS kernel can read and
 * change everything here. It gives Windows a working TPM, not a protected one.
 */
#include <Uefi.h>
#include <PrmModule.h>
#include <Protocol/PrmConfig.h>
#include <Protocol/EmuTpmEngine.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/SynchronizationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>
#include <EmuTpm/Engine.h>
#include <EmuTpm/Layout.h>
#include <EmuTpm/NvImage.h>
#include "EmuTpmRuntime.h"

#define TPM_HEADER_SIZE   10U
#define CACHE_ATTRIBUTES  (EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_UCE)

typedef struct {
  UINT64                    Count;
  PRM_RUNTIME_MMIO_RANGE    Range[1];
} EMU_TPM_RUNTIME_RANGES;

STATIC CONST EFI_GUID  mStartGuid  = EMU_TPM_PRM_START_GUID;
STATIC CONST EFI_GUID  mSyncGuid   = EMU_TPM_PRM_SYNC_GUID;
STATIC CONST EFI_GUID  mModuleGuid = EFI_CALLER_ID_GUID;

/*
 * Base of the shared region for the call in progress: the physical address
 * at boot, the address the OS passed in the PRM context at run time.
 */
STATIC UINTN                   mRegion = (UINTN)EMU_TPM_REGION_BASE;
STATIC volatile UINT32         mLock;
STATIC BOOLEAN                 mStarted;
STATIC BOOLEAN                 mStopped;
STATIC INT32                   mRamNewest = -1;
STATIC UINT32                  mCommands;
STATIC UINT32                  mEntropyFlags;
STATIC EFI_EVENT               mVirtualEvent;
STATIC EFI_HANDLE              mHandle;
STATIC PRM_CONTEXT_BUFFER      mContextBuffers[2];
STATIC EMU_TPM_RUNTIME_RANGES  mRuntimeRanges;
STATIC PRM_CONFIG_PROTOCOL     mPrmConfig;
STATIC EMU_TPM_ENGINE_PROTOCOL mEngine;
STATIC UINT8                   mResponse[EMU_TPM_RESPONSE_CAPACITY];
STATIC UINT8                   mCommand[EMU_TPM_BUFFER_SIZE];
STATIC UINT8                   mProbe[EMU_TPM_NV_IMAGE_SIZE];
STATIC UINT8                   mScratch[EMU_TPM_NV_IMAGE_SIZE];

/* ---- Shared region ------------------------------------------------------ */

STATIC
UINT32
RegionRead32 (
  IN UINTN   Base,
  IN UINT32  Offset
  )
{
  return MmioRead32 (Base + Offset);
}

STATIC
VOID
RegionWrite32 (
  IN UINTN   Base,
  IN UINT32  Offset,
  IN UINT32  Value
  )
{
  MmioWrite32 (Base + Offset, Value);
}

/* Bytes in, word by word. Offset must be aligned; Size may be any length. */
STATIC
VOID
RegionCopyIn (
  OUT UINT8  *To,
  IN  UINTN  Base,
  IN  UINT32 Offset,
  IN  UINT32 Size
  )
{
  UINT32  Index;
  UINT32  Word;

  for (Index = 0; Index < Size; Index += 4U) {
    Word = RegionRead32 (Base, Offset + Index);
    CopyMem (To + Index, &Word, MIN (4U, Size - Index));
  }
}

/* Bytes out; a partial last word is padded with zeros. */
STATIC
VOID
RegionCopyOut (
  IN UINTN        Base,
  IN UINT32       Offset,
  IN CONST UINT8  *From,
  IN UINT32       Size
  )
{
  UINT32  Index;
  UINT32  Word;

  for (Index = 0; Index < Size; Index += 4U) {
    Word = 0;
    CopyMem (&Word, From + Index, MIN (4U, Size - Index));
    RegionWrite32 (Base, Offset + Index, Word);
  }
}

STATIC
VOID
MailboxWrite (
  IN UINTN   Base,
  IN UINT32  Field,
  IN UINT32  Value
  )
{
  RegionWrite32 (Base, EMU_TPM_MAILBOX_OFFSET + Field, Value);
}

STATIC
UINT32
MailboxRead (
  IN UINTN   Base,
  IN UINT32  Field
  )
{
  return RegionRead32 (Base, EMU_TPM_MAILBOX_OFFSET + Field);
}

/* RAM slots, for the two-slot store. */
STATIC
int
SlotRead (
  void      *Context,
  unsigned  Slot,
  uint32_t  Offset,
  void      *Buffer,
  uint32_t  Size
  )
{
  if ((Slot >= EMU_TPM_SLOT_COUNT) || ((Offset & 3U) != 0) || (Offset > EMU_TPM_SLOT_SIZE) ||
      (Size > EMU_TPM_SLOT_SIZE - Offset))
  {
    return -1;
  }

  RegionCopyIn (Buffer, *(UINTN *)Context, EMU_TPM_SLOT_OFFSET + Slot * EMU_TPM_SLOT_SIZE + Offset, Size);
  return 0;
}

STATIC
int
SlotWrite (
  void        *Context,
  unsigned    Slot,
  uint32_t    Offset,
  const void  *Buffer,
  uint32_t    Size
  )
{
  if ((Slot >= EMU_TPM_SLOT_COUNT) || ((Offset & 3U) != 0) || ((Size & 3U) != 0) ||
      (Offset > EMU_TPM_SLOT_SIZE) || (Size > EMU_TPM_SLOT_SIZE - Offset))
  {
    return -1;
  }

  RegionCopyOut (*(UINTN *)Context, EMU_TPM_SLOT_OFFSET + Slot * EMU_TPM_SLOT_SIZE + Offset, Buffer, Size);
  return 0;
}

STATIC
int
SlotFlush (
  void      *Context,
  unsigned  Slot
  )
{
  (VOID)Context;
  (VOID)Slot;
  /* Uncached memory: completing the stores is enough. */
  MemoryFence ();
  return 0;
}

/* ---- Engine hooks that need the region ---------------------------------- */

VOID
EmuTpmRuntimeNoteEntropy (
  IN BOOLEAN  Secure
  )
{
  mEntropyFlags |= Secure ? 1U : 2U;
}

VOID
EmuTpmRuntimeHalt (
  VOID
  )
{
  mStopped = TRUE;
  for ( ; ;) {
    CpuDeadLoop ();
  }
}

/* Called by the engine whenever it needs its NV to be durable. */
int
EmuTpmHookCommit (
  const uint8_t  *Image
  )
{
  UINTN             Base    = mRegion;
  EMU_TPM_NV_SLOTS  Slots   = { &Base, SlotRead, SlotWrite, SlotFlush };
  int               Written = EmuTpmNvSlotsStore (&Slots, Image, mRamNewest);
  UINT64            Sequence;

  if (Written < 0) {
    return -1;
  }

  mRamNewest = Written;
  Sequence   = EmuTpmNvSequence (Image);
  MailboxWrite (Base, EMU_TPM_MB_SEQUENCE_LOW, (UINT32)Sequence);
  MailboxWrite (Base, EMU_TPM_MB_SEQUENCE_HIGH, (UINT32)(Sequence >> 32));
  /* Asks the ASL to notify the store helper after this method returns. */
  MailboxWrite (Base, EMU_TPM_MB_NOTIFY, 1U);
  return 0;
}

/* ---- Control area and mailbox ------------------------------------------- */

STATIC
VOID
PublishControlArea (
  IN UINTN  Base
  )
{
  UINT32  Offset;

  for (Offset = 0; Offset < EMU_TPM_BUFFER_SIZE; Offset += 4U) {
    RegionWrite32 (Base, EMU_TPM_CRB_OFFSET + Offset, 0);
  }

  RegionWrite32 (Base, EMU_TPM_CRB_CMD_SIZE, EMU_TPM_BUFFER_SIZE);
  RegionWrite32 (Base, EMU_TPM_CRB_CMD_LOW, (UINT32)(EMU_TPM_REGION_BASE + EMU_TPM_CMD_OFFSET));
  RegionWrite32 (Base, EMU_TPM_CRB_CMD_HIGH, (UINT32)((EMU_TPM_REGION_BASE + EMU_TPM_CMD_OFFSET) >> 32));
  RegionWrite32 (Base, EMU_TPM_CRB_RSP_SIZE, EMU_TPM_BUFFER_SIZE);
  RegionWrite32 (Base, EMU_TPM_CRB_RSP_LOW, (UINT32)(EMU_TPM_REGION_BASE + EMU_TPM_RSP_OFFSET));
  RegionWrite32 (Base, EMU_TPM_CRB_RSP_HIGH, (UINT32)((EMU_TPM_REGION_BASE + EMU_TPM_RSP_OFFSET) >> 32));
}

STATIC
VOID
PublishPlatform (
  IN UINTN                      Base,
  IN CONST EMU_TPM_NV_PLATFORM  *Platform
  )
{
  MailboxWrite (Base, EMU_TPM_MB_PPI_REQUEST, Platform->PpiRequest);
  MailboxWrite (Base, EMU_TPM_MB_PPI_PARAMETER, Platform->PpiParameter);
  MailboxWrite (Base, EMU_TPM_MB_PPI_LAST, Platform->PpiLastRequest);
  MailboxWrite (Base, EMU_TPM_MB_PPI_RESPONSE, Platform->PpiResponse);
  MailboxWrite (Base, EMU_TPM_MB_MOR, Platform->MorControl);
}

STATIC
EMU_TPM_NV_PLATFORM *
RunningPlatform (
  VOID
  )
{
  return (EMU_TPM_NV_PLATFORM *)(EmuTpmEngineImage () + EMU_TPM_NV_PLATFORM_OFFSET);
}

STATIC
UINT32
EngineState (
  VOID
  )
{
  if (mStopped) {
    return EMU_TPM_STATE_STOPPED;
  }

  if (!mStarted) {
    return EMU_TPM_STATE_OFF;
  }

  return EmuTpmEngineFailed () ? EMU_TPM_STATE_FAILURE : EMU_TPM_STATE_READY;
}

STATIC
VOID
PublishState (
  IN UINTN  Base
  )
{
  MailboxWrite (Base, EMU_TPM_MB_STATE, EngineState ());
  MailboxWrite (Base, EMU_TPM_MB_COMMANDS, mCommands);
  MailboxWrite (Base, EMU_TPM_MB_ENTROPY, mEntropyFlags);
}

STATIC
VOID
Lock (
  VOID
  )
{
  while (InterlockedCompareExchange32 (&mLock, 0U, 1U) != 0U) {
    CpuPause ();
  }
}

/*
 * Boot services run on one CPU, so a lock held there belongs to a caller this
 * one interrupted (a reset notification at a higher TPL during a command) and
 * is never released while we wait: fail instead of spinning.
 */
STATIC
BOOLEAN
TryLock (
  VOID
  )
{
  return InterlockedCompareExchange32 (&mLock, 0U, 1U) == 0U;
}

STATIC
VOID
Unlock (
  VOID
  )
{
  (VOID)InterlockedCompareExchange32 (&mLock, 1U, 0U);
}

/* ---- Boot-time protocol ------------------------------------------------- */

STATIC
EFI_STATUS
EFIAPI
EngineReadRamImage (
  IN  EMU_TPM_ENGINE_PROTOCOL  *This,
  OUT UINT8                    *Image
  )
{
  UINTN             Base  = mRegion;
  EMU_TPM_NV_SLOTS  Slots = { &Base, SlotRead, SlotWrite, SlotFlush };

  (VOID)This;
  if ((Image == NULL) || mStarted) {
    return EFI_INVALID_PARAMETER;
  }

  mRamNewest = EmuTpmNvSlotsLoad (&Slots, Image, mScratch);
  return mRamNewest < 0 ? EFI_NOT_FOUND : EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
EnginePowerOn (
  IN EMU_TPM_ENGINE_PROTOCOL  *This,
  IN CONST UINT8              *Image      OPTIONAL,
  IN CONST UINT8              *InstanceId OPTIONAL,
  IN UINT32                   Source
  )
{
  UINT8             Instance[EMU_TPM_NV_INSTANCE_SIZE];
  UINTN             Base  = mRegion;
  EMU_TPM_NV_SLOTS  Slots = { &Base, SlotRead, SlotWrite, SlotFlush };
  int               Status;
  UINT32            Offset;

  (VOID)This;
  if (mStarted || mStopped || (Source > EMU_TPM_SOURCE_DISK)) {
    return EFI_INVALID_PARAMETER;
  }

  for (Offset = 0; Offset < EMU_TPM_MAILBOX_SIZE; Offset += 4U) {
    MailboxWrite (Base, Offset, 0);
  }

  PublishControlArea (Base);
  if ((Image == NULL) && (InstanceId == NULL)) {
    (VOID)EmuTpmHookEntropy (Instance, sizeof (Instance));
    InstanceId = Instance;
  }

  if (mRamNewest < 0) {
    mRamNewest = EmuTpmNvSlotsLoad (&Slots, mProbe, mScratch);
  }

  Status   = EmuTpmEnginePowerOn (Image, InstanceId);
  mStarted = Status == 0;
  MailboxWrite (Base, EMU_TPM_MB_LAST_STATUS, (UINT32)Status);
  MailboxWrite (Base, EMU_TPM_MB_LOAD_SOURCE, Source);
  if (mStarted) {
    /*
     * Both RAM slots now hold the running image, so a warm restart never
     * finds an older image, or another instance's, as the newest one.
     */
    CONST UINT8  *Running = EmuTpmEngineImage ();
    UINT64       Sequence = EmuTpmEngineSequence ();
    mRamNewest = EmuTpmNvSlotsStore (&Slots, Running, mRamNewest);
    mRamNewest = EmuTpmNvSlotsStore (&Slots, Running, mRamNewest);
    MailboxWrite (Base, EMU_TPM_MB_SEQUENCE_LOW, (UINT32)Sequence);
    MailboxWrite (Base, EMU_TPM_MB_SEQUENCE_HIGH, (UINT32)(Sequence >> 32));
    MailboxWrite (Base, EMU_TPM_MB_NOTIFY, Source == EMU_TPM_SOURCE_DISK ? 0U : 1U);
    PublishPlatform (Base, RunningPlatform ());
  }

  MailboxWrite (Base, EMU_TPM_MB_VERSION, EMU_TPM_MB_LAYOUT);
  PublishState (Base);
  MailboxWrite (Base, EMU_TPM_MB_SIGNATURE, EMU_TPM_MB_MAGIC);
  ZeroMem (Instance, sizeof (Instance));
  DEBUG ((DEBUG_INFO, "EmuTpm: power-on source %u status %d\n", Source, Status));
  return mStarted ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
EFIAPI
EngineSubmit (
  IN     EMU_TPM_ENGINE_PROTOCOL  *This,
  IN     CONST UINT8              *Command,
  IN     UINT32                   CommandSize,
  OUT    UINT8                    *Response,
  IN OUT UINT32                   *ResponseSize
  )
{
  uint32_t  Size = 0;

  (VOID)This;
  if (!mStarted || mStopped) {
    return EFI_NOT_READY;
  }

  if ((Command == NULL) || (Response == NULL) || (ResponseSize == NULL) ||
      (CommandSize < TPM_HEADER_SIZE) || (CommandSize > EMU_TPM_BUFFER_SIZE))
  {
    return EFI_INVALID_PARAMETER;
  }

  if (!TryLock ()) {
    return EFI_NOT_READY;
  }

  EmuTpmEngineExecute (0, Command, CommandSize, mResponse, &Size);
  mCommands++;
  PublishState (mRegion);
  Unlock ();
  if (Size > *ResponseSize) {
    *ResponseSize = Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (Response, mResponse, Size);
  *ResponseSize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
EngineGetPlatform (
  IN  EMU_TPM_ENGINE_PROTOCOL  *This,
  OUT EMU_TPM_NV_PLATFORM      *Platform
  )
{
  (VOID)This;
  if (!mStarted || (Platform == NULL)) {
    return EFI_NOT_READY;
  }

  CopyMem (Platform, RunningPlatform (), sizeof (*Platform));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
EngineSetPlatform (
  IN EMU_TPM_ENGINE_PROTOCOL    *This,
  IN CONST EMU_TPM_NV_PLATFORM  *Platform
  )
{
  int  Status;

  (VOID)This;
  if (!mStarted || mStopped || (Platform == NULL)) {
    return EFI_NOT_READY;
  }

  if (!TryLock ()) {
    return EFI_NOT_READY;
  }

  CopyMem (RunningPlatform (), Platform, sizeof (*Platform));
  Status = EmuTpmEngineCommit ();
  PublishPlatform (mRegion, Platform);
  Unlock ();
  return Status == 0 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

/* ---- PRM handlers ------------------------------------------------------- */

/*
 * The OS passes the context with converted addresses. Accept only our own
 * single range at its fixed physical address and the expected length.
 */
STATIC
BOOLEAN
RuntimeBase (
  IN  CONST PRM_CONTEXT_BUFFER  *ContextBuffer,
  IN  CONST EFI_GUID            *HandlerGuid,
  OUT UINTN                     *Base
  )
{
  PRM_CONTEXT_BUFFER      Context;
  EMU_TPM_RUNTIME_RANGES  Ranges;

  if (ContextBuffer == NULL) {
    return FALSE;
  }

  CopyMem (&Context, ContextBuffer, sizeof (Context));
  if ((Context.Signature != PRM_CONTEXT_BUFFER_SIGNATURE) ||
      (Context.Version != PRM_CONTEXT_BUFFER_INTERFACE_VERSION) ||
      !CompareGuid (&Context.HandlerGuid, HandlerGuid) ||
      (Context.RuntimeMmioRanges == NULL))
  {
    return FALSE;
  }

  CopyMem (&Ranges, Context.RuntimeMmioRanges, sizeof (Ranges));
  if ((Ranges.Count != 1) ||
      (Ranges.Range[0].PhysicalBaseAddress != EMU_TPM_REGION_BASE) ||
      (Ranges.Range[0].Length != EMU_TPM_REGION_SIZE) ||
      ((Ranges.Range[0].VirtualBaseAddress & EFI_PAGE_MASK) != 0) ||
      (Ranges.Range[0].VirtualBaseAddress == 0))
  {
    return FALSE;
  }

  *Base = (UINTN)Ranges.Range[0].VirtualBaseAddress;
  return TRUE;
}

/*
 * Start method 2: run the command in the command buffer when Start is set.
 * The command and response addresses are ours; the ones in the control
 * area are not trusted, only the sizes inside the command header.
 */
PRM_HANDLER_EXPORT (EmuTpmStartHandler) {
  UINTN   Base;
  UINT32  Size;
  UINT32  ResponseSize = 0;

  (VOID)ParameterBuffer;
  if (!RuntimeBase (ContextBuffer, &mStartGuid, &Base)) {
    return EFI_INVALID_PARAMETER;
  }

  Lock ();
  mRegion = Base;
  if (RegionRead32 (Base, EMU_TPM_CRB_START) == 0) {
    Unlock ();
    return EFI_SUCCESS;
  }

  if (!mStarted || mStopped) {
    RegionWrite32 (Base, EMU_TPM_CRB_ERROR, 1U);
    RegionWrite32 (Base, EMU_TPM_CRB_START, 0);
    PublishState (Base);
    Unlock ();
    return EFI_NOT_READY;
  }

  RegionCopyIn (mCommand, Base, EMU_TPM_CMD_OFFSET, TPM_HEADER_SIZE);
  Size = SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)(mCommand + 2)));
  if ((Size < TPM_HEADER_SIZE) || (Size > EMU_TPM_BUFFER_SIZE)) {
    /* A malformed header still gets a TPM answer, as a real TPM would. */
    Size = TPM_HEADER_SIZE;
  }

  RegionCopyIn (mCommand, Base, EMU_TPM_CMD_OFFSET, Size);
  RegionWrite32 (Base, EMU_TPM_CRB_ERROR, 0);
  EmuTpmEngineExecute (0, mCommand, Size, mResponse, &ResponseSize);
  mCommands++;
  RegionCopyOut (Base, EMU_TPM_RSP_OFFSET, mResponse, MIN (ResponseSize, (UINT32)EMU_TPM_BUFFER_SIZE));
  MemoryFence ();
  RegionWrite32 (Base, EMU_TPM_CRB_START, 0);
  PublishState (Base);
  Unlock ();
  return EFI_SUCCESS;
}

/*
 * Copies the PPI request and MOR words the ASL left in the mailbox into the
 * image and commits it, so they survive a restart and reach the boot-time
 * driver. Unchanged words cost no commit.
 */
PRM_HANDLER_EXPORT (EmuTpmSyncHandler) {
  UINTN                Base;
  EMU_TPM_NV_PLATFORM  *Platform;
  EMU_TPM_NV_PLATFORM  Wanted;
  int                  Status = 0;

  (VOID)ParameterBuffer;
  if (!RuntimeBase (ContextBuffer, &mSyncGuid, &Base)) {
    return EFI_INVALID_PARAMETER;
  }

  Lock ();
  mRegion = Base;
  if (!mStarted || mStopped) {
    Unlock ();
    return EFI_NOT_READY;
  }

  Platform = RunningPlatform ();
  CopyMem (&Wanted, Platform, sizeof (Wanted));
  Wanted.PpiRequest   = MailboxRead (Base, EMU_TPM_MB_PPI_REQUEST);
  Wanted.PpiParameter = MailboxRead (Base, EMU_TPM_MB_PPI_PARAMETER);
  Wanted.MorControl   = MailboxRead (Base, EMU_TPM_MB_MOR);
  if (CompareMem (&Wanted, Platform, sizeof (Wanted)) != 0) {
    CopyMem (Platform, &Wanted, sizeof (Wanted));
    Status = EmuTpmEngineCommit ();
  }

  MailboxWrite (Base, EMU_TPM_MB_LAST_STATUS, (UINT32)Status);
  Unlock ();
  return Status == 0 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

PRM_MODULE_EXPORT (
  PRM_HANDLER_EXPORT_ENTRY (EMU_TPM_PRM_START_GUID, EmuTpmStartHandler),
  PRM_HANDLER_EXPORT_ENTRY (EMU_TPM_PRM_SYNC_GUID, EmuTpmSyncHandler)
  );

/* ---- Virtual address change --------------------------------------------- */

STATIC
VOID
ConvertOne (
  IN OUT VOID  **Pointer
  )
{
  (VOID)EfiConvertPointer (0, Pointer);
}

STATIC
VOID
EFIAPI
OnVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  /*
   * Pointers the engine built at run time (open sequence objects, the NV
   * index cache) are converted or rebuilt. A command can never be in
   * flight here. If anything is left that cannot be converted the engine
   * refuses all further work instead of following a stale pointer. The
   * region itself is not touched: from now on its address comes with each
   * PRM call.
   */
  if (mStarted && (EmuTpmEnginePrepareRemap (ConvertOne) != 0)) {
    mStopped = TRUE;
  }

  mRegion = 0;
}

/* ---- Entry -------------------------------------------------------------- */

/*
 * The memory map reserves the region as uncached. The runtime attribute
 * makes the OS map it for runtime code and convert its address.
 */
STATIC
EFI_STATUS
MarkRegionRuntime (
  VOID
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  EFI_STATUS                       Status;
  UINT64                           Attributes;

  Status = gDS->GetMemorySpaceDescriptor (EMU_TPM_REGION_BASE, &Descriptor);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Descriptor.BaseAddress > EMU_TPM_REGION_BASE) ||
      (Descriptor.BaseAddress + Descriptor.Length < EMU_TPM_REGION_BASE + EMU_TPM_REGION_SIZE) ||
      (Descriptor.GcdMemoryType == EfiGcdMemoryTypeNonExistent))
  {
    return EFI_UNSUPPORTED;
  }

  Attributes = Descriptor.Attributes | EFI_MEMORY_RUNTIME;
  if ((Attributes & CACHE_ATTRIBUTES) == 0) {
    Attributes |= EFI_MEMORY_UC;
  }

  if ((Attributes & CACHE_ATTRIBUTES) != EFI_MEMORY_UC) {
    return EFI_UNSUPPORTED;
  }

  if (Attributes == Descriptor.Attributes) {
    return EFI_SUCCESS;
  }

  if ((Descriptor.Capabilities & Attributes) != Attributes) {
    Status = gDS->SetMemorySpaceCapabilities (
                    EMU_TPM_REGION_BASE,
                    EMU_TPM_REGION_SIZE,
                    Descriptor.Capabilities | Attributes
                    );
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return gDS->SetMemorySpaceAttributes (EMU_TPM_REGION_BASE, EMU_TPM_REGION_SIZE, Attributes);
}

EFI_STATUS
EFIAPI
EmuTpmRuntimeDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  UINTN       Index;

  (VOID)ImageHandle;
  (VOID)SystemTable;
  Status = MarkRegionRuntime ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "EmuTpm: shared region is not reserved uncached: %r\n", Status));
    return Status;
  }

  /* Until the engine starts the device reports itself absent. */
  RegionWrite32 (mRegion, EMU_TPM_MAILBOX_OFFSET + EMU_TPM_MB_SIGNATURE, 0);
  RegionWrite32 (mRegion, EMU_TPM_MAILBOX_OFFSET + EMU_TPM_MB_STATE, EMU_TPM_STATE_OFF);

  ZeroMem (&mRuntimeRanges, sizeof (mRuntimeRanges));
  mRuntimeRanges.Count                         = 1;
  mRuntimeRanges.Range[0].PhysicalBaseAddress = EMU_TPM_REGION_BASE;
  mRuntimeRanges.Range[0].Length              = EMU_TPM_REGION_SIZE;
  ZeroMem (mContextBuffers, sizeof (mContextBuffers));
  for (Index = 0; Index < 2U; Index++) {
    mContextBuffers[Index].Signature = PRM_CONTEXT_BUFFER_SIGNATURE;
    mContextBuffers[Index].Version   = PRM_CONTEXT_BUFFER_INTERFACE_VERSION;
    CopyGuid (&mContextBuffers[Index].HandlerGuid, Index == 0 ? &mStartGuid : &mSyncGuid);
  }

  ZeroMem (&mPrmConfig, sizeof (mPrmConfig));
  CopyGuid (&mPrmConfig.ModuleContextBuffers.ModuleGuid, &mModuleGuid);
  mPrmConfig.ModuleContextBuffers.BufferCount       = 2;
  mPrmConfig.ModuleContextBuffers.Buffer            = mContextBuffers;
  mPrmConfig.ModuleContextBuffers.RuntimeMmioRanges = (PRM_RUNTIME_MMIO_RANGES *)&mRuntimeRanges;

  mEngine.Revision     = EMU_TPM_ENGINE_PROTOCOL_REVISION;
  mEngine.ReadRamImage = EngineReadRamImage;
  mEngine.PowerOn      = EnginePowerOn;
  mEngine.Submit       = EngineSubmit;
  mEngine.GetPlatform  = EngineGetPlatform;
  mEngine.SetPlatform  = EngineSetPlatform;

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  OnVirtualAddressChange,
                  NULL,
                  &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return gBS->InstallMultipleProtocolInterfaces (
                &mHandle,
                &gPrmConfigProtocolGuid,
                &mPrmConfig,
                &gEmuTpmEngineProtocolGuid,
                &mEngine,
                NULL
                );
}
