// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkWmtMode.h>
#ifdef STP_TEST_NATIVE
#include <stdio.h>
#endif

unsigned T70WmtModeAssertions;
#define CHECK(Condition) do { ++T70WmtModeAssertions; if (!(Condition)) return __LINE__; } while (0)
#define FATAL MtkWmtModeReady + 1

/* The stock power-on: command, compared event, then the stage a failure goes
 * on with, delay before the command and attempts. wmt-mode-binary.py checks
 * the byte strings against the shipped wmt_drv.ko. */
static const struct {
  MTK_WMT_MODE_STAGE Stage;
  const char *Command, *Event;
  unsigned OnFail, DelayMs, Attempts;
} Script[] = {
  {MtkWmtModeQueryMandatory, "0104010004", "02040600000411000000", FATAL, 0, 1},
  {MtkWmtModeSetFull, "0104050003db0e6801", "020402000003", FATAL, 0, 1},
  {MtkWmtModeQueryFull, "0104010004", "020406000004db0e6801", FATAL, 10, 1},
  {MtkWmtModeSetChipId, "010205001189670000", "0202010000", MtkWmtModeQueryAdie, 0, 1},
  {MtkWmtModeQueryAdie, "0102010012", "0202050000", FATAL, 0, 2},
  {MtkWmtModeBtTssi, "010204001003c00e", "0202010000", MtkWmtModeAntennaSwap, 0, 1},
  {MtkWmtModeAntennaSwap, "0114040007020002", "021402000007", MtkWmtModeCalibration, 0, 1},
  {MtkWmtModeCalibration, "0114010001", "021402000001", FATAL, 0, 1},
  {MtkWmtModeCoexBtCtrl, "011004001e000000", "0210010000", MtkWmtModeFmStrap, 0, 1},
  {MtkWmtModeCoexOppRatio, "011004001f000000", "0210010000", MtkWmtModeFmStrap, 0, 1},
  {MtkWmtModeCoexScanRatio, "0110040020000000", "0210010000", MtkWmtModeFmStrap, 0, 1},
  {MtkWmtModeFmStrap, "010502000202", "020502000002", FATAL, 0, 1},
  {MtkWmtModeUtcSync, "01f009000269e4480947940300", "02f002000200", MtkWmtModeBlankStatus, 0, 1},
  {MtkWmtModeBlankStatus, "01f002000301", "02f002000300", MtkWmtModeReady, 0, 1},
};
#define STEPS (sizeof(Script) / sizeof(Script[0]))
/* 155772008 s and 1234567 us, less the 10 ms since Init. */
#define UTC_US(Elapsed) (155772008ULL * 1000000U + 1234567U - (Elapsed) * 1000ULL)

static MTK_WMT_MODE Mode;
static MTK_STP_FULL_LINK Peer;
static MTK_STP_DECODER PeerDecoder;
static unsigned char Inbound[128], Outbound[256], Command[64], Event[64];
static unsigned InboundBytes, OutboundBytes, CommandBytes, Block, Short;
static uint64_t Now;

static MTK_STP_STATUS Capture(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  if (Context != &Mode || Length > sizeof(Outbound) - OutboundBytes) return MtkStpInvalid;
  *Written = 0;
  if (Block) return MtkStpFull;
  for (unsigned I = 0; I < Length; ++I) Outbound[OutboundBytes++] = Data[I];
  *Written = Short ? Length - 1 : Length;
  return MtkStpOk;
}

static MTK_STP_STATUS MandatoryWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  return Mode.Stage < MtkWmtModeQueryFull ? Capture(Context, Data, Length, Written) : MtkStpInvalid;
}

static MTK_STP_STATUS FullWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  return Mode.Stage >= MtkWmtModeQueryFull ? Capture(Context, Data, Length, Written) : MtkStpInvalid;
}

static MTK_STP_STATUS PeerWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  (void)Context;
  if (Length > sizeof(Inbound) - InboundBytes) return MtkStpInvalid;
  for (unsigned I = 0; I < Length; ++I) Inbound[InboundBytes++] = Data[I];
  *Written = Length;
  return MtkStpOk;
}

static unsigned Hex(const char *Text, unsigned char *Data)
{
  unsigned Length = 0;
  for (; Text[0]; Text += 2, ++Length)
    Data[Length] = (unsigned char)(((Text[0] <= '9' ? Text[0] - '0' : Text[0] - 'a' + 10) << 4) |
                                   (Text[1] <= '9' ? Text[1] - '0' : Text[1] - 'a' + 10));
  return Length;
}

static int Equals(const unsigned char *A, const unsigned char *B, unsigned Length)
{
  for (unsigned I = 0; I < Length; ++I)
    if (A[I] != B[I]) return 0;
  return 1;
}

/* The chip reads what the driver wrote; the last WMT payload is kept. */
static int PeerReceive(void)
{
  CommandBytes = 0;
  for (unsigned Position = 0; Position < OutboundBytes;) {
    unsigned Used;
    MTK_STP_FRAME Frame;
    int Full = Mode.Stage >= MtkWmtModeQueryFull;
    MTK_STP_STATUS Status = Full ?
      MtkStpFullReceive(&Peer, Outbound + Position, OutboundBytes - Position, &Used, &Frame) :
      MtkStpReceive(&PeerDecoder, Outbound + Position, OutboundBytes - Position, &Used, &Frame);
    CHECK(Status == MtkStpFrameReady || Status == MtkStpNeedMore);
    Position += Used;
    if (Status != MtkStpFrameReady) continue;
    CHECK(Frame.Channel == 4 && Frame.Length <= sizeof(Command));
    for (CommandBytes = 0; CommandBytes < Frame.Length; ++CommandBytes)
      Command[CommandBytes] = Frame.Data[CommandBytes];
    if (Full) CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
  }
  OutboundBytes = 0;
  return 0;
}

/* One chip frame reaches the driver cut in two at Split. */
static int Answer(unsigned Channel, const unsigned char *Data, unsigned Length, unsigned Split,
                  MTK_WMT_STATUS Expected)
{
  InboundBytes = 0;
  if (Mode.Stage < MtkWmtModeQueryFull)
    CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, Channel, Data, Length, Inbound,
                       sizeof(Inbound), &InboundBytes) == MtkStpOk);
  else
    CHECK(MtkStpFullTransmit(&Peer, Channel, Data, Length, Now) == MtkStpOk);
  if (Split > InboundBytes) Split = InboundBytes;
  MTK_WMT_STATUS Status = MtkWmtModeReceive(&Mode, Inbound, Split, Now);
  if (Status == MtkWmtPending) Status = MtkWmtModeReceive(&Mode, Inbound + Split, InboundBytes - Split, Now);
  CHECK(Status == Expected);
  return 0;
}

static int Begin(unsigned Split)
{
  static const uint32_t Values[] = {0x6789, 0x8a00, 0x1234};
  static const unsigned char Offsets[] = {8, 0, 4};
  Block = Short = OutboundBytes = 0;
  MtkStpDecoderInit(&PeerDecoder, MTK_STP_BTIF_MANDATORY);
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, Now, UTC_US(10)) == MtkWmtPending);
  for (unsigned I = 0; I < 3; ++I) {
    unsigned char Read[20], Reply[16];
    CHECK(Hex("0108100002010001" "00000080" "00000000" "ffff0000", Read) == sizeof(Read));
    CHECK(Hex("0208040000000001" "00000080" "00000000", Reply) == sizeof(Reply));
    Read[8] = Reply[8] = Offsets[I];
    Reply[12] = (unsigned char)Values[I];
    Reply[13] = (unsigned char)(Values[I] >> 8);
    CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive());
    CHECK(CommandBytes == sizeof(Read) && Equals(Command, Read, sizeof(Read)));
    CHECK(!Answer(4, Reply, 5, 3, MtkWmtPending) && (unsigned)Mode.Stage == I);
    CHECK(!Answer(4, Reply + 5, sizeof(Reply) - 5, Split, MtkWmtPending));
  }
  CHECK(Mode.ChipId == Values[0] && Mode.HardwareVersion == Values[1] && Mode.FirmwareVersion == Values[2]);
  return 0;
}

/* The driver sends the step's command once, after its delay. */
static int Expect(unsigned Index)
{
  CHECK(Mode.Stage == Script[Index].Stage);
  if (Script[Index].DelayMs) {
    Now += Script[Index].DelayMs - 1U;
    CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes);
    ++Now;
  }
  unsigned char Bytes[64];
  unsigned Length = Hex(Script[Index].Command, Bytes);
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive());
  CHECK(CommandBytes == Length && Equals(Command, Bytes, Length));
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes);
  return 0;
}

static int Reply(unsigned Index, unsigned Split)
{
  unsigned Length = Hex(Script[Index].Event, Event);
  /* The header length of the A-die event announces nine bytes. */
  while (Length < 4U + Event[2]) Event[Length++] = 0x31;
  if (Script[Index].Stage == MtkWmtModeSetFull) {
    CHECK(MtkStpFullInit(&Peer, 0, PeerWrite) == MtkStpOk);
    /* A full-mode frame may follow the mandatory event in one FIFO pass. */
    CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, 4, Event, Length, Inbound,
                       sizeof(Inbound), &InboundBytes) == MtkStpOk);
    CHECK(MtkStpFullTransmit(&Peer, 0, Event, 1, Now) == MtkStpOk);
    CHECK(MtkWmtModeReceive(&Mode, Inbound, InboundBytes, Now) == MtkWmtPending);
    CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes && !Peer.TxLength);
    return 0;
  }
  return Answer(4, Event, Length, Split, MtkWmtPending);
}

static int Finish(unsigned Index, unsigned Split)
{
  for (; Index < STEPS; ++Index) {
    int Line = Expect(Index);
    if (!Line) Line = Reply(Index, Split);
    if (Line) return Line;
  }
  CHECK(Mode.Stage == MtkWmtModeReady);
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtOk && !PeerReceive() && !Peer.TxLength);
  CHECK(MtkWmtModeService(&Mode, Now + 60000) == MtkWmtOk);
  return 0;
}

static int Until(unsigned Index)
{
  int Line = Begin(4);
  for (unsigned I = 0; !Line && I < Index; ++I)
    if (!(Line = Expect(I))) Line = Reply(I, 0);
  return Line ? Line : Expect(Index);
}

static unsigned StepOf(unsigned Stage)
{
  for (unsigned I = 0; I < STEPS; ++I)
    if ((unsigned)Script[I].Stage == Stage) return I;
  return STEPS;
}

/* Every step with a wrong status, and with no event at all. */
static int Failures(unsigned Index, unsigned Silent)
{
  unsigned Compared = Hex(Script[Index].Event, Event) && Event[1] != 0x14;
  MTK_WMT_STATUS Reason = Silent ? MtkWmtUncertain : MtkWmtRejected;
  int Line = Until(Index);
  if (Line) return Line;
  for (unsigned Attempt = 1; ; ++Attempt) {
    int Last = Attempt == Script[Index].Attempts;
    MTK_WMT_STATUS Expected = Last && Script[Index].OnFail == FATAL && (Silent || Compared) ? Reason : MtkWmtPending;
    if (Silent) {
      /* The chip takes the frame but does not answer the command. */
      if (Mode.Stage >= MtkWmtModeQueryFull) {
        InboundBytes = 0;
        CHECK(MtkStpFullService(&Peer, Now) == MtkStpOk);
        CHECK(MtkWmtModeReceive(&Mode, Inbound, InboundBytes, Now) == MtkWmtPending && !Mode.Link.TxLength);
      }
      Now += MTK_WMT_MODE_TIMEOUT_MS - 1U;
      CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && Mode.Stage == Script[Index].Stage && Mode.Sent);
      ++Now;
      CHECK(MtkWmtModeService(&Mode, Now) == Expected);
    } else {
      unsigned Length = Hex(Script[Index].Event, Event);
      Event[4] ^= 1;
      CHECK(!Answer(4, Event, Length, 0, Expected));
    }
    CHECK(Mode.Attempts <= Attempt);
    if (Expected != MtkWmtPending) {
      CHECK(Mode.Failure == Reason && MtkWmtModeService(&Mode, Now) == Reason && !Mode.FailedSteps);
      CHECK(MtkWmtModeReceive(&Mode, Inbound, 1, Now) == Reason && !OutboundBytes);
      return 0;
    }
    if (Last) break;
    CHECK(!Expect(Index));
  }
  if (!Silent && !Compared) {
    CHECK(!Mode.FailedSteps && Mode.Stage == Script[Index].Stage + 1);
    return Finish(Index + 1, 0);
  }
  CHECK(Mode.FailedSteps == 1U << Script[Index].Stage && (unsigned)Mode.Stage == Script[Index].OnFail);
  /* UTC in the script counts from Begin; a timeout shifts it. */
  Mode.UtcUs -= Silent ? MTK_WMT_MODE_TIMEOUT_MS * 1000ULL : 0;
  for (unsigned I = Index + 1; I < StepOf(Script[Index].OnFail); ++I)
    Mode.UtcUs += Script[I].DelayMs * 1000ULL;
  return Finish(StepOf(Script[Index].OnFail), 0);
}

static int Transport(void)
{
  /* A second A-die attempt is enough. */
  unsigned Adie = StepOf(MtkWmtModeQueryAdie);
  int Line = Until(Adie);
  if (Line) return Line;
  CHECK(!Answer(4, (const unsigned char[]){2, 2, 5, 0, 1}, 5, 0, MtkWmtPending));
  CHECK(!Mode.Sent && Mode.Stage == MtkWmtModeQueryAdie);
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && CommandBytes == 5);
  /* Another task's payload does not answer the command. */
  CHECK(!Answer(0, Event, 1, 0, MtkWmtPending) && Mode.Stage == MtkWmtModeQueryAdie);
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes);
  /* wmt_parser_data keeps LTE coexistence messages out of the reply. */
  static const unsigned char Coex[] = {2, 0x16, 1, 0, 0};
  static const unsigned char Mixed[] = {2, 0x16, 1, 0, 0, 2, 2, 5, 0, 0, 0x31, 0x31, 0x31, 0x31};
  CHECK(!Answer(4, Coex, sizeof(Coex), 0, MtkWmtPending) && Mode.Sent && !Mode.ReplyBytes);
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes);
  CHECK(!Answer(4, Mixed, sizeof(Mixed), 7, MtkWmtPending) && Mode.Stage == MtkWmtModeBtTssi);
  if ((Line = Finish(Adie + 1, 3))) return Line;
  CHECK(!Mode.FailedSteps);

  /* The header of the firmware's assert text ends the start at once. */
  for (unsigned Full = 0; Full < 2; ++Full) {
    unsigned char Assert[] = {0x80, 0x50, 0x10, 0};
    Assert[3] = Full ? 0xe0 : 0;
    if ((Line = Until(StepOf(Full ? MtkWmtModeQueryAdie : MtkWmtModeQueryMandatory)))) return Line;
    CHECK(MtkWmtModeReceive(&Mode, Assert, sizeof(Assert), Now) == MtkWmtMalformed);
    CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtMalformed);
  }

  /* Stock flushes what arrives between two commands. */
  unsigned Set = StepOf(MtkWmtModeSetFull);
  if ((Line = Until(Set)) || (Line = Reply(Set, 0))) return Line;
  CHECK(!Answer(4, Event, 4, 0, MtkWmtPending) && !Mode.Sent && !Mode.ReplyBytes);
  if ((Line = Finish(Set + 1, 0))) return Line;

  /* The register read compares the echoed address. */
  Now += 100;
  Block = Short = OutboundBytes = 0;
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, Now, 0) == MtkWmtPending);
  Block = 1;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !Mode.Sent);
  Block = 0;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && Mode.Sent);
  CHECK(!Answer(4, (const unsigned char[]){2, 8, 4, 0, 0, 0, 0, 1, 4, 0, 0, 0x80, 0, 0, 0, 0}, 16, 0,
                MtkWmtMalformed));
  /* An unacknowledged full-mode frame is sent again, then faults the link. */
  Line = Until(StepOf(MtkWmtModeSetChipId));
  if (Line) return Line;
  Now += MTK_STP_FULL_ACK_MS;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && !PeerReceive() && !CommandBytes);
  Now += MTK_STP_FULL_ACK_MS * MTK_STP_FULL_RETRIES;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtUncertain && Mode.Failure == MtkWmtUncertain);
  /* A FIFO that never takes the command, and a partial write. */
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, Now, 0) == MtkWmtPending);
  Block = 1;
  Now += MTK_WMT_MODE_TIMEOUT_MS;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtUncertain);
  Block = 0;
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, Now, 0) == MtkWmtPending);
  Short = 1;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtUncertain);
  Short = 0;
  CHECK(MtkWmtModeInit(&Mode, 0, 0, FullWrite, Now, 0) == MtkWmtInvalid);
  return 0;
}

int TestMain(void)
{
  Now = 1000;
  for (unsigned Split = 0; Split <= 20; ++Split) {
    int Line = Begin(Split);
    if (!Line) Line = Finish(0, Split);
    if (Line) return Line;
    CHECK(!Mode.FailedSteps);
  }
  for (unsigned Index = 0; Index < STEPS; ++Index)
    for (unsigned Silent = 0; Silent < 2; ++Silent) {
      int Line = Failures(Index, Silent);
      if (Line) return Line;
    }
  return Transport();
}

#ifdef STP_TEST_NATIVE
int main(void)
{
  int Line = TestMain();
  if (Line) fprintf(stderr, "MtkWmtModeTest.c:%d\n", Line);
  else printf("WMT power-on passed %u assertions\n", T70WmtModeAssertions);
  return !!Line;
}
#endif
