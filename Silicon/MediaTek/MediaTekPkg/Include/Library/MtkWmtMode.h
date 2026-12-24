// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_WMT_MODE_H
#define MTK_WMT_MODE_H

#include <Library/MtkStpFull.h>

#define MTK_WMT_MODE_TIMEOUT_MS 2000U /* WMT_LIB_RX_TIMEOUT, wmt_lib.h */

/* One stage per command of the stock MT6789 power-on, in its order. */
typedef enum {
  MtkWmtModeReadChipId, MtkWmtModeReadHardwareVersion, MtkWmtModeReadFirmwareVersion,
  MtkWmtModeQueryMandatory, MtkWmtModeSetFull, MtkWmtModeQueryFull,
  MtkWmtModeSetChipId, MtkWmtModeQueryAdie, MtkWmtModeBtTssi,
  MtkWmtModeAntennaSwap, MtkWmtModeCalibration, MtkWmtModeCoexBtCtrl,
  MtkWmtModeCoexOppRatio, MtkWmtModeCoexScanRatio, MtkWmtModeFmStrap,
  MtkWmtModeUtcSync, MtkWmtModeBlankStatus, MtkWmtModeReady
} MTK_WMT_MODE_STAGE;

typedef struct {
  MTK_STP_DECODER Decoder;
  MTK_STP_FULL_LINK Link;
  void *Context;
  MTK_STP_WRITE WriteMandatory;
  uint64_t SinceMs, StartMs, UtcUs;
  MTK_WMT_MODE_STAGE Stage;
  MTK_WMT_STATUS Failure;  /* fatal transport or command failure */
  MTK_WMT_STATUS Reply;    /* compare result of the reply being received */
  uint32_t FailedSteps;    /* one bit per stage that failed where stock goes on */
  unsigned Sent, ReplyBytes, Attempts;
  uint32_t ChipId, HardwareVersion, FirmwareVersion;
  unsigned char RegisterReply[16];
} MTK_WMT_MODE;

/* Run the stock WMT power-on on a newly booted MCU: wmt_core_hw_check, the
 * full mtk_wcn_soc_sw_init and the UTC and blank status that follow it. Call
 * before any BT, WLAN, FM or GPS function-on. UtcUs is the UTC time at NowMs
 * in microseconds since 1970. The owner serializes RX, timer and writes, drains
 * the FIFO after Service and runs no other WMT command in parallel. */
MTK_WMT_STATUS MtkWmtModeInit(MTK_WMT_MODE *Mode, void *Context,
  MTK_STP_WRITE WriteMandatory, MTK_STP_WRITE WriteFull, uint64_t NowMs, uint64_t UtcUs);

/* Pending includes queue pressure. Uncertain includes timeout or partial IO.
 * Ok means that every step ended, the last command's STP ACK arrived and the
 * TX backend took any response ACK. Subsequent traffic can use Link directly
 * with the same serial ownership. */
MTK_WMT_STATUS MtkWmtModeService(MTK_WMT_MODE *Mode, uint64_t NowMs);
/* Route received FIFO bytes in order through the current decoder. When the
 * set-mode reply ends, remaining bytes in the batch already use full mode.
 * Non-WMT payloads during bring-up are acknowledged and discarded. */
MTK_WMT_STATUS MtkWmtModeReceive(MTK_WMT_MODE *Mode,
  const unsigned char *Data, unsigned Length, uint64_t NowMs);

#endif
