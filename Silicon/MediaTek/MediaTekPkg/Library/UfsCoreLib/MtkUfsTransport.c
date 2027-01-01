/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Library/MtkUfsTransport.h>
#include <Library/MtkUfsCore.h>

#define UFS_QUERY_READ_DESCRIPTOR  1U
#define UFS_QUERY_UNIT_DESCRIPTOR  2U
#define UFS_QUERY_DESC_MAX_BYTES   255U
/* 32-byte response header followed by the requested descriptor, rounded up
 * to a dword. This command does not use a PRDT. */
#define UFS_UNIT_RESPONSE_BYTES    288U
#define UFS_UNIT_PRD_OFFSET        (MTK_UFS_RESPONSE_OFFSET+UFS_UNIT_RESPONSE_BYTES)
#define UFS_HC_IS_UCCS             (1U << 10)
#define UFS_HC_HCS_UCRDY           (1U << 3)
#define UFS_HC_UIC_HIBERN8_ENTER   0x17U
#define UFS_HC_UIC_CMD_OFFSET      0x90U
#define UFS_HC_UIC_ARG2_OFFSET     0x98U
#define UFS_T70_IP_VERSION_OFFSET  0x2240U
#define UFS_T70_DEBUG_SEL_OFFSET   0x22C0U
#define UFS_T70_LINK_PROBE_OFFSET  0x22C8U
#define UFS_T70_DEBUG_B0_OFFSET    0x22D0U

static uint32_t R(MTK_UFS_TRANSPORT *T, uint32_t O) { return T->Io.Read32(T->Io.Context,O); }
static void W(MTK_UFS_TRANSPORT *T, uint32_t O, uint32_t V) { T->Io.Write32(T->Io.Context,O,V); }
static void Fence(MTK_UFS_TRANSPORT *T) { T->Io.Fence(T->Io.Context); }
/* The DMA area is device memory on Windows ARM64 (uncached common buffer):
 * every access there must be aligned, and each one is a bus transaction of
 * its own. Clearing 128 KiB a byte at a time took milliseconds a command;
 * aligned eight-byte stores cut the transactions to an eighth. */
static void Zero(volatile uint8_t *P, size_t N) {
  while(N && ((uintptr_t)P&7U)) { *P++=0; N--; }
  while(N>=8) { *(volatile uint64_t *)P=0; P+=8; N-=8; }
  while(N--) *P++=0;
}
/* Caller data (ordinary memory, any alignment) into the DMA area: aligned
 * eight-byte stores once the destination is aligned. */
static void CopyIn(volatile uint8_t *P, const uint8_t *S, size_t N) {
  while(N && ((uintptr_t)P&7U)) { *P++=*S++; N--; }
  while(N>=8) {
    uint64_t V=0; unsigned I;
    for(I=0;I<8;I++) V|=(uint64_t)S[I]<<(8U*I);
    *(volatile uint64_t *)P=V; P+=8; S+=8; N-=8;
  }
  while(N--) *P++=*S++;
}
static void Le32(volatile uint8_t *P, uint32_t V) {
  P[0]=(uint8_t)V; P[1]=(uint8_t)(V>>8); P[2]=(uint8_t)(V>>16); P[3]=(uint8_t)(V>>24);
}
static void Be32(volatile uint8_t *P, uint32_t V) {
  P[0]=(uint8_t)(V>>24); P[1]=(uint8_t)(V>>16); P[2]=(uint8_t)(V>>8); P[3]=(uint8_t)V;
}
static uint32_t ReadLe32(const volatile uint8_t *P) {
  return (uint32_t)P[0]|((uint32_t)P[1]<<8)|((uint32_t)P[2]<<16)|((uint32_t)P[3]<<24);
}
static uint32_t B32(const uint8_t *P) {
  return ((uint32_t)P[0]<<24)|((uint32_t)P[1]<<16)|((uint32_t)P[2]<<8)|P[3];
}
static uint64_t B64(const uint8_t *P) { return ((uint64_t)B32(P)<<32)|B32(P+4); }

int MtkUfsTransportReadCdb(const uint8_t *C, size_t N, uint32_t Bytes) {
  uint64_t Lba=0, Blocks=0, MaxBlocks=MTK_UFS_USER_BYTES/MTK_UFS_BLOCK_BYTES;
  if (!C || N<6 || N>16 || Bytes>MTK_UFS_DATA_BYTES) return 0;
  /* Restrict control bits (including LINK/NACA), reserved flags and allocations,
   * so a data-in flag cannot hide a device-changing/vendor operation. */
  switch(C[0]) {
  case 0x00: return N==6 && !C[1] && !C[2] && !C[3] && !C[4] && !C[5] && !Bytes;
  case 0x03: return N==6 && !(C[1]&~1U) && !C[2] && !C[3] && !C[5] && C[4]==Bytes;
  case 0x12: return N==6 && !(C[1]&~1U) && ((C[1]&1U)||!C[2]) && !C[5] &&
                    (((uint32_t)C[3]<<8)|C[4])==Bytes;
  /* MODE SENSE: page control only selects which values are read. */
  case 0x1a: return N==6 && !(C[1]&~8U) && !C[3] && !C[5] && C[4]==Bytes;
  case 0x5a: return N==10 && !(C[1]&~0x18U) && !C[3] && !C[4] && !C[5] &&
                    !C[6] && !C[9] && (((uint32_t)C[7]<<8)|C[8])==Bytes;
  case 0x25: return N==10 && !C[1] && !B32(C+2) && !C[6] && !C[7] && !C[8] && !C[9] && Bytes==8;
  case 0x9e: return N==16 && C[1]==0x10 && !B64(C+2) && !C[14] && !C[15] &&
                    B32(C+10)==Bytes && Bytes;
  /* READ(6/10/12/16), DPO and FUA (0x18) allowed; reject protection/group/control extensions. */
  case 0x08:
    if(N!=6 || C[1]&0xe0U || C[5]) return 0;
    Lba=((uint32_t)(C[1]&0x1fU)<<16)|((uint32_t)C[2]<<8)|C[3]; Blocks=C[4]?C[4]:256; break;
  case 0x28:
    if(N!=10 || (C[1]&~0x18U) || C[6] || C[9]) return 0;
    Lba=B32(C+2); Blocks=((uint32_t)C[7]<<8)|C[8]; break;
  case 0xa8:
    if(N!=12 || (C[1]&~0x18U) || C[10] || C[11]) return 0;
    Lba=B32(C+2); Blocks=B32(C+6); break;
  case 0x88:
    if(N!=16 || (C[1]&~0x18U) || C[14] || C[15]) return 0;
    Lba=B64(C+2); Blocks=B32(C+10); break;
  default: return 0;
  }
  return Lba<MaxBlocks && Blocks<=MaxBlocks-Lba && Blocks<=MTK_UFS_DATA_BYTES/MTK_UFS_BLOCK_BYTES &&
         Blocks*MTK_UFS_BLOCK_BYTES==Bytes;
}

int MtkUfsTransportWriteCdb(const uint8_t *C, size_t N, uint32_t Bytes) {
  uint8_t Read[16];
  uint64_t Lba,Blocks,Max=MTK_UFS_USER_BYTES/MTK_UFS_BLOCK_BYTES;
  size_t I;
  if(!C || N<6 || N>16) return 0;
  for(I=0;I<N;I++) Read[I]=C[I];
  switch(C[0]) {
  case 0x0a: Read[0]=0x08; break;
  case 0x2a: Read[0]=0x28; break;
  case 0xaa: Read[0]=0xa8; break;
  case 0x8a: Read[0]=0x88; break;
  case 0x35:
    if(N!=10 || Bytes || C[1] || C[6] || C[9]) return 0;
    Lba=B32(C+2); Blocks=((uint32_t)C[7]<<8)|C[8];
    return Lba<Max && Blocks<=Max-Lba;
  case 0x91:
    if(N!=16 || Bytes || C[1] || C[14] || C[15]) return 0;
    Lba=B64(C+2); Blocks=B32(C+10);
    return Lba<Max && Blocks<=Max-Lba;
  /* UNMAP of LU2 blocks (Linux sd discard); the parameter list is data-out. */
  case 0x42:
    return N==10 && !(C[1]&~1U) && !C[2] && !C[3] && !C[4] && !C[5] && !(C[6]&~0x3fU) &&
           !C[9] && (((uint32_t)C[7]<<8)|C[8])==Bytes && Bytes>=8 && Bytes<=MTK_UFS_DATA_BYTES;
  default: return 0;
  }
  return MtkUfsTransportReadCdb(Read,N,Bytes);
}

uint32_t MtkUfsTransportSlotCount(uint32_t Cap) {
  uint32_t Slots=(Cap&0x1fU)+1U;
  if(Cap==UINT32_MAX) return 1;
  return Slots<MTK_UFS_MAX_TRANSFER_SLOTS?Slots:MTK_UFS_MAX_TRANSFER_SLOTS;
}
MTK_UFS_IO_STATUS MtkUfsTransportAttach(MTK_UFS_TRANSPORT *T,
  const MTK_UFS_TRANSPORT_IO *Io, volatile void *Dma, size_t DmaBytes, uint64_t Physical) {
  return MtkUfsTransportAttachSlots(T,Io,Dma,DmaBytes,Physical,1);
}
MTK_UFS_IO_STATUS MtkUfsTransportAttachSlots(MTK_UFS_TRANSPORT *T,
  const MTK_UFS_TRANSPORT_IO *Io, volatile void *Dma, size_t DmaBytes, uint64_t Physical, uint32_t Slots) {
  MTK_UFS_TRANSPORT C={0};
  uint32_t Cap,Version,Hcs;
  uint64_t Limit;
  if(!T || !Io || !Io->Read32 || !Io->Write32 || !Io->Fence || !Io->StallUs || !Dma ||
     !Slots || Slots>MTK_UFS_MAX_TRANSFER_SLOTS || DmaBytes<Slots*MTK_UFS_DMA_BYTES ||
     (Physical&1023U) || ((uintptr_t)Dma&7U)) return MtkUfsIoInvalid;
  /* Construct a local candidate; never overwrite an already-owned transport. */
  if(T->Attached || T->Active || T->Faulted) return MtkUfsIoBusy;
  C.Io=*Io; C.Dma=Dma; C.Physical=Physical;
  Cap=R(&C,0); Version=R(&C,8);
  Limit=(Cap&(1U<<24))?0x1000000000ULL:0x100000000ULL;
  C.SlotCount=(uint8_t)MtkUfsTransportSlotCount(Cap);
  if(Slots<C.SlotCount) C.SlotCount=(uint8_t)Slots;
  if(Cap==UINT32_MAX || (Version!=0x200U && Version!=0x210U) ||
     Physical>=Limit || C.SlotCount*MTK_UFS_DMA_BYTES>Limit-Physical) return MtkUfsIoInvalid;
  Hcs=R(&C,0x30);
  if(Hcs==UINT32_MAX || R(&C,0x34)!=1U || (Hcs&0xfU)!=0xfU || R(&C,0x58) || R(&C,0x78) ||
     R(&C,0x60) || R(&C,0x80) || R(&C,0x24) || R(&C,0x50) || R(&C,0x54) ||
     R(&C,0x70) || R(&C,0x74) || R(&C,0x18) || MtkUfsTransportErrorsFatal(&C,R(&C,0x20))) return MtkUfsIoNotReady;
  C.DmaLimit=Limit;
  C.NextTag=1;
  C.Attached=1;
  *T=C;
  /* The first stride contains the whole UTRD list. Other strides are
   * prepared per command, before their doorbell bits are set. */
  Zero(T->Dma,MTK_UFS_DMA_BYTES);
  W(T,0x50,(uint32_t)Physical); W(T,0x54,(uint32_t)(Physical>>32));
  W(T,0x70,(uint32_t)(Physical+0x400)); W(T,0x74,(uint32_t)((Physical+0x400)>>32));
  /* Keep per-command completion interrupts enabled. */
  W(T,0x4c,0); W(T,0x20,MTK_UFS_INTERRUPTS); Fence(T);
  W(T,0x60,1); Fence(T);
  if(R(T,0x60)!=1U) { T->Faulted=1; return MtkUfsIoError; }
  return MtkUfsIoSuccess;
}

/* Revalidate the live host/DMA layout before submission and completion.
 * Each UTRD in this list belongs to the same initialized transport;
 * an old Attached flag cannot authorize a foreign descriptor list. */
static int HostOwned(MTK_UFS_TRANSPORT *T) {
  uint32_t Hcs=R(T,0x30),Ie=R(T,0x24);
  return Hcs!=UINT32_MAX && (Hcs&0xbU)==0xbU && R(T,0x34)==1U &&
    R(T,0x60)==1U && R(T,0x80)==0U && R(T,0x78)==0U &&
    (Ie==0U || Ie==MTK_UFS_INTERRUPTS) &&
    R(T,0x50)==(uint32_t)T->Physical && R(T,0x54)==(uint32_t)(T->Physical>>32) &&
    R(T,0x70)==(uint32_t)(T->Physical+0x400U) &&
    R(T,0x74)==(uint32_t)((T->Physical+0x400U)>>32);
}

static void NoteFault(MTK_UFS_TRANSPORT *T,uint8_t Reason,uint32_t Is,uint32_t Door) {
  size_t I;
  if(T->FaultReason) return;
  T->FaultReason=Reason; T->FaultIs=Is; T->FaultDoor=Door; T->FaultOcs=T->Dma[8];
  for(I=0;I<sizeof(T->FaultResponse);I++) T->FaultResponse[I]=T->Dma[MTK_UFS_RESPONSE_OFFSET+I];
}

/* Linux ufshcd_check_errors and ufshcd_update_uic_error. INT_FATAL_ERRORS
 * need the error handler's host reset. Behind UIC_ERROR only a data link
 * PA_INIT error does; PHY lane errors and LINERESET are logged, NL/TL/DME
 * errors are retried by software, and DL NAC/replay errors matter only with a
 * device quirk this device does not have. Stock LK logs such lane errors. */
int MtkUfsTransportErrorsFatal(MTK_UFS_TRANSPORT *T,uint32_t Is) {
  size_t I;
  if(!T || Is==UINT32_MAX || (Is&MTK_UFS_FATAL_INTERRUPTS)) return 1;
  if(!(Is&MTK_UFS_UIC_ERROR_INTERRUPT)) return 0;
  for(I=0;I<5;I++) {
    T->Uec[I]=R(T,0x38U+4U*(uint32_t)I);
    if(T->Uec[I]==UINT32_MAX) return 1;
  }
  T->UicErrors++;
  return (T->Uec[1]&0x80000000U) && (T->Uec[1]&0x2000U);
}

static MTK_UFS_IO_STATUS Submit(MTK_UFS_TRANSPORT *T,uint32_t Slot,int Queued,
  const uint8_t *Cdb,size_t N,uint32_t Bytes,int Nop,int Write,const void *Data,uint8_t Lun,
  int DevicePower,uint8_t QueryOpcode,const MTK_UFS_SEGMENT *Segments,uint32_t Count) {
  MTK_UFS_SLOT *Command;
  volatile uint8_t *D,*C,*Area;
  uint32_t Bit,Door,DmaBytes,ResponseBytes,PrdOffset;
  uint64_t Base,A;
  size_t I;
  if(!T || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(Slot>=T->SlotCount) return MtkUfsIoInvalid;
  Bit=1U<<Slot;
  if((T->Active&Bit) || (T->Active && (!Queued || T->Exclusive)) ||
     T->UicPending || T->Hibernate8CommandDone) return MtkUfsIoBusy;
  if(QueryOpcode) {
    if((QueryOpcode!=UFS_QUERY_READ_DESCRIPTOR && QueryOpcode!=5U && QueryOpcode!=7U) ||
       Nop || Write || Cdb || N || Bytes || Lun || DevicePower) return MtkUfsIoInvalid;
  } else if(DevicePower) {
    if((DevicePower!=1 && DevicePower!=2) || Nop || Write || Lun!=MTK_UFS_DEVICE_WLUN || !Cdb || N!=6 || Bytes ||
       Cdb[0]!=0x1BU || Cdb[1] || Cdb[2] || Cdb[3] ||
       Cdb[4]!=(DevicePower==1?0x30U:0x10U) || Cdb[5])
      return MtkUfsIoInvalid;
  } else if(!Nop && ((!Write && !MtkUfsTransportReadCdb(Cdb,N,Bytes)) ||
                    (Write && (!MtkUfsTransportWriteCdb(Cdb,N,Bytes) || (Bytes && !Data && !Segments))))) return MtkUfsIoInvalid;
  Door=R(T,0x58);
  if(Door&~T->Active) {
    NoteFault(T,MTK_UFS_FAULT_SUBMIT,R(T,0x20),Door);
    T->Faulted=1; return MtkUfsIoError;
  }
  if(!HostOwned(T)) {
    NoteFault(T,MTK_UFS_FAULT_HOST,R(T,0x20),Door);
    T->Faulted=1; return MtkUfsIoError;
  }
  D=T->Dma+Slot*MTK_UFS_UTRD_BYTES;
  Area=T->Dma+Slot*MTK_UFS_DMA_BYTES;
  Base=T->Physical+Slot*MTK_UFS_DMA_BYTES;
  C=Area+MTK_UFS_COMMAND_OFFSET;
  Command=&T->Slot[Slot];
  ResponseBytes=QueryOpcode==UFS_QUERY_READ_DESCRIPTOR?UFS_UNIT_RESPONSE_BYTES:64U;
  PrdOffset=QueryOpcode==UFS_QUERY_READ_DESCRIPTOR?UFS_UNIT_PRD_OFFSET:MTK_UFS_PRD_OFFSET;
  DmaBytes=(Bytes+3U)&~3U;
  Zero(D,MTK_UFS_UTRD_BYTES);
  Zero(C,PrdOffset-MTK_UFS_COMMAND_OFFSET);
  if(Bytes && !Segments) Zero(Area+PrdOffset,16U);
  if(!Segments) {
    /* Queued reads are fixed-size block I/O. Only a complete successful
     * DMA is consumed by the miniport. Keep padding and pre-zeroing for
     * exclusive commands, which can report successful short replies. */
    if(Write && Bytes) {
      CopyIn(Area+MTK_UFS_DATA_OFFSET,(const uint8_t *)Data,Bytes);
      Zero(Area+MTK_UFS_DATA_OFFSET+Bytes,DmaBytes-Bytes);
    } else if(!Queued) Zero(Area+MTK_UFS_DATA_OFFSET,DmaBytes);
  }
  /* As in Android ufshcd_send_command, each pending block task uses its
   * slot as the UPIU tag. Exclusive commands retain the serial tags. */
  Command->Tag=Queued?(uint8_t)Slot:T->NextTag++;
  Command->Lun=(Nop || QueryOpcode)?0:Lun;
  Command->ExpectedBytes=Bytes; Command->Nop=(uint8_t)Nop; Command->QueryOpcode=QueryOpcode;
  C[0]=QueryOpcode?0x16U:Nop?0:1; C[1]=Bytes?(Write?0x20:0x40):0; C[2]=Command->Lun; C[3]=Command->Tag;
  if(QueryOpcode==UFS_QUERY_READ_DESCRIPTOR) {
    C[5]=1; C[12]=QueryOpcode; C[13]=UFS_QUERY_UNIT_DESCRIPTOR;
    C[14]=MTK_UFS_USER_LUN; C[19]=UFS_QUERY_DESC_MAX_BYTES;
  } else if(QueryOpcode) {
    C[5]=QueryOpcode==5U?1U:0x81U; C[12]=QueryOpcode; C[13]=4U;
  } else if(!Nop) { Be32(C+12,Bytes); for(I=0;I<N;I++) C[16+I]=Cdb[I]; }
  Le32(D,0x11000000U|(Bytes?(Write?0x02000000U:0x04000000U):0)); Le32(D+8,0xf);
  A=Base+MTK_UFS_COMMAND_OFFSET; Le32(D+16,(uint32_t)A); Le32(D+20,(uint32_t)(A>>32));
  Le32(D+24,(8U<<16)|(ResponseBytes/4U));
  Le32(D+28,(((PrdOffset-MTK_UFS_COMMAND_OFFSET)/4U)<<16)|(Bytes?(Segments?Count:1U):0));
  if(Bytes && Segments) {
    /* One PRDT entry a segment: base, upper base, reserved, byte count - 1. */
    for(I=0;I<Count;I++) {
      volatile uint8_t *P=Area+PrdOffset+16U*I;
      A=Segments[I].Address;
      Le32(P,(uint32_t)A); Le32(P+4,(uint32_t)(A>>32)); Le32(P+8,0); Le32(P+12,Segments[I].Bytes-1U);
    }
  } else if(Bytes) {
    A=Base+MTK_UFS_DATA_OFFSET;
    Le32(Area+PrdOffset,(uint32_t)A); Le32(Area+PrdOffset+4,(uint32_t)(A>>32));
    Le32(Area+PrdOffset+12,DmaBytes-1U);
  }
  {
    uint32_t Is=R(T,0x20);
    if(MtkUfsTransportErrorsFatal(T,Is)) { NoteFault(T,MTK_UFS_FAULT_SUBMIT_IS,Is,R(T,0x58)); T->Faulted=1; return MtkUfsIoError; }
    /* A completion from another slot can be pending during submission. */
    uint32_t Ack=(Queued?0U:1U)|(Is&MTK_UFS_UIC_ERROR_INTERRUPT);
    if(Ack) W(T,0x20,Ack);
    Fence(T);
  }
  T->Exclusive=(uint8_t)!Queued;
  T->Active|=Bit;
  W(T,0x58,Bit); Fence(T);
  return MtkUfsIoSuccess;
}
MTK_UFS_IO_STATUS MtkUfsTransportNop(MTK_UFS_TRANSPORT *T) { return Submit(T,0,0,0,0,0,1,0,0,0,0,0,0,0); }
MTK_UFS_IO_STATUS MtkUfsTransportScsi(MTK_UFS_TRANSPORT *T,const uint8_t *C,size_t N,uint32_t B) {
  return Submit(T,0,0,C,N,B,0,0,0,MTK_UFS_USER_LUN,0,0,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportWriteScsi(MTK_UFS_TRANSPORT *T,const uint8_t *C,size_t N,uint32_t B,const void *Data) {
  return Submit(T,0,0,C,N,B,0,1,Data,MTK_UFS_USER_LUN,0,0,0,0);
}
/* Block READ/WRITE opcodes only: the direct path never carries a command
 * whose data the caller must look at or rewrite before completion. */
static int BlockTransfer(const uint8_t *C,size_t N,int Write) {
  if(!C) return 0;
  switch(C[0]) {
  case 0x08: return !Write && N==6;
  case 0x28: return !Write && N==10;
  case 0xa8: return !Write && N==12;
  case 0x88: return !Write && N==16;
  case 0x0a: return Write && N==6;
  case 0x2a: return Write && N==10;
  case 0xaa: return Write && N==12;
  case 0x8a: return Write && N==16;
  default: return 0;
  }
}
MTK_UFS_IO_STATUS MtkUfsTransportBlockScsi(MTK_UFS_TRANSPORT *T,uint32_t Slot,
  const uint8_t *Cdb,size_t CdbLength,uint32_t Bytes,const void *Data) {
  if(!Bytes || !BlockTransfer(Cdb,CdbLength,Data!=NULL)) return MtkUfsIoInvalid;
  return Submit(T,Slot,1,Cdb,CdbLength,Bytes,0,Data!=NULL,Data,MTK_UFS_USER_LUN,0,0,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportReadUnitQueueDepth(MTK_UFS_TRANSPORT *T) {
  return Submit(T,0,0,0,0,0,0,0,0,0,0,UFS_QUERY_READ_DESCRIPTOR,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportScsiDirect(MTK_UFS_TRANSPORT *T,const uint8_t *C,size_t N,uint32_t B,int Write,
                                            const MTK_UFS_SEGMENT *Segments,uint32_t Count) {
  uint64_t Sum=0;
  uint32_t I;
  if(!T || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(!B || !Segments || !Count || Count>MTK_UFS_PRD_ENTRIES || !BlockTransfer(C,N,Write) ||
     (Write?!MtkUfsTransportWriteCdb(C,N,B):!MtkUfsTransportReadCdb(C,N,B))) return MtkUfsIoInvalid;
  for(I=0;I<Count;I++) {
    uint64_t A=Segments[I].Address; uint32_t L=Segments[I].Bytes;
    /* UFSHCI 2.1: dword-aligned base, byte count - 1 with bits 1:0 set. */
    if(!L || (A&3U) || (L&3U) || L>MTK_UFS_PRD_MAX_BYTES ||
       A>=T->DmaLimit || L>T->DmaLimit-A) return MtkUfsIoInvalid;
    Sum+=L;
  }
  if(Sum!=B) return MtkUfsIoInvalid;
  return Submit(T,0,0,C,N,B,0,Write?1:0,0,MTK_UFS_USER_LUN,0,0,Segments,Count);
}
/* UFSHCI UIC command: DME_GET (01h). Arg1 = MIBattribute << 16 | GenSelector,
 * Arg2 bits 7:0 = ConfigResultCode on completion, Arg3 = the value. */
#define UFS_HC_UIC_DME_GET 0x01U
MTK_UFS_IO_STATUS MtkUfsTransportDmeGet(MTK_UFS_TRANSPORT *T,uint16_t Attribute,uint32_t PollUs,uint32_t MaxPolls,uint32_t *Value) {
  uint32_t Is,Polls;
  if(!T || !Value || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(T->Active || T->UicPending || T->Hibernate8CommandDone || T->StopInProgress) return MtkUfsIoBusy;
  /* UCRDY clear: a UIC command is still running (HostOwned needs it set). */
  if(!(R(T,0x30)&UFS_HC_HCS_UCRDY)) return MtkUfsIoNotReady;
  Is=R(T,0x20);
  if(Is==UINT32_MAX || !HostOwned(T) || MtkUfsTransportErrorsFatal(T,Is)) return MtkUfsIoError;
  if(Is&UFS_HC_IS_UCCS) { W(T,0x20,UFS_HC_IS_UCCS); Fence(T); }
  W(T,0x94,(uint32_t)Attribute<<16); W(T,UFS_HC_UIC_ARG2_OFFSET,0); W(T,0x9C,0); Fence(T);
  W(T,UFS_HC_UIC_CMD_OFFSET,UFS_HC_UIC_DME_GET); Fence(T);
  for(Polls=0;;Polls++) {
    Is=R(T,0x20);
    if(Is==UINT32_MAX) return MtkUfsIoError;
    if(Is&UFS_HC_IS_UCCS) break;
    if(Polls>=MaxPolls) return MtkUfsIoPending;
    T->Io.StallUs(T->Io.Context,PollUs);
  }
  W(T,0x20,UFS_HC_IS_UCCS); Fence(T);
  if(R(T,UFS_HC_UIC_ARG2_OFFSET)&0xFFU) return MtkUfsIoError;
  *Value=R(T,0x9C);
  return MtkUfsIoSuccess;
}
/* Completion follows Linux ufshcd_transfer_rsp_status: a residual counts
 * unless OVERFLOW is set (some devices set neither flag), the SCSI status is
 * the result, and a bad OCS or response UPIU fails only that command. The
 * controller is given up only when it is no longer ours or reports an error
 * that Linux answers with a host reset. */
static MTK_UFS_IO_STATUS CompleteSlot(MTK_UFS_TRANSPORT *T,uint32_t Slot,MTK_UFS_IO_RESULT *Result,
                                     uint32_t Is,uint32_t Door) {
  const MTK_UFS_SLOT *Command=&T->Slot[Slot];
  const volatile uint8_t *D=T->Dma+Slot*MTK_UFS_UTRD_BYTES;
  const volatile uint8_t *R=T->Dma+Slot*MTK_UFS_DMA_BYTES+MTK_UFS_RESPONSE_OFFSET;
  MTK_UFS_RESPONSE_VIEW View;
  MTK_UFS_IO_RESULT Out={0};
  uint8_t Response[64];
  uint32_t Residual;
  uint8_t Why=MTK_UFS_FAULT_OCS,Ocs;
  size_t I,Length;
  for(I=0;I<sizeof(Response);I++) Response[I]=R[I];
  Out.ExceptionEvent=(uint8_t)(Response[9]&1U);
  /* ufshcd_get_tr_ocs: OCS is the low four bits of UTRD dword 2. */
  Ocs=(uint8_t)(D[8]&0x0FU);
  if(Ocs) {
    Out.Requeue=(uint8_t)(Ocs==6U || Ocs==0x0FU);
    goto Failed;
  }
  if(Command->QueryOpcode) {
    int Descriptor=Command->QueryOpcode==UFS_QUERY_READ_DESCRIPTOR;
    uint8_t Function=Command->QueryOpcode==7U?0x81U:1U;
    uint64_t Base=T->Physical+MTK_UFS_COMMAND_OFFSET;
    uint32_t ResponseLen=Descriptor?UFS_UNIT_RESPONSE_BYTES:64U;
    uint32_t Prd=Descriptor?UFS_UNIT_PRD_OFFSET:MTK_UFS_PRD_OFFSET;
    Why=MTK_UFS_FAULT_QUERY;
    /* A rewritten descriptor means something else wrote this DMA. */
    if(Command->Nop || Command->ExpectedBytes || Command->Lun ||
       ReadLe32(D)!=0x11000000U || ReadLe32(D+16)!=(uint32_t)Base ||
       ReadLe32(D+20)!=(uint32_t)(Base>>32) || ReadLe32(D+24)!=((8U<<16)|ResponseLen/4U) ||
       ReadLe32(D+28)!=(((Prd-MTK_UFS_COMMAND_OFFSET)/4U)<<16)) {
      NoteFault(T,Why,Is,Door); T->Faulted=1; return MtkUfsIoError;
    }
    if((Response[0]&0x3fU)!=0x36U || Response[3]!=Command->Tag ||
       Response[5]!=Function || Response[6] || Response[12]!=Command->QueryOpcode) goto Failed;
    if(Descriptor) {
      uint32_t SegmentBytes=((uint32_t)Response[10]<<8)|Response[11];
      /* Unit descriptor bytes 0..6: size, IDN, LU number and queue depth. */
      if(Response[13]!=UFS_QUERY_UNIT_DESCRIPTOR || Response[14]!=MTK_UFS_USER_LUN ||
         SegmentBytes<7U || SegmentBytes>UFS_QUERY_DESC_MAX_BYTES ||
         Response[32]<7U || Response[32]>SegmentBytes ||
         Response[33]!=UFS_QUERY_UNIT_DESCRIPTOR || Response[34]!=MTK_UFS_USER_LUN) goto Failed;
      Out.UnitQueueDepth=Response[38];
    } else {
      if(Response[13]!=4U || Response[23]>1U || (Command->QueryOpcode==7U && Response[23])) goto Failed;
      Out.QueryFlagValid=1; Out.QueryFlagValue=Response[23];
    }
  } else if(Command->Nop) {
    Why=MTK_UFS_FAULT_NOP;
    if((Response[0]&0x3fU)!=0x20U || Response[3]!=Command->Tag) goto Failed;
  } else {
    Why=MTK_UFS_FAULT_RESPONSE;
    if((Response[0]&0x3fU)!=0x21U || Response[2]!=Command->Lun || Response[3]!=Command->Tag) goto Failed;
    if(!T->Exclusive && (Response[1]&0x40U)) goto Failed;
    Residual=B32(Response+12);
    if(Response[1]&0x40U) Out.Transferred=Command->ExpectedBytes;
    else Out.Transferred=Residual<Command->ExpectedBytes?Command->ExpectedBytes-Residual:0;
    Out.ScsiStatus=Response[7];
    if(MtkUfsParseResponseUpiu(Response,sizeof(Response),&View)==MtkUfsCoreSuccess) {
      Length=View.SenseDataLength<sizeof(Out.Sense)?View.SenseDataLength:sizeof(Out.Sense);
      Out.SenseLength=(uint8_t)Length;
      for(I=0;I<Length;I++) Out.Sense[I]=View.SenseData[I];
    }
  }
  T->Active&=~(1U<<Slot); *Result=Out;
  return MtkUfsIoSuccess;
Failed:
  Out.Ocs=Ocs; Out.Reason=Why;
  for(I=0;I<16U;I++) Out.Sense[I]=Response[I];
  T->Active&=~(1U<<Slot); *Result=Out;
  return MtkUfsIoCommandError;
}
static MTK_UFS_IO_STATUS ReadCompletions(MTK_UFS_TRANSPORT *T,int Queued,uint32_t *Is,uint32_t *Door) {
  uint8_t Reason=MTK_UFS_FAULT_HOST;
  uint32_t Ack;
  *Is=*Door=0;
  if(!HostOwned(T)) goto Fault;
  Reason=MTK_UFS_FAULT_INTERRUPT;
  *Is=R(T,0x20);
  if(MtkUfsTransportErrorsFatal(T,*Is)) goto Fault;
  /* Acknowledge a queued completion before the doorbell snapshot. A
   * completion after the snapshot can then raise its own interrupt. */
  Ack=*Is&(MTK_UFS_UIC_ERROR_INTERRUPT|(Queued?1U:0U));
  if(Ack) { W(T,0x20,Ack); Fence(T); }
  *Door=R(T,0x58);
  if(*Door&~(Queued?T->Active:1U)) goto Fault;
  return MtkUfsIoSuccess;
Fault:
  NoteFault(T,Reason,*Is,*Door);
  T->Faulted=1;
  return MtkUfsIoError;
}
MTK_UFS_IO_STATUS MtkUfsTransportPoll(MTK_UFS_TRANSPORT *T,MTK_UFS_IO_RESULT *Result) {
  MTK_UFS_IO_STATUS Status;
  uint32_t Is,Door;
  if(!T || !Result || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(T->UicPending || T->Hibernate8CommandDone || (T->Active && !T->Exclusive)) return MtkUfsIoBusy;
  Status=ReadCompletions(T,0,&Is,&Door);
  if(Status!=MtkUfsIoSuccess) return Status;
  if(!T->Active) return MtkUfsIoNotReady;
  if(Door&1U) return MtkUfsIoPending;
  Fence(T);
  Status=CompleteSlot(T,0,Result,Is,Door);
  if(Status==MtkUfsIoSuccess || Status==MtkUfsIoCommandError) {
    W(T,0x20,Is&MTK_UFS_INTERRUPTS&~MTK_UFS_UIC_ERROR_INTERRUPT); Fence(T);
  }
  return Status;
}
MTK_UFS_IO_STATUS MtkUfsTransportPollBlocks(MTK_UFS_TRANSPORT *T,
  MTK_UFS_IO_RESULT Results[MTK_UFS_MAX_TRANSFER_SLOTS],uint32_t *Completed) {
  MTK_UFS_IO_STATUS Status;
  uint32_t Is,Door,Done,Slot;
  if(!T || !Results || !Completed || !T->Attached || T->Faulted || !T->Active) return MtkUfsIoNotReady;
  *Completed=0;
  if(T->Exclusive || T->UicPending || T->Hibernate8CommandDone) return MtkUfsIoBusy;
  Status=ReadCompletions(T,1,&Is,&Door);
  if(Status!=MtkUfsIoSuccess) return Status;
  Done=T->Active&~Door;
  if(!Done) return MtkUfsIoPending;
  Fence(T);
  for(Slot=0;Slot<T->SlotCount;Slot++) {
    if(!(Done&(1U<<Slot))) continue;
    Status=CompleteSlot(T,Slot,&Results[Slot],Is,Door);
    if(Status!=MtkUfsIoSuccess && Status!=MtkUfsIoCommandError) return Status;
  }
  *Completed=Done;
  return MtkUfsIoSuccess;
}

MTK_UFS_IO_STATUS MtkUfsTransportReadAutoBkops(MTK_UFS_TRANSPORT *T) {
  return Submit(T,0,0,0,0,0,0,0,0,0,0,5U,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportDisableAutoBkops(MTK_UFS_TRANSPORT *T) {
  return Submit(T,0,0,0,0,0,0,0,0,0,0,7U,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportPowerActive(MTK_UFS_TRANSPORT *T) {
  static const uint8_t Cdb[6]={0x1B,0,0,0,0x10,0};
  return Submit(T,0,0,Cdb,sizeof(Cdb),0,0,0,0,MTK_UFS_DEVICE_WLUN,2,0,0,0);
}
MTK_UFS_IO_STATUS MtkUfsTransportPowerDown(MTK_UFS_TRANSPORT *T) {
  static const uint8_t Cdb[6]={0x1B,0,0,0,0x30,0};
  return Submit(T,0,0,Cdb,sizeof(Cdb),0,0,0,0,MTK_UFS_DEVICE_WLUN,1,0,0,0);
}

MTK_UFS_IO_STATUS MtkUfsTransportBeginHibernate8(MTK_UFS_TRANSPORT *T) {
  uint32_t Is,Hcs,Ie;
  if(!T || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(T->Active || T->UicPending || T->Hibernate8CommandDone) return MtkUfsIoBusy;
  Is=R(T,0x20); Hcs=R(T,0x30); Ie=R(T,0x24);
  if(Is==UINT32_MAX || Hcs==UINT32_MAX || Ie==UINT32_MAX || MtkUfsTransportErrorsFatal(T,Is)) goto Fault;
  /* The DPC owner may already have masked IE while handling the command reply. */
  if(Ie!=0U && Ie!=MTK_UFS_INTERRUPTS) goto Fault;
  if((Hcs&UFS_HC_HCS_UCRDY)==0) return MtkUfsIoNotReady;
  if(R(T,0x34)!=1U || R(T,0x60)!=1U || R(T,0x80)!=0U ||
     R(T,0x58)!=0U || R(T,0x78)!=0U || R(T,0x50)!=(uint32_t)T->Physical ||
     R(T,0x54)!=(uint32_t)(T->Physical>>32) || R(T,0x70)!=(uint32_t)(T->Physical+0x400U) ||
     R(T,0x74)!=(uint32_t)((T->Physical+0x400U)>>32)) goto Fault;
  if(Is&(UFS_HC_IS_UCCS|MTK_UFS_UIC_ERROR_INTERRUPT)) {
    W(T,0x20,Is&(UFS_HC_IS_UCCS|MTK_UFS_UIC_ERROR_INTERRUPT)); Fence(T);
    if(R(T,0x20)&UFS_HC_IS_UCCS) goto Fault;
  }
  W(T,0x94,0); W(T,UFS_HC_UIC_ARG2_OFFSET,0); W(T,0x9C,0); Fence(T);
  W(T,UFS_HC_UIC_CMD_OFFSET,UFS_HC_UIC_HIBERN8_ENTER); Fence(T);
  T->UicPending=1; T->Hibernate8CommandDone=0;
  return MtkUfsIoSuccess;
Fault:
  T->Faulted=1;
  return MtkUfsIoError;
}

static MTK_UFS_IO_STATUS SelectT70LinkProbe(MTK_UFS_TRANSPORT *T) {
  uint32_t Raw,Version,Ie;
  if(R(T,0x34)!=1U || R(T,0x60)!=1U || R(T,0x80)!=0U ||
     R(T,0x58)!=0U || R(T,0x78)!=0U) return MtkUfsIoError;
  Ie=R(T,0x24);
  if(Ie==UINT32_MAX || (Ie!=0U && Ie!=MTK_UFS_INTERRUPTS)) return MtkUfsIoError;
  Raw=R(T,UFS_T70_IP_VERSION_OFFSET);
  if(Raw==0 || Raw==UINT32_MAX) return MtkUfsIoError;
  Version=(((Raw|0x01000000U)>>24)==1U)?((Raw&0x00FFFFFFU)|0x10000000U):Raw;
  if(((Version>>16)&0xFFU)>=0x36U) {
    W(T,UFS_T70_DEBUG_SEL_OFFSET,0x00820820U);
    W(T,UFS_T70_DEBUG_B0_OFFSET,0U);
    W(T,UFS_T70_DEBUG_B0_OFFSET+4U,0x55555555U);
    W(T,UFS_T70_DEBUG_B0_OFFSET+8U,0xAAAAAAAAU);
    W(T,UFS_T70_DEBUG_B0_OFFSET+12U,UINT32_MAX);
  } else {
    W(T,UFS_T70_DEBUG_SEL_OFFSET,0x20U);
  }
  Fence(T);
  Raw=R(T,UFS_T70_LINK_PROBE_OFFSET);
  if(Raw==UINT32_MAX) return MtkUfsIoError;
  return ((Raw>>28)==3U)?MtkUfsIoSuccess:MtkUfsIoPending;
}

MTK_UFS_IO_STATUS MtkUfsTransportPollHibernate8(MTK_UFS_TRANSPORT *T) {
  uint32_t Is,Arg2;
  if(!T || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(!T->UicPending && !T->Hibernate8CommandDone) return MtkUfsIoNotReady;
  if(R(T,0x34)!=1U || R(T,0x60)!=1U || R(T,0x80)!=0U || R(T,0x58)!=0U || R(T,0x78)!=0U)
    goto Fault;
  if(T->UicPending) {
    Is=R(T,0x20);
    if(MtkUfsTransportErrorsFatal(T,Is)) goto Fault;
    if(Is&MTK_UFS_UIC_ERROR_INTERRUPT) { W(T,0x20,MTK_UFS_UIC_ERROR_INTERRUPT); Fence(T); }
    if((Is&UFS_HC_IS_UCCS)==0) return MtkUfsIoPending;
    Arg2=R(T,UFS_HC_UIC_ARG2_OFFSET);
    if(Arg2==UINT32_MAX || (Arg2&0xFFU)!=0) goto Fault;
    W(T,0x20,UFS_HC_IS_UCCS); Fence(T);
    if(R(T,0x20)&UFS_HC_IS_UCCS) goto Fault;
    T->UicPending=0; T->Hibernate8CommandDone=1;
  }
  switch(SelectT70LinkProbe(T)) {
    case MtkUfsIoSuccess:
      T->Hibernate8CommandDone=0;
      return MtkUfsIoSuccess;
    case MtkUfsIoPending:
      return MtkUfsIoPending;
    default:
      break;
  }
Fault:
  T->Faulted=1;
  return MtkUfsIoError;
}

MTK_UFS_IO_STATUS MtkUfsTransportBeginStop(MTK_UFS_TRANSPORT *T) {
  if(!T || !T->Attached) return MtkUfsIoNotReady;
  T->Faulted=1;
  if(!T->StopInProgress) {
    T->StopInProgress=1; T->StopPhase=1;
    W(T,0x24,0); W(T,0x60,0); W(T,0x80,0); W(T,0x34,0); Fence(T);
  }
  return MtkUfsTransportPollStop(T);
}

MTK_UFS_IO_STATUS MtkUfsTransportPollStop(MTK_UFS_TRANSPORT *T) {
  uint32_t Ie,Run,Door,Hce;
  if(!T || !T->Attached || !T->StopInProgress) return MtkUfsIoNotReady;
  Ie=R(T,0x24); Run=R(T,0x60)|R(T,0x80); Door=R(T,0x58)|R(T,0x78); Hce=R(T,0x34);
  if(Ie==UINT32_MAX || Run==UINT32_MAX || Door==UINT32_MAX || Hce==UINT32_MAX)
    return MtkUfsIoUnsafeDma;
  if(T->StopPhase==1) {
    if(Hce || Ie || Run || Door) {
      W(T,0x24,0); W(T,0x60,0); W(T,0x80,0); W(T,0x34,0); Fence(T);
      return MtkUfsIoPending;
    }
    W(T,0x50,0); W(T,0x54,0); W(T,0x70,0); W(T,0x74,0); Fence(T);
    T->StopPhase=2;
    return MtkUfsIoPending;
  }
  if(T->StopPhase==2) {
    /* Re-prove all DMA-stopping roots before touching or accepting bases. */
    if(Hce || Ie || Run || Door) return MtkUfsIoUnsafeDma;
    if(R(T,0x50)==UINT32_MAX || R(T,0x54)==UINT32_MAX ||
       R(T,0x70)==UINT32_MAX || R(T,0x74)==UINT32_MAX) return MtkUfsIoUnsafeDma;
    if(R(T,0x50) || R(T,0x54) || R(T,0x70) || R(T,0x74)) {
      W(T,0x50,0); W(T,0x54,0); W(T,0x70,0); W(T,0x74,0); Fence(T);
      return MtkUfsIoPending;
    }
    T->UicPending=0; T->Hibernate8CommandDone=0; T->StopInProgress=0; T->StopPhase=0;
    T->Attached=0; T->Active=0; return MtkUfsIoSuccess;
  }
  return MtkUfsIoUnsafeDma;
}

MTK_UFS_IO_STATUS MtkUfsTransportStop(MTK_UFS_TRANSPORT *T) {
  unsigned I;
  MTK_UFS_IO_STATUS Status;
  Status=MtkUfsTransportBeginStop(T);
  if(Status!=MtkUfsIoPending) return Status;
  for(I=0;I<=100;I++) {
    Status=MtkUfsTransportPollStop(T);
    if(Status!=MtkUfsIoPending) return Status;
    if(I<100) T->Io.StallUs(T->Io.Context,10);
  }
  return MtkUfsIoUnsafeDma;
}

MTK_UFS_IO_STATUS MtkUfsTransportDetach(MTK_UFS_TRANSPORT *T) {
  if(!T || !T->Attached || T->Faulted) return MtkUfsIoNotReady;
  if(T->Active || T->UicPending || T->Hibernate8CommandDone || R(T,0x58) || R(T,0x78)) return MtkUfsIoBusy;
  W(T,0x24,0); W(T,0x60,0); W(T,0x80,0); Fence(T);
  if(R(T,0x60) || R(T,0x80) || R(T,0x58) || R(T,0x78) || R(T,0x24) ||
     R(T,0x34)!=1 || (R(T,0x30)&0xfU)!=0xfU || R(T,0x30)==UINT32_MAX ||
     MtkUfsTransportErrorsFatal(T,R(T,0x20))) { T->Faulted=1; return MtkUfsIoError; }
  W(T,0x50,0); W(T,0x54,0); W(T,0x70,0); W(T,0x74,0); W(T,0x20,MTK_UFS_INTERRUPTS); Fence(T);
  if(R(T,0x50) || R(T,0x54) || R(T,0x70) || R(T,0x74)) { T->Faulted=1; return MtkUfsIoError; }
  T->Attached=0;
  return MtkUfsIoSuccess;
}
