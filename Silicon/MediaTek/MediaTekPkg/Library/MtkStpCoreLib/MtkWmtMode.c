// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkWmtMode.h>

/* wmt_core_reg_rw_raw read of GEN_HCR, GEN_HVR and GEN_FVR, wmt_ic.h. */
static const unsigned char RegisterOffsets[] = {8, 0, 4};
#define REGISTER_COMMAND_BYTES 20U
#define UTC_COMMAND_BYTES 13U

/* Commands and events of wmt_ic_soc.c, filled as mt6789.c
 * consys_get_options, WMT_SOC.cfg and wmt_core.c do on this tablet. The
 * shipped wmt_drv.ko is built without CFG_WMT_FILTER_MODE_SETTING, so there
 * is no LTE coex command. RF calibration backup only serves a restore after
 * a firmware assert, which re-runs the calibration here. */
static const unsigned char QueryStp[] = {1, 4, 1, 0, 4};
static const unsigned char SetStp[] = {1, 4, 5, 0, 3, 0xdb, 0x0e, 0x68, 1};
static const unsigned char SetChipId[] = {1, 2, 5, 0, 0x11, 0x89, 0x67, 0, 0};
static const unsigned char QueryAdie[] = {1, 2, 1, 0, 0x12};
/* bt_tssi_from_wifi 3, bt_tssi_target 3776. */
static const unsigned char BtTssi[] = {1, 2, 4, 0, 0x10, 3, 0xc0, 0x0e};
/* wifi_main_ant_polarity 0, wifi_ant_swap_ant_sel_gpio 2. */
static const unsigned char AntennaSwap[] = {1, 0x14, 4, 0, 7, 2, 0, 2};
static const unsigned char Calibration[] = {1, 0x14, 1, 0, 1};
static const unsigned char CoexBtCtrl[] = {1, 0x10, 4, 0, 0x1e, 0, 0, 0};
static const unsigned char CoexOppRatio[] = {1, 0x10, 4, 0, 0x1f, 0, 0, 0};
static const unsigned char CoexScanRatio[] = {1, 0x10, 4, 0, 0x20, 0, 0, 0};
static const unsigned char FmStrap[] = {1, 5, 2, 0, 2, 2};
static const unsigned char BlankStatus[] = {1, 0xf0, 2, 0, 3, 1};

static const unsigned char MandatoryEvent[] = {2, 4, 6, 0, 0, 4, 0x11, 0, 0, 0};
static const unsigned char SetStpEvent[] = {2, 4, 2, 0, 0, 3};
static const unsigned char FullEvent[] = {2, 4, 6, 0, 0, 4, 0xdb, 0x0e, 0x68, 1};
static const unsigned char ChipIdEvent[] = {2, 2, 1, 0, 0};
/* The header announces nine bytes; stock reads and compares these five. */
static const unsigned char AdieEvent[] = {2, 2, 5, 0, 0};
static const unsigned char CoexEvent[] = {2, 0x10, 1, 0, 0};
static const unsigned char AntennaEvent[] = {2, 0x14, 2, 0, 0, 7};
static const unsigned char CalibrationEvent[] = {2, 0x14, 2, 0, 0, 1};
static const unsigned char FmStrapEvent[] = {2, 5, 2, 0, 0, 2};
static const unsigned char UtcEvent[] = {2, 0xf0, 2, 0, 2, 0};
static const unsigned char BlankEvent[] = {2, 0xf0, 2, 0, 3, 0};

/* OnFail is the stage stock goes on with after a failed step. */
#define FATAL 0xffU
#define STEP(Command, Event, DelayMs, Attempts, OnFail) \
  {Command, Event, sizeof(Command), sizeof(Event), DelayMs, Attempts, OnFail}
static const struct {
  const unsigned char *Command, *Event;
  unsigned char CommandLength, EventLength, DelayMs, Attempts, OnFail;
} Steps[] = {
  [MtkWmtModeQueryMandatory] = STEP(QueryStp, MandatoryEvent, 0, 1, FATAL),
  [MtkWmtModeSetFull] = STEP(SetStp, SetStpEvent, 0, 1, FATAL),
  [MtkWmtModeQueryFull] = STEP(QueryStp, FullEvent, 10, 1, FATAL),
  [MtkWmtModeSetChipId] = STEP(SetChipId, ChipIdEvent, 0, 1, MtkWmtModeQueryAdie),
  [MtkWmtModeQueryAdie] = STEP(QueryAdie, AdieEvent, 0, 2, FATAL),
  [MtkWmtModeBtTssi] = STEP(BtTssi, ChipIdEvent, 0, 1, MtkWmtModeAntennaSwap),
  [MtkWmtModeAntennaSwap] = STEP(AntennaSwap, AntennaEvent, 0, 1, MtkWmtModeCalibration),
  [MtkWmtModeCalibration] = STEP(Calibration, CalibrationEvent, 0, 1, FATAL),
  /* One script: its first failure ends it. */
  [MtkWmtModeCoexBtCtrl] = STEP(CoexBtCtrl, CoexEvent, 0, 1, MtkWmtModeFmStrap),
  [MtkWmtModeCoexOppRatio] = STEP(CoexOppRatio, CoexEvent, 0, 1, MtkWmtModeFmStrap),
  [MtkWmtModeCoexScanRatio] = STEP(CoexScanRatio, CoexEvent, 0, 1, MtkWmtModeFmStrap),
  [MtkWmtModeFmStrap] = STEP(FmStrap, FmStrapEvent, 0, 1, FATAL),
  [MtkWmtModeUtcSync] = {0, UtcEvent, UTC_COMMAND_BYTES, sizeof(UtcEvent), 0, 1, MtkWmtModeBlankStatus},
  [MtkWmtModeBlankStatus] = STEP(BlankStatus, BlankEvent, 0, 1, MtkWmtModeReady),
};

static void Put32(unsigned char *Data, uint32_t Value)
{
  for (unsigned I = 0; I < 4; ++I) Data[I] = (unsigned char)(Value >> (8 * I));
}

static uint32_t Get32(const unsigned char *Data)
{
  return (uint32_t)Data[0] | ((uint32_t)Data[1] << 8) |
         ((uint32_t)Data[2] << 16) | ((uint32_t)Data[3] << 24);
}

static MTK_WMT_STATUS Fail(MTK_WMT_MODE *Mode, MTK_WMT_STATUS Failure)
{
  Mode->Failure = Failure;
  return Failure;
}

static MTK_WMT_STATUS Enter(MTK_WMT_MODE *Mode, unsigned Stage, uint64_t NowMs)
{
  if (Stage != (unsigned)Mode->Stage) Mode->Attempts = 0;
  Mode->Stage = (MTK_WMT_MODE_STAGE)Stage;
  Mode->Sent = Mode->ReplyBytes = 0;
  Mode->Reply = MtkWmtOk;
  Mode->SinceMs = NowMs;
  return MtkWmtPending;
}

/* wmt_core_init_script_retry: only the A-die query has a second attempt. */
static MTK_WMT_STATUS StepFailed(MTK_WMT_MODE *Mode, MTK_WMT_STATUS Failure, uint64_t NowMs)
{
  if (Mode->Stage < MtkWmtModeQueryMandatory) return Fail(Mode, Failure);
  if (Mode->Attempts < Steps[Mode->Stage].Attempts) return Enter(Mode, Mode->Stage, NowMs);
  if (Steps[Mode->Stage].OnFail == FATAL) return Fail(Mode, Failure);
  Mode->FailedSteps |= 1U << Mode->Stage;
  return Enter(Mode, Steps[Mode->Stage].OnFail, NowMs);
}

MTK_WMT_STATUS MtkWmtModeInit(MTK_WMT_MODE *Mode, void *Context,
  MTK_STP_WRITE WriteMandatory, MTK_STP_WRITE WriteFull, uint64_t NowMs, uint64_t UtcUs)
{
  if (!Mode || !WriteMandatory || !WriteFull) return MtkWmtInvalid;
  MtkStpDecoderInit(&Mode->Decoder, MTK_STP_BTIF_MANDATORY);
  MtkStpFullInit(&Mode->Link, Context, WriteFull);
  Mode->Context = Context;
  Mode->WriteMandatory = WriteMandatory;
  Mode->StartMs = NowMs;
  Mode->UtcUs = UtcUs;
  Mode->ChipId = Mode->HardwareVersion = Mode->FirmwareVersion = 0;
  Mode->Failure = MtkWmtOk;
  Mode->FailedSteps = 0;
  Mode->Attempts = 0;
  return Enter(Mode, MtkWmtModeReadChipId, NowMs);
}

static MTK_STP_STATUS SendMandatory(MTK_WMT_MODE *Mode,
  const unsigned char *Command, unsigned Length)
{
  unsigned char Wire[REGISTER_COMMAND_BYTES + 6];
  unsigned Encoded, Written = 0;
  MTK_STP_STATUS Status = MtkStpEncode(MTK_STP_BTIF_MANDATORY,
    MTK_STP_WMT_CHANNEL, Command, Length, Wire, sizeof(Wire), &Encoded);
  if (Status != MtkStpOk) return Status;
  Status = Mode->WriteMandatory(Mode->Context, Wire, Encoded, &Written);
  if ((Status == MtkStpOk && Written != Encoded) ||
      (Status == MtkStpFull && Written)) return MtkStpIoError;
  return Status;
}

static MTK_STP_STATUS Send(MTK_WMT_MODE *Mode, uint64_t NowMs)
{
  if (Mode->Stage < MtkWmtModeQueryMandatory) {
    unsigned char Command[REGISTER_COMMAND_BYTES] = {1, 8, 16, 0, 2, 1, 0, 1};
    Put32(Command + 8, 0x80000000U | RegisterOffsets[Mode->Stage]);
    Command[16] = Command[17] = 0xff;
    return SendMandatory(Mode, Command, sizeof(Command));
  }
  const unsigned char *Command = Steps[Mode->Stage].Command;
  unsigned char Utc[UTC_COMMAND_BYTES] = {1, 0xf0, 9, 0, 2};
  if (Mode->Stage == MtkWmtModeUtcSync) {
    uint64_t Now = Mode->UtcUs + (NowMs - Mode->StartMs) * 1000U;
    Put32(Utc + 5, (uint32_t)(Now / 1000000U));
    Put32(Utc + 9, (uint32_t)(Now % 1000000U));
    Command = Utc;
  }
  if (Mode->Stage < MtkWmtModeQueryFull)
    return SendMandatory(Mode, Command, Steps[Mode->Stage].CommandLength);
  return MtkStpFullTransmit(&Mode->Link, MTK_STP_WMT_CHANNEL,
    Command, Steps[Mode->Stage].CommandLength, NowMs);
}

MTK_WMT_STATUS MtkWmtModeService(MTK_WMT_MODE *Mode, uint64_t NowMs)
{
  if (!Mode || !Mode->WriteMandatory) return MtkWmtInvalid;
  if (Mode->Failure != MtkWmtOk) return Mode->Failure;
  MTK_STP_STATUS Status;
  if (Mode->Stage >= MtkWmtModeQueryFull) {
    Status = MtkStpFullService(&Mode->Link, NowMs);
    if (Status != MtkStpOk && Status != MtkStpFull)
      return Fail(Mode, MtkWmtUncertain);
  }
  if (Mode->Stage == MtkWmtModeReady)
    return Mode->Link.TxLength || Mode->Link.AckPending ? MtkWmtPending : MtkWmtOk;
  if (NowMs - Mode->SinceMs >= MTK_WMT_MODE_TIMEOUT_MS)
    /* A command the peer or the FIFO never took is a transport failure. */
    return Mode->Sent && !Mode->Link.TxLength ? StepFailed(Mode, MtkWmtUncertain, NowMs)
                                              : Fail(Mode, MtkWmtUncertain);
  if (Mode->Sent || (Mode->Stage >= MtkWmtModeQueryMandatory &&
                     NowMs - Mode->SinceMs < Steps[Mode->Stage].DelayMs))
    return MtkWmtPending;
  Status = Send(Mode, NowMs);
  if (Status == MtkStpOk) {
    Mode->Sent = 1;
    ++Mode->Attempts;
    Mode->SinceMs = NowMs;
  } else if (Status != MtkStpFull) {
    return Fail(Mode, MtkWmtUncertain);
  }
  return MtkWmtPending;
}

/* Like wmt_core_rx, take the event's fixed byte count and leave the rest.
 * Stock flushes what arrived before the next command (wmt_ctrl_tx_ex). */
static MTK_WMT_STATUS ReceiveReply(MTK_WMT_MODE *Mode,
  const MTK_STP_FRAME *Message, uint64_t NowMs)
{
  int Register = Mode->Stage < MtkWmtModeQueryMandatory;
  for (unsigned I = 0; I < Message->Length && Mode->Sent; ++I) {
    unsigned Position = Mode->ReplyBytes++;
    unsigned char Byte = Message->Data[I];
    if (Position < sizeof(Mode->RegisterReply)) Mode->RegisterReply[Position] = Byte;
    if (Register) {
      if (Mode->ReplyBytes < sizeof(Mode->RegisterReply)) continue;
      uint32_t Value = Get32(Mode->RegisterReply + 12);
      if (Get32(Mode->RegisterReply + 8) != (0x80000000U | RegisterOffsets[Mode->Stage]))
        return Fail(Mode, MtkWmtMalformed);
      if (Mode->Stage == MtkWmtModeReadChipId) Mode->ChipId = Value;
      else if (Mode->Stage == MtkWmtModeReadHardwareVersion) Mode->HardwareVersion = Value;
      else Mode->FirmwareVersion = Value;
      return Enter(Mode, (unsigned)Mode->Stage + 1U, NowMs);
    }
    if (Byte != Steps[Mode->Stage].Event[Position] && Mode->Reply == MtkWmtOk)
      Mode->Reply = Position == 4 ? MtkWmtRejected : MtkWmtMalformed;
    if (Mode->ReplyBytes < Steps[Mode->Stage].EventLength) continue;
    /* Stock compares no event with the RF calibration opcode. */
    if (Mode->Reply != MtkWmtOk && Mode->RegisterReply[1] != 0x14)
      return StepFailed(Mode, Mode->Reply, NowMs);
    return Enter(Mode, (unsigned)Mode->Stage + 1U, NowMs);
  }
  return MtkWmtPending;
}

MTK_WMT_STATUS MtkWmtModeReceive(MTK_WMT_MODE *Mode,
  const unsigned char *Data, unsigned Length, uint64_t NowMs)
{
  if (!Mode || !Mode->WriteMandatory || (!Data && Length)) return MtkWmtInvalid;
  if (Mode->Failure != MtkWmtOk) return Mode->Failure;
  for (unsigned Position = 0; Position < Length;) {
    unsigned Consumed;
    MTK_STP_FRAME Frame, Message;
    int Full = Mode->Stage >= MtkWmtModeQueryFull;
    MTK_STP_STATUS Status = Full
      ? MtkStpFullReceive(&Mode->Link, Data + Position, Length - Position, &Consumed, &Frame)
      : MtkStpReceive(&Mode->Decoder, Data + Position, Length - Position, &Consumed, &Frame);
    if (Status != MtkStpFrameReady && Status != MtkStpNeedMore)
      return Fail(Mode, MtkWmtMalformed);
    Position += Consumed;
    if (Status == MtkStpFrameReady) {
      unsigned Next = Frame.Channel == MTK_STP_WMT_CHANNEL ? 0 : Frame.Length;
      while (Mode->Sent && MtkWmtNextMessage(&Frame, &Next, &Message)) {
        MTK_WMT_STATUS Reply = ReceiveReply(Mode, &Message, NowMs);
        if (Reply != MtkWmtPending) return Reply;
      }
      if (Full) MtkStpFullAccept(&Mode->Link);
    }
  }
  return MtkWmtPending;
}
