/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <PrmModule.h>
#include <Protocol/PrmConfig.h>
#include <Protocol/MtkPmicRtcRuntime.h>
#include <Protocol/MtkPmicWrapper.h>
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

typedef struct {
  UINT64 SinceNs;
  UINT16 Value;
  BOOLEAN Started;
  BOOLEAN Issued;
  BOOLEAN Answered;
} RTC_WACS_TRANSFER;

typedef union {
  MTK_RTC_ACPI_BUFFER Clock;
  MTK_RTC_EVENT_REQUEST Event;
  MTK_RTC_TAD_REQUEST Timer;
  MTK_PMIC_BATTERY_TRIP_REQUEST Trip;
} RTC_REQUEST;

/* What a request leaves behind besides the hardware. */
typedef struct {
  UINT32 EventEpoch;
  UINT32 LatchedEvent;
  UINT32 WakeGeneration;
  UINT32 TadPolicy;
  UINT32 RouteEpoch;
  UINT32 RouteLease;
  UINT32 LastRouteRelease;
  BOOLEAN TadOwnsAlarm;
  BOOLEAN WriteFault;
  MTK_PMIC_BATTERY_TRIP_CORE BatteryTrip;
} RTC_STATE;
STATIC RTC_STATE mRtc;

/* A stepped request (MTK_RTC_STEP_FIRST) continues in later calls. Each call
 * runs it from its first line on the State it found and answers the accesses
 * that are finished from Done. It adds new ones until its time is up, then
 * lets the rest fail with EFI_NOT_READY. So mRtc always holds what a failure
 * at this point leaves, and dropping the request needs no cleanup. */
#define RTC_STEP_NS        50000ULL
#define RTC_STEP_LEAST_NS  10000ULL     // for new accesses, however long the replay took
#define RTC_STEP_LEASE_NS  1000000000ULL
#define RTC_STEP_ACCESSES  352U   // SetTadTimer with a restage and a retry: 318
#define RTC_STEP_FAILED    BIT16  // the access timed out
typedef struct {
  UINT32 Ticket;                  // 0: no request
  UINT32 Epoch;
  UINT32 Count;
  UINT32 Polls;
  UINT64 PollNs;                  // start of the running poll
  UINT64 DoneNs;                  // end of the last access
  UINT64 CalledNs;
  RTC_WACS_TRANSFER Transfer;     // the running access
  RTC_REQUEST Request;
  RTC_STATE State;
  UINT32 Done[RTC_STEP_ACCESSES];
} RTC_STEP_JOB;
STATIC RTC_STEP_JOB mRtcJob;

typedef struct {
  UINTN Base;
  BOOLEAN Stepped;
  BOOLEAN Stopped;
  UINT32 Index;
  UINT64 EndNs;                   // 0 before the first new access
} RTC_CALL;

STATIC UINT64 RuntimeNowNs(VOID)
{
  return GetTimeInNanoSecond(GetPerformanceCounter());
}

STATIC UINT32 RtcWacsState(UINTN Base)
{
  return (MmioRead32(Base + WACS2_STA) >> 1) & 7U;
}

STATIC VOID RtcWacsWrite32(UINTN Base, UINTN Offset, UINT32 Value)
{
  MmioWrite32(Base + Offset, Value);
  MemoryFence();
}

STATIC VOID RtcWacsAnswer(UINTN Base, RTC_WACS_TRANSFER *Transfer)
{
  if (Transfer->Issued && !Transfer->Answered) {
    Transfer->Value = (UINT16)MmioRead32(Base + WACS2_RDATA);
    Transfer->Answered = TRUE;
  }
  RtcWacsWrite32(Base, WACS2_VLDCLR, 1);
}

/* Between the steps of a request another client may need the channel. The
 * answer to a read that is still out is kept for the next step. */
STATIC BOOLEAN RtcWacsRetire(UINTN Base)
{
  UINT32 State;

  if (!mRtcWacsPending) {
    return TRUE;
  }
  State = RtcWacsState(Base);
  if (State == WACS2_FSM_WFVLDCLR) {
    RtcWacsAnswer(Base, &mRtcJob.Transfer);
    State = RtcWacsState(Base);
  }
  mRtcWacsPending = State != WACS2_FSM_IDLE;
  return !mRtcWacsPending;
}

/* One access, with stock's 50 ms for the idle channel and for the answer.
 * EFI_NOT_READY: EndNs came first, call again with the same Transfer. */
STATIC EFI_STATUS RtcWacsTransfer(
  UINTN Base, RTC_WACS_TRANSFER *Transfer, UINT64 EndNs, UINT32 Command, UINT16 *Value
  )
{
  UINT64 Now;

  for (;;) {
    Now = RuntimeNowNs();
    if (!Transfer->Started) {
      Transfer->Started = TRUE;
      Transfer->SinceNs = Now;
    }
    if (Transfer->Issued) {
      if (!Transfer->Answered && RtcWacsState(Base) == WACS2_FSM_WFVLDCLR) RtcWacsAnswer(Base, Transfer);
      if (Transfer->Answered) {
        *Value = Transfer->Value;
        return EFI_SUCCESS;
      }
    } else if (Now < EndNs && RtcWacsRetire(Base) && RtcWacsState(Base) == WACS2_FSM_IDLE) {
      mRtcWacsPending = TRUE;
      if (Command & WACS2_WRITE) RtcWacsWrite32(Base, WACS2_WDATA, *Value);
      RtcWacsWrite32(Base, WACS2_CMD, Command);
      if (Command & WACS2_WRITE) return EFI_SUCCESS;
      Transfer->Issued = TRUE;
      Transfer->SinceNs = Now;
      continue;
    }
    if (Now >= EndNs) return EFI_NOT_READY;
    if (Now - Transfer->SinceNs >= WACS2_TIMEOUT_NS) {
      // pwrap_leave_fsm_vldclr recovers the channel for the next request.
      if (!Transfer->Issued && RtcWacsState(Base) == WACS2_FSM_WFVLDCLR) RtcWacsWrite32(Base, WACS2_VLDCLR, 1);
      return EFI_TIMEOUT;
    }
    MicroSecondDelay(1);
  }
}

/* TRUE: the access is answered without hardware, because an earlier call
 * finished it or this call stopped before it. */
STATIC BOOLEAN StepAnswered(RTC_CALL *Call, UINT16 *Value, EFI_STATUS *Status)
{
  UINT32 Done;

  if (Call->Stopped) {
    *Status = EFI_NOT_READY;
  } else if (Call->Index < mRtcJob.Count) {
    Done = mRtcJob.Done[Call->Index++];
    *Value = (UINT16)Done;
    *Status = (Done & RTC_STEP_FAILED) ? EFI_TIMEOUT : EFI_SUCCESS;
  } else if (Call->Index == RTC_STEP_ACCESSES) {
    *Status = EFI_OUT_OF_RESOURCES;
  } else {
    if (Call->EndNs == 0) Call->EndNs = MAX(mRtcJob.CalledNs + RTC_STEP_NS, RuntimeNowNs() + RTC_STEP_LEAST_NS);
    return FALSE;
  }
  return TRUE;
}

STATIC EFI_STATUS StepDone(RTC_CALL *Call, UINT16 Value, EFI_STATUS Status)
{
  if (Status == EFI_NOT_READY) {
    Call->Stopped = TRUE;
    return Status;
  }
  mRtcJob.Done[mRtcJob.Count++] = EFI_ERROR(Status) ? RTC_STEP_FAILED : Value;
  Call->Index = mRtcJob.Count;
  mRtcJob.Polls = 0;
  mRtcJob.DoneNs = RuntimeNowNs();
  ZeroMem(&mRtcJob.Transfer, sizeof(mRtcJob.Transfer));
  return Status;
}

STATIC EFI_STATUS RtcAccessRegister(RTC_CALL *Call, UINT32 Command, UINT16 *Value)
{
  RTC_WACS_TRANSFER Direct = {0};
  EFI_STATUS Status;

  if (!Call->Stepped) return RtcWacsTransfer(Call->Base, &Direct, MAX_UINT64, Command, Value);
  if (StepAnswered(Call, Value, &Status)) return Status;
  Status = RtcWacsTransfer(Call->Base, &mRtcJob.Transfer, Call->EndNs, Command, Value);
  return StepDone(Call, *Value, Status);
}

/* MtkRtcPoll and MtkRtcDelay of a stepped request. Each is one entry of Done. */
STATIC EFI_STATUS StepPoll(
  VOID *Context, UINT16 Address, UINT16 Mask, UINT16 Wanted, UINT32 Polls, UINT32 IntervalUs
  )
{
  RTC_CALL *Call = Context;
  EFI_STATUS Status;
  UINT16 Value = 0;

  if (StepAnswered(Call, &Value, &Status)) return Status;
  for (;;) {
    if (mRtcJob.Polls == 0 && !mRtcJob.Transfer.Issued) mRtcJob.PollNs = RuntimeNowNs();
    Status = RtcWacsTransfer(Call->Base, &mRtcJob.Transfer, Call->EndNs, Address, &Value);
    if (EFI_ERROR(Status) || (Value & Mask) == Wanted) break;
    ZeroMem(&mRtcJob.Transfer, sizeof(mRtcJob.Transfer));
    if (++mRtcJob.Polls == Polls ||
        (IntervalUs != 0 && RuntimeNowNs() - mRtcJob.PollNs >= (UINT64)(Polls - 1U) * IntervalUs * 1000U)) {
      Status = EFI_TIMEOUT;
      break;
    }
    if (IntervalUs != 0) MicroSecondDelay(IntervalUs);
  }
  return StepDone(Call, 0, Status);
}

STATIC EFI_STATUS StepDelay(VOID *Context, UINT32 Us)
{
  RTC_CALL *Call = Context;
  UINT64 Now = RuntimeNowNs(), Ready = mRtcJob.DoneNs + (UINT64)Us * 1000U;
  EFI_STATUS Status;
  UINT16 Value;

  if (StepAnswered(Call, &Value, &Status)) return Status;
  if (Ready > Call->EndNs) return StepDone(Call, 0, EFI_NOT_READY);
  if (Now < Ready) MicroSecondDelay((UINTN)((Ready - Now) / 1000U) + 1U);
  return StepDone(Call, 0, EFI_SUCCESS);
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
  UINT16 Answer = 0;
  EFI_STATUS Status = RtcAccessRegister(Context, Address, &Answer);

  if (!EFI_ERROR(Status)) *Value = Answer;
  return Status;
}

STATIC EFI_STATUS WriteEventRegister(VOID *Context, UINT16 Address, UINT16 Value)
{
  return RtcAccessRegister(Context, WACS2_WRITE | Address, &Value);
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
      !(Address==MTK_RTC_BBPU && Value==MTK_RTC_BBPU_ALARM_CLEAR) &&
      !(Address==MTK_RTC_TRIGGER && Value==1U)) return EFI_INVALID_PARAMETER;
  return WriteEventRegister(Context,Address,Value);
}

STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicRead32(void *Context, uint32_t Offset, uint32_t *Value);
STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicWrite32(void *Context, uint32_t Offset, uint32_t Value);
STATIC uint64_t RuntimeNowUs(void *Context);
STATIC void RuntimeUnlock(void *Context);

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

STATIC BOOLEAN RtcChannelReady(UINTN Base)
{
  UINT32 Initial;

  if (mPowerCore.WacsStage || BrokerHoldsWacs(Base)) return FALSE;
  Initial=MmioRead32(Base);
  return Initial!=MAX_UINT32 && (Initial&1U);
}

/* With mPowerLock held: a stepped request whose caller went away gives way. */
STATIC BOOLEAN RtcStepActive(VOID)
{
  if (mRtcJob.Ticket!=0 && RuntimeNowNs()-mRtcJob.CalledNs>=RTC_STEP_LEASE_NS) mRtcJob.Ticket=0;
  return mRtcJob.Ticket!=0;
}

STATIC BOOLEAN RtcNeedsChannel(UINT32 Command)
{
  return Command!=MtkRtcTadSetPolicy && Command!=MtkRtcTadMarkWake;
}

/* For a request that ends within the call. Only reading the clock may come
 * between the steps of another request. */
STATIC EFI_STATUS RtcAcquireRuntime(UINTN Base,UINT32 Command)
{
  if (!PointerSpanValid(Base,0x1000U) || (Base&0xFFFU)) return EFI_INVALID_PARAMETER;
  if (InterlockedCompareExchange32(&mPowerLock,0U,1U)!=0U) return EFI_NOT_READY;
  if ((Command==MtkRtcAcpiGetTime || !RtcStepActive()) &&
      (!RtcNeedsChannel(Command) || RtcChannelReady(Base))) return EFI_SUCCESS;
  RuntimeUnlock(NULL);
  return EFI_NOT_READY;
}

/* Boot services hand over a boot RTC write that failed, at ExitBootServices.
 * MtkRtcRestage repairs it, or one that failed here, before the next
 * operation that commits. */
STATIC VOID EFIAPI RtcMarkWriteFault(VOID)
{
  mRtc.WriteFault=TRUE;
}

/* Stock reads the clock under rtc->lock, so never during a commit. A stepped
 * request can be inside one when a read within one call comes in. */
STATIC EFI_STATUS ReadRuntimeCalendar(CONST MTK_RTC_IO *Io, EFI_TIME *Time)
{
  EFI_STATUS Status=(mRtcJob.Ticket && Io->Poll==NULL)?MtkRtcWriteReady(Io):EFI_SUCCESS;
  return EFI_ERROR(Status)?Status:MtkRtcReadCalendar(Io,Time);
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

  Status=MtkRtcRestage(Io,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  if (!mRtc.TadOwnsAlarm) return MtkRtcWriteCalendar(Io,Values,&mRtc.WriteFault);
  Status=MtkRtcReadWakeState(Io,&Enabled,&Pending);
  if (EFI_ERROR(Status)) return Status;
  if (!Enabled || Pending) {
    mRtc.TadOwnsAlarm=FALSE;
    return MtkRtcWriteCalendar(Io,Values,&mRtc.WriteFault);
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

  Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  mRtc.TadOwnsAlarm=FALSE;
  Status=MtkRtcWriteCalendar(Io,Values,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) {
    // A failed write that staged shadow registers cannot be followed by
    // another commit. Otherwise restore the original deadline if still valid.
    if (!mRtc.WriteFault) {
      RestoreStatus=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&OldDeadline,&mRtc.WriteFault);
      mRtc.TadOwnsAlarm=!EFI_ERROR(RestoreStatus);
    }
    return Status;
  }

  Status=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&NewDeadline,&mRtc.WriteFault);
  mRtc.TadOwnsAlarm=!EFI_ERROR(Status);
  return Status;
}

STATIC EFI_STATUS EFIAPI RuntimeRtcAccess(UINTN Base,BOOLEAN SetTime,EFI_TIME *Time)
{
  RTC_CALL Call={Base};
  CONST MTK_RTC_IO Io={&Call,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
  EFI_STATUS Status;
  UINT16 Values[MTK_RTC_FIELDS];

  if (!Time) return EFI_INVALID_PARAMETER;
  if (SetTime) {
    Status=MtkRtcEncodeCalendar(Time,Values);
    if (EFI_ERROR(Status)) return Status;
  }
  Status=RtcAcquireRuntime(Base,SetTime?MtkRtcAcpiSetTime:MtkRtcAcpiGetTime);
  if (EFI_ERROR(Status)) return Status;
  Status=SetTime?WriteRuntimeCalendar(&Io,Time,Values):ReadRuntimeCalendar(&Io,Time);
  RuntimeUnlock(NULL);
  return Status;
}

STATIC EFI_STATUS EFIAPI RuntimeRtcWakeAccess(UINTN Base,BOOLEAN SetAlarm,MTK_RTC_WAKE_ALARM *Alarm)
{
  RTC_CALL Call={Base};
  CONST MTK_RTC_IO Io={&Call,RtcReadRegister,RtcWriteRegister,MTK_RTC_STOCK_POLL_US};
  EFI_STATUS Status;

  if (!Alarm) return EFI_INVALID_PARAMETER;
  Status=RtcAcquireRuntime(Base,MtkRtcTadSetTimer);
  if (EFI_ERROR(Status)) return Status;
  if (SetAlarm) {
    Status=MtkRtcRestage(&Io,&mRtc.WriteFault);
    if (!EFI_ERROR(Status)) {
      Status=MtkRtcSetWakeAlarm(&Io,Alarm->Enabled,&Alarm->Time,&mRtc.WriteFault);
    }
    if (!EFI_ERROR(Status)) {
      mRtc.LatchedEvent=0;
      mRtc.WakeGeneration=0;
      mRtc.TadOwnsAlarm=FALSE;
    }
  } else {
    Status=MtkRtcReadWakeAlarm(&Io,Alarm);
    if (!EFI_ERROR(Status) && mRtc.LatchedEvent) Alarm->Pending=TRUE;
  }
  RuntimeUnlock(NULL);
  return Status;
}

/* Interrupt enable registers of the eight PMIC groups (mt6366/core.h). */
STATIC CONST UINT16 mPmicInterruptEnables[]={
  0x1318U, 0x1A50U, 0x1A56U, 0x0910U, 0x052EU, 0x0C32U, 0x0C38U, 0x0F92U, 0x2228U, 0x0188U
};

STATIC VOID EFIAPI PublishRtcAcpi(BOOLEAN PmicEventRoute)
{
  UINTN Base = MTK_RTC_ACPI_HANDOFF_ADDRESS;
  MTK_PMIC_WRAPPER_PROTOCOL *Pmic;
  // The RTC library calls this after checking the stock FDT and the runtime
  // PWRAP mapping at BeforeExitBootServices.
  if (!mRtcAcpiBufferAddress) return;
  /* Windows gets the PMIC interrupt line here. Stock clears every enable that
   * LK or another OS left on before its users set theirs (mt6358-irq.c
   * mt6358_irq_init). In Windows those are the key lease, the RTC route and
   * the battery trip. */
  if (PmicEventRoute && !EFI_ERROR(gBS->LocateProtocol(&gMediaTekPmicWrapperProtocolGuid, NULL, (VOID **)&Pmic))) {
    for (UINTN Index = 0; Index < ARRAY_SIZE(mPmicInterruptEnables); Index++) {
      (VOID)Pmic->Write(mPmicInterruptEnables[Index], 0);
    }
  }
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

/* The SCK source is pending. As stock's interrupt thread, take an alarm,
 * switch its comparator off and clear its BBPU latch, but never refuse because
 * of another RTC enable. As mt6358_irq_sp_handler, acknowledge the source even
 * if no alarm is behind it. */
STATIC EFI_STATUS ServiceRtcSource(CONST MTK_RTC_IO *Io, UINT32 *EventFlags)
{
  UINT16 Enable, Cause, Flags, PowerOn;
  EFI_STATUS Status;

  if (!mRtc.LatchedEvent && mRtc.EventEpoch==MTK_RTC_ROUTE_TOKEN-1U) return EFI_OUT_OF_RESOURCES;
  Status=MtkRtcRestage(Io,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcWriteReady(Io);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_IRQ_ENABLE,&Enable);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_FLAGS,&Flags);
  if (EFI_ERROR(Status)) return Status;
  Status=Io->Read(Io->Context,MTK_RTC_POWERON_YEAR_MONTH,&PowerOn);
  if (EFI_ERROR(Status)) return Status;
  // RTC_IRQ_STATUS clears on read.
  Status=Io->Read(Io->Context,MTK_RTC_IRQ_STATUS,&Cause);
  if (EFI_ERROR(Status)) return Status;
  if (!(Cause&MTK_RTC_ALARM_STATUS) && !mRtc.LatchedEvent) {
    Status=Io->Write(Io->Context,MTK_RTC_SCK_IRQ_STATUS,MTK_RTC_SCK_ALARM);
    if (EFI_ERROR(Status)) return Status;
    // An alarm between the two is gone from the parent status, not from here.
    Status=Io->Read(Io->Context,MTK_RTC_IRQ_STATUS,&Cause);
    if (EFI_ERROR(Status) || !(Cause&MTK_RTC_ALARM_STATUS)) return Status;
  }

  // The status is lost now. Keep the alarm before anything can fail, and
  // finish one that an earlier service left half done.
  if (!mRtc.LatchedEvent) mRtc.LatchedEvent=++mRtc.EventEpoch;
  mRtc.TadOwnsAlarm=FALSE;
  mRtc.TadPolicy=MTK_RTC_TAD_DISABLED;
  Status=MtkRtcDisableComparator(Io,Enable,Flags,PowerOn,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  Status=MtkRtcClearAlarmLatch(Io,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  *EventFlags=MTK_RTC_EVENT_SERVICED;
  return MtkRtcAckSck(Io);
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
      (!mRtc.RouteLease || Events->Generation!=mRtc.RouteLease)) return EFI_NOT_FOUND;
  if (Command==MtkRtcAcpiClearEvent &&
      (!mRtc.LatchedEvent || Events->Generation!=mRtc.LatchedEvent)) return EFI_NOT_FOUND;

  Status=ReadPmicEvents(Io,Events);
  if (EFI_ERROR(Status)) return Status;
  if (Command==MtkRtcAcpiServiceRtcEvent && (Events->RtcStatus&MTK_RTC_SCK_ALARM)) {
    Status=ServiceRtcSource(Io,&Events->Flags);
    if (EFI_ERROR(Status)) return Status;
    Status=ReadPmicEvents(Io,Events);
    if (EFI_ERROR(Status)) return Status;
  }

  Pending=(Events->RtcStatus&MTK_RTC_SCK_ALARM)!=0;
  if (Command==MtkRtcAcpiClearEvent) {
    if (Pending) return EFI_NOT_READY;
    mRtc.LatchedEvent=0;
    mRtc.WakeGeneration=0;
  }
  if (Pending || mRtc.LatchedEvent) Events->Flags|=MTK_RTC_EVENT_PENDING;
  Events->Generation=mRtc.LatchedEvent;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS SetTadTimer(CONST MTK_RTC_IO *Io, UINT32 Seconds)
{
  BOOLEAN Enable=Seconds!=MTK_RTC_TAD_DISABLED;
  EFI_STATUS Status;

  if (Enable && !mRtc.RouteLease) return EFI_NOT_READY;
  Status=MtkRtcRestage(Io,&mRtc.WriteFault);
  if (EFI_ERROR(Status)) return Status;
  if (!Enable) {
    Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRtc.WriteFault);
  } else {
    EFI_TIME Current={0}, Deadline;
    // Zero means expire as soon as the whole-second comparator permits. A
    // deadline that passed before it was armed gets one more second.
    Seconds=Seconds?Seconds:1U;
    for (UINT32 Attempt=0; Attempt<2; ++Attempt) {
      Status=MtkRtcReadCalendar(Io,&Current);
      if (EFI_ERROR(Status)) return Status;
      Status=MtkRtcAddSeconds(&Current,Seconds+Attempt,&Deadline);
      if (EFI_ERROR(Status)) return Status;
      Status=MtkRtcProgramWakeAlarm(Io,TRUE,FALSE,&Deadline,&mRtc.WriteFault);
      if (Status!=EFI_INVALID_PARAMETER) break;
    }
  }
  if (!EFI_ERROR(Status)) {
    mRtc.TadOwnsAlarm=Enable;
    mRtc.LatchedEvent=0;
    mRtc.WakeGeneration=0;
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
    mRtc.TadPolicy=*Value;
    return EFI_SUCCESS;
  }
  if (Command==MtkRtcTadMarkWake) {
    if (!mRtc.LatchedEvent || *Value!=mRtc.LatchedEvent) return EFI_NOT_FOUND;
    mRtc.WakeGeneration=*Value;
    return EFI_SUCCESS;
  }

  Status=MtkRtcReadWakeState(Io,&Enabled,&Pending);
  if (EFI_ERROR(Status)) return Status;
  if (Pending) mRtc.TadPolicy=MTK_RTC_TAD_DISABLED;
  switch (Command) {
  case MtkRtcTadGetTimer:
    return ReadTadTimer(Io,Enabled && !Pending && !mRtc.LatchedEvent,Value);
  case MtkRtcTadGetPolicy:
    *Value=mRtc.TadPolicy;
    return EFI_SUCCESS;
  case MtkRtcTadGetWakeStatus:
    *Value=(Pending || mRtc.LatchedEvent)?MTK_RTC_TAD_EXPIRED:0;
    if (mRtc.LatchedEvent && mRtc.LatchedEvent==mRtc.WakeGeneration) *Value|=MTK_RTC_TAD_WOKE;
    return EFI_SUCCESS;
  case MtkRtcTadClearWakeStatus:
    if (Pending) {
      // Disarm the expired comparator and acknowledge only its RTC source.
      Status=MtkRtcRestage(Io,&mRtc.WriteFault);
      if (EFI_ERROR(Status)) return Status;
      Status=MtkRtcProgramWakeAlarm(Io,FALSE,FALSE,NULL,&mRtc.WriteFault);
      if (EFI_ERROR(Status)) return Status;
      mRtc.TadOwnsAlarm=FALSE;
    }
    mRtc.LatchedEvent=0;
    mRtc.WakeGeneration=0;
    return EFI_SUCCESS;
  default:
    return EFI_INVALID_PARAMETER;
  }
}

/* The SCK enable of the RTC. It is not one of the RTC's own registers, so it
 * needs no write trigger. */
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

/* GPIO188 has one Windows owner, which gets the same token until it releases
 * it, including when an uncertain enable write reached the PMIC. The SCK bit is
 * ours alone: stock's mt6358-irq.c sets and clears it with the interrupt,
 * whatever RTC_IRQ_EN holds. */
STATIC EFI_STATUS LeaseRtcEventRoute(
  CONST MTK_RTC_IO *Io,
  UINT32 Command,
  MTK_RTC_PMIC_EVENTS *Events
  )
{
  EFI_STATUS Status;

  if (Command==MtkRtcAcpiAcquireEventRoute) {
    if (!mRtc.RouteLease) {
      if (mRtc.RouteEpoch==MTK_RTC_ROUTE_TOKEN-1U) return EFI_OUT_OF_RESOURCES;
      mRtc.RouteLease=MTK_RTC_ROUTE_TOKEN|++mRtc.RouteEpoch;
    }
    Status=SetRtcSckEnable(Io,TRUE);
    if (!EFI_ERROR(Status)) Events->Generation=mRtc.RouteLease;
    return Status;
  }

  if (!Events->Generation || Events->Generation!=mRtc.RouteLease) {
    return (!mRtc.RouteLease && Events->Generation &&
            Events->Generation==mRtc.LastRouteRelease)?EFI_SUCCESS:EFI_NOT_FOUND;
  }

  Status=SetRtcSckEnable(Io,FALSE);
  if (EFI_ERROR(Status)) return Status;
  mRtc.LastRouteRelease=mRtc.RouteLease;
  mRtc.RouteLease=0;
  return EFI_SUCCESS;
}

/* ACPI time to the UTC calendar. */
STATIC EFI_STATUS DecodeAcpiTime(CONST MTK_RTC_ACPI_TIME *Acpi, EFI_TIME *Time, UINT16 Values[MTK_RTC_FIELDS])
{
  EFI_STATUS Status;

  if (Acpi->Milliseconds > 1000 || Acpi->Reserved[0] || Acpi->Reserved[1] || Acpi->Reserved[2]) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem(Time, sizeof(*Time));
  Time->Year = Acpi->Year;
  Time->Month = Acpi->Month;
  Time->Day = Acpi->Day;
  Time->Hour = Acpi->Hour;
  Time->Minute = Acpi->Minute;
  Time->Second = Acpi->Second;
  Time->TimeZone = Acpi->TimeZone;
  Time->Daylight = Acpi->Daylight;
  Status = MtkRtcEncodeCalendar(Time, Values);
  if (EFI_ERROR(Status)) return Status;
  if (Time->TimeZone != EFI_UNSPECIFIED_TIMEZONE) MtkRtcShiftMinutes(Time, Time->TimeZone);
  Time->TimeZone = 0;
  Time->Daylight = 0;
  return MtkRtcEncodeCalendar(Time, Values);
}

/* Everything that needs neither the lock nor the PMIC. */
STATIC EFI_STATUS CheckRtcRequest(CONST RTC_REQUEST *Request)
{
  CONST MTK_RTC_PMIC_EVENTS *Events = &Request->Event.Events;
  CONST MTK_RTC_TAD_PAYLOAD *Timer = &Request->Timer.Data;
  UINT16 Values[MTK_RTC_FIELDS];
  EFI_TIME Time;

  switch (Request->Clock.Command) {
  case MtkRtcAcpiGetTime:
    return EFI_SUCCESS;

  case MtkRtcAcpiSetTime:
    return DecodeAcpiTime(&Request->Clock.Time, &Time, Values);

  case MtkRtcAcpiReadPmicEvents:
  case MtkRtcAcpiServiceRtcEvent:
  case MtkRtcAcpiClearEvent:
  case MtkRtcAcpiAcquireEventRoute:
  case MtkRtcAcpiReleaseEventRoute:
    if (!mRtcPmicEventRoute) return EFI_UNSUPPORTED;
    return (Events->Summary || Events->RtcStatus || Events->KeyStatus || Events->Flags ||
            (Events->Generation && (Request->Clock.Command == MtkRtcAcpiReadPmicEvents ||
                                    Request->Clock.Command == MtkRtcAcpiAcquireEventRoute))) ?
           EFI_INVALID_PARAMETER : EFI_SUCCESS;

  case MtkRtcTadSetTimer:
  case MtkRtcTadGetTimer:
  case MtkRtcTadSetPolicy:
  case MtkRtcTadGetPolicy:
  case MtkRtcTadGetWakeStatus:
  case MtkRtcTadClearWakeStatus:
  case MtkRtcTadMarkWake:
  case MtkRtcTadGetAbi:
    if (!mRtcPmicEventRoute) return EFI_UNSUPPORTED;
    return (Timer->Reserved[0] || Timer->Reserved[1] || Timer->Reserved[2] ||
            (Timer->Value && Request->Clock.Command != MtkRtcTadSetTimer &&
             Request->Clock.Command != MtkRtcTadSetPolicy && Request->Clock.Command != MtkRtcTadMarkWake)) ?
           EFI_INVALID_PARAMETER : EFI_SUCCESS;

  case MtkPmicBatteryTripProgram:
  case MtkPmicBatteryTripRelease:
  case MtkPmicBatteryTripRead:
  case MtkPmicBatteryTripService:
  case MtkPmicBatteryTripAcknowledge:
    return mRtcPmicEventRoute ? EFI_SUCCESS : EFI_UNSUPPORTED;

  default:
    return EFI_INVALID_PARAMETER;
  }
}

STATIC BOOLEAN TripUsesGauge(UINT32 Command)
{
  return Command == MtkPmicBatteryTripProgram || Command == MtkPmicBatteryTripRelease;
}

/* One checked request, with mPowerLock held. A stepped one runs again from
 * here in every call, so only mRtc, the request and the accesses may decide
 * what it does. */
STATIC EFI_STATUS RunRtcRequest(RTC_CALL *Call, RTC_REQUEST *Request)
{
  MTK_RTC_IO Io = {Call, RtcReadRegister, RtcWriteRegister, MTK_RTC_STOCK_POLL_US};
  UINT32 Command = Request->Clock.Command;
  EFI_TIME Time = {0};
  UINT16 Values[MTK_RTC_FIELDS];
  EFI_STATUS Status;

  if (Call->Stepped) {
    Io.Poll = StepPoll;
    Io.Delay = StepDelay;
  }

  switch (Command) {
  case MtkRtcAcpiGetTime:
    Status = ReadRuntimeCalendar(&Io, &Time);
    if (!EFI_ERROR(Status)) {
      // The platform calendar is UTC. Seconds are the supported resolution.
      MTK_RTC_ACPI_TIME Result = {
        .Year = Time.Year, .Month = Time.Month, .Day = Time.Day,
        .Hour = Time.Hour, .Minute = Time.Minute, .Second = Time.Second,
        .Valid = 1, .Milliseconds = 1, .TimeZone = 0
      };
      CopyMem(&Request->Clock.Time, &Result, sizeof(Result));
    }
    return Status;

  case MtkRtcAcpiSetTime:
    Status = DecodeAcpiTime(&Request->Clock.Time, &Time, Values);
    return EFI_ERROR(Status) ? Status : WriteRuntimeCalendar(&Io, &Time, Values);

  case MtkRtcAcpiReadPmicEvents:
  case MtkRtcAcpiServiceRtcEvent:
  case MtkRtcAcpiClearEvent:
    return ProcessPmicEvents(&Io, Command, &Request->Event.Events);

  case MtkRtcAcpiAcquireEventRoute:
  case MtkRtcAcpiReleaseEventRoute:
    return LeaseRtcEventRoute(&Io, Command, &Request->Event.Events);

  case MtkPmicBatteryTripProgram:
  case MtkPmicBatteryTripRelease:
  case MtkPmicBatteryTripRead:
  case MtkPmicBatteryTripService:
  case MtkPmicBatteryTripAcknowledge:
    if (mPmicBroker.GaugeLeaseToken && TripUsesGauge(Command)) return EFI_NOT_READY;
    /* Only the battery trip core supplies PMIC addresses for these commands. */
    Io.Read = ReadEventRegister;
    Io.Write = WriteEventRegister;
    return MtkPmicBatteryTripControl(&mRtc.BatteryTrip, &Io, Command, &Request->Trip.Data);

  default:
    return ControlTad(&Io, Command, &Request->Timer.Data.Value);
  }
}

/* One step. The reply stays "in progress" while another request, a UFS or
 * broker job or the lock holder uses the PMIC, so callers need no second kind
 * of retry. */
STATIC EFI_STATUS StepRtcRequest(UINTN Base, RTC_REQUEST *Request)
{
  RTC_CALL Call = {Base, TRUE};
  EFI_STATUS Status = EFI_SUCCESS;

  if (InterlockedCompareExchange32(&mPowerLock, 0U, 1U) != 0U) return EFI_SUCCESS;
  if (Request->Clock.Reserved != mRtcJob.Ticket) {
    Request->Clock.Reserved = MTK_RTC_STEP_FIRST;
    if (RtcStepActive()) {
      RuntimeUnlock(NULL);
      return EFI_SUCCESS;
    }
    mRtcJob.Count = 0;
    mRtcJob.Polls = 0;
    ZeroMem(&mRtcJob.Transfer, sizeof(mRtcJob.Transfer));
    CopyMem(&mRtcJob.State, &mRtc, sizeof(mRtc));
    mRtcJob.Ticket = MTK_RTC_STEP_TICKET | ++mRtcJob.Epoch;
    Request->Clock.Reserved = mRtcJob.Ticket;
    CopyMem(&mRtcJob.Request, Request, sizeof(*Request));
  }
  mRtcJob.CalledNs = RuntimeNowNs();

  // The saved request runs, so its command decides, not the caller's buffer.
  if (!RtcNeedsChannel(mRtcJob.Request.Clock.Command) || RtcChannelReady(Base)) {
    CopyMem(&mRtc, &mRtcJob.State, sizeof(mRtc));
    CopyMem(Request, &mRtcJob.Request, sizeof(*Request));
    Status = RunRtcRequest(&Call, Request);
    if (Call.Stopped) {
      CopyMem(Request, &mRtcJob.Request, sizeof(*Request));
      Status = EFI_SUCCESS;
    } else {
      mRtcJob.Ticket = 0;
      Request->Clock.Reserved = 0;
    }
  }
  RuntimeUnlock(NULL);
  return Status;
}

STATIC EFI_STATUS HandleRtcPrmRequest(VOID *ParameterBuffer, CONST UFS_RUNTIME_IO_CONTEXT *Context)
{
  UINTN Base = Context->Base[MtkUfsPowerBankPwrap];
  RTC_CALL Call = {Base};
  RTC_REQUEST Request;
  UINT32 Step;
  EFI_STATUS Status;

  CopyMem(&Request, ParameterBuffer, sizeof(Request));
  Step = Request.Clock.Reserved;
  if (Request.Clock.Signature != MTK_RTC_ACPI_BUFFER_SIGNATURE || Request.Clock.Length != sizeof(Request) ||
      (Step != 0 && Step != MTK_RTC_STEP_FIRST && !(Step & MTK_RTC_STEP_TICKET))) return EFI_INVALID_PARAMETER;
  Status = CheckRtcRequest(&Request);
  if (EFI_ERROR(Status)) return Status;

  if (Request.Clock.Command == MtkRtcTadGetAbi) {
    // Capability detection must not contend with RTC or UFS access.
    Request.Timer.Data.Value = MTK_RTC_ACPI_TIMER_ABI;
    Request.Clock.Reserved = 0;
  } else if (Step != 0) {
    Status = StepRtcRequest(Base, &Request);
  } else {
    Status = RtcAcquireRuntime(Base, Request.Clock.Command);
    if (EFI_ERROR(Status)) return Status;
    Status = RunRtcRequest(&Call, &Request);
    RuntimeUnlock(NULL);
  }
  if (!EFI_ERROR(Status)) CopyMem(ParameterBuffer, &Request, sizeof(Request));
  return Status;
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
STATIC MTK_PMIC_BROKER_IO_STATUS RuntimePmicWrite32(
  void *Context, uint32_t Offset, uint32_t Value)
{
  UFS_RUNTIME_IO_CONTEXT *IoContext = Context;
  /* The broker allows only the command its running job is about to issue. */
  if (IoContext == NULL || !MtkPmicBrokerWacsWriteAllowed(&mPmicBroker,Offset,Value)) return MtkPmicBrokerIoFailed;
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
  } else if (!RtcWacsRetire(Context.Base[MtkUfsPowerBankPwrap]) ||
             (Request.Operation == MtkPmicBrokerAcquireGaugeLease && RtcStepActive() &&
              TripUsesGauge(mRtcJob.Request.Clock.Command))) {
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
  ZeroMem(&mRtc, sizeof(mRtc));
  mRtc.TadPolicy = MTK_RTC_TAD_DISABLED;
  ZeroMem(&mRtcJob, sizeof(mRtcJob));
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
