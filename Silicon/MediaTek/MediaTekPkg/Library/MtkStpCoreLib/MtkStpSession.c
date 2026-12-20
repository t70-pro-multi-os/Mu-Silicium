// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkStpSession.h>

/* stp_add_to_rx_queue, stp_core.c:960-995. */
static unsigned RingRoom(const MTK_STP_RING *Ring) {
  return Ring->Read<=Ring->Write ?
    MTK_STP_RING_BYTES-Ring->Write+Ring->Read-1U : Ring->Read-Ring->Write-1U;
}

static void RingAdd(MTK_STP_RING *Ring,const unsigned char *Data,unsigned Length) {
  unsigned I;
  for (I=0;I<Length;I++) {
    Ring->Data[Ring->Write]=Data[I];
    Ring->Write=(Ring->Write+1U)%MTK_STP_RING_BYTES;
  }
}

/* stp_rest_ctx_state, stp_core.c:612-640. */
static void ResetState(MTK_STP_SESSION *S) {
  unsigned I;
  for (I=0;I<MTK_STP_TASKS;I++) S->Ring[I].Read=S->Ring[I].Write=0;
  S->Offered=0;
  (void)MtkStpDecoderInit(&S->Mandatory,MTK_STP_BTIF_MANDATORY);
  (void)MtkStpFullInit(&S->Full,S->Context,S->Write);
}

MTK_STP_STATUS MtkStpSessionInit(MTK_STP_SESSION *S,void *Context,
  MTK_STP_WRITE Write) {
  unsigned I;
  if (!S || !Write) return MtkStpInvalid;
  S->Context=Context;
  S->Write=Write;
  for (I=0;I<MTK_STP_TASKS;I++) { S->Event[I]=0; S->EventContext[I]=0; }
  S->Enabled=S->Ready=0;
  S->Mode=MTK_STP_BTIF_MANDATORY;
  ResetState(S);
  return MtkStpOk;
}

MTK_STP_STATUS MtkStpSessionRegister(MTK_STP_SESSION *S,unsigned Task,
  MTK_STP_EVENT Event,void *Context) {
  if (!S || Task>=MTK_STP_TASKS) return MtkStpInvalid;
  S->Event[Task]=Event;
  S->EventContext[Task]=Context;
  return MtkStpOk;
}

void MtkStpSessionEnable(MTK_STP_SESSION *S,unsigned Value) {
  if (!S) return;
  ResetState(S);
  S->Enabled=Value!=0;
}

void MtkStpSessionReady(MTK_STP_SESSION *S,unsigned Value) {
  if (S) S->Ready=Value!=0;
}

MTK_STP_STATUS MtkStpSessionSetMode(MTK_STP_SESSION *S,unsigned Mode) {
  if (!S) return MtkStpInvalid;
  if (Mode!=MTK_STP_BTIF_MANDATORY && Mode!=MTK_STP_BTIF_FULL)
    return MtkStpUnsupported;
  S->Mode=Mode;
  return MtkStpOk;
}

int MtkStpSessionSend(MTK_STP_SESSION *S,unsigned Task,
  const unsigned char *Data,unsigned Length,uint64_t NowMs) {
  unsigned Bytes=0,Written=0;
  /* stp_core.c:2596-2599; STP_MAX_PKT_LEN - MTKSTP_HEADER_SIZE is 1996. */
  if (!S || !Data || !Length || Length>MTK_STP_TX_MAX || Task>=MTK_STP_TASKS)
    return -1;
  /* stp_core.c:2655-2658: nothing leaves while STP is disabled. */
  if (!S->Enabled) return 0;
  if (S->Mode==MTK_STP_BTIF_MANDATORY) {
    /* stp_core.c:2659-2690: header, payload, two zero bytes. */
    if (MtkStpEncode(MTK_STP_BTIF_MANDATORY,Task,Data,Length,S->Tx,
          sizeof(S->Tx),&Bytes)!=MtkStpOk) return 0;
    if (S->Write(S->Context,S->Tx,Bytes,&Written)!=MtkStpOk || Written!=Bytes)
      return 0;
    return (int)Length;
  }
  /* stp_core.c:2691-2753: no window space returns 0 and the caller retries. */
  return MtkStpFullTransmit(&S->Full,Task,Data,Length,NowMs)==MtkStpOk ?
    (int)Length : 0;
}

unsigned MtkStpSessionReceive(MTK_STP_SESSION *S,unsigned Task,
  unsigned char *Buffer,unsigned Length) {
  MTK_STP_RING *Ring;
  unsigned Copied=0;
  if (!S || !Buffer || Task>=MTK_STP_TASKS) return 0;
  Ring=&S->Ring[Task];
  while (Copied<Length && Ring->Read!=Ring->Write) {
    Buffer[Copied++]=Ring->Data[Ring->Read];
    Ring->Read=(Ring->Read+1U)%MTK_STP_RING_BYTES;
  }
  return Copied;
}

void MtkStpSessionFlushRx(MTK_STP_SESSION *S,unsigned Task) {
  if (S && Task<MTK_STP_TASKS) S->Ring[Task].Read=S->Ring[Task].Write=0;
}

int MtkStpSessionRxEmpty(const MTK_STP_SESSION *S,unsigned Task) {
  return !S || Task>=MTK_STP_TASKS || S->Ring[Task].Read==S->Ring[Task].Write;
}

/* stp_sdio_process_packet (stp_core.c:262-300) and the queueing half of
 * stp_process_packet (1354-1429). Returns -1 when the queue has no room. */
static int Deliver(MTK_STP_SESSION *S,const MTK_STP_FRAME *Frame) {
  unsigned Task=Frame->Channel,Used=0,Size,Left;
  MTK_STP_RING *Ring;
  /* An inactive function's frame is dropped (and still acknowledged). */
  if (Task>=MTK_STP_TASKS || !S->Event[Task]) return 0;
  Ring=&S->Ring[Task];
  if (RingRoom(Ring)<Frame->Length) return -1;
  if (Task!=MTK_STP_TASK_WMT) {
    RingAdd(Ring,Frame->Data,Frame->Length);
    S->Event[Task](S->EventContext[Task],Task);
    return 0;
  }
  /* wmt_parser_data, stp_core.c:1009-1044: one WMT frame may carry several
   * packets of 4 + length bytes; each is queued and signalled on its own.
   * LTE coexistence packets are dropped because CFG_WMT_LTE_COEX_HANDLING is
   * 0 in this kernel (stp_exp.h:35-41, CONFIG_MTK_CONN_LTE_IDC_SUPPORT unset).
   * Linux does not compare the declared length with the frame; the copy is
   * bounded here because the frame view ends at Length. */
  while (Used<Frame->Length) {
    Left=Frame->Length-Used;
    if (Left<4U) break;
    Size=((unsigned)Frame->Data[Used+3U]<<8|Frame->Data[Used+2U])+4U;
    if (Size>Left) Size=Left;
    if (Frame->Data[Used+1U]!=MTK_STP_WMT_LTE_COEX) {
      RingAdd(Ring,Frame->Data+Used,Size);
      S->Event[Task](S->EventContext[Task],Task);
    }
    Used+=Size;
  }
  return 0;
}

MTK_STP_STATUS MtkStpSessionParse(MTK_STP_SESSION *S,const unsigned char *Data,
  unsigned Length,uint64_t NowMs) {
  unsigned Used=0,Consumed=0;
  MTK_STP_FRAME Frame;
  MTK_STP_STATUS Status;
  if (!S || (!Data && Length)) return MtkStpInvalid;
  /* stp_core.c:2387-2402: no parser runs while STP is disabled. */
  if (!S->Enabled) return MtkStpOk;
  if (S->Mode==MTK_STP_BTIF_MANDATORY) {
    while (Used<Length) {
      Status=MtkStpReceive(&S->Mandatory,Data+Used,Length-Used,&Consumed,&Frame);
      Used+=Consumed;
      if (Status==MtkStpFrameReady) { (void)Deliver(S,&Frame); continue; }
      if (Status==MtkStpNeedMore) break;
      /* stp_parser_data_in_mand_mode, stp_core.c:1780-1826: discard the rest
       * of this buffer and go back to MTKSTP_SYNC. */
      (void)MtkStpDecoderInit(&S->Mandatory,MTK_STP_BTIF_MANDATORY);
      break;
    }
    return MtkStpOk;
  }
  if (S->Offered) {
    if (Deliver(S,&S->OfferedFrame)) return MtkStpFull;
    S->Offered=0;
    (void)MtkStpFullAccept(&S->Full);
  }
  while (Used<Length) {
    Status=MtkStpFullReceive(&S->Full,Data+Used,Length-Used,&Consumed,&Frame);
    Used+=Consumed;
    if (Status==MtkStpNeedMore) break;
    if (Status!=MtkStpFrameReady) return Status;
    if (Deliver(S,&Frame)) {
      /* stp_core.c:1409-1429: no acknowledgement, the chip retries. A full
       * GPS queue is flushed first (1411-1414). */
      if (Frame.Channel==MTK_STP_TASK_GPS)
        MtkStpSessionFlushRx(S,MTK_STP_TASK_GPS);
      S->Offered=1;
      S->OfferedFrame=Frame;
      return MtkStpFull;
    }
    (void)MtkStpFullAccept(&S->Full);
  }
  /* stp_core.c:1391-1397: the acknowledgement goes out at once. */
  return MtkStpSessionService(S,NowMs);
}

MTK_STP_STATUS MtkStpSessionService(MTK_STP_SESSION *S,uint64_t NowMs) {
  MTK_STP_STATUS Status;
  if (!S) return MtkStpInvalid;
  if (!S->Enabled || S->Mode!=MTK_STP_BTIF_FULL) return MtkStpOk;
  Status=MtkStpFullService(&S->Full,NowMs);
  /* A blocked BTIF write keeps its work pending for the next call. */
  return Status==MtkStpFull ? MtkStpOk : Status;
}
