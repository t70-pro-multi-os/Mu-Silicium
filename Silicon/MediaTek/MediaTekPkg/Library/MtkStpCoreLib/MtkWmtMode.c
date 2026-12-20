// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkWmtMode.h>

/* _wmt_soc_mode_ctrl of the shipped MT6789 wmt_drv.ko. The set-mode reply
 * uses mandatory framing. Enable the fresh full link for the second query. */
/* wmt_core_hw_check and mtk_wcn_soc_ver_check issue these reads in
 * mandatory mode before mtk_wcn_soc_sw_init switches to full mode.
 * The register addresses and 16-bit masks are from wmt_ic.h. */
static const uint32_t RegisterAddresses[] = {0x80000008U, 0x80000000U, 0x80000004U};
static const unsigned char Query[] = {1, 4, 1, 0, 4};
static const unsigned char SetFull[] = {1, 4, 5, 0, 3, 0xdb, 0x0e, 0x68, 1};
static const unsigned char MandatoryReply[] = {2, 4, 6, 0, 0, 4, 0x11, 0, 0, 0};
static const unsigned char SetReply[] = {2, 4, 2, 0, 0, 3};
static const unsigned char FullReply[] = {2, 4, 6, 0, 0, 4, 0xdb, 0x0e, 0x68, 1};
/* wmt_ic_soc.c WMT_SET_CHIP_ID_CMD/EVT, with PLATFORM_SOC_CHIP from
 * platform/include/mt6789.h. Linux logs a failed command and continues. */
static const unsigned char SetChipId[] = {1, 2, 5, 0, 0x11, 0x89, 0x67, 0, 0};
static const unsigned char ChipIdReply[] = {2, 2, 1, 0, 0};
/* mt6789.c consys_get_options enables OPT_QUERY_ADIE. */
static const unsigned char QueryAdie[] = {1, 2, 1, 0, 0x12};
static const unsigned char AdieReply[] = {2, 2, 5, 0, 0};

static MTK_WMT_STATUS Fail(MTK_WMT_MODE *Mode, MTK_WMT_STATUS Failure)
{
  Mode->Failure = Failure;
  return Failure;
}

/* The stock SoC initializer logs a failed set-chip-ID reply and continues
 * with the required A-die query. */
static void FinishChipSetup(MTK_WMT_MODE *Mode, MTK_WMT_STATUS Result, uint64_t NowMs)
{
  Mode->ChipSetupStatus = Result;
  Mode->Stage = MtkWmtModeQueryAdie;
  Mode->Sent = Mode->ReplyBytes = 0;
  Mode->SinceMs = NowMs;
}

/* wmt_core_init_script_retry retries the A-die query once. It is a query,
 * not a write; the full STP link still owns any unacknowledged frame. */
static MTK_WMT_STATUS RetryAdie(MTK_WMT_MODE *Mode, MTK_WMT_STATUS Result, uint64_t NowMs)
{
  if (Mode->AdieAttempts >= MTK_WMT_ADIE_ATTEMPTS) return Fail(Mode, Result);
  Mode->Sent = Mode->ReplyBytes = 0;
  Mode->AdieReplyStatus = MtkWmtPending;
  Mode->SinceMs = NowMs;
  return MtkWmtPending;
}

MTK_WMT_STATUS MtkWmtModeInit(MTK_WMT_MODE *Mode, void *Context,
  MTK_STP_WRITE WriteMandatory, MTK_STP_WRITE WriteFull, uint64_t NowMs)
{
  if (!Mode || !WriteMandatory || !WriteFull) return MtkWmtInvalid;
  MtkStpDecoderInit(&Mode->Decoder, MTK_STP_BTIF_MANDATORY);
  MtkStpFullInit(&Mode->Link, Context, WriteFull);
  Mode->Context = Context;
  Mode->WriteMandatory = WriteMandatory;
  Mode->SinceMs = NowMs;
  Mode->Stage = MtkWmtModeReadChipId;
  Mode->ChipId = Mode->HardwareVersion = Mode->FirmwareVersion = 0;
  Mode->Failure = MtkWmtOk;
  Mode->ChipSetupStatus = Mode->AdieReplyStatus = MtkWmtPending;
  Mode->Sent = Mode->ReplyBytes = Mode->AdieAttempts = 0;
  return MtkWmtPending;
}

static MTK_STP_STATUS SendMandatory(MTK_WMT_MODE *Mode,
  const unsigned char *Command, unsigned Length)
{
  unsigned char Wire[20 + 6];
  unsigned Encoded, Written = 0;
  MTK_STP_STATUS Status = MtkStpEncode(MTK_STP_BTIF_MANDATORY,
    MTK_STP_WMT_CHANNEL, Command, Length, Wire, sizeof(Wire), &Encoded);
  if (Status != MtkStpOk) return Status;
  Status = Mode->WriteMandatory(Mode->Context, Wire, Encoded, &Written);
  if ((Status == MtkStpOk && Written != Encoded) ||
      (Status == MtkStpFull && Written)) return MtkStpIoError;
  return Status;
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
    if (Mode->Stage == MtkWmtModeReady && !Mode->Link.TxLength && !Mode->Link.AckPending)
      return MtkWmtOk;
  }
  if (NowMs - Mode->SinceMs >= MTK_WMT_MODE_TIMEOUT_MS) {
    /* The stock SoC initializer logs a missing set-chip-ID reply and
     * continues. A still-unacknowledged STP frame is handled by the link's
     * own retry/expiry rules; do not start another transaction over it. */
    if (Mode->Stage == MtkWmtModeSetChipId && Mode->Sent && !Mode->Link.TxLength) {
      FinishChipSetup(Mode, MtkWmtUncertain, NowMs);
      return MtkWmtPending;
    }
    if (Mode->Stage == MtkWmtModeQueryAdie && Mode->Sent && !Mode->Link.TxLength)
      return RetryAdie(Mode, MtkWmtUncertain, NowMs);
    return Fail(Mode, MtkWmtUncertain);
  }
  if (Mode->Stage == MtkWmtModeReady || Mode->Sent ||
      (Mode->Stage == MtkWmtModeQueryFull &&
                    NowMs - Mode->SinceMs < MTK_WMT_MODE_SETTLE_MS))
    return MtkWmtPending;
  switch (Mode->Stage) {
    case MtkWmtModeReadChipId:
    case MtkWmtModeReadHardwareVersion:
    case MtkWmtModeReadFirmwareVersion: {
      uint32_t Address = RegisterAddresses[Mode->Stage];
      unsigned char Command[20] = {1, 8, 16, 0, 2, 1, 0, 1};
      Command[8] = (unsigned char)Address;
      Command[9] = (unsigned char)(Address >> 8);
      Command[10] = (unsigned char)(Address >> 16);
      Command[11] = (unsigned char)(Address >> 24);
      Command[16] = Command[17] = 0xff;
      Status = SendMandatory(Mode, Command, sizeof(Command));
      break;
    }
    case MtkWmtModeQueryMandatory:
      Status = SendMandatory(Mode, Query, sizeof(Query));
      break;
    case MtkWmtModeSetFull:
      Status = SendMandatory(Mode, SetFull, sizeof(SetFull));
      break;
    case MtkWmtModeQueryFull:
      Status = MtkStpFullTransmit(&Mode->Link, MTK_STP_WMT_CHANNEL,
        Query, sizeof(Query), NowMs);
      break;
    case MtkWmtModeSetChipId:
      Status = MtkStpFullTransmit(&Mode->Link, MTK_STP_WMT_CHANNEL,
        SetChipId, sizeof(SetChipId), NowMs);
      break;
    case MtkWmtModeQueryAdie:
      Status = MtkStpFullTransmit(&Mode->Link, MTK_STP_WMT_CHANNEL,
        QueryAdie, sizeof(QueryAdie), NowMs);
      break;
    default:
      return Fail(Mode, MtkWmtMalformed);
  }
  if (Status == MtkStpOk) {
    if (Mode->Stage == MtkWmtModeQueryAdie) {
      ++Mode->AdieAttempts;
      Mode->AdieReplyStatus = MtkWmtPending;
    }
    Mode->Sent = 1;
    Mode->SinceMs = NowMs;
  } else if (Status != MtkStpFull) {
    return Fail(Mode, MtkWmtUncertain);
  }
  return MtkWmtPending;
}

static MTK_WMT_STATUS ReceiveReply(MTK_WMT_MODE *Mode,
  const MTK_STP_FRAME *Frame, uint64_t NowMs)
{
  static const struct {
    const unsigned char *Data;
    unsigned Length;
  } Expected[] = {
    {MandatoryReply, sizeof(MandatoryReply)},
    {SetReply, sizeof(SetReply)},
    {FullReply, sizeof(FullReply)},
    {ChipIdReply, sizeof(ChipIdReply)},
    {AdieReply, sizeof(AdieReply)}
  };
  if (!Mode->Sent || Mode->Stage >= MtkWmtModeReady)
    return Fail(Mode, MtkWmtUncertain);
  if (NowMs - Mode->SinceMs >= MTK_WMT_MODE_TIMEOUT_MS) {
    /* A late chip-ID reply follows the same nonfatal timeout path whether
     * it is noticed by the receive callback or the timer first. */
    if (Mode->Stage == MtkWmtModeSetChipId && !Mode->Link.TxLength) {
      FinishChipSetup(Mode, MtkWmtUncertain, NowMs);
      return MtkWmtPending;
    }
    if (Mode->Stage == MtkWmtModeQueryAdie && !Mode->Link.TxLength)
      return RetryAdie(Mode, MtkWmtUncertain, NowMs);
    return Fail(Mode, MtkWmtUncertain);
  }
  if (Mode->Stage < MtkWmtModeQueryMandatory) {
    const unsigned Length = sizeof(Mode->RegisterReply);
    if (Frame->Length > Length - Mode->ReplyBytes)
      return Fail(Mode, MtkWmtMalformed);
    for (unsigned Index = 0; Index < Frame->Length; ++Index)
      Mode->RegisterReply[Mode->ReplyBytes++] = Frame->Data[Index];
    if (Mode->ReplyBytes == Length) {
      const unsigned char *Reply = Mode->RegisterReply;
      uint32_t Address = (uint32_t)Reply[8] | ((uint32_t)Reply[9] << 8) |
                         ((uint32_t)Reply[10] << 16) | ((uint32_t)Reply[11] << 24);
      uint32_t Value = (uint32_t)Reply[12] | ((uint32_t)Reply[13] << 8) |
                       ((uint32_t)Reply[14] << 16) | ((uint32_t)Reply[15] << 24);
      if (Address != RegisterAddresses[Mode->Stage])
        return Fail(Mode, MtkWmtMalformed);
      if (Mode->Stage == MtkWmtModeReadChipId) Mode->ChipId = Value;
      else if (Mode->Stage == MtkWmtModeReadHardwareVersion) Mode->HardwareVersion = Value;
      else Mode->FirmwareVersion = Value;
      ++Mode->Stage;
      Mode->Sent = Mode->ReplyBytes = 0;
      Mode->SinceMs = NowMs;
    }
    return MtkWmtPending;
  }
  unsigned Step = (unsigned)Mode->Stage - MtkWmtModeQueryMandatory;
  const unsigned char *Reply = Expected[Step].Data;
  unsigned Length = Expected[Step].Length;
  if (Frame->Length > Length - Mode->ReplyBytes) {
    if (Mode->Stage == MtkWmtModeSetChipId) {
      FinishChipSetup(Mode, MtkWmtMalformed, NowMs);
      return MtkWmtPending;
    }
    if (Mode->Stage == MtkWmtModeQueryAdie) return RetryAdie(Mode, MtkWmtMalformed, NowMs);
    return Fail(Mode, MtkWmtMalformed);
  }
  for (unsigned Index = 0; Index < Frame->Length; ++Index) {
    unsigned Position = Mode->ReplyBytes++;
    unsigned char Byte = Frame->Data[Index];
    if (Byte != Reply[Position]) {
      MTK_WMT_STATUS Status = Position == 4 ? MtkWmtRejected : MtkWmtMalformed;
      MTK_WMT_STATUS *Result = Mode->Stage == MtkWmtModeSetChipId ? &Mode->ChipSetupStatus :
                               Mode->Stage == MtkWmtModeQueryAdie ? &Mode->AdieReplyStatus : 0;
      if (!Result) return Fail(Mode, Status);
      if (*Result == MtkWmtPending) *Result = Status;
    }
  }
  if (Mode->ReplyBytes == Length) {
    if (Mode->Stage == MtkWmtModeSetChipId) {
      MTK_WMT_STATUS Result = Mode->ChipSetupStatus == MtkWmtPending ? MtkWmtOk : Mode->ChipSetupStatus;
      FinishChipSetup(Mode, Result, NowMs);
      return MtkWmtPending;
    }
    if (Mode->Stage == MtkWmtModeQueryAdie && Mode->AdieReplyStatus != MtkWmtPending)
      return RetryAdie(Mode, Mode->AdieReplyStatus, NowMs);
    if (Mode->Stage == MtkWmtModeQueryAdie) Mode->AdieReplyStatus = MtkWmtOk;
    ++Mode->Stage;
    Mode->Sent = Mode->ReplyBytes = 0;
    if (Mode->Stage != MtkWmtModeReady) Mode->SinceMs = NowMs;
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
    MTK_STP_FRAME Frame;
    int Full = Mode->Stage >= MtkWmtModeQueryFull;
    MTK_STP_STATUS Status = Full
      ? MtkStpFullReceive(&Mode->Link, Data + Position, Length - Position, &Consumed, &Frame)
      : MtkStpReceive(&Mode->Decoder, Data + Position, Length - Position, &Consumed, &Frame);
    if (Status != MtkStpFrameReady && Status != MtkStpNeedMore)
      return Fail(Mode, MtkWmtMalformed);
    Position += Consumed;
    if (Status == MtkStpFrameReady) {
      if (Frame.Channel == MTK_STP_WMT_CHANNEL) {
        MTK_WMT_STATUS Reply = ReceiveReply(Mode, &Frame, NowMs);
        if (Reply != MtkWmtPending) return Reply;
      }
      if (Full) MtkStpFullAccept(&Mode->Link);
    }
  }
  return MtkWmtPending;
}
