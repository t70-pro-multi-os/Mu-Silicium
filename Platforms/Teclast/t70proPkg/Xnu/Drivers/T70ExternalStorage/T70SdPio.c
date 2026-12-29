/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "T70SdPio.h"
#include <stdbool.h>

/* MT6789 MSDC1, using the transfer mode left by the T70 MsdcDxe. */
enum {
  MsdcCfg = 0x00,
  MsdcInt = 0x0c,
  MsdcIntEn = 0x10,
  MsdcFifoCs = 0x14,
  MsdcRxData = 0x1c,
  SdcCmd = 0x34,
  SdcArg = 0x38,
  SdcStatus = 0x3c,
  SdcResponse = 0x40,
  SdcBlockCount = 0x50,

  ConfigSdMode = 1U << 0,
  ConfigClockOn = 1U << 1,
  ConfigReset = 1U << 2,
  ConfigPio = 1U << 3,
  ConfigClockStable = 1U << 7,
  StatusBusy = (1U << 0) | (1U << 1),

  IntAutoDone = 1U << 3,
  IntAutoTimeout = 1U << 4,
  IntAutoCrc = 1U << 5,
  IntCmdDone = 1U << 8,
  IntCmdTimeout = 1U << 9,
  IntCmdCrc = 1U << 10,
  IntTransferDone = 1U << 12,
  IntDataTimeout = 1U << 14,
  IntDataCrc = 1U << 15,

  R1Response = 1U << 7,
  SingleBlock = 1U << 11,
  MultipleBlocks = 1U << 12,
  AutoCmd12 = 1U << 28,
  BlockLengthShift = 16,
  R1ErrorBits = 0xfff80008U,
  FifoClear = 1U << 31,
  FifoBytes = 128U,
  PollTimeoutUs = 100000U,
  FifoDrainUs = 1000U
};

#define INT_TIMEOUTS (IntAutoTimeout | IntCmdTimeout | IntDataTimeout)
#define INT_ERRORS (IntAutoCrc | IntCmdCrc | IntDataCrc)
#define INT_TRANSFER (INT_TIMEOUTS | INT_ERRORS | IntAutoDone | IntCmdDone | IntTransferDone)

static T70_SD_READ_STATUS CheckInterrupts(uint32_t Flags)
{
  if ((Flags & INT_ERRORS) != 0) {
    return T70SdReadError;
  }
  if ((Flags & INT_TIMEOUTS) != 0) {
    return T70SdReadTimeout;
  }
  return T70SdReadSuccess;
}

static bool WaitClear(const T70_SD_IO *Io, uint32_t Reg, uint32_t Mask)
{
  for (uint32_t Elapsed = 0; Elapsed < PollTimeoutUs; Elapsed += 10) {
    if ((Io->Read32(Io->Context, Reg) & Mask) == 0) {
      return true;
    }
    Io->Delay(Io->Context, 10);
  }
  return false;
}

static T70_SD_READ_STATUS WaitResponse(const T70_SD_IO *Io)
{
  for (uint32_t Elapsed = 0; Elapsed < PollTimeoutUs; Elapsed++) {
    uint32_t Flags = Io->Read32(Io->Context, MsdcInt);
    T70_SD_READ_STATUS Result = CheckInterrupts(Flags);
    if (Result != T70SdReadSuccess) {
      return Result;
    }
    if ((Flags & IntCmdDone) != 0) {
      Io->Write32(Io->Context, MsdcInt, IntCmdDone);
      return (Io->Read32(Io->Context, SdcResponse) & R1ErrorBits) == 0
        ? T70SdReadSuccess : T70SdReadError;
    }
    Io->Delay(Io->Context, 1);
  }
  return T70SdReadTimeout;
}

static void ReadFifo(const T70_SD_IO *Io, uint32_t Bytes, uint8_t *Data)
{
  while (Bytes >= 4) {
    uint32_t Word = Io->Read32(Io->Context, MsdcRxData);
    Data[0] = (uint8_t)Word;
    Data[1] = (uint8_t)(Word >> 8);
    Data[2] = (uint8_t)(Word >> 16);
    Data[3] = (uint8_t)(Word >> 24);
    Data += 4;
    Bytes -= 4;
  }
  while (Bytes-- != 0) {
    *Data++ = Io->Read8(Io->Context, MsdcRxData);
  }
}

static T70_SD_READ_STATUS ReadPayload(const T70_SD_IO *Io, bool Multi, uint32_t Bytes,
                                     uint8_t *Data)
{
  uint32_t Idle = 0;
  while (true) {
    uint32_t Flags = Io->Read32(Io->Context, MsdcInt);
    T70_SD_READ_STATUS Result = CheckInterrupts(Flags);
    if (Result != T70SdReadSuccess) {
      return Result;
    }

    uint32_t Available = Io->Read32(Io->Context, MsdcFifoCs) & 0xffU;
    if (Available > FifoBytes || Available > Bytes) {
      return T70SdReadError;
    }
    if (Available != 0) {
      ReadFifo(Io, Available, Data);
      Data += Available;
      Bytes -= Available;
      Idle = 0;
    }

    // With the MT6789 async FIFO, completion can arrive before the last bytes.
    bool Complete = (Flags & IntTransferDone) != 0;
    if (Complete && Bytes == 0 && (!Multi || (Flags & IntAutoDone) != 0)) {
      if (!WaitClear(Io, SdcStatus, StatusBusy)) {
        return T70SdReadTimeout;
      }
      Flags = Io->Read32(Io->Context, MsdcInt);
      Result = CheckInterrupts(Flags);
      Io->Write32(Io->Context, MsdcInt, Flags & INT_TRANSFER);
      return Result;
    }
    if (Available == 0) {
      if (++Idle >= (Complete && Bytes != 0 ? FifoDrainUs : PollTimeoutUs)) {
        return T70SdReadTimeout;
      }
      Io->Delay(Io->Context, 1);
    }
  }
}

T70_SD_READ_STATUS T70SdPioRead(const T70_SD_IO *Io, uint32_t LastLba,
                              uint32_t FirstLba, uint32_t Blocks, uint8_t *Data)
{
  const uint32_t RequiredConfig = ConfigSdMode | ConfigClockOn | ConfigPio | ConfigClockStable;
  if (!Io || !Io->Read32 || !Io->Read8 || !Io->Write32 || !Io->Delay || !Data ||
      LastLba <= T70_SD_MAX_BYTE_ADDRESSED_LBA || FirstLba > LastLba ||
      Blocks == 0 || Blocks > T70_SD_MAX_READ_BLOCKS || Blocks - 1 > LastLba - FirstLba) {
    return T70SdReadBadArgument;
  }

  if ((Io->Read32(Io->Context, MsdcCfg) & (RequiredConfig | ConfigReset)) != RequiredConfig) {
    return T70SdReadNotReady;
  }
  if (!WaitClear(Io, SdcStatus, StatusBusy)) {
    return T70SdReadTimeout;
  }

  Io->Write32(Io->Context, MsdcIntEn, 0);
  Io->Write32(Io->Context, MsdcInt, INT_TRANSFER);
  Io->Write32(Io->Context, MsdcFifoCs, Io->Read32(Io->Context, MsdcFifoCs) | FifoClear);
  if (!WaitClear(Io, MsdcFifoCs, FifoClear)) {
    return T70SdReadTimeout;
  }

  const bool Multi = Blocks > 1;
  const uint32_t ReadCommand = Multi ? (18U | MultipleBlocks | AutoCmd12) : (17U | SingleBlock);
  Io->Write32(Io->Context, SdcBlockCount, Blocks);
  Io->Write32(Io->Context, SdcArg, FirstLba);
  Io->Write32(Io->Context, SdcCmd, ReadCommand | R1Response | (T70_SD_BLOCK_BYTES << BlockLengthShift));
  T70_SD_READ_STATUS Result = WaitResponse(Io);
  if (Result != T70SdReadSuccess) {
    return Result;
  }
  return ReadPayload(Io, Multi, Blocks * T70_SD_BLOCK_BYTES, Data);
}
