// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkWmtMode.h>
#ifdef STP_TEST_NATIVE
#include <stdio.h>
#endif

unsigned T70WmtModeAssertions;
#define CHECK(Condition) do { ++T70WmtModeAssertions; if (!(Condition)) return __LINE__; } while (0)

static const unsigned char Query[] = {1, 4, 1, 0, 4};
static const unsigned char Set[] = {1, 4, 5, 0, 3, 0xdb, 0x0e, 0x68, 1};
static const unsigned char Initial[] = {2, 4, 6, 0, 0, 4, 0x11, 0, 0, 0};
static const unsigned char Changed[] = {2, 4, 2, 0, 0, 3};
static const unsigned char Verified[] = {2, 4, 6, 0, 0, 4, 0xdb, 0x0e, 0x68, 1};
static const unsigned char SetChipId[] = {1, 2, 5, 0, 0x11, 0x89, 0x67, 0, 0};
static const unsigned char ChipReply[] = {2, 2, 1, 0, 0};
static const unsigned char QueryAdie[] = {1, 2, 1, 0, 0x12};
static const unsigned char AdieReply[] = {2, 2, 5, 0, 0};
static const unsigned char Ack[] = {0x80, 0, 0, 0x80};

static MTK_WMT_MODE Mode;
static MTK_STP_FULL_LINK Peer;
static unsigned char Inbound[128], Outbound[128];
static unsigned Bytes, LastFull, Writes, Block, Short;

static MTK_STP_STATUS Capture(unsigned Full, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  if (Block) {
    *Written = 0;
    return MtkStpFull;
  }
  if (Length > sizeof(Outbound)) return MtkStpInvalid;
  for (unsigned I = 0; I < Length; ++I) Outbound[I] = Data[I];
  Bytes = Length;
  LastFull = Full;
  ++Writes;
  *Written = Short ? Length - 1 : Length;
  return MtkStpOk;
}

static MTK_STP_STATUS MandatoryWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  if (Context != &Mode) return MtkStpInvalid;
  return Capture(0, Data, Length, Written);
}

static MTK_STP_STATUS FullWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  if (Context != &Mode) return MtkStpInvalid;
  return Capture(1, Data, Length, Written);
}

static MTK_STP_STATUS PeerWrite(void *Context, const unsigned char *Data, unsigned Length, unsigned *Written)
{
  unsigned char *Output = Context;
  if (Length > 64) return MtkStpInvalid;
  for (unsigned I = 0; I < Length; ++I) Output[I] = Data[I];
  *Written = Length;
  return MtkStpOk;
}

static int Equals(const unsigned char *A, const unsigned char *B, unsigned Length)
{
  for (unsigned I = 0; I < Length; ++I)
    if (A[I] != B[I]) return 0;
  return 1;
}

static int Mandatory(unsigned Channel, const unsigned char *Reply, unsigned Length, unsigned Split, uint64_t Now)
{
  unsigned Encoded;
  CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, Channel, Reply, Length, Inbound,
                     sizeof(Inbound), &Encoded) == MtkStpOk && Split <= Encoded);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Split, Now) == MtkWmtPending);
  CHECK(MtkWmtModeReceive(&Mode, Inbound + Split, Encoded - Split, Now) == MtkWmtPending);
  return 0;
}

static int Start(unsigned Split)
{
  Bytes = LastFull = Writes = Block = Short = 0;
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, 0) == MtkWmtPending);
  Block = 1;
  CHECK(MtkWmtModeService(&Mode, 0) == MtkWmtPending && Writes == 0);
  Block = 0;
  /* GEN_HCR, GEN_HVR and GEN_FVR come before the STP mode exchange. */
  const unsigned char Addresses[] = {8, 0, 4};
  const uint32_t Values[] = {0x6789, 0x8a00, 0x1234};
  for (unsigned I = 0; I < 3; ++I) {
    unsigned char Command[20] = {1, 8, 16, 0, 2, 1, 0, 1};
    unsigned char Reply[16] = {2, 8, 4, 0, 0, 0, 0, 1};
    Command[8] = Reply[8] = Addresses[I];
    Command[11] = Reply[11] = 0x80;
    Command[16] = Command[17] = 0xff;
    Reply[12] = (unsigned char)Values[I];
    Reply[13] = (unsigned char)(Values[I] >> 8);
    CHECK(MtkWmtModeService(&Mode, 1) == MtkWmtPending && Writes == I + 1 && !LastFull);
    CHECK(Bytes == sizeof(Command) + 6 && Equals(Outbound + 4, Command, sizeof(Command)));
    CHECK(!Mandatory(4, Reply, 5, 3, 1));
    CHECK(!Mandatory(4, Reply + 5, sizeof(Reply) - 5, Split, 1));
  }
  CHECK(Mode.ChipId == Values[0] && Mode.HardwareVersion == Values[1] &&
        Mode.FirmwareVersion == Values[2]);
  CHECK(MtkWmtModeService(&Mode, 1) == MtkWmtPending && Writes == 4 && !LastFull);
  CHECK(Bytes == sizeof(Query) + 6 && Equals(Outbound + 4, Query, sizeof(Query)));
  CHECK(MtkWmtModeService(&Mode, 2) == MtkWmtPending && Writes == 4);
  CHECK(!Mandatory(0, Initial, 3, 1, 2));
  CHECK(!Mandatory(4, Initial, 3, 2, 2));
  CHECK(Mode.Stage == MtkWmtModeQueryMandatory);
  CHECK(!Mandatory(4, Initial + 3, sizeof(Initial) - 3, Split, 3));
  CHECK(MtkWmtModeService(&Mode, 4) == MtkWmtPending);
  CHECK(Writes == 5 && !LastFull && Bytes == sizeof(Set) + 6 &&
        Equals(Outbound + 4, Set, sizeof(Set)));
  return 0;
}

static int Switch(unsigned Split)
{
  CHECK(!Start(Split));
  unsigned Encoded;
  // A full-mode frame may follow the mandatory ACK in one FIFO service pass.
  const unsigned char Noise = 0x11;
  CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, 4, Changed, sizeof(Changed),
                     Inbound, sizeof(Inbound), &Encoded) == MtkStpOk);
  CHECK(MtkStpFullInit(&Peer, Inbound + Encoded, PeerWrite) == MtkStpOk);
  CHECK(MtkStpFullTransmit(&Peer, 0, &Noise, 1, 5) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Encoded + Peer.TxLength, 5) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryFull && Mode.Link.RxNext == 1 && Mode.Link.AckPending);
  CHECK(MtkWmtModeService(&Mode, 5) == MtkWmtPending && Writes == 6 && LastFull);
  CHECK(Bytes == sizeof(Ack) && Equals(Outbound, Ack, sizeof(Ack)));
  CHECK(MtkStpFullReceive(&Peer, Outbound, Bytes, &Encoded, &(MTK_STP_FRAME){0}) == MtkStpNeedMore);
  CHECK(Peer.TxLength == 0);
  CHECK(MtkWmtModeService(&Mode, 14) == MtkWmtPending && Writes == 6);
  Block = 1;
  CHECK(MtkWmtModeService(&Mode, 15) == MtkWmtPending && Writes == 6);
  Block = 0;
  CHECK(MtkWmtModeService(&Mode, 16) == MtkWmtPending && Writes == 7 && LastFull);
  CHECK(Bytes == sizeof(Query) + 6 && Equals(Outbound + 4, Query, sizeof(Query)));
  CHECK(Outbound[0] == 0x80 && Outbound[1] == 0x40 && Outbound[2] == 5 && Outbound[3] == 0xc5);
  return 0;
}

/* Finish the mode switch and deliver the chip-ID command to the peer. */
static int SetupChip(unsigned Split, int CommandAckFirst, int ChipAck)
{
  CHECK(!Switch(Split));
  unsigned Used;
  MTK_STP_FRAME Request;
  CHECK(MtkStpFullReceive(&Peer, Outbound, Bytes, &Used, &Request) == MtkStpFrameReady);
  CHECK(Used == Bytes && Request.Channel == 4 && Request.Length == sizeof(Query));
  if (CommandAckFirst) {
    CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
    CHECK(MtkStpFullService(&Peer, 17) == MtkStpOk);
    CHECK(MtkWmtModeReceive(&Mode, Peer.Context, sizeof(Ack), 17) == MtkWmtPending);
    CHECK(Mode.Link.TxLength == 0 && MtkWmtModeService(&Mode, 17) == MtkWmtPending);
  }
  CHECK(MtkStpFullTransmit(&Peer, 4, Verified, sizeof(Verified), 17) == MtkStpOk);
  const unsigned char *Data = Peer.Context;
  CHECK(MtkWmtModeReceive(&Mode, Data, Split, 17) == MtkWmtPending);
  CHECK(MtkWmtModeReceive(&Mode, Data + Split, Peer.TxLength - Split, 17) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeSetChipId && Mode.Link.AckPending);
  if (!CommandAckFirst) {
    Block = 1;
    CHECK(MtkWmtModeService(&Mode, 17) == MtkWmtPending && Mode.Link.TxLength != 0);
    CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
    CHECK(MtkStpFullService(&Peer, 18) == MtkStpOk);
    CHECK(MtkWmtModeReceive(&Mode, Peer.Context, sizeof(Ack), 18) == MtkWmtPending);
  }
  Block = 1;
  CHECK(MtkWmtModeService(&Mode, 19) == MtkWmtPending && Mode.Link.AckPending);
  Block = 0;
  CHECK(MtkWmtModeService(&Mode, 20) == MtkWmtPending && Mode.Link.RxNext == 2);
  CHECK(Bytes == sizeof(SetChipId) + 6 && Equals(Outbound + 4, SetChipId, sizeof(SetChipId)));
  CHECK(MtkStpFullReceive(&Peer, Outbound, Bytes, &Used, &Request) == MtkStpFrameReady);
  CHECK(Used == Bytes && Request.Channel == 4 && Request.Length == sizeof(SetChipId) &&
        Equals(Request.Data, SetChipId, sizeof(SetChipId)) && Peer.TxLength == 0);
  CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
  CHECK(MtkStpFullService(&Peer, 21) == MtkStpOk);
  if (ChipAck) {
    CHECK(MtkWmtModeReceive(&Mode, Peer.Context, sizeof(Ack), 21) == MtkWmtPending);
    CHECK(!Mode.Link.TxLength);
  } else {
    CHECK(Mode.Link.TxLength != 0);
  }
  return 0;
}

/* Complete chip-ID setup and deliver the first A-die query. */
static int SetupAdie(unsigned Split, int CommandAckFirst, int AdieAck)
{
  CHECK(!SetupChip(Split, CommandAckFirst, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, ChipReply, sizeof(ChipReply), 21) == MtkStpOk);
  const unsigned char *Data = Peer.Context;
  unsigned Cut = Split % (Peer.TxLength + 1U);
  CHECK(MtkWmtModeReceive(&Mode, Data, Cut, 21) == MtkWmtPending);
  CHECK(MtkWmtModeReceive(&Mode, Data + Cut, Peer.TxLength - Cut, 21) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryAdie && Mode.ChipSetupStatus == MtkWmtOk && Mode.Link.AckPending);
  CHECK(MtkWmtModeService(&Mode, 22) == MtkWmtPending && Mode.AdieAttempts == 1);
  CHECK(Bytes == sizeof(QueryAdie) + 6 && Equals(Outbound + 4, QueryAdie, sizeof(QueryAdie)));
  unsigned Used;
  MTK_STP_FRAME Request;
  CHECK(MtkStpFullReceive(&Peer, Outbound, Bytes, &Used, &Request) == MtkStpFrameReady);
  CHECK(Used == Bytes && Request.Channel == 4 && Request.Length == sizeof(QueryAdie) &&
        Equals(Request.Data, QueryAdie, sizeof(QueryAdie)) && Peer.TxLength == 0);
  CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
  CHECK(MtkStpFullService(&Peer, 23) == MtkStpOk);
  if (AdieAck) {
    CHECK(MtkWmtModeReceive(&Mode, Peer.Context, sizeof(Ack), 23) == MtkWmtPending);
    CHECK(!Mode.Link.TxLength);
  } else {
    CHECK(Mode.Link.TxLength != 0);
  }
  return 0;
}

/* The next attempt sends the same read-only A-die query. */
static int RetryQuery(uint64_t Now)
{
  unsigned Used;
  MTK_STP_FRAME Request;
  CHECK(MtkWmtModeService(&Mode, Now) == MtkWmtPending && Mode.AdieAttempts == 2);
  CHECK(Bytes == sizeof(QueryAdie) + 6 && Equals(Outbound + 4, QueryAdie, sizeof(QueryAdie)));
  CHECK(MtkStpFullReceive(&Peer, Outbound, Bytes, &Used, &Request) == MtkStpFrameReady);
  CHECK(Used == Bytes && Request.Channel == 4 && Request.Length == sizeof(QueryAdie) &&
        Equals(Request.Data, QueryAdie, sizeof(QueryAdie)) && Peer.TxLength == 0);
  CHECK(MtkStpFullAccept(&Peer) == MtkStpOk);
  CHECK(MtkStpFullService(&Peer, Now + 1) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, sizeof(Ack), Now + 1) == MtkWmtPending);
  CHECK(!Mode.Link.TxLength);
  return 0;
}

static int Confirm(unsigned Split, int CommandAckFirst)
{
  CHECK(!SetupAdie(Split, CommandAckFirst, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, AdieReply, sizeof(AdieReply), 23) == MtkStpOk);
  const unsigned char *Data = Peer.Context;
  unsigned Cut = Split % (Peer.TxLength + 1U);
  CHECK(MtkWmtModeReceive(&Mode, Data, Cut, 23) == MtkWmtPending);
  CHECK(MtkWmtModeReceive(&Mode, Data + Cut, Peer.TxLength - Cut, 23) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeReady && Mode.AdieReplyStatus == MtkWmtOk && Mode.Link.AckPending);
  CHECK(MtkWmtModeService(&Mode, 24) == MtkWmtOk && Mode.Link.RxNext == 4 && Mode.Link.TxNext == 3);
  return 0;
}

static int Failures(void)
{
  unsigned Encoded;
  /* A failed set-chip-ID response is logged, then A-die is queried. */
  const unsigned char ChipDenied[] = {2, 2, 1, 0, 1};
  CHECK(!SetupChip(0, 1, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, ChipDenied, sizeof(ChipDenied), 21) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 21) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryAdie && Mode.ChipSetupStatus == MtkWmtRejected);
  CHECK(MtkWmtModeService(&Mode, 22) == MtkWmtPending && Mode.AdieAttempts == 1);
  CHECK(!SetupChip(0, 1, 1));
  CHECK(MtkWmtModeService(&Mode, 20 + MTK_WMT_MODE_TIMEOUT_MS - 1) == MtkWmtPending);
  CHECK(MtkWmtModeService(&Mode, 20 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtPending &&
        Mode.Stage == MtkWmtModeQueryAdie && Mode.ChipSetupStatus == MtkWmtUncertain);
  /* A late reply can reach receive before the timer processes expiry. */
  CHECK(!SetupChip(0, 1, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, ChipReply, sizeof(ChipReply), 21) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength,
                          20 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryAdie && Mode.ChipSetupStatus == MtkWmtUncertain &&
        MtkWmtModeService(&Mode, 20 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtPending);
  const unsigned char ChipMalformed[] = {2, 3, 1, 0, 0};
  CHECK(!SetupChip(0, 1, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, ChipMalformed, sizeof(ChipMalformed), 21) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 21) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryAdie && Mode.ChipSetupStatus == MtkWmtMalformed);
  CHECK(MtkWmtModeService(&Mode, 22) == MtkWmtPending && Mode.AdieAttempts == 1);
  /* An unacknowledged STP frame faults rather than being replayed as a new command. */
  CHECK(!SetupChip(0, 1, 0));
  CHECK(MtkWmtModeService(&Mode, 20 + MTK_STP_FULL_ACK_MS * (MTK_STP_FULL_RETRIES + 1U)) == MtkWmtUncertain &&
        Mode.Failure == MtkWmtUncertain);

  /* Stock retries a rejected A-die query once and requires success. */
  const unsigned char AdieDenied[] = {2, 2, 5, 0, 1};
  CHECK(!SetupAdie(0, 1, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, AdieDenied, sizeof(AdieDenied), 23) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 23) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeQueryAdie && !Mode.Sent && Mode.AdieAttempts == 1);
  CHECK(!RetryQuery(24));
  CHECK(MtkStpFullTransmit(&Peer, 4, AdieReply, sizeof(AdieReply), 25) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 25) == MtkWmtPending);
  CHECK(Mode.Stage == MtkWmtModeReady && Mode.AdieReplyStatus == MtkWmtOk && Mode.AdieAttempts == 2);
  CHECK(MtkWmtModeService(&Mode, 26) == MtkWmtOk);

  CHECK(!SetupAdie(0, 1, 1));
  CHECK(MtkStpFullTransmit(&Peer, 4, AdieDenied, sizeof(AdieDenied), 23) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 23) == MtkWmtPending);
  CHECK(!RetryQuery(24));
  CHECK(MtkStpFullTransmit(&Peer, 4, AdieDenied, sizeof(AdieDenied), 25) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Peer.Context, Peer.TxLength, 25) == MtkWmtRejected &&
        Mode.Failure == MtkWmtRejected && Mode.AdieAttempts == 2);

  /* A missing reply gets one more query; a second timeout is fatal. */
  CHECK(!SetupAdie(0, 1, 1));
  CHECK(MtkWmtModeService(&Mode, 22 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtPending &&
        !Mode.Sent && Mode.AdieAttempts == 1);
  CHECK(!RetryQuery(23 + MTK_WMT_MODE_TIMEOUT_MS));
  CHECK(MtkWmtModeService(&Mode, 23 + 2 * MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtUncertain &&
        Mode.Failure == MtkWmtUncertain && Mode.AdieAttempts == 2);
  CHECK(!SetupAdie(0, 1, 0));
  CHECK(MtkWmtModeService(&Mode, 22 + MTK_STP_FULL_ACK_MS * (MTK_STP_FULL_RETRIES + 1U)) == MtkWmtUncertain &&
        Mode.AdieAttempts == 1);
  const unsigned char Denied[] = {2, 4, 2, 0, 1, 3};
  const unsigned char Wrong[] = {2, 4, 2, 0, 0, 4};
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, 0) == MtkWmtPending);
  CHECK(MtkWmtModeService(&Mode, 1) == MtkWmtPending);
  const unsigned char BadAddress[16] = {2, 8, 4, 0, 0, 0, 0, 1, 4, 0, 0, 0x80};
  CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, 4, BadAddress, sizeof(BadAddress),
                     Inbound, sizeof(Inbound), &Encoded) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Encoded, 2) == MtkWmtMalformed);
  CHECK(!Start(4));
  CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, 4, Denied, sizeof(Denied),
                     Inbound, sizeof(Inbound), &Encoded) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Encoded, 6) == MtkWmtRejected);
  CHECK(MtkWmtModeService(&Mode, 7) == MtkWmtRejected && Writes == 5);
  CHECK(!Start(5));
  CHECK(MtkStpEncode(MTK_STP_BTIF_MANDATORY, 4, Wrong, sizeof(Wrong),
                     Inbound, sizeof(Inbound), &Encoded) == MtkStpOk);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Encoded, 6) == MtkWmtMalformed);
  CHECK(MtkWmtModeService(&Mode, 7) == MtkWmtMalformed && Writes == 5);
  CHECK(!Start(6));
  CHECK(MtkWmtModeService(&Mode, 4 + MTK_WMT_MODE_TIMEOUT_MS - 1) == MtkWmtPending);
  CHECK(MtkWmtModeService(&Mode, 4 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtUncertain);
  CHECK(MtkWmtModeReceive(&Mode, Inbound, Encoded, 5 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtUncertain);
  CHECK(Writes == 5);
  CHECK(!Switch(7));
  CHECK(MtkWmtModeService(&Mode, 16 + MTK_STP_FULL_ACK_MS) == MtkWmtPending);
  CHECK(Writes == 8 && Bytes == sizeof(Query) + 10 &&
        Equals(Outbound, (const unsigned char[]){0x7f, 0x7f, 0x7f, 0x7f}, 4));
  CHECK(MtkWmtModeService(&Mode, 16 + MTK_WMT_MODE_TIMEOUT_MS) == MtkWmtUncertain);
  CHECK(Writes == 8);
  CHECK(MtkWmtModeInit(&Mode, &Mode, MandatoryWrite, FullWrite, 0) == MtkWmtPending);
  Short = 1;
  CHECK(MtkWmtModeService(&Mode, 1) == MtkWmtUncertain);
  Short = 0;
  CHECK(MtkWmtModeService(&Mode, 2) == MtkWmtUncertain && Writes == 9);
  return 0;
}

int TestMain(void)
{
  for (unsigned Split = 0; Split <= 13; ++Split) {
    int Line = Confirm(Split, 0);
    if (Line) return Line;
    Line = Confirm(Split, 1);
    if (Line) return Line;
  }
  return Failures();
}

#ifdef STP_TEST_NATIVE
int main(void)
{
  int Line = TestMain();
  if (Line) fprintf(stderr, "MtkWmtModeTest.c:%d\n", Line);
  else printf("WMT mode switch passed %u assertions\n", T70WmtModeAssertions);
  return !!Line;
}
#endif
