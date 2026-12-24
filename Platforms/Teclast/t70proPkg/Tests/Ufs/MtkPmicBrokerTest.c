/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-side tests for the production MT6789 PMIC WACS broker core. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Library/MtkPmicBroker.h>

_Static_assert(sizeof(MTK_PMIC_BROKER_REQUEST) == 64, "wire request must stay 64 bytes");
_Static_assert(offsetof(MTK_PMIC_BROKER_REQUEST, Size) == 0, "Size offset");
_Static_assert(offsetof(MTK_PMIC_BROKER_REQUEST, Generation) == 16, "Generation offset");
_Static_assert(offsetof(MTK_PMIC_BROKER_REQUEST, Result) == 24, "Result offset");
_Static_assert(offsetof(MTK_PMIC_BROKER_REQUEST, Reserved) == 40, "Reserved offset");

#define WACS_CMD       0x880U
#define WACS_WDATA     0x884U
#define WACS_RDATA     0x894U
#define WACS_VLDCLR    0x8A4U
#define WACS_STATUS    0x8A8U
#define TRACE_CAP      512U
#define MAX_STEPS      128U

static unsigned Checks;
#define CHECK(X) do { \
  Checks++; \
  if (!(X)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #X); \
    fprintf(stderr, "broker state=%u phase=%u op=%u generation=%llu address=%x value=%x result=%u; io reads=%u writes=%u cmds=%u clears=%u\n", \
            Core.State, Core.Phase, Core.Operation, \
            (unsigned long long)Core.Generation, Core.Address, Core.Value, Core.FinalResult, \
            Model.ReadCalls, Model.WriteCalls, Model.CommandEffects, Model.ClearEffects); \
    abort(); \
  } \
} while (0)

typedef struct {
  char Kind;
  uint32_t Offset;
  uint32_t Value;
  uint64_t TimeUs;
} TRACE_EVENT;

typedef struct {
  uint16_t Pmic[0x8000U];
  unsigned NoInitDone;
  TRACE_EVENT Trace[TRACE_CAP];
  unsigned TraceCount;
  unsigned ReadCalls, WriteCalls, UnexpectedReads, UnexpectedWrites;
  unsigned CommandAttempts, CommandEffects, ReadCommandEffects, WriteCommandEffects;
  unsigned WdataAttempts, WdataEffects, ClearAttempts, ClearEffects;
  unsigned StatusReads;
  uint32_t Address, WriteData, Fsm;
  uint32_t IgnoreWriteAddress;
  unsigned DelayValidPolls, ValidPollsRemaining;
  int HoldReadValid, IdleUntilValid;
  uint64_t TimeUs, TimeIncrement;
  uint32_t FailReadOffset, FailWriteOffset;
  uint32_t FailWriteValue;
  int FailWriteValueMatch;
  int FailReadOnce, FailWriteOnce, FailAfterEffect;
} MODEL;

static MODEL Model;
static MTK_PMIC_BROKER Core;
static MTK_PMIC_BROKER_IO Io;

static void
Trace(char Kind, uint32_t Offset, uint32_t Value)
{
  if (Model.TraceCount < TRACE_CAP) {
    TRACE_EVENT *Event = &Model.Trace[Model.TraceCount++];
    Event->Kind = Kind;
    Event->Offset = Offset;
    Event->Value = Value;
    Event->TimeUs = Model.TimeUs;
  }
}

static MTK_PMIC_BROKER_IO_STATUS
ModelRead32(void *Context, uint32_t Offset, uint32_t *Value)
{
  if (Context != &Model || Value == NULL) return MtkPmicBrokerIoFailed;
  Model.ReadCalls++;
  if (Model.FailReadOnce && Offset == Model.FailReadOffset) {
    Model.FailReadOnce = 0;
    Trace('e', Offset, 0);
    return MtkPmicBrokerIoFailed;
  }
  if (Offset == 0U) {
    *Value = 1U; /* PWRAP INIT_DONE2 */
  } else if (Offset == WACS_STATUS) {
    Model.StatusReads++;
    if (Model.ValidPollsRemaining != 0U) {
      Model.ValidPollsRemaining--;
      if (Model.ValidPollsRemaining == 0U && !Model.HoldReadValid) Model.Fsm = 6U;
    }
    *Value = (Model.NoInitDone ? 0U : (1U<<15)) | (Model.Fsm << 1);
  } else if (Offset == WACS_RDATA) {
    *Value = Model.Address < 0x8000U ? Model.Pmic[Model.Address] : UINT32_MAX;
  } else {
    Model.UnexpectedReads++;
    Trace('?', Offset, 0);
    return MtkPmicBrokerIoFailed;
  }
  Trace('r', Offset, *Value);
  return MtkPmicBrokerIoOk;
}

static void
ApplyWrite(uint32_t Offset, uint32_t Value)
{
  if (Offset == WACS_CMD) {
    Model.Address = Value & 0xFFFFU;
    Model.CommandEffects++;
    if ((Value & 0x20000000U) != 0U) {
      Model.WriteCommandEffects++;
      if (Model.Address==0x91CU)
        Model.Pmic[Model.Address]&=(uint16_t)~Model.WriteData;
      else if (Model.Address!=Model.IgnoreWriteAddress) {
        if (Model.Address==0x1726U)
          Model.Pmic[0x1724U]|=(uint16_t)Model.WriteData;
        else if (Model.Address==0x1728U)
          Model.Pmic[0x1724U]&=(uint16_t)~Model.WriteData;
        else Model.Pmic[Model.Address] = (uint16_t)Model.WriteData;
      }
      Model.Fsm = 0U;
    } else {
      Model.ReadCommandEffects++;
      if (Model.HoldReadValid) {
        Model.Fsm = 1U;
        Model.ValidPollsRemaining = 0U;
      } else if (Model.DelayValidPolls != 0U) {
        Model.Fsm = Model.IdleUntilValid ? 0U : 1U;
        Model.ValidPollsRemaining = Model.DelayValidPolls;
      } else {
        Model.Fsm = 6U;
      }
    }
  } else if (Offset == WACS_WDATA) {
    Model.WdataEffects++;
    Model.WriteData = Value;
  } else if (Offset == WACS_VLDCLR && Value == 1U) {
    Model.ClearEffects++;
    Model.Fsm = 0U;
  }
}

static MTK_PMIC_BROKER_IO_STATUS
ModelWrite32(void *Context, uint32_t Offset, uint32_t Value)
{
  int Fail;
  if (Context != &Model) return MtkPmicBrokerIoFailed;
  CHECK(MtkPmicBrokerWacsWriteAllowed(&Core,Offset,Value));
  if (Core.Operation==MtkPmicBrokerAckKeySnapshot && (Core.KeySnapshotAckMask&5U)!=0U) {
    /* The gate lets no key edge through that the snapshot does not hold. */
    uint32_t Captured=Core.KeySnapshotStatus;
    Core.KeySnapshotStatus&=~5U;
    CHECK(!MtkPmicBrokerWacsWriteAllowed(&Core,Offset,Value));
    Core.KeySnapshotStatus=Captured;
  }
  Model.WriteCalls++;
  Trace('w', Offset, Value);
  if (Offset == WACS_CMD) Model.CommandAttempts++;
  else if (Offset == WACS_WDATA) Model.WdataAttempts++;
  else if (Offset == WACS_VLDCLR) Model.ClearAttempts++;
  else {
    Model.UnexpectedWrites++;
    return MtkPmicBrokerIoFailed;
  }

  Fail = Model.FailWriteOnce && Offset == Model.FailWriteOffset &&
         (!Model.FailWriteValueMatch || Value == Model.FailWriteValue);
  if (!Fail || Model.FailAfterEffect) ApplyWrite(Offset, Value);
  if (Fail) {
    Model.FailWriteOnce = 0;
    return MtkPmicBrokerIoFailed;
  }
  return MtkPmicBrokerIoOk;
}

static uint64_t
ModelNowUs(void *Context)
{
  uint64_t Now;
  if (Context != &Model) return 0;
  Now = Model.TimeUs;
  Model.TimeUs += Model.TimeIncrement;
  return Now;
}

static void
ResetHarness(void)
{
  memset(&Model, 0, sizeof(Model));
  Model.TimeIncrement = 1U;
  MtkPmicBrokerInitialize(&Core);
  Io.Context = &Model;
  Io.Read32 = ModelRead32;
  Io.Write32 = ModelWrite32;
  Io.NowUs = ModelNowUs;
}

static MTK_PMIC_BROKER_RESULT
SendVersion(uint16_t Version, MTK_PMIC_BROKER_OPERATION Operation,
            uint64_t Generation, uint32_t Address, uint32_t Value,
            int OtherOwned, MTK_PMIC_BROKER_REQUEST *Response)
{
  MTK_PMIC_BROKER_REQUEST Request;
  MTK_PMIC_BROKER_RESULT Result;
  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = Version;
  Request.Operation = (uint16_t)Operation;
  Request.Generation = Generation;
  Request.Address = Address;
  Request.Value = Value;
  Result = MtkPmicBrokerHandle(&Core, &Io, OtherOwned, &Request);
  if (Response != NULL) *Response = Request;
  return Result;
}

static MTK_PMIC_BROKER_RESULT
Send(MTK_PMIC_BROKER_OPERATION Operation, uint64_t Generation,
     uint32_t Address, uint32_t Value, int OtherOwned,
     MTK_PMIC_BROKER_REQUEST *Response)
{
  return SendVersion(MTK_PMIC_BROKER_VERSION,Operation,Generation,Address,Value,
                     OtherOwned,Response);
}

static MTK_PMIC_BROKER_RESULT
SendRaw(MTK_PMIC_BROKER_REQUEST *Request, int OtherOwned)
{
  return MtkPmicBrokerHandle(&Core, &Io, OtherOwned, Request);
}

static MTK_PMIC_BROKER_RESULT
BeginRead(uint32_t Address, uint64_t *Generation)
{
  MTK_PMIC_BROKER_REQUEST Response;
  MTK_PMIC_BROKER_RESULT Result = Send(MtkPmicBrokerBeginRead, 0, Address, 0, 0, &Response);
  if (Generation != NULL) *Generation = Response.Generation;
  return Result;
}

static MTK_PMIC_BROKER_RESULT
BeginWrite(uint32_t Address, uint32_t Value, uint64_t *Generation)
{
  MTK_PMIC_BROKER_REQUEST Response;
  MTK_PMIC_BROKER_RESULT Result = Send(MtkPmicBrokerBeginWrite, 0, Address, Value, 0, &Response);
  if (Generation != NULL) *Generation = Response.Generation;
  return Result;
}

static MTK_PMIC_BROKER_RESULT
BeginSnapshot(uint64_t Generation, uint32_t Address, uint32_t Value,
              int OtherOwned, MTK_PMIC_BROKER_REQUEST *Response)
{
  return Send(MtkPmicBrokerBeginKeySnapshot, Generation, Address, Value,
              OtherOwned, Response);
}

static MTK_PMIC_BROKER_RESULT
Step(uint64_t Generation, int OtherOwned, MTK_PMIC_BROKER_REQUEST *Response)
{
  return Send(MtkPmicBrokerStep, Generation, 0, 0, OtherOwned, Response);
}

static MTK_PMIC_BROKER_RESULT
StepVersion(uint16_t Version, uint64_t Generation, int OtherOwned,
            MTK_PMIC_BROKER_REQUEST *Response)
{
  return SendVersion(Version,MtkPmicBrokerStep,Generation,0U,0U,OtherOwned,Response);
}

static MTK_PMIC_BROKER_RESULT
Ack(uint64_t Generation)
{
  return Send(MtkPmicBrokerAck, Generation, 0, 0, 0, NULL);
}

static MTK_PMIC_BROKER_RESULT
AckVersion(uint16_t Version, uint64_t Generation)
{
  return SendVersion(Version,MtkPmicBrokerAck,Generation,0U,0U,0,NULL);
}

static MTK_PMIC_BROKER_RESULT
DriveVersionToTerminal(uint16_t Version, uint64_t Generation,
                       MTK_PMIC_BROKER_REQUEST *Last)
{
  unsigned Index;
  MTK_PMIC_BROKER_RESULT Result=MtkPmicBrokerResultInProgress;
  for (Index=0;Index<MAX_STEPS;Index++) {
    if (Core.State==MtkPmicBrokerStateDone || Core.State==MtkPmicBrokerStateFault)
      return (MTK_PMIC_BROKER_RESULT)Core.FinalResult;
    Result=StepVersion(Version,Generation,0,Last);
    if (Result!=MtkPmicBrokerResultInProgress) return Result;
  }
  return MtkPmicBrokerResultTimeout;
}

static MTK_PMIC_BROKER_RESULT
DriveToTerminal(uint64_t Generation, MTK_PMIC_BROKER_REQUEST *Last)
{
  unsigned Index;
  MTK_PMIC_BROKER_RESULT Result = MtkPmicBrokerResultInProgress;
  for (Index = 0; Index < MAX_STEPS; Index++) {
    if (Core.State == MtkPmicBrokerStateDone || Core.State == MtkPmicBrokerStateFault)
      return (MTK_PMIC_BROKER_RESULT)Core.FinalResult;
    Result = Step(Generation, 0, Last);
    if (Result != MtkPmicBrokerResultInProgress) return Result;
  }
  return MtkPmicBrokerResultTimeout;
}

static unsigned
GetReadCommandAddresses(uint32_t *Addresses, unsigned Capacity)
{
  unsigned Count = 0;
  for (unsigned Index = 0; Index < Model.TraceCount; Index++) {
    TRACE_EVENT *Event = &Model.Trace[Index];
    if (Event->Kind != 'w' || Event->Offset != WACS_CMD ||
        (Event->Value & 0x20000000U) != 0U)
      continue;
    if (Count < Capacity) Addresses[Count] = Event->Value;
    Count++;
  }
  return Count;
}

static void
TestWireAndInvalidRequests(void)
{
  MTK_PMIC_BROKER_REQUEST Request;
  uint32_t Reads, Writes;
  ResetHarness();
  CHECK(sizeof(Request) == 64U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Size) == 0U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Version) == 4U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Flags) == 8U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, State) == 12U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Generation) == 16U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Result) == 24U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Address) == 28U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Value) == 32U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Reserved0) == 36U);
  CHECK(offsetof(MTK_PMIC_BROKER_REQUEST, Reserved) == 40U);

  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1B1CU; /* shared VEMC is never exposed */
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request) - 1U;
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION_CONN_RAILS + 1U;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  Request.Flags = 1U;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  Request.Reserved[2] = 1U;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  Request.State = MtkPmicBrokerStatePending;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = MtkPmicBrokerBeginRead;
  Request.Address = 0x1508U;
  Request.Result = MtkPmicBrokerResultInProgress;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  memset(&Request, 0, sizeof(Request));
  Request.Size = sizeof(Request);
  Request.Version = MTK_PMIC_BROKER_VERSION;
  Request.Operation = 99U;
  CHECK(SendRaw(&Request, 0) == MtkPmicBrokerResultInvalid);

  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x1520U, 1U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* begin-read input value must be zero */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x28U, 0U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* TOPSTATUS must never be writable */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x28U, 2U, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x26U, 0U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* no neighboring register exposure */
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x2AU, 0U, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x19EU, 0U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* key summary is snapshot-only */
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x91CU, 0U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* key status is snapshot-only */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x910U, 1U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* key IRQ enable is not brokered */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x1520U, 1U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* DA/status registers are read-only */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x1B1CU, 1U, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* shared VEMC cannot be written */
  CHECK(Send(MtkPmicBrokerBeginWrite, 0, 0x1508U, 0x10000U, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerQuery, 1U, 0, 0, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerStep, 1U, 1U, 0, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x1510U, 0, 0, NULL) ==
        MtkPmicBrokerResultInvalid);
  CHECK(MtkPmicBrokerHandle(NULL, &Io, 0, &Request) == MtkPmicBrokerResultInvalid);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  CHECK(Core.State == MtkPmicBrokerStateIdle);
  CHECK(!MtkPmicBrokerBlocksUfs(&Core));
}

static void
TestKeySnapshotOrderResultAndMetadataAck(void)
{
  MTK_PMIC_BROKER_REQUEST Response;
  uint32_t Addresses[4] = {0};
  uint64_t Generation;
  unsigned ReadCalls, WriteCalls;
  MTK_PMIC_BROKER_RESULT Result = MtkPmicBrokerResultInProgress;

  ResetHarness();
  Model.Pmic[0x19EU] = 0x0004U; /* group 2 is present */
  Model.Pmic[0x91CU] = 0xA55AU;
  Model.Pmic[0x28U] = 0x5A01U;
  CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultInProgress);
  Generation = Response.Generation;
  CHECK(Generation == 1U);
  CHECK(Response.State == MtkPmicBrokerStatePending);
  CHECK(Response.Address == 0x91CU && Response.Value == 0U);
  CHECK(Core.Address == 0x91CU && Core.Value == 0U);
  for (unsigned Index = 0; Index < MAX_STEPS &&
       Core.State == MtkPmicBrokerStatePending; Index++) {
    Result = Step(Generation, 0, &Response);
    if (Core.State == MtkPmicBrokerStatePending) {
      CHECK(Result == MtkPmicBrokerResultInProgress);
      CHECK(Response.Result == MtkPmicBrokerResultInProgress);
      CHECK(Response.Generation == Generation && Response.Address == 0x91CU &&
            Response.Value == 0U);
    }
  }
  CHECK(Result == MtkPmicBrokerResultSuccess);
  CHECK(Response.State == MtkPmicBrokerStateDone);
  CHECK(Response.Generation == Generation);
  CHECK(Response.Address == 0x91CU);
  CHECK(Response.Value == 0xA55A5A01U);
  CHECK(Core.Address == 0x91CU && Core.Value == 0xA55A5A01U);
  CHECK(Core.Operation == MtkPmicBrokerBeginKeySnapshot);
  CHECK(GetReadCommandAddresses(Addresses, 4U) == 3U);
  CHECK(Addresses[0] == 0x19EU && Addresses[1] == 0x91CU &&
        Addresses[2] == 0x28U);
  CHECK(Model.ReadCommandEffects == 3U);
  CHECK(Model.WriteCommandEffects == 0U && Model.WdataEffects == 0U);
  CHECK(Model.UnexpectedReads == 0U && Model.UnexpectedWrites == 0U);

  ReadCalls = Model.ReadCalls;
  WriteCalls = Model.WriteCalls;
  CHECK(Step(Generation, 0, &Response) == MtkPmicBrokerResultSuccess);
  CHECK(Response.Generation == Generation && Response.Address == 0x91CU &&
        Response.Value == 0xA55A5A01U);
  CHECK(Send(MtkPmicBrokerQuery, 0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultSuccess);
  CHECK(Response.State == MtkPmicBrokerStateDone &&
        Response.Generation == Generation && Response.Address == 0x91CU &&
        Response.Value == 0xA55A5A01U);
  CHECK(Model.ReadCalls == ReadCalls && Model.WriteCalls == WriteCalls);

  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  CHECK(Model.ReadCalls == ReadCalls && Model.WriteCalls == WriteCalls);
  CHECK(Model.WriteCommandEffects == 0U && Model.WdataEffects == 0U);
}

static void
TestKeySnapshotSkipsAbsentGroup(void)
{
  MTK_PMIC_BROKER_REQUEST Response;
  uint32_t Addresses[3] = {0};
  uint64_t Generation;

  ResetHarness();
  Model.Pmic[0x19EU] = 0x0001U; /* group 2 bit is clear */
  Model.Pmic[0x91CU] = 0xDEADU; /* must not be read */
  Model.Pmic[0x28U] = 0x1234U;
  CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultInProgress);
  Generation = Response.Generation;
  CHECK(Response.Address == 0x91CU && Response.Value == 0U);
  CHECK(DriveToTerminal(Generation, &Response) == MtkPmicBrokerResultSuccess);
  CHECK(Response.Address == 0x91CU && Response.Value == 0x00001234U);
  CHECK(Core.SnapshotGroupStatus == 0U);
  CHECK(GetReadCommandAddresses(Addresses, 3U) == 2U);
  CHECK(Addresses[0] == 0x19EU && Addresses[1] == 0x28U);
  CHECK(Model.ReadCommandEffects == 2U && Model.ClearEffects == 2U);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
}

static void
TestKeySnapshotInvalidInputsAndBusyOwnership(void)
{
  MTK_PMIC_BROKER_REQUEST Response;
  uint64_t Generation;
  unsigned Reads, Writes;

  ResetHarness();
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(BeginSnapshot(1U, 0, 0, 0, NULL) == MtkPmicBrokerResultInvalid);
  CHECK(BeginSnapshot(0, 0x19EU, 0, 0, NULL) == MtkPmicBrokerResultInvalid);
  CHECK(BeginSnapshot(0, 0, 1U, 0, NULL) == MtkPmicBrokerResultInvalid);
  CHECK(Core.State == MtkPmicBrokerStateIdle);
  CHECK(Core.Generation == 0U && Model.ReadCalls == Reads &&
        Model.WriteCalls == Writes);

  CHECK(BeginSnapshot(0, 0, 0, 1, NULL) == MtkPmicBrokerResultBusy);
  CHECK(Core.State == MtkPmicBrokerStateIdle);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);

  Model.Pmic[0x19EU] = 4U;
  Model.Pmic[0x91CU] = 0xFFFFU;
  Model.Pmic[0x28U] = 0xBEEFU;
  CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultInProgress);
  Generation = Response.Generation;
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation, 1, &Response) == MtkPmicBrokerResultBusy);
  CHECK(Response.State == MtkPmicBrokerStatePending &&
        Response.Address == 0x91CU && Response.Value == 0U);
  CHECK(Core.State == MtkPmicBrokerStatePending && Core.SnapshotStage == 0U);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);

  Model.Fsm = 6U; /* an unowned stale response is not cleared */
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultBusy);
  CHECK(Model.ReadCommandEffects == 0U && Model.ClearEffects == 0U);
  CHECK(Core.State == MtkPmicBrokerStatePending && Core.SnapshotStage == 0U);
  Model.Fsm = 0U;
  CHECK(DriveToTerminal(Generation, &Response) == MtkPmicBrokerResultSuccess);
  CHECK(Response.Value == 0xFFFFBEEFU);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
}

static void
TestKeySnapshotTimeoutAndFaultPreservation(void)
{
  MTK_PMIC_BROKER_REQUEST Response;
  uint64_t Generation;
  unsigned Reads, Writes, Commands, Clears;

  for (int AfterEffect = 0; AfterEffect <= 1; AfterEffect++) {
    ResetHarness();
    CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
          MtkPmicBrokerResultInProgress);
    Generation = Response.Generation;
    Model.FailWriteOffset = WACS_CMD;
    Model.FailWriteOnce = 1;
    Model.FailAfterEffect = AfterEffect;
    CHECK(Step(Generation, 0, &Response) == MtkPmicBrokerResultIoError);
    CHECK(Core.State == MtkPmicBrokerStateFault);
    CHECK(Core.Address == 0x91CU && Core.Value == 0U &&
          Core.SnapshotStage == 0U);
    CHECK(Response.State == MtkPmicBrokerStateFault &&
          Response.Address == 0x91CU && Response.Value == 0U);
    CHECK(MtkPmicBrokerBlocksUfs(&Core));
    Commands = Model.CommandAttempts;
    Reads = Model.ReadCalls;
    Writes = Model.WriteCalls;
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
    CHECK(Model.CommandAttempts == Commands && Model.ReadCalls == Reads &&
          Model.WriteCalls == Writes);
  }

  ResetHarness();
  CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultInProgress);
  Generation = Response.Generation;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Core.Phase == 2U && Core.SnapshotStage == 0U); /* PhaseReadWait */
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Core.Phase == 3U && Core.SnapshotStage == 0U); /* PhaseReadClear */
  Model.FailWriteOffset = WACS_VLDCLR;
  Model.FailWriteOnce = 1;
  Model.FailAfterEffect = 1; /* clear may take effect, so it cannot be retried */
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Core.State == MtkPmicBrokerStateFault && Core.SnapshotStage == 0U);
  CHECK(Core.Address == 0x91CU && Core.Value == 0U);
  Commands = Model.CommandAttempts;
  Clears = Model.ClearAttempts;
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Model.CommandAttempts == Commands && Model.ClearAttempts == Clears &&
        Model.ReadCalls == Reads && Model.WriteCalls == Writes);

  ResetHarness();
  Model.HoldReadValid = 1;
  CHECK(BeginSnapshot(0, 0, 0, 0, &Response) ==
        MtkPmicBrokerResultInProgress);
  Generation = Response.Generation;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 0U);
  Model.TimeIncrement = 30000U;
  for (int Index = 0; Index < 5 && Core.State != MtkPmicBrokerStateFault; Index++)
    (void)Step(Generation, 0, NULL);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(Core.FinalResult == MtkPmicBrokerResultTimeout);
  CHECK(Core.Address == 0x91CU && Core.Value == 0U &&
        Core.SnapshotStage == 0U);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  Commands = Model.CommandAttempts;
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultTimeout);
  CHECK(Model.CommandAttempts == Commands && Model.ReadCalls == Reads &&
        Model.WriteCalls == Writes);
  CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 0U);
}

static void
TestReadAllowlistAndAck(void)
{
  static const uint32_t Addresses[] = {
    0x28U, 0x1508U, 0x1520U, 0x1526U, 0x1BC8U, 0x1BE4U, 0x1BE2U, 0x1BF4U
  };
  unsigned Index;
  for (Index = 0; Index < sizeof(Addresses) / sizeof(Addresses[0]); Index++) {
    MTK_PMIC_BROKER_REQUEST Response;
    uint64_t Generation;
    uint16_t Expected = (uint16_t)(0x2100U + Index);
    ResetHarness();
    Model.Pmic[Addresses[Index]] = Expected;
    CHECK(BeginRead(Addresses[Index], &Generation) == MtkPmicBrokerResultInProgress);
    CHECK(Generation == 1U);
    CHECK(Core.State == MtkPmicBrokerStatePending);
    CHECK(MtkPmicBrokerBlocksUfs(&Core));
    CHECK(DriveToTerminal(Generation, &Response) == MtkPmicBrokerResultSuccess);
    CHECK(Core.State == MtkPmicBrokerStateDone);
    CHECK(Response.State == MtkPmicBrokerStateDone);
    CHECK(Response.Generation == Generation);
    CHECK(Response.Address == Addresses[Index]);
    CHECK(Response.Value == Expected);
    CHECK(!MtkPmicBrokerBlocksUfs(&Core));
    CHECK(Model.ReadCommandEffects == 1U);
    CHECK(Model.WriteCommandEffects == 0U);
    CHECK(Model.ClearEffects == 1U);
    CHECK(Model.UnexpectedReads == 0U && Model.UnexpectedWrites == 0U);
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess); /* idempotent last ack */
    CHECK(Core.State == MtkPmicBrokerStateIdle);
    CHECK(!MtkPmicBrokerBlocksUfs(&Core));
  }

  ResetHarness();
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x1E38U, 0, 0, NULL) ==
        MtkPmicBrokerResultInvalid); /* shared VEMC voltage is not in the broker */
  CHECK(Model.ReadCalls == 0U && Model.WriteCalls == 0U);
}

static void
TestOtherOwnerAndUnknownResponse(void)
{
  uint64_t Generation;
  unsigned Reads, Writes;

  ResetHarness();
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x1508U, 0, 1, NULL) ==
        MtkPmicBrokerResultBusy);
  CHECK(Model.ReadCalls == 0U && Model.WriteCalls == 0U);
  CHECK(Core.State == MtkPmicBrokerStateIdle);

  CHECK(BeginRead(0x1508U, &Generation) == MtkPmicBrokerResultInProgress);
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation, 1, NULL) == MtkPmicBrokerResultBusy);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  CHECK(Core.State == MtkPmicBrokerStatePending);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Model.CommandEffects == 1U);

  ResetHarness();
  Model.Fsm = 6U; /* response already valid, but no broker owner can claim it */
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultBusy);
  CHECK(Model.CommandEffects == 0U && Model.ClearEffects == 0U);
  CHECK(Core.State == MtkPmicBrokerStatePending);
  Model.Fsm = 0U;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Model.ReadCommandEffects == 1U);
  CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
  CHECK(Model.ClearEffects == 1U);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
}

static void
TestDelayedReadValid(void)
{
  uint64_t Generation;
  unsigned Index;
  ResetHarness();
  Model.Pmic[0x1520U] = 0xA55AU;
  Model.DelayValidPolls = 3U;
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Model.ReadCommandEffects == 1U);
  for (Index = 0; Index < 2U; Index++) {
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
    CHECK(Model.ClearEffects == 0U);
    CHECK(Model.ReadCommandEffects == 1U);
  }
  CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
  CHECK(Core.Value == 0xA55AU);
  CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 1U);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
}

static void
TestWriteMasksAndReadback(void)
{
  static const struct {
    uint32_t Address, Before, Desired;
  } Cases[] = {
    {0x1508U, 0x00A0U, 0x00A1U},
    {0x1526U, 0xA500U, 0xA523U},
    {0x1BC8U, 0x0040U, 0x0041U},
    {0x1BF4U, 0xB000U, 0xB011U}
  };
  unsigned Index, EventIndex;
  for (Index = 0; Index < sizeof(Cases) / sizeof(Cases[0]); Index++) {
    uint64_t Generation;
    ResetHarness();
    Model.Pmic[Cases[Index].Address] = (uint16_t)Cases[Index].Before;
    CHECK(BeginWrite(Cases[Index].Address, Cases[Index].Desired, &Generation) ==
          MtkPmicBrokerResultInProgress);
    CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
    CHECK(Core.State == MtkPmicBrokerStateDone);
    CHECK(Model.Pmic[Cases[Index].Address] == (uint16_t)Cases[Index].Desired);
    CHECK(Model.ReadCommandEffects == 2U); /* pre-read and post-write readback */
    CHECK(Model.WriteCommandEffects == 1U);
    CHECK(Model.WdataEffects == 1U);
    CHECK(Model.ClearEffects == 2U);
    CHECK(!MtkPmicBrokerBlocksUfs(&Core));
    CHECK(Model.UnexpectedReads == 0U && Model.UnexpectedWrites == 0U);

    EventIndex = 0;
    while (EventIndex < Model.TraceCount && Model.Trace[EventIndex].Kind != 'w') EventIndex++;
    CHECK(EventIndex < Model.TraceCount);
    CHECK(Model.Trace[EventIndex].Offset == WACS_CMD &&
          Model.Trace[EventIndex].Value == Cases[Index].Address);
    EventIndex++;
    while (EventIndex < Model.TraceCount &&
           !(Model.Trace[EventIndex].Kind == 'w' && Model.Trace[EventIndex].Offset == WACS_WDATA))
      EventIndex++;
    CHECK(EventIndex < Model.TraceCount);
    CHECK(Model.Trace[EventIndex].Value == Cases[Index].Desired);
    EventIndex++;
    while (EventIndex < Model.TraceCount &&
           !(Model.Trace[EventIndex].Kind == 'w' && Model.Trace[EventIndex].Offset == WACS_CMD &&
             Model.Trace[EventIndex].Value == (0x20000000U | Cases[Index].Address)))
      EventIndex++;
    CHECK(EventIndex < Model.TraceCount);
    CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  }

  ResetHarness();
  Model.Pmic[0x1508U] = 0U;
  {
    uint64_t Generation;
    CHECK(BeginWrite(0x1508U, 2U, &Generation) == MtkPmicBrokerResultInProgress);
    CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultInvalid);
    CHECK(Core.State == MtkPmicBrokerStateDone);
    CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 1U);
    CHECK(Model.WdataEffects == 0U && Model.WriteCommandEffects == 0U);
    CHECK(!MtkPmicBrokerBlocksUfs(&Core));
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  }

  ResetHarness();
  Model.Pmic[0x1526U] = 0U;
  {
    uint64_t Generation;
    CHECK(BeginWrite(0x1526U, 0x80U, &Generation) == MtkPmicBrokerResultInProgress);
    CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultInvalid);
    CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 1U);
    CHECK(Model.WdataEffects == 0U && Model.WriteCommandEffects == 0U);
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  }

  ResetHarness();
  Model.Pmic[0x1BF4U] = 0x7F55U;
  {
    uint64_t Generation;
    CHECK(BeginWrite(0x1BF4U, 0x7F55U, &Generation) == MtkPmicBrokerResultInProgress);
    CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
    CHECK(Model.WdataEffects == 0U && Model.WriteCommandEffects == 0U);
    CHECK(Model.ReadCommandEffects == 1U && Model.ClearEffects == 1U);
    CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  }
}

static void
TestAckAndGenerationRules(void)
{
  MTK_PMIC_BROKER_REQUEST Response;
  uint64_t Generation, NextGeneration;
  unsigned Reads, Writes;
  ResetHarness();
  Model.Pmic[0x1508U] = 1U;
  CHECK(BeginRead(0x1508U, &Generation) == MtkPmicBrokerResultInProgress);
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation + 1U, 0, NULL) == MtkPmicBrokerResultStaleGeneration);
  CHECK(Ack(Generation + 1U) == MtkPmicBrokerResultStaleGeneration);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  CHECK(DriveToTerminal(Generation, &Response) == MtkPmicBrokerResultSuccess);
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Send(MtkPmicBrokerBeginRead, 0, 0x1520U, 0, 0, NULL) == MtkPmicBrokerResultBusy);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);
  CHECK(Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  CHECK(Core.State == MtkPmicBrokerStateIdle);
  CHECK(BeginRead(0x1520U, &NextGeneration) == MtkPmicBrokerResultInProgress);
  CHECK(NextGeneration == Generation + 1U);

  ResetHarness();
  Core.Generation = UINT64_MAX;
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultExhausted);
  CHECK(Core.State == MtkPmicBrokerStateIdle);
  CHECK(Core.Generation == UINT64_MAX);
  CHECK(Model.ReadCalls == 0U && Model.WriteCalls == 0U);
}

static void
TestNoReplayAfterCommandOrClearFailure(void)
{
  uint64_t Generation;
  unsigned Attempts, Clears, Reads, Writes;

  ResetHarness();
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  Model.FailWriteOffset = WACS_CMD;
  Model.FailWriteOnce = 1;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  CHECK(Model.CommandAttempts == 1U && Model.CommandEffects == 0U);
  Attempts = Model.CommandAttempts;
  Reads = Model.ReadCalls;
  Writes = Model.WriteCalls;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Model.CommandAttempts == Attempts && Model.ReadCalls == Reads && Model.WriteCalls == Writes);

  ResetHarness();
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  Model.FailWriteOffset = WACS_CMD;
  Model.FailWriteOnce = 1;
  Model.FailAfterEffect = 1;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(Model.CommandAttempts == 1U && Model.CommandEffects == 1U);
  CHECK(Model.ClearEffects == 0U);
  Attempts = Model.CommandAttempts;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Model.CommandAttempts == Attempts && Model.ClearEffects == 0U);

  for (int After = 0; After <= 1; After++) {
    ResetHarness();
    CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress); /* accepted read */
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress); /* capture response */
    Model.FailWriteOffset = WACS_VLDCLR;
    Model.FailWriteOnce = 1;
    Model.FailAfterEffect = After;
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
    CHECK(Core.State == MtkPmicBrokerStateFault);
    CHECK(MtkPmicBrokerBlocksUfs(&Core));
    CHECK(Model.ClearAttempts == 1U);
    Clears = Model.ClearAttempts;
    Reads = Model.ReadCalls;
    Writes = Model.WriteCalls;
    CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
    CHECK(Model.ClearAttempts == Clears && Model.ReadCalls == Reads && Model.WriteCalls == Writes);
  }

  ResetHarness();
  CHECK(BeginRead(0x1508U, &Generation) == MtkPmicBrokerResultInProgress);
  Model.HoldReadValid = 1;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultInProgress);
  CHECK(Model.CommandEffects == 1U);
  Model.TimeIncrement = 30000U;
  for (int Index = 0; Index < 4 && Core.State != MtkPmicBrokerStateFault; Index++)
    (void)Step(Generation, 0, NULL);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(Core.FinalResult == MtkPmicBrokerResultTimeout);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  CHECK(Model.CommandEffects == 1U && Model.ClearEffects == 0U);
}

static void
TestBlocksUfsFailsClosedForCorruptJournal(void)
{
  ResetHarness();
  CHECK(!MtkPmicBrokerBlocksUfs(&Core)); /* normal Idle */

  Core.State = UINT32_MAX; /* valid signature, unknown state */
  CHECK(MtkPmicBrokerBlocksUfs(&Core));

  ResetHarness();
  Core.State = MtkPmicBrokerStateIdle;
  Core.Phase = 1U; /* Idle with a retained phase journal */
  CHECK(MtkPmicBrokerBlocksUfs(&Core));

  ResetHarness();
  Core.State = MtkPmicBrokerStateDone;
  Core.Phase = 1U; /* Done with a non-idle phase journal */
  CHECK(MtkPmicBrokerBlocksUfs(&Core));

  ResetHarness();
  Core.Signature ^= 1U;
  CHECK(MtkPmicBrokerBlocksUfs(&Core));

  ResetHarness();
  CHECK(!MtkPmicBrokerBlocksUfs(&Core)); /* normal Idle restored */
  Core.State = MtkPmicBrokerStateDone;
  Core.Phase = 0U;
  CHECK(!MtkPmicBrokerBlocksUfs(&Core)); /* normal Done after hardware-idle proof */

  ResetHarness();
  Core.Phase = 1U;
  Core.Address = 0xABCDU;
  Core.Value = 0x1234U;
  CHECK(BeginRead(0x1508U, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(Core.Phase == 1U);
  CHECK(Core.Address == 0xABCDU && Core.Value == 0x1234U);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  CHECK(Model.ReadCalls == 0U && Model.WriteCalls == 0U);
  {
    MTK_PMIC_BROKER_REQUEST Response;
    CHECK(Send(MtkPmicBrokerQuery, 0, 0, 0, 0, &Response) ==
          MtkPmicBrokerResultIoError);
    CHECK(Response.State == MtkPmicBrokerStateFault);
    CHECK(Response.Result == MtkPmicBrokerResultIoError);
    CHECK(Response.Address == 0xABCDU && Response.Value == 0x1234U);
    CHECK(Model.ReadCalls == 0U && Model.WriteCalls == 0U);
  }
}

static void
TestUfsOwnerAndFaultBlocking(void)
{
  uint64_t Generation;
  ResetHarness();
  CHECK(!MtkPmicBrokerBlocksUfs(&Core));
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
  CHECK(DriveToTerminal(Generation, NULL) == MtkPmicBrokerResultSuccess);
  CHECK(!MtkPmicBrokerBlocksUfs(&Core)); /* Done means channel idle, despite pending Ack */
  CHECK(Ack(Generation) == MtkPmicBrokerResultSuccess);

  ResetHarness();
  CHECK(BeginRead(0x1520U, &Generation) == MtkPmicBrokerResultInProgress);
  Model.FailWriteOffset = WACS_CMD;
  Model.FailWriteOnce = 1;
  CHECK(Step(Generation, 0, NULL) == MtkPmicBrokerResultIoError);
  CHECK(Core.State == MtkPmicBrokerStateFault);
  CHECK(MtkPmicBrokerBlocksUfs(&Core));
}


static uint64_t V2Job(MTK_PMIC_BROKER_OPERATION Op,uint64_t Token,
                      MTK_PMIC_BROKER_RESULT Expected) {
  MTK_PMIC_BROKER_REQUEST R;
  MTK_PMIC_BROKER_RESULT Result=SendVersion(2U,Op,Token,0,0,0,&R);
  uint64_t Job=R.Generation;
  CHECK(Result==MtkPmicBrokerResultInProgress || Result==Expected);
  CHECK(Job>Token && Job!=0U);
  if (Result==MtkPmicBrokerResultInProgress)
    Result=DriveVersionToTerminal(2U,Job,&R);
  CHECK(Result==Expected && Core.State==MtkPmicBrokerStateDone);
  CHECK(AckVersion(2U,Job)==MtkPmicBrokerResultSuccess);
  CHECK(Core.State==MtkPmicBrokerStateIdle && Core.WriteCallbackActive==0U);
  return Job;
}
static void V2CapabilityNoEffects(void) {
  MTK_PMIC_BROKER_REQUEST R;
  MTK_PMIC_BROKER Before=Core;
  unsigned Reads=Model.ReadCalls,Writes=Model.WriteCalls;
  CHECK(SendVersion(2U,MtkPmicBrokerQuery,0,0,0,0,&R)==MtkPmicBrokerResultSuccess);
  CHECK(R.Flags==3U && R.State==0U && R.Generation==0U && R.Address==0U && R.Value==0U);
  CHECK(memcmp(&Before,&Core,sizeof(Core))==0);
  CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls);
}
static void TestV2LeaseCaptureAndRestore(void) {
  for (uint32_t Borrowed=0;Borrowed<6U;Borrowed++) {
    if (Borrowed==2U || Borrowed==3U) continue;
    ResetHarness();Model.Pmic[0x910]=0xA0U|Borrowed;
    V2CapabilityNoEffects();
    uint64_t Lease=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
    CHECK(Core.KeyLeaseToken==Lease && Model.Pmic[0x910]==0xA5U);
    CHECK(Core.KeyLeaseOwnedMask==((~Borrowed)&5U));
    CHECK(Core.KeyLeaseBaselineBits==Borrowed);
    Model.Pmic[0x19e]=4U;Model.Pmic[0x91c]=1U;Model.Pmic[0x28]=2U;
    uint64_t Snap=V2Job(MtkPmicBrokerBeginKeySnapshot,Lease,MtkPmicBrokerResultSuccess);
    CHECK(Core.KeySnapshotValid && Core.KeySnapshotToken==Snap &&
          Core.KeySnapshotLeaseToken==Lease && Core.KeySnapshotStatus==1U &&
          Core.KeySnapshotTopStatus==2U && Model.Pmic[0x91c]==1U);
    V2CapabilityNoEffects();
    unsigned Reads=Model.ReadCalls,Writes=Model.WriteCalls;
    CHECK(SendVersion(2U,MtkPmicBrokerReleaseKeyLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);
    CHECK(SendVersion(2U,MtkPmicBrokerAckKeySnapshot,Snap+1U,0,0,0,NULL)==MtkPmicBrokerResultStaleGeneration);
    CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls && Core.KeySnapshotToken==Snap);
    /* A v1 snapshot and a GPU read do not replace the retained event. */
    uint64_t G;
    MTK_PMIC_BROKER_REQUEST Legacy;
    CHECK(BeginSnapshot(0,0,0,0,&Legacy)==MtkPmicBrokerResultInProgress);G=Legacy.Generation;
    CHECK(DriveToTerminal(G,NULL)==MtkPmicBrokerResultSuccess && Ack(G)==MtkPmicBrokerResultSuccess);
    CHECK(Core.KeySnapshotToken==Snap && Core.KeySnapshotStatus==1U);
    CHECK(BeginRead(0x1520U,&G)==MtkPmicBrokerResultInProgress);
    CHECK(DriveToTerminal(G,NULL)==MtkPmicBrokerResultSuccess && Ack(G)==MtkPmicBrokerResultSuccess);
    CHECK(Core.KeySnapshotToken==Snap && Core.KeySnapshotStatus==1U);
    /* Fresh release bit4 was not part of capture1: W1C must leave it set. */
    Model.Pmic[0x91c]=5U;
    unsigned Commands=Model.WriteCommandEffects;
    uint64_t AckJob=V2Job(MtkPmicBrokerAckKeySnapshot,Snap,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x91c]==4U && Model.WriteCommandEffects==Commands+1U);
    CHECK(Core.KeySnapshotValid==0U && Core.KeyLeaseToken==Lease);
    CHECK(Model.WriteData==1U);
    Reads=Model.ReadCalls;Writes=Model.WriteCalls;
    MTK_PMIC_BROKER_REQUEST R;
    CHECK(SendVersion(2U,MtkPmicBrokerAckKeySnapshot,Snap,0,0,0,&R)==MtkPmicBrokerResultSuccess);
    CHECK(R.State==0U && R.Generation==AckJob && Reads==Model.ReadCalls && Writes==Model.WriteCalls);
    Model.Pmic[0x910]|=0x200U;
    uint64_t Release=V2Job(MtkPmicBrokerReleaseKeyLease,Lease,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x910]==(0x2A0U|Borrowed) && Core.KeyLeaseToken==0U);
    Reads=Model.ReadCalls;Writes=Model.WriteCalls;
    CHECK(SendVersion(2U,MtkPmicBrokerReleaseKeyLease,Lease,0,0,0,&R)==MtkPmicBrokerResultSuccess);
    CHECK(R.Generation==Release && R.State==0U && Reads==Model.ReadCalls && Writes==Model.WriteCalls);
    V2CapabilityNoEffects();
  }
}
static void TestV2SiblingAckAndProtocolGuards(void) {
  /* Status captured, status at the ack, written back, left. Like
   * mt6358_irq_sp_handler, the ack clears PSC sources without a handler too;
   * a key edge latched after the snapshot stays for the next one. */
  static const uint16_t Cases[][4]={
    {7U,7U,7U,0U}, {0x40U,0x40U,0x40U,0U}, {1U,0x8045U,0x8041U,4U}, {0U,0U,0U,0U}
  };
  ResetHarness();
  uint64_t Lease=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  unsigned Writes;
  Model.Pmic[0x19e]=4U;Model.Pmic[0x28]=2U;
  for (unsigned I=0;I<sizeof(Cases)/sizeof(*Cases);I++) {
    Model.Pmic[0x91c]=Cases[I][0];
    uint64_t Snap=V2Job(MtkPmicBrokerBeginKeySnapshot,Lease,MtkPmicBrokerResultSuccess);
    CHECK(Core.KeySnapshotStatus==Cases[I][0]);
    Model.Pmic[0x91c]=Cases[I][1];
    Writes=Model.WriteCommandEffects;
    V2Job(MtkPmicBrokerAckKeySnapshot,Snap,MtkPmicBrokerResultSuccess);
    CHECK(Model.WriteCommandEffects==Writes+(Cases[I][2]!=0U) && !Core.KeySnapshotValid);
    CHECK((Cases[I][2]==0U || Model.WriteData==Cases[I][2]) && Model.Pmic[0x91c]==Cases[I][3]);
  }
  V2Job(MtkPmicBrokerReleaseKeyLease,Lease,MtkPmicBrokerResultSuccess);
  ResetHarness();
  unsigned Reads=Model.ReadCalls;Writes=Model.WriteCalls;
  CHECK(SendVersion(1U,MtkPmicBrokerAcquireKeyLease,0,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(2U,MtkPmicBrokerBeginRead,0,0x910U,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(2U,MtkPmicBrokerBeginWrite,0,0x91cU,5U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(2U,MtkPmicBrokerAcquireKeyLease,1U,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(2U,MtkPmicBrokerAcquireKeyLease,0,0x910U,5U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls);
  CHECK(!MtkPmicBrokerWacsWriteAllowed(&Core,WACS_CMD,0x2000091cU));
  CHECK(!MtkPmicBrokerWacsWriteAllowed(&Core,WACS_WDATA,5U));
}
static void TestV2AcceptedFailureAndCleanupReserve(void) {
  for (unsigned Which=0;Which<2U;Which++) {
    ResetHarness();
    uint64_t Lease=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
    uint64_t Token=Lease;
    MTK_PMIC_BROKER_OPERATION Op=MtkPmicBrokerReleaseKeyLease;
    if (Which==0U) {
      Model.Pmic[0x19e]=4U;Model.Pmic[0x91c]=5U;Model.Pmic[0x28]=2U;
      Token=V2Job(MtkPmicBrokerBeginKeySnapshot,Lease,MtkPmicBrokerResultSuccess);
      Op=MtkPmicBrokerAckKeySnapshot;
    }
    Model.FailWriteOffset=WACS_CMD;Model.FailWriteValueMatch=1;
    Model.FailWriteValue=Which?0x20000910U:0x2000091cU;
    Model.FailWriteOnce=1;Model.FailAfterEffect=1;
    MTK_PMIC_BROKER_REQUEST R;
    CHECK(SendVersion(2U,Op,Token,0,0,0,&R)==MtkPmicBrokerResultInProgress);
    CHECK(DriveVersionToTerminal(2U,R.Generation,NULL)==MtkPmicBrokerResultIoError);
    CHECK(Core.State==MtkPmicBrokerStateFault && Core.KeyLeaseToken==Lease);
    CHECK(Which || (Core.KeySnapshotValid && Core.KeyAckWriteMayHaveEffect));
    unsigned Reads=Model.ReadCalls,Writes=Model.WriteCalls,Commands=Model.CommandAttempts;
    CHECK(StepVersion(2U,R.Generation,0,NULL)==MtkPmicBrokerResultIoError);
    CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls && MtkPmicBrokerBlocksUfs(&Core));
    /* The owner closes the failed job once WACS2 is idle. No command is
     * sent again: a W1C that may have gone out counts as sent, and the
     * lease is still held for a release retry. */
    CHECK(AckVersion(2U,R.Generation)==MtkPmicBrokerResultSuccess);
    CHECK(Model.CommandAttempts==Commands && !MtkPmicBrokerBlocksUfs(&Core));
    CHECK(Core.State==MtkPmicBrokerStateIdle && Core.KeyLeaseToken==Lease);
    if (Which==0U) {
      CHECK(!Core.KeySnapshotValid && Core.LastAckedSnapshotToken==Token);
      MTK_PMIC_BROKER_REQUEST Cached;
      CHECK(SendVersion(2U,MtkPmicBrokerAckKeySnapshot,Token,0,0,0,&Cached)==MtkPmicBrokerResultSuccess);
      CHECK(Cached.State==MtkPmicBrokerStateIdle && Model.CommandAttempts==Commands);
    } else {
      V2Job(MtkPmicBrokerReleaseKeyLease,Lease,MtkPmicBrokerResultSuccess);
      CHECK(!Core.KeyLeaseToken && Model.Pmic[0x910]==0U);
    }
    V2CapabilityNoEffects();
  }
  ResetHarness();
  uint64_t Lease=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  Model.Pmic[0x19e]=4U;Model.Pmic[0x91c]=5U;Model.Pmic[0x28]=2U;
  uint64_t Snap=V2Job(MtkPmicBrokerBeginKeySnapshot,Lease,MtkPmicBrokerResultSuccess);
  Core.Generation=UINT64_MAX-2U;
  CHECK(SendVersion(1U,MtkPmicBrokerBeginRead,0,0x1520U,0,0,NULL)==MtkPmicBrokerResultExhausted);
  V2Job(MtkPmicBrokerAckKeySnapshot,Snap,MtkPmicBrokerResultSuccess);
  CHECK(Core.Generation==UINT64_MAX-1U);
  V2Job(MtkPmicBrokerReleaseKeyLease,Lease,MtkPmicBrokerResultSuccess);
  CHECK(Core.Generation==UINT64_MAX && !Core.KeyLeaseToken && !Core.KeySnapshotValid);
  V2CapabilityNoEffects();
}

static const uint32_t SdVersion=MTK_PMIC_BROKER_VERSION_SD_POWER;

static uint64_t
SdPowerJob(MTK_PMIC_BROKER_OPERATION Operation,uint64_t Lease,MTK_PMIC_BROKER_RESULT Expected)
{
  MTK_PMIC_BROKER_REQUEST Request;
  CHECK(SendVersion(SdVersion,Operation,Lease,0,0,0,&Request)==MtkPmicBrokerResultInProgress);
  uint64_t Job=Request.Generation;
  CHECK(Job!=0 && Core.State==MtkPmicBrokerStatePending && MtkPmicBrokerBlocksUfs(&Core));
  CHECK(StepVersion(SdVersion,Job,1,NULL)==MtkPmicBrokerResultBusy);
  CHECK(StepVersion(2U,Job,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(DriveVersionToTerminal(SdVersion,Job,&Request)==Expected);
  if (Core.State==MtkPmicBrokerStateDone) {
    unsigned Reads=Model.ReadCalls,Writes=Model.WriteCalls;
    CHECK(!MtkPmicBrokerBlocksUfs(&Core));
    CHECK(StepVersion(SdVersion,Job,0,NULL)==Expected);
    CHECK(AckVersion(SdVersion,Job)==MtkPmicBrokerResultSuccess);
    CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls);
  }
  return Job;
}

static void
CheckSdWrites(const uint32_t *Addresses,const uint16_t *Values,unsigned Count)
{
  unsigned Index=0;
  uint32_t Value=0;
  uint64_t VmchDisabled=0;
  for (unsigned I=0;I<Model.TraceCount;++I) {
    const TRACE_EVENT *Event=&Model.Trace[I];
    if (Event->Kind!='w') continue;
    if (Event->Offset==WACS_WDATA) Value=Event->Value;
    if (Event->Offset!=WACS_CMD || (Event->Value&0x20000000U)==0U) continue;
    CHECK(Index<Count && Event->Value==(0x20000000U|Addresses[Index]) && Value==Values[Index]);
    if (Addresses[Index]==0x1CD8U && (Value&1U)==0U) VmchDisabled=Event->TimeUs;
    if (Addresses[Index]==0x1D70U && (Value&1U)==0U && VmchDisabled)
      CHECK(Event->TimeUs-VmchDisabled>=1500U);
    ++Index;
  }
  CHECK(Index==Count);
}

static void
TestSdPowerLease(void)
{
  MTK_PMIC_BROKER_REQUEST Request;
  ResetHarness();
  Model.TimeIncrement=100U;
  CHECK(SendVersion(SdVersion,MtkPmicBrokerQuery,0,0,0,1,&Request)==MtkPmicBrokerResultSuccess);
  CHECK(Request.Flags==(MTK_PMIC_BROKER_CAP_SD_POWER_LEASE | MTK_PMIC_BROKER_CAP_SD_POWER_CUT) &&
        !Request.Generation);
  CHECK(SendVersion(2U,MtkPmicBrokerAcquireSdPower,0,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerAcquireSdPower,1U,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerAcquireSdPower,0,0,0,1,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerBeginWrite,0,0x1CD8U,1U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(Send(MtkPmicBrokerBeginWrite,0,0x1CD8U,1U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(Model.ReadCalls==0 && Model.WriteCalls==0);

  Model.Pmic[0x1e48]=0xA200U; Model.Pmic[0x1e4c]=0xB400U;
  Model.Pmic[0x1d70]=0x84U; Model.Pmic[0x1cd8]=0x20U; Model.Pmic[0x1cc4]=0x40U;
  uint64_t Lease=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
  CHECK(Core.SdPowerToken==Lease);
  static const uint32_t EnableAddress[]={0x1e48,0x1e4c,0x1d70,0x1cd8,0x1d70,0x1cc4};
  static const uint16_t EnableValue[]={0xA500,0xBD00,0x80,0x21,0x81,0x41};
  CheckSdWrites(EnableAddress,EnableValue,6);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerAcquireSdPower,0,0,0,0,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease+1,0,0,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  Model.Pmic[0x1e48]^=0x1000U;
  Model.Pmic[0x1d70]^=0x10U;
  Model.TraceCount=0;
  uint64_t Restore=SdPowerJob(MtkPmicBrokerReleaseSdPower,Lease,MtkPmicBrokerResultSuccess);
  static const uint32_t RestoreAddress[]={0x1cc4,0x1cd8,0x1d70,0x1e4c,0x1e48};
  static const uint16_t RestoreValue[]={0x40,0x20,0x94,0xB400,0xB200};
  CheckSdWrites(RestoreAddress,RestoreValue,5);
  unsigned Reads=Model.ReadCalls,Writes=Model.WriteCalls;
  CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,0,0,&Request)==MtkPmicBrokerResultSuccess);
  CHECK(Request.Generation==Restore && !Core.SdPowerToken);
  CHECK(Reads==Model.ReadCalls && Writes==Model.WriteCalls);
}

static void
TestSdPowerInheritedAndFailures(void)
{
  for (unsigned Case=0;Case<5;++Case) {
    uint32_t Vmc=Case==3?0x40AU:Case==4?0xB00U:0xD00U;
    ResetHarness();
    Model.TimeIncrement=100U;
    Model.Pmic[0x1e48]=Case==1?0x200U:0x500U;
    Model.Pmic[0x1d70]=Case==2?5U:1U;
    Model.Pmic[0x1cd8]=1U;
    Model.Pmic[0x1e4c]=(uint16_t)Vmc;
    Model.Pmic[0x1cc4]=1U;
    /* Rails left on at another voltage (cases 1 and 4) are moved to 3.3 V
     * while on, as Linux regulator_set_voltage does, and restored on release.
     * A card in 1.8 V signalling (case 3) must not see 3.3 V before it is
     * powered off. Only an enable that disagrees with VMCH_EINT_LOW (case 2)
     * is refused. */
    uint64_t Lease=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,
                              Case==2?MtkPmicBrokerResultWrongState:MtkPmicBrokerResultSuccess);
    if (Case!=2) {
      CHECK((Model.Pmic[0x1e48]&0x700U)==0x500U && (Model.Pmic[0x1e4c]&0xFFFU)==(Case==3?Vmc:0xD00U));
      SdPowerJob(MtkPmicBrokerReleaseSdPower,Lease,MtkPmicBrokerResultSuccess);
      CHECK((Model.Pmic[0x1e48]&0x700U)==(Case==1?0x200U:0x500U) &&
            (Model.Pmic[0x1e4c]&0xFFFU)==Vmc);
    }
    CHECK((Case==1 || Case==4 || Model.WriteCommandEffects==0) &&
          Core.SdPowerToken==0 && !Core.SdPowerFault);
  }

  /* A slot found off is powered up at 3.3 V whatever VMC was left at. */
  ResetHarness();
  Model.TimeIncrement=100U;
  Model.Pmic[0x1e4c]=0x400U;
  uint64_t Lease=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
  CHECK((Model.Pmic[0x1e4c]&0xFFFU)==0xD00U);
  Model.Pmic[0x1e4c]=0x400U;
  unsigned Writes=Model.WriteCommandEffects;
  SdPowerJob(MtkPmicBrokerReleaseSdPower,Lease,MtkPmicBrokerResultIoError);
  CHECK(Core.SdPowerFault && Model.WriteCommandEffects==Writes);
  CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);

  ResetHarness();
  Model.TimeIncrement=100U;
  Model.IgnoreWriteAddress=0x1cc4U;
  SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultIoError);
  CHECK(Core.SdPowerFault && !Core.SdPowerToken && !MtkPmicBrokerBlocksUfs(&Core));

  ResetHarness();
  Model.TimeIncrement=100U;
  Model.FailWriteOffset=WACS_CMD;
  Model.FailWriteValueMatch=1;
  Model.FailWriteValue=0x20001cd8U;
  Model.FailWriteOnce=1;
  Model.FailAfterEffect=1;
  uint64_t Job=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultIoError);
  Writes=Model.WriteCommandEffects;
  CHECK(Model.Pmic[0x1cd8]==1U && Model.Pmic[0x1cc4]==0U);
  CHECK(Core.State==MtkPmicBrokerStateFault && MtkPmicBrokerBlocksUfs(&Core));
  CHECK(StepVersion(SdVersion,Job,0,NULL)==MtkPmicBrokerResultIoError);
  /* The owner closes the failed acquire once WACS2 is idle. Nothing is
   * replayed; the rails found before it stay the baseline for a retry. */
  CHECK(AckVersion(SdVersion,Job)==MtkPmicBrokerResultSuccess);
  CHECK(Writes==Model.WriteCommandEffects && !Core.SdPowerToken && Core.SdBaselineHeld &&
        !MtkPmicBrokerBlocksUfs(&Core));
  Model.FailWriteOnce=0;
  uint64_t Retry=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
  CHECK(Core.SdPowerToken==Retry && Model.Pmic[0x1cd8]==1U && Model.Pmic[0x1cc4]==1U);
  SdPowerJob(MtkPmicBrokerReleaseSdPower,Retry,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1cd8]==0U && Model.Pmic[0x1cc4]==0U && !Core.SdBaselineHeld);
}

/* mmc_sd_hw_reset takes the supplies of a card that hangs down, also when they
 * were found on; the card starts again at 3.3 V. */
static void
TestSdPowerCut(void)
{
  static const uint32_t CutAddress[]={0x1cc4,0x1cd8,0x1d70};
  static const uint16_t CutValue[]={0x40,0x20,0x80};
  for (int Left=0;Left<2;++Left) {
    MTK_PMIC_BROKER_REQUEST Request;
    ResetHarness();
    Model.TimeIncrement=100U;
    Model.Pmic[0x1e48]=0xA500U; Model.Pmic[0x1e4c]=0xB40AU;
    Model.Pmic[0x1d70]=0x81U; Model.Pmic[0x1cd8]=0x21U; Model.Pmic[0x1cc4]=0x41U;
    CHECK(SendVersion(SdVersion,MtkPmicBrokerAcquireSdPower,0,0,1U,0,NULL)==MtkPmicBrokerResultInvalid);
    uint64_t Lease=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
    CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,2U,0,NULL)==MtkPmicBrokerResultInvalid);
    CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0x1cd8U,1U,0,NULL)==MtkPmicBrokerResultInvalid);
    CHECK(Core.SdPowerToken==Lease && Model.WriteCommandEffects==0);

    CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,1U,0,&Request)==
          MtkPmicBrokerResultInProgress && !Request.Value);
    uint64_t Job=Request.Generation;
    if (Left) { /* finished by the calls of others */
      Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
      while (MtkPmicBrokerService(&Core,&Io,0));
    }
    CHECK(DriveVersionToTerminal(SdVersion,Job,&Request)==MtkPmicBrokerResultSuccess &&
          !Request.Address && !Request.Value);
    CHECK(AckVersion(SdVersion,Job)==MtkPmicBrokerResultSuccess);
    CheckSdWrites(CutAddress,CutValue,3);
    CHECK(!Core.SdPowerToken && !Core.SdBaselineHeld && !MtkPmicBrokerBlocksUfs(&Core));
    /* The lease is gone, and only a plain release counts as done by it. */
    CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,1U,0,NULL)==MtkPmicBrokerResultWrongState);
    CHECK(SendVersion(SdVersion,MtkPmicBrokerReleaseSdPower,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);

    Lease=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x1e48]==0xA500U && Model.Pmic[0x1e4c]==0xBD00U && Model.Pmic[0x1d70]==0x81U &&
          Model.Pmic[0x1cd8]==0x21U && Model.Pmic[0x1cc4]==0x41U);
    /* Off is what this acquire found. */
    SdPowerJob(MtkPmicBrokerReleaseSdPower,Lease,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x1d70]==0x80U && Model.Pmic[0x1cd8]==0x20U && Model.Pmic[0x1cc4]==0x40U);
  }
}

static void
TestSdPowerGenerationReserve(void)
{
  ResetHarness();
  Model.TimeIncrement=100U;
  uint64_t Key=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  uint64_t Capture=V2Job(MtkPmicBrokerBeginKeySnapshot,Key,MtkPmicBrokerResultSuccess);
  Core.Generation=UINT64_MAX-4U;
  uint64_t Sd=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
  CHECK(Sd==UINT64_MAX-3U);
  CHECK(Send(MtkPmicBrokerBeginRead,0,0x1520U,0,0,NULL)==MtkPmicBrokerResultExhausted);
  V2Job(MtkPmicBrokerAckKeySnapshot,Capture,MtkPmicBrokerResultSuccess);
  V2Job(MtkPmicBrokerReleaseKeyLease,Key,MtkPmicBrokerResultSuccess);
  CHECK(SdPowerJob(MtkPmicBrokerReleaseSdPower,Sd,MtkPmicBrokerResultSuccess)==UINT64_MAX);
}

static const uint16_t ConnVersion=MTK_PMIC_BROKER_VERSION_CONN_RAILS;

static uint64_t
AcquireConnLease(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  unsigned Writes=Model.WriteCalls, Reads=Model.ReadCalls;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerAcquireConnRails,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.State==MtkPmicBrokerStateDone && Reply.Generation && !Reply.Address && !Reply.Value);
  CHECK(AckVersion(ConnVersion,Reply.Generation)==MtkPmicBrokerResultSuccess);
  CHECK(!MtkPmicBrokerBlocksUfs(&Core) && Model.WriteCalls==Writes && Model.ReadCalls==Reads);
  return Reply.Generation;
}

static MTK_PMIC_BROKER_REQUEST
ConnJob(MTK_PMIC_BROKER_OPERATION Operation,uint64_t Lease,uint32_t Address,uint32_t Value,
        MTK_PMIC_BROKER_RESULT Expected)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(ConnVersion,Operation,Lease,Address,Value,0,&Reply)==MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  CHECK(Job>Lease && Reply.State==MtkPmicBrokerStatePending && MtkPmicBrokerBlocksUfs(&Core));
  CHECK(DriveVersionToTerminal(ConnVersion,Job,&Reply)==Expected);
  CHECK(Reply.Address==Address && Reply.Generation==Job && Reply.State==MtkPmicBrokerStateDone);
  CHECK(!MtkPmicBrokerBlocksUfs(&Core));
  CHECK(AckVersion(ConnVersion,Job)==MtkPmicBrokerResultSuccess);
  return Reply;
}

static void
TestConnLease(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  Model.TimeIncrement=100U;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerQuery,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==MTK_PMIC_BROKER_CAP_CONN_RAIL_LEASE && !Reply.Generation);
  CHECK(SendVersion(3U,MtkPmicBrokerAcquireConnRails,0,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,1,0x1C58U,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerAcquireConnRails,0,0,0,1,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerAcquireConnRails,0,0,1,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(!Model.WriteCalls && !Model.ReadCalls);
  uint64_t Lease=AcquireConnLease();
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerAcquireConnRails,0,0,0,0,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease+1,0x1C58U,0,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease,0x1726U,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease,0x1CD8U,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1D2AU,1,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1724U,0x10U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1726U,0x11U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(1U,MtkPmicBrokerBeginWrite,0,0x1E8CU,0xC00U,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(!Model.WriteCalls && !Model.ReadCalls);

  Model.Pmic[0x1E8CU]=0xB352U;
  Model.Pmic[0x1D2AU]=0x1001U;
  Reply=ConnJob(MtkPmicBrokerBeginConnRead,Lease,0x1D2AU,0,MtkPmicBrokerResultSuccess);
  CHECK(Reply.Value==0x1001U && !Model.WriteCommandEffects);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xBC51U,MtkPmicBrokerResultInvalid);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xCC50U,MtkPmicBrokerResultInvalid);
  CHECK(Model.Pmic[0x1E8CU]==0xB352U && !Model.WriteCommandEffects && !Core.ConnDirty);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xBC50U,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1E8CU]==0xBC50U && Model.WriteCommandEffects==1U && Core.ConnDirty);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);

  /* Key IRQ lease and SD rail jobs still work while CONN owns its fields. */
  uint64_t Key=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  uint64_t Sd=SdPowerJob(MtkPmicBrokerAcquireSdPower,0,MtkPmicBrokerResultSuccess);
  CHECK(Core.SdPowerToken==Sd && Core.KeyLeaseToken==Key && Core.ConnLeaseToken==Lease);
  V2Job(MtkPmicBrokerReleaseKeyLease,Key,MtkPmicBrokerResultSuccess);
  SdPowerJob(MtkPmicBrokerReleaseSdPower,Sd,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1E8CU]==0xBC50U && Model.Pmic[0x1D2AU]==0x1001U);

  Model.IgnoreWriteAddress=0x1E8CU;
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xB352U,MtkPmicBrokerResultIoError);
  CHECK(Core.ConnDirty && Core.ConnLeaseToken==Lease);
  Model.IgnoreWriteAddress=0;
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xB352U,MtkPmicBrokerResultSuccess);
  CHECK(!Core.ConnDirty);

  /* VCN33: stock keeps the fine adjustment, older drivers clear it. */
  Model.Pmic[0x1E28U]=0x1843U;
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E28U,0x1942U,MtkPmicBrokerResultInvalid);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E28U,0x1A43U,MtkPmicBrokerResultInvalid);
  CHECK(Model.Pmic[0x1E28U]==0x1843U && !Core.ConnDirty);
  for (uint32_t Selected=0x1940U; Selected<=0x1943U; Selected+=3U) {
    ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E28U,Selected,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x1E28U]==Selected && Core.ConnDirty);
    ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1E28U,0x1843U,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[0x1E28U]==0x1843U && !Core.ConnDirty);
  }
  unsigned Writes=Model.WriteCalls;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,1,&Reply)==MtkPmicBrokerResultBusy);
  CHECK(!Reply.State && Reply.Generation==Lease && !Reply.Address && !Reply.Value && Core.ConnLeaseToken==Lease);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(!Core.ConnLeaseToken);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  CHECK(Model.WriteCalls==Writes && !MtkPmicBrokerBlocksUfs(&Core));
  uint64_t Next=AcquireConnLease();
  CHECK(Next>Lease && !Core.ConnReleasedToken);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  CHECK(Core.ConnLeaseToken==Next);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Next,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestConnBusyContract(void)
{
  MTK_PMIC_BROKER_REQUEST Reply,Foreign;
  ResetHarness();
  CHECK(Send(MtkPmicBrokerBeginRead,0,0x1520U,0,0,&Foreign)==MtkPmicBrokerResultInProgress);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerAcquireConnRails,0,0,0,0,&Reply)==MtkPmicBrokerResultBusy);
  CHECK(Reply.State==MtkPmicBrokerStateIdle && !Reply.Generation && !Reply.Address && !Reply.Value);
  CHECK(Core.State==MtkPmicBrokerStatePending && Core.Generation==Foreign.Generation);
  CHECK(DriveVersionToTerminal(MTK_PMIC_BROKER_VERSION,Foreign.Generation,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(AckVersion(MTK_PMIC_BROKER_VERSION,Foreign.Generation)==MtkPmicBrokerResultSuccess);
  const uint64_t Lease=AcquireConnLease();
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1E8CU,0xBC50U,1,&Reply)==MtkPmicBrokerResultBusy);
  CHECK(!Reply.State && Reply.Generation==Lease && Reply.Address==0x1E8CU && Reply.Value==0xBC50U);
  const unsigned Writes=Model.WriteCalls;
  Model.NoInitDone=1;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease,0x1D2AU,0,0,&Reply)==MtkPmicBrokerResultBusy);
  CHECK(!Reply.State && Reply.Generation==Lease && Reply.Address==0x1D2AU && !Reply.Value &&
        Core.Generation==Lease && Model.WriteCalls==Writes);
  Model.NoInitDone=0;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease,0x1D2AU,0,0,&Reply)==MtkPmicBrokerResultInProgress);
  const uint64_t Job=Reply.Generation;
  CHECK(StepVersion(ConnVersion,Job,1,&Reply)==MtkPmicBrokerResultBusy &&
        !Reply.State && Reply.Generation==Job && !Reply.Address && !Reply.Value);
  Model.NoInitDone=1;
  CHECK(StepVersion(ConnVersion,Job,0,&Reply)==MtkPmicBrokerResultBusy &&
        !Reply.State && Reply.Generation==Job && !Reply.Address && !Reply.Value);
  CHECK(Core.State==MtkPmicBrokerStatePending && Core.Generation==Job && Model.WriteCalls==Writes);
  Model.NoInitDone=0;
  Model.Pmic[0x1D2AU]=0x4321U;
  CHECK(DriveVersionToTerminal(ConnVersion,Job,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Value==0x4321U && Reply.Generation==Job);
  CHECK(AckVersion(ConnVersion,Job)==MtkPmicBrokerResultSuccess);
  CHECK(StepVersion(ConnVersion,Job+1U,1,&Reply)==MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease+1U,0,0,0,&Reply)==
        MtkPmicBrokerResultStaleGeneration);
  CHECK(Core.ConnLeaseToken==Lease);

  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Lease,0x1D2AU,0,0,&Reply)==
        MtkPmicBrokerResultInProgress);
  const uint64_t Timed=Reply.Generation;
  const unsigned BeforeTimeout=Model.CommandEffects;
  Model.NoInitDone=1;
  Model.TimeUs+=1000000U;
  CHECK(StepVersion(ConnVersion,Timed,0,&Reply)==MtkPmicBrokerResultTimeout &&
        Reply.State==MtkPmicBrokerStateFault && Model.CommandEffects==BeforeTimeout);

  ResetHarness();
  const uint64_t Second=AcquireConnLease();
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnRead,Second,0x1D2AU,0,0,&Reply)==
        MtkPmicBrokerResultInProgress);
  const uint64_t InFlight=Reply.Generation;
  CHECK(StepVersion(ConnVersion,InFlight,0,&Reply)==MtkPmicBrokerResultInProgress);
  const unsigned BeforeFault=Model.CommandEffects, BeforeClear=Model.ClearEffects;
  Model.NoInitDone=1;
  CHECK(StepVersion(ConnVersion,InFlight,0,&Reply)==MtkPmicBrokerResultIoError &&
        Reply.State==MtkPmicBrokerStateFault);
  Model.NoInitDone=0;
  CHECK(StepVersion(ConnVersion,InFlight,0,&Reply)==MtkPmicBrokerResultIoError &&
        Model.CommandEffects==BeforeFault && Model.ClearEffects==BeforeClear);
}

static void
TestConnVcn28(void)
{
  ResetHarness();
  uint64_t Lease=AcquireConnLease();
  Model.Pmic[0x1d88U]=0x1200U;
  Model.Pmic[0x1d8aU]=0x1200U;
  Model.Pmic[0x1d90U]=0x1103U;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1d96U,0,0,NULL)==MtkPmicBrokerResultInvalid);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d8aU,0x1203U,MtkPmicBrokerResultSuccess);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d90U,0x1100U,MtkPmicBrokerResultSuccess);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d88U,0x1201U,MtkPmicBrokerResultSuccess);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d88U,0x1200U,MtkPmicBrokerResultInvalid);
  CHECK(Model.Pmic[0x1d88U]==0x1201U && Core.ConnDirty);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d8aU,0x1200U,MtkPmicBrokerResultSuccess);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1d90U,0x1103U,MtkPmicBrokerResultSuccess);
  CHECK(!Core.ConnDirty);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestConnVs2VoteAndFault(void)
{
  ResetHarness();
  uint64_t Lease=AcquireConnLease();
  Model.Pmic[0x1724U]=0x25U;
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1726U,0x10U,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1724U]==0x35U && Core.ConnDirty);
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1728U,0x10U,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1724U]==0x25U && !Core.ConnDirty);
  uint32_t Reads[4];
  CHECK(GetReadCommandAddresses(Reads,4)==4);
  for (unsigned Index=0;Index<4;++Index) CHECK(Reads[Index]==0x1724U);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  Lease=AcquireConnLease();
  Model.Pmic[0x1724U]|=0x10U;
  ConnJob(MtkPmicBrokerBeginConnWrite,Lease,0x1728U,0x10U,MtkPmicBrokerResultInvalid);
  CHECK(Model.Pmic[0x1724U]==0x35U && !Core.ConnDirty);

  MTK_PMIC_BROKER_REQUEST Reply;
  Model.FailWriteOnce=1;
  Model.FailWriteOffset=WACS_CMD;
  Model.FailWriteValue=0x20001C58U;
  Model.FailWriteValueMatch=1;
  Model.FailAfterEffect=1;
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerBeginConnWrite,Lease,0x1C58U,1,0,&Reply)==MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  CHECK(StepVersion(1U,Job,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(DriveVersionToTerminal(ConnVersion,Job,&Reply)==MtkPmicBrokerResultIoError);
  CHECK(Reply.State==MtkPmicBrokerStateFault && Core.ConnDirty && MtkPmicBrokerBlocksUfs(&Core));
  CHECK(Model.Pmic[0x1C58U]==1U);
  unsigned Writes=Model.WriteCalls;
  CHECK(StepVersion(ConnVersion,Job,0,NULL)==MtkPmicBrokerResultIoError);
  /* The owner closes its failed job once WACS2 is idle. Nothing is
   * replayed, and the possibly written field stays dirty under the lease. */
  CHECK(AckVersion(ConnVersion,Job)==MtkPmicBrokerResultSuccess);
  CHECK(Core.State==MtkPmicBrokerStateIdle && !MtkPmicBrokerBlocksUfs(&Core));
  CHECK(AckVersion(ConnVersion,Job)==MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(ConnVersion,MtkPmicBrokerReleaseConnRails,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(Model.WriteCalls==Writes && Core.ConnLeaseToken==Lease && Core.ConnDirty);
}

static const uint16_t GaugeVersion=MTK_PMIC_BROKER_VERSION_GAUGE;

static uint64_t
AcquireGaugeLease(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerAcquireGaugeLease,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(Reply.State==MtkPmicBrokerStateDone && Reply.Generation!=0U && !Reply.Address && !Reply.Value);
  uint64_t Lease=Reply.Generation;
  CHECK(AckVersion(GaugeVersion,Lease)==MtkPmicBrokerResultSuccess);
  /* A lease owns gauge fields, not WACS: an idle broker leaves UFS free. */
  CHECK(Core.GaugeLeaseToken==Lease && !MtkPmicBrokerBlocksUfs(&Core));
  return Lease;
}

static MTK_PMIC_BROKER_RESULT
GaugeJob(MTK_PMIC_BROKER_OPERATION Operation,uint64_t Lease,uint32_t Address,
         uint32_t Value,MTK_PMIC_BROKER_RESULT Expected,MTK_PMIC_BROKER_REQUEST *Final)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(GaugeVersion,Operation,Lease,Address,Value,0,&Reply)==
        MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  MTK_PMIC_BROKER_RESULT Result=DriveVersionToTerminal(GaugeVersion,Job,&Reply);
  CHECK(Result==Expected);
  if (Core.State==MtkPmicBrokerStateDone)
    CHECK(AckVersion(GaugeVersion,Job)==MtkPmicBrokerResultSuccess);
  if (Final) *Final=Reply;
  return Result;
}

static const uint16_t AccdetConfigVersion=MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG;

static void AccdetConfigJob(uint64_t Lease,uint16_t Address,uint32_t Action,
                            MTK_PMIC_BROKER_RESULT Expected)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(AccdetConfigVersion,MtkPmicBrokerBeginGaugeWrite,Lease,Address,Action,0,&Reply)==
        MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  CHECK(Reply.Value==Action && Reply.Address==Address);
  CHECK(DriveVersionToTerminal(AccdetConfigVersion,Job,&Reply)==Expected);
  CHECK(Reply.Value==Action && Reply.Address==Address && Reply.State==MtkPmicBrokerStateDone);
  CHECK(AckVersion(AccdetConfigVersion,Job)==MtkPmicBrokerResultSuccess);
}

static void TestAccdetConfig(void)
{
  const uint16_t V=AccdetConfigVersion;
  const MTK_PMIC_ACCDET_REGISTER *Profile=MtkPmicAccdetProfile();
  uint16_t Original[MtkAccdetRegisterCount];
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==MTK_PMIC_BROKER_CAP_ACCDET_CONFIG);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,0,0x250a,1,0,NULL)==MtkPmicBrokerResultWrongState);
  uint64_t Lease=AcquireGaugeLease();
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease+1,0x250a,1,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  for (unsigned A=0;A<=0xffff;++A) {
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,A,0,0,NULL)==MtkPmicBrokerResultInvalid);
    if (!MtkPmicBrokerAccdetConfigAddressAllowed(A))
      CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,A,1,0,NULL)==MtkPmicBrokerResultInvalid);
  }
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x250a,6,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x239c,1,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x250a,MtkAccdetEnable,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(!Core.AccdetCaptured && !Model.CommandEffects);
  Model.Pmic[0x250a]=1;
  AccdetConfigJob(Lease,0x250a,MtkAccdetApply,MtkPmicBrokerResultInvalid);
  CHECK(!Core.AccdetCaptured && !Model.WriteCommandEffects);
  AccdetConfigJob(Lease,0x250a,MtkAccdetDisable,MtkPmicBrokerResultSuccess);
  CHECK(!Core.AccdetCaptured && !Model.WriteCommandEffects);

  for (unsigned I=0;I<MtkAccdetRegisterCount;++I)
    Original[I]=Model.Pmic[Profile[I].Address]=(uint16_t)(I?0xa5a5U^(I<<4):0x8004U);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x2514,MtkAccdetApply,0,NULL)==MtkPmicBrokerResultInvalid);
  for (unsigned I=0;I<MtkAccdetBeforeInitCount;++I) {
    AccdetConfigJob(Lease,Profile[I].Address,MtkAccdetApply,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[Profile[I].Address]==((Original[I]&~Profile[I].Mask)|Profile[I].Value));
  }

  AccdetConfigJob(Lease,0x250a,MtkAccdetAssertInit,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x250a]==0x8002);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x250a,MtkAccdetClearInit,0,NULL)==MtkPmicBrokerResultInvalid);
  Model.TimeUs+=2000;
  AccdetConfigJob(Lease,0x250a,MtkAccdetClearInit,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x250a]==0x8000);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x250a,MtkAccdetEnable,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x2514,MtkAccdetApply,0,NULL)==MtkPmicBrokerResultInvalid);
  Model.TimeUs+=1000;
  for (unsigned I=MtkAccdetBeforeInitCount;I<MtkAccdetRegisterCount;++I) {
    AccdetConfigJob(Lease,Profile[I].Address,MtkAccdetApply,MtkPmicBrokerResultSuccess);
    CHECK(Model.Pmic[Profile[I].Address]==((Original[I]&~Profile[I].Mask)|Profile[I].Value));
  }
  AccdetConfigJob(Lease,0x250a,MtkAccdetEnable,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x250a]==0x8001 && !MtkPmicBrokerBlocksUfs(&Core));
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x220c,MtkAccdetRestore,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  Lease=AcquireGaugeLease();
  Model.Pmic[0x239c]^=1; /* Non-ACCDET MICBIAS1 switch can change independently. */
  Model.Pmic[0x220c]^=6; /* v6 AUD/AUDIF clocks */
  Model.Pmic[0x2394]^=3; /* v6 ADC clock */
  AccdetConfigJob(Lease,0x250a,MtkAccdetDisable,MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x250a,MtkAccdetRestore,0,NULL)==MtkPmicBrokerResultInvalid);
  Model.IgnoreWriteAddress=0x250e;
  AccdetConfigJob(Lease,0x250e,MtkAccdetRestore,MtkPmicBrokerResultIoError);
  CHECK(Core.AccdetCaptured && !MtkPmicBrokerBlocksUfs(&Core));
  Model.IgnoreWriteAddress=0;
  for (unsigned I=MtkAccdetRegisterCount;I!=0;) {
    --I;
    uint16_t Address=Profile[I].Address;
    AccdetConfigJob(Lease,Address,MtkAccdetRestore,MtkPmicBrokerResultSuccess);
    uint16_t Changed=Address==0x239c?1:Address==0x220c?6:Address==0x2394?3:0;
    CHECK(Model.Pmic[Address]==(Original[I]^Changed));
  }
  CHECK(!Core.AccdetCaptured && !Model.UnexpectedWrites);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestAccdetState(void)
{
  const uint16_t V=MTK_PMIC_BROKER_VERSION_ACCDET_STATE;
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==MTK_PMIC_BROKER_CAP_ACCDET_STATE);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,0,0x2524,0,0,NULL)==MtkPmicBrokerResultWrongState);
  uint64_t Lease=AcquireGaugeLease();
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease+1,0x2524,0,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  for (unsigned A=0;A<=0xffff;++A) {
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,A,1,0,NULL)==MtkPmicBrokerResultInvalid);
    if (A!=0x250a && A!=0x2520 && A!=0x2524) {
      CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,A,0,0,NULL)==MtkPmicBrokerResultInvalid);
      continue;
    }
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,A,1,0,NULL)==MtkPmicBrokerResultInvalid);
    Model.Pmic[A]=A;
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,A,0,0,&Reply)==MtkPmicBrokerResultInProgress);
    uint64_t Job=Reply.Generation;
    CHECK(DriveVersionToTerminal(V,Job,&Reply)==MtkPmicBrokerResultSuccess);
    CHECK(Reply.Value==A && Model.WriteCommandEffects==0);
    CHECK(AckVersion(V,Job)==MtkPmicBrokerResultSuccess);
  }
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestAccdetTrim(void)
{
  const uint16_t V=MTK_PMIC_BROKER_VERSION_ACCDET_TRIM;
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==MTK_PMIC_BROKER_CAP_ACCDET_TRIM);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,0,0x38a,230,0,NULL)==MtkPmicBrokerResultWrongState);
  uint64_t Lease=AcquireGaugeLease();
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease+1,0x38a,230,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x38a,230,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_ACCDET,MtkPmicBrokerBeginGaugeWrite,Lease,0x38a,230,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,0x38a,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108,32,0,NULL)==MtkPmicBrokerResultInvalid);
  for (unsigned Row=0;Row<256;++Row)
    if (Row!=230) CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x38a,Row,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x38a,230,0,&Reply)==MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  CHECK(DriveVersionToTerminal(V,Job,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Value==230 && Model.Pmic[0x38a]==230 && Model.WriteCommandEffects==1);
  CHECK(AckVersion(V,Job)==MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestAccdetAdc(void)
{
  const uint16_t V=MTK_PMIC_BROKER_VERSION_ACCDET;
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==MTK_PMIC_BROKER_CAP_ACCDET_ADC);
  CHECK(SendVersion(V,MtkPmicBrokerAcquireGaugeLease,0,0,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,0,0x1092,0,0,NULL)==MtkPmicBrokerResultWrongState);
  uint64_t Lease=AcquireGaugeLease();
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease+1,0x1108,32,0,NULL)==MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108,32,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,0x1088,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,0x1108,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x1092,32,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108,33,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108,1,0,NULL)==MtkPmicBrokerResultInvalid);
  for (unsigned Repeat=0;Repeat<2;++Repeat) {
    uint32_t Before=Model.WriteCommandEffects;
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108,32,0,&Reply)==MtkPmicBrokerResultInProgress);
    uint64_t Job=Reply.Generation;
    CHECK(MtkPmicBrokerBlocksUfs(&Core));
    CHECK(DriveVersionToTerminal(V,Job,&Reply)==MtkPmicBrokerResultSuccess);
    CHECK(Model.WriteCommandEffects==Before+1 && Model.Pmic[0x1108]==32);
    CHECK(AckVersion(V,Job)==MtkPmicBrokerResultSuccess);
    Model.Pmic[0x1092]=0x8123;
    CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,0x1092,0,0,&Reply)==MtkPmicBrokerResultInProgress);
    Job=Reply.Generation;
    CHECK(DriveVersionToTerminal(V,Job,&Reply)==MtkPmicBrokerResultSuccess && Reply.Value==0x8123);
    CHECK(AckVersion(V,Job)==MtkPmicBrokerResultSuccess);
    CHECK(Core.GaugeLeaseToken==Lease && !MtkPmicBrokerBlocksUfs(&Core));
  }
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(V,MtkPmicBrokerBeginGaugeRead,Lease,0x1092,0,0,NULL)==MtkPmicBrokerResultWrongState);
}

static void
TestGaugeLeaseAndRegisterScope(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerQuery,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(Reply.Flags==(MTK_PMIC_BROKER_CAP_CONN_RAIL_LEASE|MTK_PMIC_BROKER_CAP_GAUGE_LEASE));
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerAcquireGaugeLease,0,0,0,1,NULL)==
        MtkPmicBrokerResultBusy);
  CHECK(!Core.GaugeLeaseToken);

  uint64_t Lease=AcquireGaugeLease();
  /* Other clients' fields stay reachable between gauge jobs. */
  {
    uint64_t Gpu;
    Model.Pmic[0x1520U]=0x1234U;
    CHECK(BeginRead(0x1520U,&Gpu)==MtkPmicBrokerResultInProgress);
    CHECK(MtkPmicBrokerBlocksUfs(&Core));
    CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeRead,Lease,0x0D8AU,0,0,NULL)==
          MtkPmicBrokerResultBusy);
    CHECK(DriveToTerminal(Gpu,&Reply)==MtkPmicBrokerResultSuccess && Reply.Value==0x1234U);
    CHECK(Ack(Gpu)==MtkPmicBrokerResultSuccess && Core.GaugeLeaseToken==Lease);
  }
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeRead,Lease+1U,0x0D8AU,0,0,NULL)==
        MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeRead,Lease,0x91CU,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x0D8AU,1,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x0D0AU,2,0,NULL)==
        MtkPmicBrokerResultInvalid);

  Model.Pmic[0x0D0AU]=0U;
  GaugeJob(MtkPmicBrokerBeginGaugeRead,Lease,0x0D0AU,0,
           MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==0U);
  Model.Pmic[0x0D8AU]=0xA55AU;
  GaugeJob(MtkPmicBrokerBeginGaugeRead,Lease,0x0D8AU,0,
           MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==0xA55AU);

  GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x0D0AU,1U,
           MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Model.Pmic[0x0D0AU]==1U);
  Model.Pmic[0x0D0AU]=0x8001U;
  GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x0D0AU,0x8008U,
           MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Model.Pmic[0x0D0AU]==0x8008U);
  Model.Pmic[0x0D0AU]=8U;
  GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x0D0AU,0U,
           MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Model.Pmic[0x0D0AU]==0U);

  for (uint32_t Row=0x3EU;Row<0x50U;Row++) {
    if (Row>=0x40U && Row<=0x4AU && !(Row&1U)) {
      GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x038AU,Row,MtkPmicBrokerResultSuccess,&Reply);
      CHECK(Model.Pmic[0x038AU]==Row);
    } else {
      CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x038AU,Row,0,NULL)==
            MtkPmicBrokerResultInvalid);
    }
  }
  for (uint32_t Bit=0;Bit<16;Bit++) {
    uint32_t Trigger=1U<<Bit;
    if (Bit>=8 && Bit<=10) {
      uint32_t Output=0x10D4U+2U*(Bit-8U);
      for (unsigned Repeat=0;Repeat<2;Repeat++) {
        uint32_t Before=Model.WriteCommandEffects;
        GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x110AU,Trigger,MtkPmicBrokerResultSuccess,&Reply);
        CHECK(Model.WriteCommandEffects>Before && Model.Pmic[0x110AU]==Trigger);
      }
      Model.Pmic[Output]=0x8000U|Bit;
      GaugeJob(MtkPmicBrokerBeginGaugeRead,Lease,Output,0,MtkPmicBrokerResultSuccess,&Reply);
      CHECK(Reply.Value==(0x8000U|Bit));
      CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,Output,Trigger,0,NULL)==
            MtkPmicBrokerResultInvalid);
    } else {
      CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x110AU,Trigger,0,NULL)==
            MtkPmicBrokerResultInvalid);
    }
  }
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x110AU,0x300U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x110AU,0U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  static const struct {uint32_t Output,Request,Raw;} Adc[]={
    {0x1088U,1U,0x9234U}, {0x108EU,8U,0x85ABU}, {0x1090U,16U,0x89CDU}
  };
  for (uint32_t Index=0;Index<sizeof(Adc)/sizeof(Adc[0]);++Index) {
    GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,Adc[Index].Request,
             MtkPmicBrokerResultSuccess,&Reply);
    CHECK(Model.Pmic[0x1108U]==Adc[Index].Request && Reply.Value==Adc[Index].Request);
    /* Repeat write of the same trigger bit must still write hardware (W1T). */
    uint32_t CommandsBefore=Model.WriteCommandEffects;
    GaugeJob(MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,Adc[Index].Request,
             MtkPmicBrokerResultSuccess,&Reply);
    CHECK(Model.WriteCommandEffects>CommandsBefore && Reply.Value==Adc[Index].Request);
    Model.Pmic[Adc[Index].Output]=Adc[Index].Raw;
    GaugeJob(MtkPmicBrokerBeginGaugeRead,Lease,Adc[Index].Output,0,
             MtkPmicBrokerResultSuccess,&Reply);
    CHECK(Reply.Value==Adc[Index].Raw);
  }
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeRead,Lease,0x108AU,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeRead,Lease,0x1092U,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,0U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,2U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,9U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerBeginGaugeWrite,Lease,0x1108U,0x8001U,0,NULL)==
        MtkPmicBrokerResultInvalid);

  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease+1U,0,0,0,NULL)==
        MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(!Core.GaugeLeaseToken && !MtkPmicBrokerBlocksUfs(&Core));
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Lease,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(1U,MtkPmicBrokerBeginRead,0,0x0D8AU,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
}

static const uint16_t AudioVersion=MTK_PMIC_BROKER_VERSION_AUDIO;
static const uint16_t AudioDuplexVersion=MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX;

static uint64_t
AcquireAudioLeaseVersion(uint16_t Version)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(Version,MtkPmicBrokerAcquireAudioLease,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(Reply.State==MtkPmicBrokerStateDone && Reply.Generation!=0U && !Reply.Address);
  uint64_t Lease=Reply.Generation;
  CHECK(AckVersion(Version,Lease)==MtkPmicBrokerResultSuccess);
  CHECK(Core.AudioLeaseToken==Lease && !MtkPmicBrokerBlocksUfs(&Core));
  return Lease;
}

static uint64_t
AcquireAudioLease(void)
{
  return AcquireAudioLeaseVersion(AudioVersion);
}

static MTK_PMIC_BROKER_RESULT
AudioJobVersion(uint16_t Version,MTK_PMIC_BROKER_OPERATION Operation,uint64_t Lease,
                uint32_t Address,uint32_t Value,MTK_PMIC_BROKER_RESULT Expected,
                MTK_PMIC_BROKER_REQUEST *Final)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  CHECK(SendVersion(Version,Operation,Lease,Address,Value,0,&Reply)==
        MtkPmicBrokerResultInProgress);
  uint64_t Job=Reply.Generation;
  MTK_PMIC_BROKER_RESULT Result=DriveVersionToTerminal(Version,Job,&Reply);
  CHECK(Result==Expected);
  if (Core.State==MtkPmicBrokerStateDone)
    CHECK(AckVersion(Version,Job)==MtkPmicBrokerResultSuccess);
  if (Final) *Final=Reply;
  return Result;
}

static MTK_PMIC_BROKER_RESULT
AudioJob(MTK_PMIC_BROKER_OPERATION Operation,uint64_t Lease,uint32_t Address,
         uint32_t Value,MTK_PMIC_BROKER_RESULT Expected,MTK_PMIC_BROKER_REQUEST *Final)
{
  return AudioJobVersion(AudioVersion,Operation,Lease,Address,Value,Expected,Final);
}

static uint32_t
AudioUpdateVersion(uint16_t Version,uint64_t Lease,uint32_t Address,uint32_t Mask,uint32_t Data)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  AudioJobVersion(Version,MtkPmicBrokerBeginAudioWrite,Lease,Address,(Mask<<16)|Data,
                  MtkPmicBrokerResultSuccess,&Reply);
  CHECK((Reply.Value&Mask)==Data);
  return Reply.Value;
}

static uint32_t
AudioUpdate(uint64_t Lease,uint32_t Address,uint32_t Mask,uint32_t Data)
{
  return AudioUpdateVersion(AudioVersion,Lease,Address,Mask,Data);
}

/* The codec uplink lease: field-scoped update_bits on an allowlist, stock
 * values only where the stock driver writes a fixed value. */
static void
TestHeadphoneFieldScope(void)
{
  const uint16_t V=MTK_PMIC_BROKER_VERSION_HEADPHONE;
  MTK_PMIC_BROKER_REQUEST R;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&R)==MtkPmicBrokerResultSuccess &&
        R.Flags==MTK_PMIC_BROKER_CAP_HEADPHONE);
  CHECK(SendVersion(V,MtkPmicBrokerAcquireAudioLease,0,0,0,0,&R)==MtkPmicBrokerResultSuccess);
  uint64_t Lease=R.Generation;
  CHECK(AckVersion(V,Lease)==MtkPmicBrokerResultSuccess && Core.AudioLeaseVersion==V);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerAcquireAudioLease,0,0,0,0,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioWrite,Lease,0x2288,0x10001,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioRead,Lease,0x239a,0,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioWrite,Lease,0x2408,0x30003000,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioWrite,Lease,0x223e,0x01ff002b,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioWrite,Lease,0x242a,0xffff0000,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(!Model.WriteCommandEffects);
  Model.Pmic[0x2408]=0x4000;
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioWrite,Lease,0x2408,0x0f000a00,0,&R)==MtkPmicBrokerResultInProgress);
  uint64_t Job=R.Generation;
  CHECK(DriveVersionToTerminal(V,Job,&R)==MtkPmicBrokerResultSuccess && R.Value==0x4a00);
  CHECK(AckVersion(V,Job)==MtkPmicBrokerResultSuccess && Model.Pmic[0x2408]==0x4a00);
  CHECK(SendVersion(V,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(V,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
  uint64_t Capture=AcquireAudioLease();
  CHECK(Capture>Lease);
  CHECK(SendVersion(V,MtkPmicBrokerAcquireAudioLease,0,0,0,0,NULL)==MtkPmicBrokerResultBusy);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Capture,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestAudioDuplexLeaseAndFieldScope(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  const uint16_t V=AudioDuplexVersion;
  ResetHarness();
  CHECK(SendVersion(V,MtkPmicBrokerQuery,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess && Reply.Flags==MTK_PMIC_BROKER_CAP_AUDIO_DUPLEX);

  uint64_t Lease=AcquireAudioLeaseVersion(V);
  CHECK(Core.AudioLeaseVersion==V);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease,0x239AU,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_HEADPHONE,MtkPmicBrokerBeginAudioRead,
                    Lease,0x2408U,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_HEADPHONE,MtkPmicBrokerReleaseAudioLease,
                    Lease,0,0,0,NULL)==MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioRead,Lease+1U,0x239AU,0,0,NULL)==
        MtkPmicBrokerResultStaleGeneration);

  /* Capture and headphone writes run under this same v12 lease. MICBIAS1's
   * VREF and low-power fields belong to v10 and survive the wired-capture bit. */
  Model.Pmic[0x239CU]=0xA564U;
  CHECK(AudioUpdateVersion(V,Lease,0x239CU,1U,1U)==0xA565U);
  CHECK((Model.Pmic[0x239CU]&0x0074U)==0x0064U);
  CHECK(Model.Pmic[0x239CU]==0xA565U);
  Model.Pmic[0x239AU]=0xA000U;
  CHECK(AudioUpdateVersion(V,Lease,0x239AU,0x0021U,0x0021U)==0xA021U);
  Model.Pmic[0x2408U]=0x4000U;
  CHECK(AudioUpdateVersion(V,Lease,0x2408U,0x0F00U,0x0A00U)==0x4A00U);

  /* Scoped RMW preserves v10's ACCDET bit and the v6-only ADC/audio bit
   * while v12 updates the headphone masks in these shared registers. */
  Model.Pmic[0x220CU]=0x8001U;
  uint32_t Updated=AudioUpdateVersion(V,Lease,0x220CU,0x0066U,0x0066U);
  CHECK(Updated==0x8067U && (Updated&1U)==1U);
  Model.Pmic[0x2422U]=0xA530U;
  uint32_t Before=Model.Pmic[0x2422U];
  Updated=AudioUpdateVersion(V,Lease,0x2422U,0x0011U,0x0001U);
  CHECK(Updated==0xA521U && ((Updated^Before)&0x0020U)==0U);
  CHECK((Updated&0x0020U)==(Before&0x0020U));

  /* v12 reads the physical register image through either allowlist. */
  AudioJobVersion(V,MtkPmicBrokerBeginAudioRead,Lease,0x239CU,0,
                  MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==Model.Pmic[0x239CU] && Reply.Value==0xA565U);
  AudioJobVersion(V,MtkPmicBrokerBeginAudioRead,Lease,0x2408U,0,
                  MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==Model.Pmic[0x2408U] && Reply.Value==0x4A00U);

  static const struct {uint32_t Address,Value;} Refused[]={
    {0x2408U,(0x0500U<<16)|0x0500U}, /* short-circuit controls */
    {0x239CU,(0x0074U<<16)|0x0064U}, /* v10 VREF and low-power fields */
    {0x239CU,(0x0002U<<16)|0x0002U},
    {0x1108U,(0xFFFFU<<16)|0x0001U}, /* ADC request */
    {0x038AU,(0xFFFFU<<16)|0x00E6U}, /* ACCDET trim row */
    {0x248CU,(0x0F9FU<<16)|0x0800U}, /* headphone gain/trim */
    {0x223EU,(0x01FFU<<16)|0x002DU}, /* NCP divider must be stock */
    {0x23A0U,(1U<<16)|1U},            /* read-only ADC status */
    {0x2292U,(0x0002U<<16)|0U},       /* unowned testmodel field */
    {0x250AU,(0xFFFFU<<16)|1U}        /* ACCDET state/config */
  };
  unsigned Writes=Model.WriteCommandEffects;
  for (unsigned Index=0;Index<sizeof(Refused)/sizeof(Refused[0]);++Index)
    CHECK(SendVersion(V,MtkPmicBrokerBeginAudioWrite,Lease,Refused[Index].Address,
                      Refused[Index].Value,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(Model.WriteCommandEffects==Writes);

  CHECK(SendVersion(V,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,NULL)==
        MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioRead,Lease,0x239AU,0,0,NULL)==
        MtkPmicBrokerResultWrongState);

  uint64_t Capture=AcquireAudioLeaseVersion(AudioVersion);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioRead,Capture,0x239AU,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(V,MtkPmicBrokerReleaseAudioLease,Capture,0,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Capture,0,0,0,NULL)==
        MtkPmicBrokerResultSuccess);

  uint64_t Headphone=AcquireAudioLeaseVersion(MTK_PMIC_BROKER_VERSION_HEADPHONE);
  CHECK(SendVersion(V,MtkPmicBrokerBeginAudioRead,Headphone,0x2408U,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(V,MtkPmicBrokerReleaseAudioLease,Headphone,0,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_HEADPHONE,MtkPmicBrokerReleaseAudioLease,
                    Headphone,0,0,0,NULL)==MtkPmicBrokerResultSuccess);
}

static void
TestAudioLeaseAndFieldScope(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerQuery,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess && Reply.Flags==MTK_PMIC_BROKER_CAP_AUDIO_LEASE);
  /* Older wire versions do not reach the audio operations. */
  for (uint16_t Version=1U;Version<AudioVersion;++Version)
    CHECK(SendVersion(Version,MtkPmicBrokerAcquireAudioLease,0,0,0,0,NULL)==
          MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginRead,0,0x1520U,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,1U,0x23A0U,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerAcquireAudioLease,0,0,0,1,NULL)==
        MtkPmicBrokerResultBusy && !Core.AudioLeaseToken);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerAcquireAudioLease,0,0x2388U,0,0,NULL)==
        MtkPmicBrokerResultInvalid && !Core.AudioLeaseToken);

  uint64_t Lease=AcquireAudioLease();
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerAcquireAudioLease,0,0,0,0,NULL)==
        MtkPmicBrokerResultBusy && Core.AudioLeaseToken==Lease);
  /* The audio lease and the gauge lease own disjoint fields. */
  uint64_t Gauge=AcquireGaugeLease();
  CHECK(Core.AudioLeaseToken==Lease && Core.GaugeLeaseToken==Gauge);

  CHECK(MtkPmicBrokerAudioAddressAllowed(0x2388U) && MtkPmicBrokerAudioAddressAllowed(0x23A0U) &&
        MtkPmicBrokerAudioAddressAllowed(0x07ACU) && MtkPmicBrokerAudioAddressAllowed(0x1AC4U) &&
        !MtkPmicBrokerAudioAddressAllowed(0x1508U) && !MtkPmicBrokerAudioAddressAllowed(0x0D8AU) &&
        !MtkPmicBrokerAudioAddressAllowed(0x23A2U) && !MtkPmicBrokerAudioAddressAllowed(0x00D8U));
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease+1U,0x23A0U,0,0,NULL)==
        MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease,0x91CU,0,0,NULL)==
        MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease,0x23A0U,1U,0,NULL)==
        MtkPmicBrokerResultInvalid);
  Model.Pmic[0x23A0U]=0x0A0BU;
  AudioJob(MtkPmicBrokerBeginAudioRead,Lease,0x23A0U,0,MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==0x0A0BU);
  /* Another client's job holds WACS: audio waits with its lease kept. */
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease,0x23A0U,0,1,&Reply)==
        MtkPmicBrokerResultBusy && Reply.Generation==Lease && Core.State==MtkPmicBrokerStateIdle);

  static const struct {uint32_t Address,Value;} Refused[]={
    {0x1508U,(1U<<16)|1U},          /* not an audio field */
    {0x23A0U,(1U<<16)|1U},          /* read-only status */
    {0x07ACU,(1U<<16)|1U},          /* DCXO: only RG_XO_AUDIO_EN_M */
    {0x07ACU,(0x2000U<<16)|0x2001U},/* data outside the mask */
    {0x07ACU,0U},                   /* empty mask */
    {0x0030U,(0x0FF0U<<16)|0U},     /* pad schmitt is set only */
    {0x1AC4U,(1U<<16)|0U},          /* always-on VAUD28 is never disabled */
    {0x0088U,(0xF000U<<16)|0x1000U},/* MISO directions only to input */
    {0x0088U,(0x0F00U<<16)|0U},     /* MOSI directions are not ours */
    {0x00DEU,(0xFFFFU<<16)|0x0248U},/* MISO modes: 0 or 0x0249 only */
    {0x00DEU,(0x0FFFU<<16)|0x0249U},
    {0x22CCU,(0xFFFFU<<16)|0x3100U},/* PAD_TOP: TX byte only */
    {0x22CCU,(0xFF00U<<16)|0x3800U},
    {0x22B4U,(0xFFFFU<<16)|0x0001U},/* protocol 1 only */
    {0x239AU,(0xFFFFU<<16)|0x0071U},/* MICBIAS0 1.9 V or off */
    {0x239CU,(1U<<16)|1U},          /* MICBIAS1 off only */
    {0x2388U,(0x0002U<<16)|0x0002U},/* DCC enable is not used */
    {0x2292U,(0x0040U<<16)|0U},     /* AUDIO_TOP_CON0 DAC/testmodel bits */
    {0x2292U,(0x0010U<<16)|0x0010U},/* AUDIO_TOP_CON0 has no bit 4 */
    {0x2424U,(0xFFFFU<<16)|0x2500U},
  };
  for (unsigned Index=0;Index<sizeof(Refused)/sizeof(Refused[0]);++Index)
    CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioWrite,Lease,
                      Refused[Index].Address,Refused[Index].Value,0,NULL)==
          MtkPmicBrokerResultInvalid);
  CHECK(Model.WriteCommandEffects==0U);

  /* Masked update keeps every other bit of a shared register. */
  Model.Pmic[0x07ACU]=0x5A5AU;
  CHECK(AudioUpdate(Lease,0x07ACU,0x2000U,0x2000U)==0x7A5AU && Model.Pmic[0x07ACU]==0x7A5AU);
  unsigned Writes=Model.WriteCommandEffects;
  CHECK(AudioUpdate(Lease,0x07ACU,0x2000U,0x2000U)==0x7A5AU && Model.WriteCommandEffects==Writes);
  CHECK(AudioUpdate(Lease,0x07ACU,0x2000U,0U)==0x5A5AU && Model.Pmic[0x07ACU]==0x5A5AU);
  Model.Pmic[0x0088U]=0xF0F0U;
  CHECK(AudioUpdate(Lease,0x0088U,0xF000U,0U)==0x00F0U);
  Model.Pmic[0x00DEU]=0xF000U;
  CHECK(AudioUpdate(Lease,0x00DEU,0xFFFFU,0x0249U)==0x0249U);
  CHECK(AudioUpdate(Lease,0x00DEU,0xFFFFU,0U)==0U);
  Model.Pmic[0x22CCU]=0x0031U;
  CHECK(AudioUpdate(Lease,0x22CCU,0xFF00U,0x3100U)==0x3131U);
  CHECK(AudioUpdate(Lease,0x22CCU,0xFF00U,0x3000U)==0x3031U);
  Model.Pmic[0x239AU]=0x1234U;
  CHECK(AudioUpdate(Lease,0x239AU,0xFF00U,0U)==0x0034U);
  CHECK(AudioUpdate(Lease,0x239AU,0x00FFU,0x0021U)==0x0021U);
  Model.Pmic[0x1AC4U]=0x0000U;
  CHECK(AudioUpdate(Lease,0x1AC4U,1U,1U)==1U);
  Model.Pmic[0x0030U]=0x000FU;
  CHECK(AudioUpdate(Lease,0x0030U,0x0FF0U,0x0FF0U)==0x0FFFU);
  Model.Pmic[0x2388U]=0x0002U;
  CHECK(AudioUpdate(Lease,0x2388U,0xF8FDU,0U)==0x0002U);
  CHECK(AudioUpdate(Lease,0x2388U,0x0700U,0x0400U)==0x0402U);

  /* A write that does not land is reported, not retried. */
  Model.IgnoreWriteAddress=0x2394U;
  Model.Pmic[0x2394U]=0U;
  Writes=Model.WriteCommandEffects;
  AudioJob(MtkPmicBrokerBeginAudioWrite,Lease,0x2394U,(1U<<16)|1U,
           MtkPmicBrokerResultIoError,&Reply);
  CHECK(Model.WriteCommandEffects==Writes+1U && Model.Pmic[0x2394U]==0U &&
        Core.State==MtkPmicBrokerStateIdle && Core.AudioLeaseToken==Lease);
  Model.IgnoreWriteAddress=0U;

  /* The WACS gate refuses an audio command outside an executing audio job. */
  CHECK(!MtkPmicBrokerWacsWriteAllowed(&Core,0x880U,0x20002388U));
  CHECK(!MtkPmicBrokerWacsWriteAllowed(&Core,0x884U,0x0400U));

  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease+1U,0,0,0,NULL)==
        MtkPmicBrokerResultStaleGeneration);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,1,NULL)==
        MtkPmicBrokerResultBusy && Core.AudioLeaseToken==Lease);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess && !Core.AudioLeaseToken);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerReleaseAudioLease,Lease,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(AudioVersion,MtkPmicBrokerBeginAudioRead,Lease,0x23A0U,0,0,NULL)==
        MtkPmicBrokerResultWrongState);
  CHECK(Core.GaugeLeaseToken==Gauge);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Gauge,0,0,0,NULL)==
        MtkPmicBrokerResultSuccess);
  uint64_t Again=AcquireAudioLease();
  CHECK(Again!=Lease && !Core.AudioReleasedToken);
}

/* Each lease owns disjoint PMIC fields. The battery's gauge lease must be
 * obtainable while the button driver holds its key lease for its lifetime,
 * and the key path must keep working while a gauge sample is in progress. */
static void
TestGaugeLeaseBesideKeyLease(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  ResetHarness();
  Model.Pmic[0x910]=0xA0U;
  uint64_t Key=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  CHECK(Core.KeyLeaseState!=0U && Model.Pmic[0x910]==0xA5U);
  uint64_t Gauge=AcquireGaugeLease();
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerAcquireGaugeLease,0,0,0,0,NULL)==
        MtkPmicBrokerResultBusy);
  CHECK(Core.GaugeLeaseToken==Gauge);
  Model.Pmic[0x0D8AU]=0x0123U;
  GaugeJob(MtkPmicBrokerBeginGaugeRead,Gauge,0x0D8AU,0,MtkPmicBrokerResultSuccess,&Reply);
  CHECK(Reply.Value==0x0123U);
  /* A key event between gauge jobs is captured and acknowledged normally. */
  Model.Pmic[0x19e]=4U;Model.Pmic[0x91c]=1U;Model.Pmic[0x28]=2U;
  uint64_t Snap=V2Job(MtkPmicBrokerBeginKeySnapshot,Key,MtkPmicBrokerResultSuccess);
  CHECK(Core.KeySnapshotValid && Core.KeySnapshotToken==Snap && Core.GaugeLeaseToken==Gauge);
  V2Job(MtkPmicBrokerAckKeySnapshot,Snap,MtkPmicBrokerResultSuccess);
  CHECK(!Core.KeySnapshotValid && Model.Pmic[0x91c]==0U);
  CHECK(SendVersion(GaugeVersion,MtkPmicBrokerReleaseGaugeLease,Gauge,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  CHECK(!Core.GaugeLeaseToken && Core.KeyLeaseToken==Key);
  V2Job(MtkPmicBrokerReleaseKeyLease,Key,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x910]==0xA0U && !MtkPmicBrokerBlocksUfs(&Core));
}

/* Windows steps a job with one PRM call per poll and can be descheduled
 * between calls for a clock tick (15.6 ms) or more. A transfer that finished
 * meanwhile must complete; only a channel still not ready may time out. */
static void
TestLateStepIsNotTimeout(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  uint64_t Generation;
  ResetHarness();
  Model.TimeIncrement=15625U;
  Model.Pmic[0x1520U]=0x5AA5U;
  CHECK(BeginRead(0x1520U,&Generation)==MtkPmicBrokerResultInProgress);
  CHECK(DriveToTerminal(Generation,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.Value==0x5AA5U && Ack(Generation)==MtkPmicBrokerResultSuccess);
  CHECK(BeginWrite(0x1508U,1U,&Generation)==MtkPmicBrokerResultInProgress);
  CHECK(DriveToTerminal(Generation,NULL)==MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1508U]==1U && Ack(Generation)==MtkPmicBrokerResultSuccess);
  /* A channel that is still not ready after the budget times out and
   * faults closed. */
  Model.HoldReadValid=1;
  CHECK(BeginRead(0x1520U,&Generation)==MtkPmicBrokerResultInProgress);
  CHECK(DriveToTerminal(Generation,NULL)==MtkPmicBrokerResultTimeout);
  CHECK(Core.State==MtkPmicBrokerStateFault && MtkPmicBrokerBlocksUfs(&Core));
}

/* pwrap_wait_for_state (mtk-pmic-wrap.c) polls through every other state, the
 * idle one included, for 50 ms. */
static void
TestStockPwrapWait(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  uint64_t Generation;
  for (int Idle=0;Idle<2;++Idle) {
    ResetHarness();
    Model.IdleUntilValid=Idle;
    Model.DelayValidPolls=12U;
    Model.Pmic[0x1520U]=0x5AA5U;
    CHECK(BeginRead(0x1520U,&Generation)==MtkPmicBrokerResultInProgress);
    CHECK(Step(Generation,0,NULL)==MtkPmicBrokerResultInProgress && Model.CommandAttempts==1U);
    Model.TimeIncrement=4000U; /* 48 ms */
    for (unsigned Poll=0;Poll<11U;++Poll)
      CHECK(Step(Generation,0,&Reply)==MtkPmicBrokerResultInProgress &&
            Reply.State==MtkPmicBrokerStatePending);
    CHECK(DriveToTerminal(Generation,&Reply)==MtkPmicBrokerResultSuccess && Reply.Value==0x5AA5U);
    CHECK(Model.CommandAttempts==1U && Ack(Generation)==MtkPmicBrokerResultSuccess);
  }
  /* By time alone, however often the status was read in it: for the owner
   * and for the calls that finish a job it left. */
  for (int Left=0;Left<2;++Left) {
    ResetHarness();
    Model.DelayValidPolls=12000U;
    Model.Pmic[0x1520U]=0x5AA5U;
    CHECK(BeginRead(0x1520U,&Generation)==MtkPmicBrokerResultInProgress);
    CHECK(Step(Generation,0,NULL)==MtkPmicBrokerResultInProgress);
    if (Left) Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
    while (Left?MtkPmicBrokerService(&Core,&Io,0):
                Step(Generation,0,NULL)==MtkPmicBrokerResultInProgress);
    CHECK(Model.StatusReads>=12000U && Model.CommandAttempts==1U);
    CHECK(Step(Generation,0,&Reply)==MtkPmicBrokerResultSuccess && Reply.Value==0x5AA5U);
  }
}

/* An owner that stops calling (lost reply, driver timeout, unloaded) must
 * not hold the journal, UFS or RTC for the rest of the boot. */
static void
TestStaleOwnerTakeover(void)
{
  MTK_PMIC_BROKER_REQUEST Reply;
  uint64_t Left,Next;
  unsigned Commands;

  /* A pending read with its command already out is finished, not replayed. */
  ResetHarness();
  Model.Pmic[0x1520U]=0x1234U;
  Model.Pmic[0x1508U]=0U;
  CHECK(BeginRead(0x1520U,&Left)==MtkPmicBrokerResultInProgress);
  CHECK(Step(Left,0,NULL)==MtkPmicBrokerResultInProgress);
  Commands=Model.CommandAttempts;
  CHECK(Commands==1U && MtkPmicBrokerBlocksUfs(&Core));
  /* A live owner keeps its job. */
  CHECK(BeginWrite(0x1508U,1U,NULL)==MtkPmicBrokerResultBusy);
  CHECK(Core.Generation==Left && Core.State==MtkPmicBrokerStatePending);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  CHECK(BeginWrite(0x1508U,1U,&Next)==MtkPmicBrokerResultInProgress);
  CHECK(Next==Left+1U && Model.CommandAttempts==Commands && Model.ClearAttempts==1U);
  CHECK(DriveToTerminal(Next,NULL)==MtkPmicBrokerResultSuccess && Ack(Next)==MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x1508U]==1U);
  /* The owner's late Step and Ack get its own result. */
  CHECK(Step(Left,0,&Reply)==MtkPmicBrokerResultSuccess);
  CHECK(Reply.State==MtkPmicBrokerStateDone && Reply.Generation==Left &&
        Reply.Address==0x1520U && Reply.Value==0x1234U);
  CHECK(Ack(Left)==MtkPmicBrokerResultSuccess);
  CHECK(Send(MtkPmicBrokerAck,Left,0,0,0,&Reply)==MtkPmicBrokerResultSuccess &&
        Reply.State==MtkPmicBrokerStateIdle && Reply.Value==0x1234U);
  CHECK(StepVersion(2U,Left,0,NULL)==MtkPmicBrokerResultWrongState);

  /* One call drives a left job for about 50 us; the next goes on from there. */
  ResetHarness();
  Model.Pmic[0x1508U]=0U;
  CHECK(BeginWrite(0x1508U,1U,&Left)==MtkPmicBrokerResultInProgress);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  Model.TimeIncrement=20U;
  Commands=1U;
  for (uint64_t Start=Model.TimeUs; MtkPmicBrokerService(&Core,&Io,0); Start=Model.TimeUs) {
    CHECK(Model.TimeUs-Start<=100U && ++Commands<20U);
  }
  CHECK(Commands>1U && Model.Pmic[0x1508U]==1U && Model.WriteCommandEffects==1U);
  CHECK(Step(Left,0,&Reply)==MtkPmicBrokerResultSuccess && Reply.Value==1U);

  /* The settle time of a left job is not waited out inside a call. */
  ResetHarness();
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS,MtkPmicBrokerBeginModemBootRails,
                    0,0,0,0,NULL)==MtkPmicBrokerResultInProgress);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  CHECK(MtkPmicBrokerService(&Core,&Io,0) && Model.Pmic[0x15A6U]==52U);
  uint64_t Settle=Model.TimeUs;
  CHECK(MtkPmicBrokerService(&Core,&Io,0) && Model.TimeUs-Settle<5U && !Model.Pmic[0x1BF8U]);
  Model.TimeUs+=2000U;
  CHECK(!MtkPmicBrokerService(&Core,&Io,0) && Model.Pmic[0x1BF8U]==52U);

  /* A Done job nobody acknowledged is retired; a late Ack still succeeds. */
  ResetHarness();
  Model.Pmic[0x1520U]=0x55U;
  CHECK(BeginRead(0x1520U,&Left)==MtkPmicBrokerResultInProgress);
  CHECK(DriveToTerminal(Left,NULL)==MtkPmicBrokerResultSuccess);
  CHECK(BeginRead(0x1520U,NULL)==MtkPmicBrokerResultBusy);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  CHECK(BeginRead(0x1520U,&Next)==MtkPmicBrokerResultInProgress && Next==Left+1U);
  CHECK(Ack(Left)==MtkPmicBrokerResultSuccess);
  CHECK(Core.Generation==Next && Core.State==MtkPmicBrokerStatePending);

  /* A faulted job is closed once the channel is idle; its leftover
   * response is cleared as stock pwrap_leave_fsm_vldclr does. */
  ResetHarness();
  CHECK(BeginRead(0x1520U,&Left)==MtkPmicBrokerResultInProgress);
  CHECK(Step(Left,0,NULL)==MtkPmicBrokerResultInProgress);
  CHECK(Model.Fsm==6U);
  Model.FailReadOffset=WACS_RDATA;
  Model.FailReadOnce=1;
  CHECK(Step(Left,0,NULL)==MtkPmicBrokerResultIoError && Core.State==MtkPmicBrokerStateFault);
  CHECK(BeginRead(0x1520U,NULL)==MtkPmicBrokerResultBusy && Model.ClearAttempts==0U);
  CHECK(MtkPmicBrokerService(&Core,&Io,0) && Model.ClearAttempts==0U);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  CHECK(MtkPmicBrokerService(&Core,&Io,1)); /* a UFS response is never touched */
  CHECK(Model.ClearAttempts==0U);
  CHECK(!MtkPmicBrokerService(&Core,&Io,0));
  CHECK(Model.ClearAttempts==1U && Model.Fsm==0U && Core.State==MtkPmicBrokerStateIdle);
  CHECK(Model.CommandAttempts==1U);
  CHECK(Step(Left,0,&Reply)==MtkPmicBrokerResultIoError);
  CHECK(Reply.State==MtkPmicBrokerStateDone && Reply.Generation==Left);
  CHECK(Ack(Left)==MtkPmicBrokerResultSuccess);
  CHECK(BeginRead(0x1520U,&Next)==MtkPmicBrokerResultInProgress);
  CHECK(DriveToTerminal(Next,NULL)==MtkPmicBrokerResultSuccess && Ack(Next)==MtkPmicBrokerResultSuccess);

  /* The owner closes its own fault: Busy (not run) while WACS2 is busy. */
  ResetHarness();
  Model.HoldReadValid=1;
  CHECK(BeginRead(0x1520U,&Left)==MtkPmicBrokerResultInProgress);
  Model.TimeIncrement=30000U;
  CHECK(DriveToTerminal(Left,NULL)==MtkPmicBrokerResultTimeout);
  Model.TimeIncrement=1U;
  CHECK(Send(MtkPmicBrokerAck,Left,0,0,0,&Reply)==MtkPmicBrokerResultBusy);
  CHECK(Reply.State==MtkPmicBrokerStateIdle && Reply.Generation==Left && !Reply.Address &&
        Core.State==MtkPmicBrokerStateFault);
  Model.HoldReadValid=0;
  Model.Fsm=6U;
  CHECK(Ack(Left)==MtkPmicBrokerResultSuccess && Model.Fsm==0U && Model.CommandAttempts==1U);
  CHECK(!MtkPmicBrokerBlocksUfs(&Core) && Ack(Left)==MtkPmicBrokerResultSuccess);

  /* A channel that is not ready yet before the first command is waited
   * for; it is not a fault. */
  ResetHarness();
  CHECK(BeginRead(0x1520U,&Left)==MtkPmicBrokerResultInProgress);
  Model.Fsm=2U;
  CHECK(Step(Left,0,NULL)==MtkPmicBrokerResultBusy && Core.State==MtkPmicBrokerStatePending);
  Model.Fsm=0U;
  CHECK(DriveToTerminal(Left,NULL)==MtkPmicBrokerResultSuccess && Ack(Left)==MtkPmicBrokerResultSuccess);

  /* An unacknowledged lease grant is withdrawn; its late Ack fails. */
  ResetHarness();
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_GAUGE,MtkPmicBrokerAcquireGaugeLease,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess);
  Left=Reply.Generation;
  CHECK(Core.GaugeLeaseToken==Left && Core.State==MtkPmicBrokerStateDone);
  Model.TimeUs+=MTK_PMIC_BROKER_STALE_US+1U;
  CHECK(!MtkPmicBrokerService(&Core,&Io,0));
  CHECK(!Core.GaugeLeaseToken && Core.State==MtkPmicBrokerStateIdle);
  CHECK(AckVersion(MTK_PMIC_BROKER_VERSION_GAUGE,Left)!=MtkPmicBrokerResultSuccess);
  CHECK(SendVersion(MTK_PMIC_BROKER_VERSION_GAUGE,MtkPmicBrokerAcquireGaugeLease,0,0,0,0,&Reply)==
        MtkPmicBrokerResultSuccess && Reply.Generation>Left);
  CHECK(AckVersion(MTK_PMIC_BROKER_VERSION_GAUGE,Reply.Generation)==MtkPmicBrokerResultSuccess);

  /* A key lease acquire that failed after its write leaves the bits to the
   * next lease, which restores them at release. */
  ResetHarness();
  Model.Pmic[0x910]=0xA0U;
  Model.FailWriteOffset=WACS_CMD;Model.FailWriteValueMatch=1;
  Model.FailWriteValue=0x20000910U;Model.FailWriteOnce=1;Model.FailAfterEffect=1;
  CHECK(SendVersion(2U,MtkPmicBrokerAcquireKeyLease,0,0,0,0,&Reply)==MtkPmicBrokerResultInProgress);
  Left=Reply.Generation;
  CHECK(DriveVersionToTerminal(2U,Left,NULL)==MtkPmicBrokerResultIoError);
  CHECK(Model.Pmic[0x910]==0xA5U);
  CHECK(AckVersion(2U,Left)==MtkPmicBrokerResultSuccess && Core.KeyLeaseState==0U);
  uint64_t Lease=V2Job(MtkPmicBrokerAcquireKeyLease,0,MtkPmicBrokerResultSuccess);
  CHECK(Core.KeyLeaseOwnedMask==5U && !Core.KeyLeaseResidualMask);
  V2Job(MtkPmicBrokerReleaseKeyLease,Lease,MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[0x910]==0xA0U);
}

static void
TestModemBootRails(void)
{
  const uint16_t Version=MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS;
  const uint32_t Vmodem=0x15A6U, Vsram=0x1BF8U;
  MTK_PMIC_BROKER_REQUEST Response;
  uint64_t Generation, FirstWrite=0;
  unsigned RailWrites=0;

  ResetHarness();
  Model.TimeIncrement=100U;
  Model.Pmic[Vmodem]=0xA928;
  Model.Pmic[Vsram]=0x8580;
  CHECK(SendVersion(Version,MtkPmicBrokerQuery,0,0,0,0,&Response)==MtkPmicBrokerResultSuccess);
  CHECK(Response.Flags==MTK_PMIC_BROKER_CAP_MODEM_BOOT_RAILS);
  CHECK(Send(MtkPmicBrokerBeginWrite,0,Vmodem,52,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(Version,MtkPmicBrokerBeginWrite,0,Vmodem,52,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,Vmodem,52,0,NULL)==MtkPmicBrokerResultInvalid);
  CHECK(Model.WriteCalls==0 && Model.ReadCalls==0);
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,1,&Response)==MtkPmicBrokerResultBusy);
  CHECK(Response.State==MtkPmicBrokerStateIdle && !Response.Address && !Response.Value);
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,0,&Response)==
        MtkPmicBrokerResultInProgress);
  Generation=Response.Generation;
  CHECK(Generation && !Response.Address && !Response.Value);
  CHECK(StepVersion(Version,Generation,1,&Response)==MtkPmicBrokerResultBusy);
  CHECK(Response.State==MtkPmicBrokerStateIdle && !Response.Address && !Response.Value);
  CHECK(DriveVersionToTerminal(Version,Generation,&Response)==MtkPmicBrokerResultSuccess);
  CHECK(Response.Generation==Generation && !Response.Address && !Response.Value);
  CHECK(Model.Pmic[Vmodem]==0xA934 && Model.Pmic[Vsram]==0x85B4);
  for (unsigned Index=0;Index<Model.TraceCount;++Index) {
    const TRACE_EVENT *Event=&Model.Trace[Index];
    if (Event->Kind!='w' || Event->Offset!=WACS_CMD) continue;
    if (Event->Value==(0x20000000U|Vmodem)) {
      CHECK(RailWrites++==0);
      FirstWrite=Event->TimeUs;
    } else if (Event->Value==(0x20000000U|Vsram)) {
      CHECK(RailWrites++==1 && Event->TimeUs>=FirstWrite+2000U);
    }
  }
  CHECK(RailWrites==2 && Model.WriteCommandEffects==2);
  CHECK(AckVersion(Version,Generation)==MtkPmicBrokerResultSuccess);

  // A failed second selector readback leaves no outstanding bus command.
  // Repeating the stock sequence skips the selector already at 825 mV.
  Model.Pmic[Vsram]=0x8580;
  Model.IgnoreWriteAddress=Vsram;
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,0,&Response)==
        MtkPmicBrokerResultInProgress);
  Generation=Response.Generation;
  CHECK(DriveVersionToTerminal(Version,Generation,&Response)==MtkPmicBrokerResultIoError);
  CHECK(Model.Pmic[Vmodem]==0xA934 && Model.Pmic[Vsram]==0x8580 && Model.WriteCommandEffects==3);
  CHECK(AckVersion(Version,Generation)==MtkPmicBrokerResultSuccess);
  Model.IgnoreWriteAddress=0;
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,0,&Response)==
        MtkPmicBrokerResultInProgress);
  Generation=Response.Generation;
  CHECK(DriveVersionToTerminal(Version,Generation,&Response)==MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[Vmodem]==0xA934 && Model.Pmic[Vsram]==0x85B4 && Model.WriteCommandEffects==4);
  CHECK(AckVersion(Version,Generation)==MtkPmicBrokerResultSuccess);

  // As md1_pmic_setting_on: a VMODEM that was not set does not keep VSRAM
  // from its voltage. The job still reports it, the next job starts clean.
  Model.Pmic[Vmodem]=0xA928;
  Model.Pmic[Vsram]=0x8580;
  Model.IgnoreWriteAddress=Vmodem;
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,0,&Response)==
        MtkPmicBrokerResultInProgress);
  Generation=Response.Generation;
  CHECK(DriveVersionToTerminal(Version,Generation,&Response)==MtkPmicBrokerResultIoError);
  CHECK(Model.Pmic[Vmodem]==0xA928 && Model.Pmic[Vsram]==0x85B4);
  CHECK(AckVersion(Version,Generation)==MtkPmicBrokerResultSuccess);
  Model.IgnoreWriteAddress=0;
  CHECK(SendVersion(Version,MtkPmicBrokerBeginModemBootRails,0,0,0,0,&Response)==
        MtkPmicBrokerResultInProgress);
  Generation=Response.Generation;
  CHECK(DriveVersionToTerminal(Version,Generation,&Response)==MtkPmicBrokerResultSuccess);
  CHECK(Model.Pmic[Vmodem]==0xA934 && Model.Pmic[Vsram]==0x85B4);
  CHECK(AckVersion(Version,Generation)==MtkPmicBrokerResultSuccess);
}

int
main(void)
{
  TestGaugeLeaseBesideKeyLease();
  TestStaleOwnerTakeover();
  TestLateStepIsNotTimeout();
  TestStockPwrapWait();
  TestAccdetConfig();
  TestAccdetState();
  TestAccdetTrim();
  TestAccdetAdc();
  TestGaugeLeaseAndRegisterScope();
  TestAudioLeaseAndFieldScope();
  TestHeadphoneFieldScope();
  TestAudioDuplexLeaseAndFieldScope();
  TestConnLease();
  TestConnBusyContract();
  TestConnVs2VoteAndFault();
  TestConnVcn28();
  TestSdPowerLease();
  TestSdPowerInheritedAndFailures();
  TestSdPowerCut();
  TestSdPowerGenerationReserve();
  TestV2LeaseCaptureAndRestore();
  TestV2SiblingAckAndProtocolGuards();
  TestV2AcceptedFailureAndCleanupReserve();
  TestWireAndInvalidRequests();
  TestKeySnapshotOrderResultAndMetadataAck();
  TestKeySnapshotSkipsAbsentGroup();
  TestKeySnapshotInvalidInputsAndBusyOwnership();
  TestKeySnapshotTimeoutAndFaultPreservation();
  TestReadAllowlistAndAck();
  TestOtherOwnerAndUnknownResponse();
  TestDelayedReadValid();
  TestWriteMasksAndReadback();
  TestAckAndGenerationRules();
  TestNoReplayAfterCommandOrClearFailure();
  TestBlocksUfsFailsClosedForCorruptJournal();
  TestUfsOwnerAndFaultBlocking();
  TestModemBootRails();
  printf("MtkPmicBrokerTest: %u checks; journal=%zu bytes\n", Checks, sizeof(Core));
  return 0;
}
