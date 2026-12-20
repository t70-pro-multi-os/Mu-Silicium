/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <PrmModule.h>
#include <Protocol/PrmConfig.h>
#include <Protocol/MtkPmicRtcRuntime.h>
#include <Library/MtkRtcCalendar.h>
#include <Library/MtkRtcAcpi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MtkUfsPowerCore.h>
#include <Library/MtkPmicBroker.h>
#include <Library/SynchronizationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "MtkBatteryTrip.h"

#define RUNTIME_BANK_COUNT 4U
#define UFS_SMC_FID        0xC2000276U

typedef struct {
  UINT64 Count;
  PRM_RUNTIME_MMIO_RANGE Range[RUNTIME_BANK_COUNT];
} UFS_RUNTIME_RANGES;
typedef struct {
  UINTN Base[RUNTIME_BANK_COUNT];
} UFS_RUNTIME_IO_CONTEXT;

STATIC CONST UINT64 mPhysicalBases[RUNTIME_BANK_COUNT] = {
  0x11270000U, 0x10001000U, 0x10000000U, 0x10026000U
};
/* PRM maps whole pages; controller accesses stay within its stock 0x2300
 * resource; the remaining page padding is never accessed. */
STATIC CONST UINT32 mMappedLengths[RUNTIME_BANK_COUNT] = {
  0x3000U, 0x1000U, 0x1000U, 0x1000U
};
STATIC CONST UINT32 mAccessLengths[RUNTIME_BANK_COUNT] = {
  0x2300U, 0x1000U, 0x1000U, 0x1000U
};
STATIC CONST EFI_GUID mHandlerGuid = MTK_UFS_PRM_HANDLER_GUID;
STATIC CONST EFI_GUID mModuleGuid = EFI_CALLER_ID_GUID;
STATIC CONST EFI_GUID mPmicHandlerGuid = MTK_PMIC_PRM_HANDLER_GUID;
STATIC CONST EFI_GUID mRtcHandlerGuid = MTK_RTC_ACPI_PRM_HANDLER_GUID;
STATIC CONST EFI_GUID mRtcAmlHandlerGuid = MTK_RTC_AML_PRM_HANDLER_GUID;
STATIC MTK_PMIC_BROKER mPmicBroker;
STATIC MTK_UFS_POWER_CORE mPowerCore;
STATIC volatile UINT32 mPowerLock;
STATIC EFI_HANDLE mConfigHandle;
STATIC PRM_CONTEXT_BUFFER mContextBuffers[4];
STATIC ACPI_PARAMETER_BUFFER_DESCRIPTOR mRtcParamDescriptor;
STATIC EFI_PHYSICAL_ADDRESS mRtcAcpiBufferAddress;
STATIC BOOLEAN mRtcAcpiEnabled;
STATIC BOOLEAN mRtcPmicEventRoute;
STATIC UINT32 mRtcEventEpoch;
STATIC UINT32 mRtcLatchedEvent;
STATIC UINT32 mRtcWakeGeneration;
STATIC UINT32 mRtcTadPolicy;
STATIC BOOLEAN mRtcTadOwnsAlarm;
STATIC UINT32 mRtcRouteEpoch;
STATIC UINT32 mRtcRouteLease;
STATIC UINT32 mRtcLastRouteRelease;
STATIC BOOLEAN mRtcOwnsSckEnable;
STATIC MTK_PMIC_BATTERY_TRIP_CORE mBatteryTrip;
STATIC UFS_RUNTIME_RANGES mRuntimeRanges;
STATIC PRM_CONFIG_PROTOCOL mConfiguration;

STATIC BOOLEAN PointerSpanValid(UINTN Pointer, UINTN Bytes)
{
  return Pointer != 0 && Bytes != 0 && Pointer <= MAX_UINTN - (Bytes - 1U);
}

STATIC BOOLEAN SpansOverlap(UINTN Left, UINTN LeftBytes, UINTN Right, UINTN RightBytes)
{
  return Left <= Right + RightBytes - 1U && Right <= Left + LeftBytes - 1U;
}

/* The OS supplies converted virtual addresses. Check the entire fixed table
 * before any register access; never use the physical base as a fallback. */
STATIC BOOLEAN BuildRuntimeContext(
  CONST PRM_CONTEXT_BUFFER *ContextBuffer,
  CONST VOID *ParameterBuffer,
  UINTN ParameterBytes,
  CONST EFI_GUID *HandlerGuid,
  UFS_RUNTIME_IO_CONTEXT *IoContext
  )
{
  PRM_CONTEXT_BUFFER Context;
  UFS_RUNTIME_RANGES Ranges;
  UINTN Index, Other, Base, End, OtherEnd;
  UINT64 Count;
  if (!PointerSpanValid((UINTN)ContextBuffer, sizeof(Context)) ||
      !PointerSpanValid((UINTN)ParameterBuffer, ParameterBytes) ||
      IoContext == NULL ||
      SpansOverlap((UINTN)ParameterBuffer, ParameterBytes,
                   (UINTN)ContextBuffer, sizeof(Context))) return FALSE;
  CopyMem(&Context, ContextBuffer, sizeof(Context));
  if (Context.Signature != PRM_CONTEXT_BUFFER_SIGNATURE ||
      Context.Version != PRM_CONTEXT_BUFFER_INTERFACE_VERSION ||
      Context.Reserved != 0 || !CompareGuid(&Context.HandlerGuid, HandlerGuid) ||
      Context.StaticDataBuffer != NULL ||
      !PointerSpanValid((UINTN)Context.RuntimeMmioRanges, sizeof(Ranges)) ||
      SpansOverlap((UINTN)ParameterBuffer, ParameterBytes,
                   (UINTN)Context.RuntimeMmioRanges, sizeof(Ranges)) ||
      SpansOverlap((UINTN)ContextBuffer, sizeof(Context),
                   (UINTN)Context.RuntimeMmioRanges, sizeof(Ranges))) return FALSE;
  CopyMem(&Count, Context.RuntimeMmioRanges, sizeof(Count));
  if (Count != RUNTIME_BANK_COUNT) return FALSE;
  CopyMem(&Ranges, Context.RuntimeMmioRanges, sizeof(Ranges));
  for (Index = 0; Index < RUNTIME_BANK_COUNT; Index++) {
    CONST PRM_RUNTIME_MMIO_RANGE *Range = &Ranges.Range[Index];
    Base = (UINTN)Range->VirtualBaseAddress;
    if (Range->PhysicalBaseAddress != mPhysicalBases[Index] ||
        Range->Length != mMappedLengths[Index] || (Base & 0xFFFU) != 0 ||
        !PointerSpanValid(Base, Range->Length)) return FALSE;
    IoContext->Base[Index] = Base;
    End = Base + Range->Length - 1U;
    /* A request must never turn the final response copy into a register write,
     * nor overwrite the context/range metadata used by later invocations. */
    if (SpansOverlap(Base, Range->Length, (UINTN)ParameterBuffer, ParameterBytes) ||
        SpansOverlap(Base, Range->Length, (UINTN)ContextBuffer, sizeof(Context)) ||
        SpansOverlap(Base, Range->Length, (UINTN)Context.RuntimeMmioRanges, sizeof(Ranges))) return FALSE;
    for (Other = 0; Other < Index; Other++) {
      OtherEnd = IoContext->Base[Other] + mMappedLengths[Other] - 1U;
      if (Base <= OtherEnd && IoContext->Base[Other] <= End) return FALSE;
    }
  }
  return TRUE;
}

/* MT6789 PWRAP_CAP_ARB, pwrap_read16/pwrap_write16 and
 * pwrap_wait_for_state in the stock mtk-pmic-wrap.c. All accesses here hold
 * mPowerLock, shared with the existing PMIC and UFS handlers. */
#define WACS2_CMD                0x880U
#define WACS2_WDATA              0x884U
#define WACS2_RDATA              0x894U
#define WACS2_VLDCLR             0x8A4U
#define WACS2_STA                0x8A8U
#define WACS2_WRITE              (1U << 29)
#define WACS2_FSM_IDLE           0U
#define WACS2_FSM_WFVLDCLR       6U
#define WACS2_TIMEOUT_NS         50000000ULL

/* Only needed while the other handlers still drive WACS2 across calls.
 * The hardware FSM determines when they may issue their next command. */
STATIC BOOLEAN mRtcWacsPending;
STATIC BOOLEAN mRuntimeRtcWriteFault;

STATIC UINT32 RtcWacsState(UINTN Base)
{
  return (MmioRead32(Base + WACS2_STA) >> 1) & 7U;
}

STATIC VOID RtcWacsWrite32(UINTN Base, UINTN Offset, UINT32 Value)
{
  MmioWrite32(Base + Offset, Value);
  MemoryFence();
}

STATIC EFI_STATUS RtcWacsWait(UINTN Base, UINT32 Expected)
{
  UINT64 Start = GetPerformanceCounter();

  while (RtcWacsState(Base) != Expected) {
    if (GetTimeInNanoSecond(GetPerformanceCounter() - Start) >= WACS2_TIMEOUT_NS) {
      return EFI_TIMEOUT;
    }
    MicroSecondDelay(1);
  }
  return EFI_SUCCESS;
}

/* A stale read can leave WFVLDCLR after the original caller timed out. */
STATIC EFI_STATUS RtcWacsWaitIdle(UINTN Base)
{
  EFI_STATUS Status = RtcWacsWait(Base, WACS2_FSM_IDLE);
  if (EFI_ERROR(Status) && RtcWacsState(Base) == WACS2_FSM_WFVLDCLR) {
    // pwrap_leave_fsm_vldclr recovers the channel for the next request.
    RtcWacsWrite32(Base, WACS2_VLDCLR, 1);
  }
  return Status;
}

STATIC BOOLEAN RtcWacsRetire(UINTN Base)
{
  UINT32 State;

  if (!mRtcWacsPending) {
    return TRUE;
  }
  State = RtcWacsState(Base);
  if (State == WACS2_FSM_WFVLDCLR) {
    RtcWacsWrite32(Base, WACS2_VLDCLR, 1);
    State = RtcWacsState(Base);
  }
  mRtcWacsPending = State != WACS2_FSM_IDLE;
  return !mRtcWacsPending;
}

STATIC BOOLEAN RtcCalendarRegister(UINT16 Address)
{
  return Address>=MTK_RTC_SECONDS && Address<MTK_RTC_SECONDS+2*MTK_RTC_FIELDS && !(Address&1U);
}

STATIC BOOLEAN RtcAlarmRegister(UINT16 Address)
{
  return Address>=MTK_RTC_ALARM_SECONDS &&
         Address<MTK_RTC_ALARM_SECONDS+2*MTK_RTC_FIELDS && !(Address&1U);
}

STATIC BOOLEAN RtcAlarmDataRegister(UINT16 Address)
{
  return RtcAlarmRegister(Address) ||
         Address==MTK_RTC_IRQ_ENABLE || Address==MTK_RTC_ALARM_MASK ||
         Address==MTK_RTC_POWERON_FLAGS || Address==MTK_RTC_POWERON_YEAR_MONTH ||
         Address==MTK_RTC_POWERON_SECONDS || Address==MTK_RTC_POWERON_DAY_TIME;
}

STATIC EFI_STATUS ReadEventRegister(VOID *Context, UINT16 Address, UINT16 *Value)
{
  UINTN Base = *(UINTN *)Context;
  EFI_STATUS Status = RtcWacsWaitIdle(Base);

  if (EFI_ERROR(Status)) {
    return Status;
  }
  mRtcWacsPending = TRUE;
  RtcWacsWrite32(Base, WACS2_CMD, Address);
  Status = RtcWacsWait(Base, WACS2_FSM_WFVLDCLR);
  if (EFI_ERROR(Status)) {
    return Status;
  }
  *Value = (UINT16)MmioRead32(Base + WACS2_RDATA);
  RtcWacsWrite32(Base, WACS2_VLDCLR, 1);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS WriteEventRegister(VOID *Context, UINT16 Address, UINT16 Value)
{
  UINTN Base = *(UINTN *)Context;
  EFI_STATUS Status = RtcWacsWaitIdle(Base);

  if (EFI_ERROR(Status)) {
    return Status;
  }
  mRtcWacsPending = TRUE;
  RtcWacsWrite32(Base, WACS2_WDATA, Value);
  RtcWacsWrite32(Base, WACS2_CMD, WACS2_WRITE | Address);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS RtcReadRegister(VOID *Context,UINT16 Address,UINT16 *Value)
{
  if (Address!=MTK_RTC_BBPU && Address!=MTK_RTC_IRQ_STATUS &&
      Address!=MTK_RTC_SCK_IRQ_STATUS && Address!=MTK_RTC_SCK_IRQ_ENABLE &&
      Address!=PMIC_IRQ_SUMMARY && Address!=PMIC_PSC_STATUS &&
      !RtcCalendarRegister(Address) && !RtcAlarmDataRegister(Address))
    return EFI_INVALID_PARAMETER;
  return ReadEventRegister(Context,Address,Value);
}

STATIC EFI_STATUS RtcWriteRegister(VOID *Context,UINT16 Address,UINT16 Value)
{
  if (!RtcCalendarRegister(Address) && !RtcAlarmDataRegister(Address) &&
      Address!=MTK_RTC_SCK_IRQ_ENABLE &&
      !(Address==MTK_RTC_SCK_IRQ_STATUS && Value==MTK_RTC_SCK_ALARM) &&
      !(Address==MTK_RTC_TRIGGER && Value==1U)) return EFI_INVALID_PARAMETER;
  return WriteEventRegister(Context,Address,Value);
}

STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicRead32(void *Context, uint32_t Offset, uint32_t *Value);
STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicWrite32(void *Context, uint32_t Offset, uint32_t Value);
STATIC uint64_t RuntimeNowUs(void *Context);

/* With mPowerLock held: does a broker job own WACS2? A job whose Windows
 * owner stopped calling is finished or closed first, so one lost client
 * cannot keep UFS and the RTC off WACS2 for the rest of the boot. */
STATIC BOOLEAN BrokerHoldsWacs(UINTN PwrapBase)
{
  UFS_RUNTIME_IO_CONTEXT Context;
  MTK_PMIC_BROKER_IO Io;
  ZeroMem(&Context,sizeof(Context));
  Context.Base[MtkUfsPowerBankPwrap]=PwrapBase;
  Io.Context=&Context;
  Io.Read32=RuntimePmicRead32;
  Io.Write32=RuntimePmicWrite32;
  Io.NowUs=RuntimeNowUs;
  return MtkPmicBrokerService(&mPmicBroker,&Io,mPowerCore.WacsStage!=0U)!=0;
}

STATIC EFI_STATUS AcquirePmicEventRuntime(UINTN Base)
{
  EFI_STATUS Status=EFI_SUCCESS;
  UINT32 Initial;

  if (!PointerSpanValid(Base,0x1000U) || (Base&0xFFFU)) return EFI_INVALID_PARAMETER;
  if (InterlockedCompareExchange32(&mPowerLock,0U,1U)!=0U) return EFI_NOT_READY;
  if (mPowerCore.WacsStage || BrokerHoldsWacs(Base)) {
    Status=EFI_NOT_READY;
  } else {
    Initial=MmioRead32(Base);
    if (Initial==MAX_UINT32 || !(Initial&1U)) Status=EFI_NOT_READY;
  }
  if (EFI_ERROR(Status)) (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
  return Status;
}

/* A failed RTC write, here or at boot, is repaired by MtkRtcRestage before
 * the next operation that commits, instead of refusing every later call. */
STATIC EFI_STATUS RtcRestageRuntime(CONST MTK_RTC_IO *Io)
{
  return MtkRtcRestage(Io,&mRuntimeRtcWriteFault);
}

/* Boot services hand over a boot RTC write that failed, at ExitBootServices. */
STATIC VOID EFIAPI RtcMarkWriteFault(VOID)
{
  mRuntimeRtcWriteFault=TRUE;
}

/* Commit is TRUE for an operation that may trigger an RTC write. */
STATIC EFI_STATUS RtcAcquireRuntime(UINTN Base,BOOLEAN Commit)
{
  CONST MTK_RTC_IO Io={&Base,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
  EFI_STATUS Status=AcquirePmicEventRuntime(Base);
  if (EFI_ERROR(Status) || !Commit) return Status;
  Status=RtcRestageRuntime(&Io);
  if (EFI_ERROR(Status)) (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
  return Status;
}

/* Rebase a relative ACPI timer when either calendar interface moves the
 * clock. UEFI alarms are absolute dates and retain that behavior. */
STATIC EFI_STATUS WriteRuntimeCalendar(
  CONST MTK_RTC_IO *Io, CONST EFI_TIME *Time, CONST UINT16 Values[MTK_RTC_FIELDS]
  )
{
  BOOLEAN Enabled, Pending;
  EFI_TIME Current={0}, OldDeadline={0}, NewDeadline;
  INT64 Remaining;
  EFI_STATUS Status, RestoreStatus;

  if (!mRtcTadOwnsAlarm) return MtkRtcWriteCalendar(Io,Values,&mRuntimeRtcWriteFault);
  Status=MtkRtcReadWakeState(Io,&Enabled,&Pending);
  if (EFI_ERROR(Status)) return Status;
  if (!Enabled || Pending) {
    mRtcTadOwnsAlarm=FALSE;
    return MtkRtcWriteCalendar(Io,Values,&mRuntimeRtcWriteFault);
  }

  Status=MtkRtcReadComparator(Io,&OldDeadline);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcReadCalendar(Io,&Current);
  if (EFI_ERROR(Status)) return Status;
  Remaining=MtkRtcCalendarSeconds(&OldDeadline)-MtkRtcCalendarSeconds(&Current);
  // Allow an imminent one-shot to expire before moving its time base.
  if (Remaining<=1) return EFI_NOT_READY;
  if (Remaining>=MTK_RTC_TAD_DISABLED) return EFI_INVALID_PARAMETER;
  Status=MtkRtcAddSeconds(Time,(UINT32)Remaining,&NewDeadline);
  if (EFI_ERROR(Status)) return Status;

  Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRuntimeRtcWriteFault);
  if (EFI_ERROR(Status)) return Status;
  mRtcTadOwnsAlarm=FALSE;
  Status=MtkRtcWriteCalendar(Io,Values,&mRuntimeRtcWriteFault);
  if (EFI_ERROR(Status)) {
    // A failed write that staged shadow registers cannot be followed by
    // another commit. Otherwise restore the original deadline if still valid.
    if (!mRuntimeRtcWriteFault) {
      RestoreStatus=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&OldDeadline,&mRuntimeRtcWriteFault);
      mRtcTadOwnsAlarm=!EFI_ERROR(RestoreStatus);
    }
    return Status;
  }

  Status=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&NewDeadline,&mRuntimeRtcWriteFault);
  mRtcTadOwnsAlarm=!EFI_ERROR(Status);
  return Status;
}

STATIC EFI_STATUS EFIAPI RuntimeRtcAccess(UINTN Base,BOOLEAN SetTime,EFI_TIME *Time)
{
  MTK_RTC_IO Io={&Base,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
  EFI_STATUS Status;
  UINT16 Values[MTK_RTC_FIELDS];

  if (!Time) return EFI_INVALID_PARAMETER;
  if (SetTime) {
    Status=MtkRtcEncodeCalendar(Time,Values);
    if (EFI_ERROR(Status)) return Status;
  }
  Status=RtcAcquireRuntime(Base,SetTime);
  if (EFI_ERROR(Status)) return Status;
  Status=SetTime?WriteRuntimeCalendar(&Io,Time,Values):MtkRtcReadCalendar(&Io,Time);
  (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
  return Status;
}

STATIC EFI_STATUS EFIAPI RuntimeRtcWakeAccess(UINTN Base,BOOLEAN SetAlarm,MTK_RTC_WAKE_ALARM *Alarm)
{
  MTK_RTC_IO Io={&Base,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
  EFI_STATUS Status;

  if (!Alarm) return EFI_INVALID_PARAMETER;
  Status=RtcAcquireRuntime(Base,SetAlarm);
  if (EFI_ERROR(Status)) return Status;
  if (SetAlarm) {
    Status=MtkRtcSetWakeAlarm(&Io,Alarm->Enabled,&Alarm->Time,&mRuntimeRtcWriteFault);
    if (!EFI_ERROR(Status)) {
      mRtcLatchedEvent=0;
      mRtcWakeGeneration=0;
      mRtcTadOwnsAlarm=FALSE;
    }
  } else {
    Status=MtkRtcReadWakeAlarm(&Io,Alarm);
    if (!EFI_ERROR(Status) && mRtcLatchedEvent) Alarm->Pending=TRUE;
  }
  (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
  return Status;
}

STATIC VOID EFIAPI PublishRtcAcpi(BOOLEAN PmicEventRoute)
{
  UINTN Base = MTK_RTC_ACPI_HANDOFF_ADDRESS;
  // The RTC library calls this after checking the stock FDT and the runtime
  // PWRAP mapping at BeforeExitBootServices.
  if (!mRtcAcpiBufferAddress) return;
  mRtcAcpiEnabled = TRUE;
  mRtcPmicEventRoute = PmicEventRoute;
  MmioWrite32(Base + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, Length), sizeof(MTK_RTC_ACPI_BUFFER));
  MmioWrite64(Base + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, BufferAddress), mRtcAcpiBufferAddress);
  MmioWrite64(Base + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, PmicRoute),
      PmicEventRoute ? MTK_RTC_ACPI_PMIC_ROUTE_READY : 0);
  MmioWrite32(Base + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, TimerAbi),
      PmicEventRoute ? MTK_RTC_ACPI_TIMER_ABI : 0);
  MemoryFence();
  MmioWrite32(Base, MTK_RTC_ACPI_HANDOFF_SIGNATURE);
  WriteBackDataCacheRange((VOID *)Base, sizeof(MTK_RTC_ACPI_HANDOFF));
}

STATIC MTK_PMIC_RTC_RUNTIME_PROTOCOL mRtcAccess={RuntimeRtcAccess, RuntimeRtcWakeAccess, PublishRtcAcpi,
                                                 RtcMarkWriteFault};

STATIC EFI_STATUS ReadPmicEvents(CONST MTK_RTC_IO *Io, MTK_RTC_PMIC_EVENTS *Events)
{
  UINT16 Summary;
  EFI_STATUS Status;

  Events->KeyStatus=0;
  Events->RtcStatus=0;
  Status=Io->Read(Io->Context,PMIC_IRQ_SUMMARY,&Summary);
  if (EFI_ERROR(Status)) return Status;
  Events->Summary=Summary;
  if (Summary&PMIC_SCK_PENDING) {
    Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_STATUS,&Events->RtcStatus);
    if (EFI_ERROR(Status)) return Status;
  }
  if (Summary&PMIC_PSC_PENDING) {
    Status=Io->Read(Io->Context,PMIC_PSC_STATUS,&Events->KeyStatus);
    if (EFI_ERROR(Status)) return Status;
  }
  return EFI_SUCCESS;
}

/* Called with the shared WACS lock held. The PSC group belongs to the key
 * client. Reading its status here never acknowledges a key or another cause. */
STATIC EFI_STATUS ProcessPmicEvents(
  CONST MTK_RTC_IO *Io,
  UINT32 Command,
  MTK_RTC_PMIC_EVENTS *Events
  )
{
  EFI_STATUS Status;
  BOOLEAN Pending;

  if (Command==MtkRtcAcpiServiceRtcEvent &&
      (!mRtcRouteLease || Events->Generation!=mRtcRouteLease)) return EFI_NOT_FOUND;
  if (Command==MtkRtcAcpiClearEvent &&
      (!mRtcLatchedEvent || Events->Generation!=mRtcLatchedEvent)) return EFI_NOT_FOUND;

  Status=ReadPmicEvents(Io,Events);
  if (EFI_ERROR(Status)) return Status;
  Pending=(Events->RtcStatus&MTK_RTC_SCK_ALARM)!=0;

  if (Command==MtkRtcAcpiServiceRtcEvent && Pending) {
    UINT16 Enable, Cause, Flags, PowerOn;
    Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&Enable);
    if (EFI_ERROR(Status)) return Status;
    // RTC_IRQ_STATUS clears on read. Preserve a separate low-power RTC
    // source if it owns that same latch.
    if (Enable&~MTK_RTC_ALARM_ONESHOT) return EFI_ACCESS_DENIED;
    if (!mRtcLatchedEvent && mRtcEventEpoch==MTK_RTC_ROUTE_TOKEN-1U) return EFI_OUT_OF_RESOURCES;
    Status=MtkRtcWriteReady(Io);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Read(Io->Context,MTK_RTC_POWERON_FLAGS,&Flags);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&PowerOn);
    if (EFI_ERROR(Status)) return Status;
    Status=Io->Read(Io->Context,MTK_RTC_IRQ_STATUS,&Cause);
    if (EFI_ERROR(Status)) return Status;

    if (Cause&MTK_RTC_ALARM_STATUS) {
      // Cache a confirmed alarm so querying it is independent of the
      // destructive status read and the hardware acknowledgement.
      if (!mRtcLatchedEvent) mRtcLatchedEvent=++mRtcEventEpoch;
      mRtcTadOwnsAlarm=FALSE;
      mRtcTadPolicy=MTK_RTC_TAD_DISABLED;
      Status=MtkRtcDisableComparator(Io,Enable,Flags,PowerOn,&mRuntimeRtcWriteFault);
      if (EFI_ERROR(Status)) return Status;
      Events->Flags=MTK_RTC_EVENT_SERVICED;
    } else if (Enable&MTK_RTC_ALARM_ENABLE) {
      // A still-armed comparator can fire after the child status read.
      // Leave the parent latch selected for a later service pass.
      return EFI_NOT_READY;
    }
    Status=MtkRtcAckSck(Io);
    if (EFI_ERROR(Status)) return Status;
    Status=ReadPmicEvents(Io,Events);
    if (EFI_ERROR(Status)) return Status;
    Pending=(Events->RtcStatus&MTK_RTC_SCK_ALARM)!=0;
  } else if (Command==MtkRtcAcpiClearEvent) {
    if (Pending) return EFI_NOT_READY;
    mRtcLatchedEvent=0;
    mRtcWakeGeneration=0;
  }

  if (Pending || mRtcLatchedEvent) Events->Flags|=MTK_RTC_EVENT_PENDING;
  Events->Generation=mRtcLatchedEvent;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS SetTadTimer(CONST MTK_RTC_IO *Io, UINT32 Seconds)
{
  BOOLEAN Enable=Seconds!=MTK_RTC_TAD_DISABLED;
  EFI_STATUS Status;

  if (!Enable) {
    Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRuntimeRtcWriteFault);
  } else {
    EFI_TIME Current={0}, Deadline;
    if (!mRtcRouteLease) return EFI_NOT_READY;
    // Zero means expire as soon as the whole-second comparator permits.
    Seconds=Seconds?Seconds:1U;
    for (UINTN Attempt=0; Attempt<2; ++Attempt) {
      Status=MtkRtcReadCalendar(Io,&Current);
      if (EFI_ERROR(Status)) return Status;
      Status=MtkRtcAddSeconds(&Current,Seconds,&Deadline);
      if (EFI_ERROR(Status)) return Status;
      Status=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&Deadline,&mRuntimeRtcWriteFault);
      if (Status!=EFI_INVALID_PARAMETER || Seconds!=1U) break;
    }
  }
  if (!EFI_ERROR(Status)) {
    mRtcTadOwnsAlarm=Enable;
    mRtcLatchedEvent=0;
    mRtcWakeGeneration=0;
  }
  return Status;
}

STATIC EFI_STATUS ReadTadTimer(CONST MTK_RTC_IO *Io, BOOLEAN Armed, UINT32 *Value)
{
  EFI_TIME Current={0}, Deadline={0};
  INT64 Remaining;
  EFI_STATUS Status;
  if (!Armed) {
    *Value=MTK_RTC_TAD_DISABLED;
    return EFI_SUCCESS;
  }
  Status=MtkRtcReadComparator(Io,&Deadline);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcReadCalendar(Io,&Current);
  if (EFI_ERROR(Status)) return Status;
  Remaining=MtkRtcCalendarSeconds(&Deadline)-MtkRtcCalendarSeconds(&Current);
  if (Remaining>=MTK_RTC_TAD_DISABLED) return EFI_DEVICE_ERROR;
  *Value=Remaining>0?(UINT32)Remaining:0;
  return EFI_SUCCESS;
}

/* Values are exchanged in one dword, with a zeroed tail in the PRM payload.
 * The caller holds the WACS lock shared by calendar, RTC events and UFS. */
STATIC EFI_STATUS ControlTad(CONST MTK_RTC_IO *Io, UINT32 Command, UINT32 *Value)
{
  EFI_STATUS Status;
  BOOLEAN Enabled, Pending;
  if (Command==MtkRtcTadSetTimer) return SetTadTimer(Io,*Value);
  if (Command==MtkRtcTadSetPolicy) {
    mRtcTadPolicy=*Value;
    return EFI_SUCCESS;
  }
  if (Command==MtkRtcTadMarkWake) {
    if (!mRtcLatchedEvent || *Value!=mRtcLatchedEvent) return EFI_NOT_FOUND;
    mRtcWakeGeneration=*Value;
    return EFI_SUCCESS;
  }

  Status=MtkRtcReadWakeState(Io,&Enabled,&Pending);
  if (EFI_ERROR(Status)) return Status;
  if (Pending) mRtcTadPolicy=MTK_RTC_TAD_DISABLED;
  switch (Command) {
  case MtkRtcTadGetTimer:
    return ReadTadTimer(Io,Enabled && !Pending && !mRtcLatchedEvent,Value);
  case MtkRtcTadGetPolicy:
    *Value=mRtcTadPolicy;
    return EFI_SUCCESS;
  case MtkRtcTadGetWakeStatus:
    *Value=(Pending || mRtcLatchedEvent)?MTK_RTC_TAD_EXPIRED:0;
    if (mRtcLatchedEvent && mRtcLatchedEvent==mRtcWakeGeneration) *Value|=MTK_RTC_TAD_WOKE;
    return EFI_SUCCESS;
  case MtkRtcTadClearWakeStatus:
    if (Pending) {
      // Disarm the expired comparator and acknowledge only its RTC source.
      Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRuntimeRtcWriteFault);
      if (EFI_ERROR(Status)) return Status;
      mRtcTadOwnsAlarm=FALSE;
    }
    mRtcLatchedEvent=0;
    mRtcWakeGeneration=0;
    return EFI_SUCCESS;
  default:
    return EFI_INVALID_PARAMETER;
  }
}

STATIC EFI_STATUS SetRtcSckEnable(CONST MTK_RTC_IO *Io, BOOLEAN Enable)
{
  UINT16 Current, Value;
  EFI_STATUS Status;

  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_ENABLE,&Current);
  if (EFI_ERROR(Status)) return Status;
  Value=Enable?(Current|MTK_RTC_SCK_ALARM):(Current&~MTK_RTC_SCK_ALARM);
  if (Current==Value) return EFI_SUCCESS;

  Status=Io->Write(Io->Context,MTK_RTC_SCK_IRQ_ENABLE,Value);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_ENABLE,&Current);
  if (EFI_ERROR(Status)) return Status;
  return ((Current&MTK_RTC_SCK_ALARM)==(Value&MTK_RTC_SCK_ALARM))?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

/* GPIO188 has one Windows owner. Keep the old bit and the same token across
 * retries, including when an uncertain enable write reached the PMIC. */
STATIC EFI_STATUS LeaseRtcEventRoute(
  CONST MTK_RTC_IO *Io,
  UINT32 Command,
  MTK_RTC_PMIC_EVENTS *Events
  )
{
  EFI_STATUS Status;

  if (Command==MtkRtcAcpiAcquireEventRoute) {
    UINT16 Enable, Sck;
    if (Events->Generation) return EFI_INVALID_PARAMETER;
    Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&Enable);
    if (EFI_ERROR(Status)) return Status;
    if (Enable&~MTK_RTC_ALARM_ONESHOT) return EFI_ACCESS_DENIED;
    Status=Io->Read(Io->Context,MTK_RTC_SCK_IRQ_ENABLE,&Sck);
    if (EFI_ERROR(Status)) return Status;

    if (!mRtcRouteLease) {
      if (mRtcRouteEpoch==MTK_RTC_ROUTE_TOKEN-1U) return EFI_OUT_OF_RESOURCES;
      mRtcOwnsSckEnable=(Sck&MTK_RTC_SCK_ALARM)==0;
      mRtcRouteLease=MTK_RTC_ROUTE_TOKEN|++mRtcRouteEpoch;
    }
    if (!(Sck&MTK_RTC_SCK_ALARM)) {
      if (!mRtcOwnsSckEnable) return EFI_ACCESS_DENIED;
      Status=SetRtcSckEnable(Io,TRUE);
      if (EFI_ERROR(Status)) return Status;
    }
    Events->Generation=mRtcRouteLease;
    return EFI_SUCCESS;
  }

  if (!Events->Generation || Events->Generation!=mRtcRouteLease) {
    return (!mRtcRouteLease && Events->Generation &&
            Events->Generation==mRtcLastRouteRelease)?EFI_SUCCESS:EFI_NOT_FOUND;
  }

  if (mRtcOwnsSckEnable) {
    Status=SetRtcSckEnable(Io,FALSE);
    if (EFI_ERROR(Status)) return Status;
  }
  mRtcLastRouteRelease=mRtcRouteLease;
  mRtcRouteLease=0;
  mRtcOwnsSckEnable=FALSE;
  return EFI_SUCCESS;
}

STATIC VOID GaugeComparatorDelay(VOID)
{
  MicroSecondDelay(1000U);
}

STATIC EFI_STATUS HandleRtcPrmRequest(VOID *ParameterBuffer, CONST UFS_RUNTIME_IO_CONTEXT *Context)
{
  MTK_RTC_ACPI_BUFFER Request;
  EFI_TIME Time = {0};
  EFI_STATUS Status;
  UINT16 Values[MTK_RTC_FIELDS];

  CopyMem(&Request, ParameterBuffer, sizeof(Request));
  if (Request.Signature != MTK_RTC_ACPI_BUFFER_SIGNATURE ||
      Request.Length != sizeof(Request) || Request.Reserved != 0) return EFI_INVALID_PARAMETER;

  switch (Request.Command) {
  case MtkRtcAcpiGetTime:
    Status = RuntimeRtcAccess(Context->Base[MtkUfsPowerBankPwrap], FALSE, &Time);
    if (!EFI_ERROR(Status)) {
      // The platform calendar is UTC. Seconds are the supported resolution.
      MTK_RTC_ACPI_TIME Result = {
        .Year = Time.Year, .Month = Time.Month, .Day = Time.Day,
        .Hour = Time.Hour, .Minute = Time.Minute, .Second = Time.Second,
        .Valid = 1, .Milliseconds = 1, .TimeZone = 0
      };
      CopyMem((UINT8 *)ParameterBuffer + OFFSET_OF(MTK_RTC_ACPI_BUFFER, Time), &Result, sizeof(Result));
    }
    return Status;

  case MtkRtcAcpiSetTime:
    if (Request.Time.Milliseconds > 1000 ||
        Request.Time.Reserved[0] || Request.Time.Reserved[1] || Request.Time.Reserved[2]) {
      return EFI_INVALID_PARAMETER;
    }
    Time.Year = Request.Time.Year;
    Time.Month = Request.Time.Month;
    Time.Day = Request.Time.Day;
    Time.Hour = Request.Time.Hour;
    Time.Minute = Request.Time.Minute;
    Time.Second = Request.Time.Second;
    Time.TimeZone = Request.Time.TimeZone;
    Time.Daylight = Request.Time.Daylight;
    Status = MtkRtcEncodeCalendar(&Time, Values);
    if (EFI_ERROR(Status)) return Status;
    if (Time.TimeZone != EFI_UNSPECIFIED_TIMEZONE && Time.TimeZone != 0) {
      MtkRtcShiftMinutes(&Time, Time.TimeZone);
    }
    Time.TimeZone = 0;
    Time.Daylight = 0;
    return RuntimeRtcAccess(Context->Base[MtkUfsPowerBankPwrap], TRUE, &Time);

  case MtkRtcAcpiReadPmicEvents:
  case MtkRtcAcpiServiceRtcEvent:
  case MtkRtcAcpiClearEvent:
  case MtkRtcAcpiAcquireEventRoute:
  case MtkRtcAcpiReleaseEventRoute: {
    UINTN Base=Context->Base[MtkUfsPowerBankPwrap];
    CONST MTK_RTC_IO Io={&Base,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
    MTK_RTC_PMIC_EVENTS Events;

    if (!mRtcPmicEventRoute) return EFI_UNSUPPORTED;
    CopyMem(&Events,&Request.Time,sizeof(Events));
    if (Events.Summary || Events.RtcStatus || Events.KeyStatus || Events.Flags ||
        (Request.Command!=MtkRtcAcpiClearEvent && Request.Command!=MtkRtcAcpiReleaseEventRoute &&
         Request.Command!=MtkRtcAcpiServiceRtcEvent && Events.Generation)) {
      return EFI_INVALID_PARAMETER;
    }

    Status=RtcAcquireRuntime(Base,Request.Command==MtkRtcAcpiServiceRtcEvent);
    if (EFI_ERROR(Status)) return Status;
    Status=(Request.Command==MtkRtcAcpiAcquireEventRoute || Request.Command==MtkRtcAcpiReleaseEventRoute)?
      LeaseRtcEventRoute(&Io,Request.Command,&Events):ProcessPmicEvents(&Io,Request.Command,&Events);
    (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
    if (!EFI_ERROR(Status)) {
      CopyMem((UINT8 *)ParameterBuffer+OFFSET_OF(MTK_RTC_ACPI_BUFFER,Time),&Events,sizeof(Events));
    }
    return Status;
  }

  case MtkRtcTadSetTimer:
  case MtkRtcTadGetTimer:
  case MtkRtcTadSetPolicy:
  case MtkRtcTadGetPolicy:
  case MtkRtcTadGetWakeStatus:
  case MtkRtcTadClearWakeStatus:
  case MtkRtcTadMarkWake:
  case MtkRtcTadGetAbi: {
    UINTN Base=Context->Base[MtkUfsPowerBankPwrap];
    CONST MTK_RTC_IO Io={&Base,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
    MTK_RTC_TAD_PAYLOAD Timer;

    if (!mRtcPmicEventRoute) return EFI_UNSUPPORTED;
    CopyMem(&Timer,&Request.Time,sizeof(Timer));
    if (Timer.Reserved[0] || Timer.Reserved[1] || Timer.Reserved[2] ||
        (Request.Command!=MtkRtcTadSetTimer && Request.Command!=MtkRtcTadSetPolicy &&
         Request.Command!=MtkRtcTadMarkWake && Timer.Value)) return EFI_INVALID_PARAMETER;
    if (Request.Command==MtkRtcTadGetAbi) {
      // Capability detection must not contend with RTC or UFS access.
      Timer.Value=MTK_RTC_ACPI_TIMER_ABI;
      Status=EFI_SUCCESS;
    } else {
      if (Request.Command==MtkRtcTadMarkWake || Request.Command==MtkRtcTadSetPolicy) {
        // These requests only update state protected by the shared RTC lock.
        Status=InterlockedCompareExchange32(&mPowerLock,0U,1U)==0U?EFI_SUCCESS:EFI_NOT_READY;
      } else {
        Status=RtcAcquireRuntime(Base,Request.Command==MtkRtcTadSetTimer ||
                                       Request.Command==MtkRtcTadClearWakeStatus);
      }
      if (EFI_ERROR(Status)) return Status;
      Status=ControlTad(&Io,Request.Command,&Timer.Value);
      (VOID)InterlockedCompareExchange32(&mPowerLock,1U,0U);
    }
    if (!EFI_ERROR(Status)) {
      CopyMem((UINT8 *)ParameterBuffer+OFFSET_OF(MTK_RTC_ACPI_BUFFER,Time),&Timer,sizeof(Timer));
    }
    return Status;
  }

  case MtkPmicBatteryTripProgram:
  case MtkPmicBatteryTripRelease:
  case MtkPmicBatteryTripRead:
  case MtkPmicBatteryTripService:
  case MtkPmicBatteryTripAcknowledge: {
    UINTN Base = Context->Base[MtkUfsPowerBankPwrap];
    /* Only the battery trip core supplies PMIC addresses for these commands. */
    CONST MTK_RTC_IO Io = {&Base, ReadEventRegister, WriteEventRegister};
    MTK_PMIC_BATTERY_TRIP Trip;

    if (!mRtcPmicEventRoute) return EFI_UNSUPPORTED;
    CopyMem(&Trip, &Request.Time, sizeof(Trip));
    Status = AcquirePmicEventRuntime(Base);
    if (EFI_ERROR(Status)) return Status;
    if (mPmicBroker.GaugeLeaseToken &&
        (Request.Command == MtkPmicBatteryTripProgram || Request.Command == MtkPmicBatteryTripRelease)) {
      Status = EFI_NOT_READY;
    } else {
      Status = MtkPmicBatteryTripControl(&mBatteryTrip, &Io, Request.Command, &Trip, GaugeComparatorDelay);
    }
    (VOID)InterlockedCompareExchange32(&mPowerLock, 1U, 0U);
    if (!EFI_ERROR(Status)) {
      CopyMem((UINT8 *)ParameterBuffer + OFFSET_OF(MTK_RTC_ACPI_BUFFER, Time), &Trip, sizeof(Trip));
    }
    return Status;
  }

  default:
    return EFI_INVALID_PARAMETER;
  }
}

STATIC int RuntimeTryLock(void *Context)
{
  UFS_RUNTIME_IO_CONTEXT *IoContext=Context;
  /* PRM LockModule prevents module replacement; it does not serialize calls. */
  if (InterlockedCompareExchange32(&mPowerLock, 0U, 1U) != 0U) return 0;
  /* An unfinished broker job owns WACS2 across PRM returns. One its owner
   * left is finished or closed here first. A completed cached response needs
   * no hardware and does not hold UFS. */
  if (BrokerHoldsWacs(IoContext->Base[MtkUfsPowerBankPwrap]) ||
      !RtcWacsRetire(IoContext->Base[MtkUfsPowerBankPwrap])) {
    (VOID)InterlockedCompareExchange32(&mPowerLock, 1U, 0U);
    return 0;
  }
  return 1;
}
STATIC void RuntimeUnlock(void *Context)
{
  (VOID)Context;
  (VOID)InterlockedCompareExchange32(&mPowerLock, 1U, 0U);
}
STATIC MTK_UFS_POWER_IO_STATUS RuntimeRead32(
  void *Context, MTK_UFS_POWER_BANK Bank, uint32_t Offset, uint32_t *Value
  )
{
  UFS_RUNTIME_IO_CONTEXT *IoContext = Context;
  if (IoContext == NULL || Value == NULL || (UINT32)Bank >= RUNTIME_BANK_COUNT ||
      (Offset & 3U) != 0 || Offset > mAccessLengths[Bank] - sizeof(UINT32)) return MtkUfsPowerIoFailed;
  if (Bank == MtkUfsPowerBankPwrap &&
      Offset != 0U && Offset != 0x8A8U && Offset != 0x894U) return MtkUfsPowerIoFailed;
  *Value = MmioRead32(IoContext->Base[Bank] + Offset);
  return MtkUfsPowerIoOk;
}
STATIC MTK_UFS_POWER_IO_STATUS RuntimeWrite32(
  void *Context, MTK_UFS_POWER_BANK Bank, uint32_t Offset, uint32_t Value
  )
{
  UFS_RUNTIME_IO_CONTEXT *IoContext = Context;
  /* TOP_UFS is a retained shared parent. No runtime client may alter it.
   * UFSHCI IE (0x24) belongs to the Windows UFS driver, which parks the host
   * with IE=0 before PrepareStop/StopHost; PRM acks only its own IS bits. */
  if (IoContext == NULL || (UINT32)Bank >= RUNTIME_BANK_COUNT ||
      Bank == MtkUfsPowerBankTop || (Offset & 3U) != 0 ||
      Offset > mAccessLengths[Bank] - sizeof(UINT32) ||
      (Bank == MtkUfsPowerBankHci && Offset == 0x24U)) return MtkUfsPowerIoFailed;
  if (Bank == MtkUfsPowerBankInfra) {
    UINT32 Allowed = 0;
    if (Offset == 0xA4U || Offset == 0xA8U) Allowed = 0x30003800U;
    else if (Offset == 0x130U || Offset == 0x134U) Allowed = 1U << 15;
    else if (Offset == 0x140U || Offset == 0x144U) Allowed = 1U << 7;
    else if (Offset == 0x150U || Offset == 0x154U) Allowed = 1U << 21;
    if (Value == 0 || (Value & ~Allowed) != 0) return MtkUfsPowerIoFailed;
  }
  /* PWRAP access is limited to a read command and consuming our own response.
   * A PMIC data/enable/voltage write has no runtime wrapper path. */
  if (Bank == MtkUfsPowerBankPwrap &&
      !((Offset == 0x880U && (Value == 0x1B1CU || Value == 0x1E38U)) ||
        (Offset == 0x8A4U && Value == 1U))) return MtkUfsPowerIoFailed;
  MmioWrite32(IoContext->Base[Bank] + Offset, Value);
  MemoryFence();
  return MtkUfsPowerIoOk;
}
STATIC MTK_UFS_POWER_IO_STATUS RuntimeSmc(
  void *Context, uint32_t Command, uint32_t Value, uint32_t Stage, int64_t *RawResult
  )
{
  ARM_SMC_ARGS Args;
  (VOID)Context;
  if (RawResult == NULL || Value > 1U ||
      !((Command == 2U && Stage == 0U) || (Command == 8U && Stage <= 1U))) return MtkUfsPowerIoFailed;
  ZeroMem(&Args, sizeof(Args));
  Args.Arg0 = UFS_SMC_FID;
  Args.Arg1 = Command;
  Args.Arg2 = Value;
  Args.Arg3 = Stage;
  ArmCallSmc(&Args);
  *RawResult = (int64_t)Args.Arg0;
  return MtkUfsPowerIoOk;
}
STATIC uint64_t RuntimeNowUs(void *Context)
{
  (VOID)Context;
  return GetTimeInNanoSecond(GetPerformanceCounter()) / 1000U;
}

PRM_HANDLER_EXPORT(MtkRtcPrmHandler)
{
  UFS_RUNTIME_IO_CONTEXT Context;

  if (!mRtcAcpiEnabled) return EFI_UNSUPPORTED;
  if (!BuildRuntimeContext(ContextBuffer, ParameterBuffer, sizeof(MTK_RTC_ACPI_BUFFER),
                           &mRtcHandlerGuid, &Context)) return EFI_INVALID_PARAMETER;
  return HandleRtcPrmRequest(ParameterBuffer, &Context);
}

PRM_HANDLER_EXPORT(MtkRtcAmlPrmHandler)
{
  UFS_RUNTIME_IO_CONTEXT Context;
  EFI_STATUS Status;

  if (!mRtcAcpiEnabled) return EFI_UNSUPPORTED;
  if (((UINTN)ParameterBuffer & EFI_PAGE_MASK) ||
      !BuildRuntimeContext(ContextBuffer, ParameterBuffer, sizeof(MTK_RTC_ACPI_BUFFER),
                           &mRtcAmlHandlerGuid, &Context)) return EFI_INVALID_PARAMETER;

  /* RCAL serializes access to its dedicated page. Retire cache lines before
   * reading AML writes and after publishing the reply. Kernel PRM callers
   * use the original handler with their own cacheable buffers. */
  WriteBackInvalidateDataCacheRange(ParameterBuffer, sizeof(MTK_RTC_ACPI_BUFFER));
  Status = HandleRtcPrmRequest(ParameterBuffer, &Context);
  WriteBackInvalidateDataCacheRange(ParameterBuffer, sizeof(MTK_RTC_ACPI_BUFFER));
  return Status;
}

PRM_HANDLER_EXPORT(MtkUfsPrmHandler)
{
  UFS_RUNTIME_IO_CONTEXT Context;
  MTK_UFS_POWER_CORE_IO Io;
  MTK_UFS_POWER_REQUEST Request;
  if (!BuildRuntimeContext(ContextBuffer, ParameterBuffer, sizeof(Request), &mHandlerGuid, &Context)) {
    return EFI_INVALID_PARAMETER;
  }
  CopyMem(&Request, ParameterBuffer, sizeof(Request));
  ZeroMem(&Io, sizeof(Io));
  Io.Context = &Context;
  Io.TryLock = RuntimeTryLock;
  Io.Unlock = RuntimeUnlock;
  Io.Read32 = RuntimeRead32;
  Io.Write32 = RuntimeWrite32;
  Io.Smc = RuntimeSmc;
  Io.NowUs = RuntimeNowUs;
  (VOID)MtkUfsPowerCoreHandle(&mPowerCore, &Io, &Request);
  CopyMem(ParameterBuffer, &Request, sizeof(Request));
  /* Endpoint results, including bounded progress, are in the wire buffer.
   * EFI status describes validation/dispatch of the handler itself. */
  return EFI_SUCCESS;
}

STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicRead32(
  void *Context, uint32_t Offset, uint32_t *Value)
{
  return (MTK_PMIC_BROKER_IO_STATUS)RuntimeRead32(
    Context, MtkUfsPowerBankPwrap, Offset, Value);
}
STATIC BOOLEAN BrokerPmicAddressAllowed(UINT32 Address)
{
  /* The operation-specific WACS gate checks the executing lease and fields. */
  return Address == 0x28U || Address == 0x19EU || Address == 0x91CU ||
         Address == 0x910U ||
         Address == 0x1508U || Address == 0x1520U || Address == 0x1526U ||
         Address == 0x1BC8U || Address == 0x1BE4U || Address == 0x1BF4U ||
         Address == 0x1BE2U ||
         Address == 0x1E48U || Address == 0x1E4CU || Address == 0x1D70U ||
         Address == 0x1CD8U || Address == 0x1CC4U ||
         MtkPmicBrokerConnAddressAllowed(Address) ||
         MtkPmicBrokerGaugeAddressAllowed(Address) ||
         MtkPmicBrokerAccdetConfigAddressAllowed(Address) ||
         MtkPmicBrokerAccdetStateAddressAllowed(Address) ||
         Address == MTK_PMIC_ACCDET_ADC_ADDRESS ||
         MtkPmicBrokerAudioAddressAllowed(Address) || MtkPmicBrokerHeadphoneAddressAllowed(Address);
}
STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicWrite32(
  void *Context, uint32_t Offset, uint32_t Value)
{
  UFS_RUNTIME_IO_CONTEXT *IoContext = Context;
  if (IoContext == NULL) return MtkPmicBrokerIoFailed;
  if (Offset == 0x880U) {
    UINT32 Address=Value&0xFFFFU;
    if ((Value&~0x2000FFFFU)!=0U || !BrokerPmicAddressAllowed(Address) ||
        !MtkPmicBrokerWacsWriteAllowed(&mPmicBroker,Offset,Value))
      return MtkPmicBrokerIoFailed;
  } else if (!MtkPmicBrokerWacsWriteAllowed(&mPmicBroker,Offset,Value)) {
    return MtkPmicBrokerIoFailed;
  }
  MmioWrite32(IoContext->Base[MtkUfsPowerBankPwrap] + Offset, Value);
  MemoryFence();
  return MtkPmicBrokerIoOk;
}
PRM_HANDLER_EXPORT(MtkPmicPrmHandler)
{
  UFS_RUNTIME_IO_CONTEXT Context;
  MTK_PMIC_BROKER_IO Io;
  MTK_PMIC_BROKER_REQUEST Request, Input;
  MTK_PMIC_BROKER_RESULT Result;
  if (!BuildRuntimeContext(ContextBuffer, ParameterBuffer, sizeof(Request), &mPmicHandlerGuid, &Context)) {
    return EFI_INVALID_PARAMETER;
  }
  CopyMem(&Request, ParameterBuffer, sizeof(Request));
  CopyMem(&Input, &Request, sizeof(Input));
  if (InterlockedCompareExchange32(&mPowerLock, 0U, 1U) != 0U) {
    /* No unlocked journal snapshot. Busy means the input was not executed. */
    Request.Result = MtkPmicBrokerResultBusy;
  } else if (!RtcWacsRetire(Context.Base[MtkUfsPowerBankPwrap])) {
    Request.Result = MtkPmicBrokerResultBusy;
    RuntimeUnlock(NULL);
  } else {
    Io.Context = &Context;
    Io.Read32 = RuntimePmicRead32;
    Io.Write32 = RuntimePmicWrite32;
    Io.NowUs = RuntimeNowUs;
    Result = MtkPmicBrokerHandle(&mPmicBroker, &Io, mPowerCore.WacsStage != 0U, &Request);
    if (Result == MtkPmicBrokerResultBusy) {
      CopyMem(&Request, &Input, sizeof(Request));
      Request.Result = MtkPmicBrokerResultBusy;
    }
    RuntimeUnlock(NULL);
  }
  CopyMem(ParameterBuffer, &Request, sizeof(Request));
  return EFI_SUCCESS;
}

PRM_MODULE_EXPORT(
  PRM_HANDLER_EXPORT_ENTRY(MTK_UFS_PRM_HANDLER_GUID, MtkUfsPrmHandler),
  PRM_HANDLER_EXPORT_ENTRY(MTK_PMIC_PRM_HANDLER_GUID, MtkPmicPrmHandler),
  PRM_HANDLER_EXPORT_ENTRY(MTK_RTC_ACPI_PRM_HANDLER_GUID, MtkRtcPrmHandler),
  PRM_HANDLER_EXPORT_ENTRY(MTK_RTC_AML_PRM_HANDLER_GUID, MtkRtcAmlPrmHandler)
  );

EFI_STATUS EFIAPI MtkUfsPrmInitialize(
  EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable
  )
{
  STATIC CONST EFI_GUID *CONST Handlers[] = {
    &mHandlerGuid, &mPmicHandlerGuid, &mRtcHandlerGuid, &mRtcAmlHandlerGuid
  };
  EFI_PHYSICAL_ADDRESS AcpiPage = 0;
  EFI_STATUS Status;
  UINTN Index;
  (VOID)ImageHandle;
  (VOID)SystemTable;
  // Retire any previous boot's clock handoff before installing the PRM table.
  mRtcAcpiEnabled = FALSE;
  mRtcAcpiBufferAddress = 0;
  mRtcPmicEventRoute = FALSE;
  mRtcEventEpoch = 0;
  mRtcLatchedEvent = 0;
  mRtcWakeGeneration = 0;
  mRtcTadPolicy = MTK_RTC_TAD_DISABLED;
  mRtcTadOwnsAlarm = FALSE;
  mRtcRouteEpoch = 0;
  mRtcRouteLease = 0;
  mRtcLastRouteRelease = 0;
  mRtcOwnsSckEnable = FALSE;
  ZeroMem(&mBatteryTrip, sizeof(mBatteryTrip));
  MmioWrite32(MTK_RTC_ACPI_HANDOFF_ADDRESS, 0);
  MmioWrite64(MTK_RTC_ACPI_HANDOFF_ADDRESS + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, PmicRoute), 0);
  MmioWrite32(MTK_RTC_ACPI_HANDOFF_ADDRESS + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, TimerAbi), 0);
  MmioWrite32(MTK_RTC_ACPI_HANDOFF_ADDRESS + OFFSET_OF(MTK_RTC_ACPI_HANDOFF, Reserved), 0);
  WriteBackDataCacheRange((VOID *)MTK_RTC_ACPI_HANDOFF_ADDRESS, sizeof(MTK_RTC_ACPI_HANDOFF));
  MtkUfsPowerCoreInitialize(&mPowerCore);
  MtkPmicBrokerInitialize(&mPmicBroker);
  mPowerLock = 0;
  ZeroMem(&mRuntimeRanges, sizeof(mRuntimeRanges));
  mRuntimeRanges.Count = RUNTIME_BANK_COUNT;
  for (Index = 0; Index < RUNTIME_BANK_COUNT; Index++) {
    mRuntimeRanges.Range[Index].PhysicalBaseAddress = mPhysicalBases[Index];
    mRuntimeRanges.Range[Index].Length = mMappedLengths[Index];
  }
  ZeroMem(mContextBuffers, sizeof(mContextBuffers));
  for (Index = 0; Index < ARRAY_SIZE(Handlers); Index++) {
    mContextBuffers[Index].Signature = PRM_CONTEXT_BUFFER_SIGNATURE;
    mContextBuffers[Index].Version = PRM_CONTEXT_BUFFER_INTERFACE_VERSION;
    CopyGuid(&mContextBuffers[Index].HandlerGuid, Handlers[Index]);
  }
  ZeroMem(&mRtcParamDescriptor, sizeof(mRtcParamDescriptor));
  if (!EFI_ERROR(gBS->AllocatePages(AllocateAnyPages, EfiRuntimeServicesData, 1, &AcpiPage))) {
    MTK_RTC_ACPI_BUFFER *Buffer = (MTK_RTC_ACPI_BUFFER *)(UINTN)AcpiPage;
    ZeroMem(Buffer, EFI_PAGE_SIZE);
    Buffer->Signature = MTK_RTC_ACPI_BUFFER_SIGNATURE;
    Buffer->Length = sizeof(*Buffer);
    WriteBackInvalidateDataCacheRange(Buffer, EFI_PAGE_SIZE);
    mRtcAcpiBufferAddress = AcpiPage;
    CopyGuid(&mRtcParamDescriptor.HandlerGuid, &mRtcAmlHandlerGuid);
    mRtcParamDescriptor.AcpiParameterBufferAddress = AcpiPage;
  }

  ZeroMem(&mConfiguration, sizeof(mConfiguration));
  CopyGuid(&mConfiguration.ModuleContextBuffers.ModuleGuid, &mModuleGuid);
  mConfiguration.ModuleContextBuffers.BufferCount = ARRAY_SIZE(mContextBuffers);
  mConfiguration.ModuleContextBuffers.Buffer = mContextBuffers;
  if (mRtcAcpiBufferAddress) {
    mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptorCount = 1;
    mConfiguration.ModuleContextBuffers.AcpiParameterBufferDescriptors = &mRtcParamDescriptor;
  }
  mConfiguration.ModuleContextBuffers.RuntimeMmioRanges =
    (PRM_RUNTIME_MMIO_RANGES *)&mRuntimeRanges;
  Status=gBS->InstallProtocolInterface(
    &mConfigHandle, &gPrmConfigProtocolGuid, EFI_NATIVE_INTERFACE, &mConfiguration);
  if (!EFI_ERROR(Status)) {
    // RTC is optional. Keep the installed PRM image resident if publishing
    // its time provider fails.
    (VOID)gBS->InstallProtocolInterface(
      &mConfigHandle, &gMtkPmicRtcRuntimeProtocolGuid, EFI_NATIVE_INTERFACE, &mRtcAccess);
  } else if (mRtcAcpiBufferAddress) {
    (VOID)gBS->FreePages(mRtcAcpiBufferAddress, 1);
    mRtcAcpiBufferAddress = 0;
  }
  return Status;
}
