// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_STP_SESSION_H
#define MTK_STP_SESSION_H
/* The one STP session of the CONN chip, as common_main/core/stp_core.c keeps
 * it: the WMT owner opens and configures it, and every function sends and
 * receives on its own task index. Framing is the existing MtkStpCore
 * (mandatory mode) and MtkStpFull (full mode) code. Pure logic: the owner
 * serializes every call and supplies the BTIF write. */
#include <Library/MtkStpFull.h>

/* Task indexes, common_main/include/stp_exp.h:41-55. Bluetooth HCI uses 0
 * (bt/mt66xx/wmt/stp_chrdev_bt.c:438), WMT commands use 4 (wmt_ctrl.c:391). */
#define MTK_STP_TASK_BT 0U
#define MTK_STP_TASK_FM 1U
#define MTK_STP_TASK_GPS 2U
#define MTK_STP_TASK_WIFI 3U
#define MTK_STP_TASK_WMT 4U
#define MTK_STP_TASK_STP 5U
#define MTK_STP_TASK_INFO 6U /* GPSL5_TASK_INDX is the same number */
#define MTK_STP_TASK_ANT 7U
#define MTK_STP_TASKS 8U /* MTKSTP_MAX_TASK_NUM, stp_exp.h:58 */
#define MTK_STP_RING_BYTES 16384U /* MTKSTP_BUFFER_SIZE, stp_exp.h:61 */
/* WMT sub-type of an LTE coexistence packet, core/include/stp_core.h:34. */
#define MTK_STP_WMT_LTE_COEX 0x16U

/* mtk_wcn_stp_register_event_cb: called once per queued packet. */
typedef void (*MTK_STP_EVENT)(void *Context, unsigned Task);

typedef struct {
  unsigned Read, Write; /* read_p, write_p */
  unsigned char Data[MTK_STP_RING_BYTES];
} MTK_STP_RING;

typedef struct {
  void *Context;
  MTK_STP_WRITE Write; /* sys_if_tx */
  MTK_STP_EVENT Event[MTK_STP_TASKS]; /* event_callback_tbl, stp_exp.c:133-144 */
  void *EventContext[MTK_STP_TASKS];
  unsigned Enabled, Ready, Mode; /* f_enable, f_ready, f_mode */
  unsigned Offered; /* a full-mode frame waits for queue room, not acknowledged */
  MTK_STP_FRAME OfferedFrame;
  MTK_STP_DECODER Mandatory;
  MTK_STP_FULL_LINK Full;
  MTK_STP_RING Ring[MTK_STP_TASKS];
  unsigned char Tx[MTK_STP_FRAME_MAX];
} MTK_STP_SESSION;

/* Software state only. Mode starts as BTIF mandatory, disabled. */
MTK_STP_STATUS MtkStpSessionInit(MTK_STP_SESSION *Session, void *Context,
  MTK_STP_WRITE Write);
/* mtk_wcn_stp_register_event_cb. A task without a callback is inactive and
 * its frames are dropped (stp_exp.c:158-173, stp_core.c:275-298). Event 0
 * unregisters. */
MTK_STP_STATUS MtkStpSessionRegister(MTK_STP_SESSION *Session, unsigned Task,
  MTK_STP_EVENT Event, void *Context);
/* mtk_wcn_stp_enable, stp_core.c:2420-2434: resets queues, parser and
 * sequence numbers (stp_rest_ctx_state, 612-640), then stores the flag. */
void MtkStpSessionEnable(MTK_STP_SESSION *Session, unsigned Value);
/* mtk_wcn_stp_ready, stp_core.c:2490-2506. */
void MtkStpSessionReady(MTK_STP_SESSION *Session, unsigned Value);
/* mtk_wcn_stp_set_mode, stp_core.c:2951-2955. Mode is MTK_STP_BTIF_MANDATORY
 * or MTK_STP_BTIF_FULL; it takes effect with the next Enable, as in
 * _wmt_soc_mode_ctrl (wmt_ic_soc.c:1157-1172). */
MTK_STP_STATUS MtkStpSessionSetMode(MTK_STP_SESSION *Session, unsigned Mode);
/* mtk_wcn_stp_send_data, stp_core.c:2585-2770. Returns Length when the frame
 * left, 0 when nothing was sent (disabled, no window space, short write: the
 * caller retries) and -1 for a bad length. */
int MtkStpSessionSend(MTK_STP_SESSION *Session, unsigned Task,
  const unsigned char *Data, unsigned Length, uint64_t NowMs);
/* mtk_wcn_stp_receive_data, stp_core.c:2844-2902: bytes copied, 0 if empty. */
unsigned MtkStpSessionReceive(MTK_STP_SESSION *Session, unsigned Task,
  unsigned char *Buffer, unsigned Length);
/* mtk_wcn_stp_flush_rx_queue and mtk_wcn_stp_is_rxqueue_empty. */
void MtkStpSessionFlushRx(MTK_STP_SESSION *Session, unsigned Task);
int MtkStpSessionRxEmpty(const MTK_STP_SESSION *Session, unsigned Task);
/* mtk_wcn_stp_parser_data, stp_core.c:2368-2405: bytes from BTIF. Returns
 * MtkStpFull when a full-mode frame found its queue full: the frame stays
 * unacknowledged (stp_core.c:1409-1429) and is queued by a later call; the
 * rest of this buffer may be dropped because the chip sends it again.
 * MtkStpFaulted means the full link cannot continue; Linux starts the
 * whole-chip reset from there. */
MTK_STP_STATUS MtkStpSessionParse(MTK_STP_SESSION *Session,
  const unsigned char *Data, unsigned Length, uint64_t NowMs);
/* The transmit timer of full mode (MTKSTP_TX_TIMEOUT 180 ms, retry limit 10,
 * stp_core.h:126-127). MtkStpFaulted: the retry limit is reached and Linux
 * resets the whole chip (stp_core.c:750-776, wmt_lib_btm_cb wmt_lib.c:2129). */
MTK_STP_STATUS MtkStpSessionService(MTK_STP_SESSION *Session, uint64_t NowMs);

#endif
