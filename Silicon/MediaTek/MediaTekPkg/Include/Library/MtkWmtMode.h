// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_WMT_MODE_H
#define MTK_WMT_MODE_H

#include <Library/MtkStpFull.h>

#define MTK_WMT_MODE_SETTLE_MS 10U
#define MTK_WMT_MODE_TIMEOUT_MS 2000U
/* wmt_ic_soc.c calls wmt_core_init_script_retry(..., 1, 0). */
#define MTK_WMT_ADIE_ATTEMPTS 2U

typedef enum {
  MtkWmtModeReadChipId, MtkWmtModeReadHardwareVersion,
  MtkWmtModeReadFirmwareVersion, MtkWmtModeQueryMandatory,
  MtkWmtModeSetFull, MtkWmtModeQueryFull, MtkWmtModeSetChipId,
  MtkWmtModeQueryAdie, MtkWmtModeReady
} MTK_WMT_MODE_STAGE;

typedef struct {
  MTK_STP_DECODER Decoder;
  MTK_STP_FULL_LINK Link;
  void *Context;
  MTK_STP_WRITE WriteMandatory;
  uint64_t SinceMs;
  MTK_WMT_MODE_STAGE Stage;
  MTK_WMT_STATUS Failure;          /* fatal transport or mode failure */
  MTK_WMT_STATUS ChipSetupStatus;  /* nonfatal set-chip-ID result */
  MTK_WMT_STATUS AdieReplyStatus;
  unsigned Sent, ReplyBytes, AdieAttempts;
  uint32_t ChipId, HardwareVersion, FirmwareVersion;
  unsigned char RegisterReply[16];
} MTK_WMT_MODE;

/* On a newly booted MCU, read GEN_HCR, GEN_HVR and GEN_FVR in mandatory
 * mode, switch to full mode, send the MT6789 SoC ID and query A-die as in
 * the stock mtk_wcn_soc_sw_init. The owner serializes RX,
 * timer and writes and drains the FIFO after Service. A mode-switch or link
 * failure is terminal. A set-chip-ID response error is recorded in
 * ChipSetupStatus and is nonfatal; A-die must reply after at most two tries.
 * These are startup steps, not the complete stock RF initialization.
 * Do not run other WMT transactions in parallel. */
MTK_WMT_STATUS MtkWmtModeInit(MTK_WMT_MODE *Mode, void *Context,
  MTK_STP_WRITE WriteMandatory, MTK_STP_WRITE WriteFull, uint64_t NowMs);

/* Pending includes queue pressure. Uncertain includes timeout or partial IO.
 * Ok means both the new mode's WMT response and the command's STP ACK arrived,
 * and any response ACK was accepted by the TX backend. Subsequent traffic
 * can use Link directly with the same serial ownership. */
MTK_WMT_STATUS MtkWmtModeService(MTK_WMT_MODE *Mode, uint64_t NowMs);
/* Route received FIFO bytes in order through the current decoder. When the
 * set-mode reply ends, remaining bytes in the batch already use full mode.
 * Non-WMT payloads during bring-up are acknowledged and discarded. */
MTK_WMT_STATUS MtkWmtModeReceive(MTK_WMT_MODE *Mode,
  const unsigned char *Data, unsigned Length, uint64_t NowMs);

#endif
