/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFS_TRANSPORT_H_
#define MTK_UFS_TRANSPORT_H_
#include <stddef.h>
#include <stdint.h>
/* UFSHCI legacy doorbell transport. The caller serializes all functions.
 * DMA memory must be contiguous, uncached, and owned until Stop succeeds.
 * Data goes through the private data area, except for the block READ/WRITE
 * of MtkUfsTransportScsiDirect, where the controller moves it straight to
 * and from pages the operating system mapped for that request. Uncached
 * memory is device memory on Windows ARM64: the transport only touches it
 * with aligned accesses. */
#define MTK_UFS_MAX_TRANSFER_SLOTS 4U
#define MTK_UFS_UTRD_BYTES      32U
/* One UTRD list at the start, followed by the existing command, response
 * and data layout in each slot's own stride. */
#define MTK_UFS_DMA_BYTES       0x21000U
#define MTK_UFS_DATA_OFFSET     0x1000U
#define MTK_UFS_DATA_BYTES      0x20000U
#define MTK_UFS_COMMAND_OFFSET  0x0800U
#define MTK_UFS_RESPONSE_OFFSET 0x0820U
#define MTK_UFS_PRD_OFFSET      0x0860U
/* PRDT entries between MTK_UFS_PRD_OFFSET and the data area, and the most
 * one entry may move (UFSHCI 2.1 PRDT data byte count, 18 bits). */
#define MTK_UFS_PRD_ENTRIES     ((MTK_UFS_DATA_OFFSET - MTK_UFS_PRD_OFFSET) / 16U)
#define MTK_UFS_PRD_MAX_BYTES   0x40000U
/* Linux ufshcd UFSHCD_ERROR_MASK: UIC error plus INT_FATAL_ERRORS (device
 * fatal, controller fatal, system bus fatal, crypto engine fatal, link lost).
 * UDEPRI and UTP error are not enabled, as in Linux. */
#define MTK_UFS_UIC_ERROR_INTERRUPT 0x00000004U
#define MTK_UFS_FATAL_INTERRUPTS    0x00070880U
#define MTK_UFS_ERROR_INTERRUPTS    (MTK_UFS_FATAL_INTERRUPTS | MTK_UFS_UIC_ERROR_INTERRUPT)
#define MTK_UFS_INTERRUPTS          (MTK_UFS_ERROR_INTERRUPTS | 1U)
#define MTK_UFS_USER_LUN         2U
#define MTK_UFS_DEVICE_WLUN      0xD0U
#define MTK_UFS_USER_BYTES       127959826432ULL
#define MTK_UFS_BLOCK_BYTES      4096U

typedef enum {
  MtkUfsIoSuccess = 0, MtkUfsIoPending, MtkUfsIoBusy, MtkUfsIoInvalid,
  MtkUfsIoNotReady, MtkUfsIoError, MtkUfsIoUnsafeDma,
  /* The slot completed but the command failed (OCS or response UPIU), as
   * Linux reports DID_ERROR/DID_REQUEUE: the controller stays usable. */
  MtkUfsIoCommandError
} MTK_UFS_IO_STATUS;
typedef struct {
  void *Context;
  uint32_t (*Read32)(void *Context, uint32_t Offset);
  void (*Write32)(void *Context, uint32_t Offset, uint32_t Value);
  void (*Fence)(void *Context);
  void (*StallUs)(void *Context, uint32_t Microseconds);
} MTK_UFS_TRANSPORT_IO;
typedef struct {
  uint32_t ExpectedBytes;
  uint8_t Tag, Lun, Nop, QueryOpcode;
} MTK_UFS_SLOT;
typedef struct {
  MTK_UFS_TRANSPORT_IO Io;
  volatile uint8_t *Dma;
  uint64_t Physical;
  /* First bus address the controller cannot reach (CAP.64AS: 36 bits). */
  uint64_t DmaLimit;
  MTK_UFS_SLOT Slot[MTK_UFS_MAX_TRANSFER_SLOTS];
  uint32_t Active; /* bit per outstanding UTRD */
  uint8_t NextTag, SlotCount, Exclusive;
  uint8_t Attached, Faulted;
  uint8_t UicPending, Hibernate8CommandDone;
  uint8_t StopInProgress, StopPhase;
  /* The first fault, for the caller's record: MTK_UFS_FAULT_* reason, the
   * interrupt status and doorbell as read, the UTRD overall command status
   * and the first 16 bytes of the response UPIU. Cleared by Attach. */
  uint8_t FaultReason, FaultOcs;
  uint32_t FaultIs, FaultDoor;
  uint8_t FaultResponse[16];
  /* UIC error code registers (PA, DL, NL, TL, DME) as last read; reading
   * clears them, so this is the only copy. UicErrors counts UIC_ERROR events. */
  uint32_t Uec[5];
  uint32_t UicErrors;
} MTK_UFS_TRANSPORT;
#define MTK_UFS_FAULT_HOST       1U  /* Poll: host registers no longer ours */
#define MTK_UFS_FAULT_INTERRUPT  2U  /* Poll: error interrupt or foreign doorbell */
#define MTK_UFS_FAULT_OCS        3U  /* Poll: UTRD overall command status */
#define MTK_UFS_FAULT_QUERY      4U  /* Poll: query response mismatch */
#define MTK_UFS_FAULT_NOP        5U  /* Poll: NOP IN mismatch */
#define MTK_UFS_FAULT_RESPONSE   6U  /* Poll: SCSI response UPIU rejected */
#define MTK_UFS_FAULT_SUBMIT     7U  /* Submit: list running, doorbell or HCE/HCS */
#define MTK_UFS_FAULT_SUBMIT_IS  8U  /* Submit: error interrupt pending */
typedef struct {
  uint32_t Transferred;
  uint8_t ScsiStatus;
  uint8_t SenseLength;
  uint8_t Sense[30];
  uint8_t QueryFlagValid, QueryFlagValue, UnitQueueDepth;
  /* MtkUfsIoCommandError: the masked OCS, the MTK_UFS_FAULT_* reason and
   * whether Linux would requeue (OCS aborted/invalid). */
  uint8_t Ocs, Reason, Requeue;
  /* Response UPIU device information bit 0: an exception event is pending. */
  uint8_t ExceptionEvent;
} MTK_UFS_IO_RESULT;
/* Performs read-only validation first; failure before ownership makes no writes.
 * Requires firmware to leave the link enabled but both lists stopped, interrupt
 * masked, and old DMA bases zero. Only UFSHCI 2.0/2.1 legacy mode is accepted. */
MTK_UFS_IO_STATUS MtkUfsTransportAttach(MTK_UFS_TRANSPORT *T,
  const MTK_UFS_TRANSPORT_IO *Io, volatile void *Dma, size_t DmaBytes,
  uint64_t Physical);
/* Legacy CAP.NUTRS is zero based. Clamp it to the driver-supported slots. */
uint32_t MtkUfsTransportSlotCount(uint32_t Cap);
MTK_UFS_IO_STATUS MtkUfsTransportAttachSlots(MTK_UFS_TRANSPORT *T,
  const MTK_UFS_TRANSPORT_IO *Io, volatile void *Dma, size_t DmaBytes,
  uint64_t Physical, uint32_t Slots);
/* Buffered block I/O to LU2. A non-null Data buffer identifies a write.
 * Slots can execute concurrently. The single-slot calls require the queue
 * to be idle, and all slot buffers remain owned through completion. */
MTK_UFS_IO_STATUS MtkUfsTransportBlockScsi(MTK_UFS_TRANSPORT *T, uint32_t Slot,
  const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes, const void *Data);
/* On success, Completed contains each finished slot's bit. A nonzero
 * Results[slot].Reason indicates that slot's command error. */
MTK_UFS_IO_STATUS MtkUfsTransportPollBlocks(MTK_UFS_TRANSPORT *T,
  MTK_UFS_IO_RESULT Results[MTK_UFS_MAX_TRANSFER_SLOTS], uint32_t *Completed);
/* Fixed read of the LU2 Unit Descriptor. A successful Poll returns
 * bLUQueueDepth (zero means the device uses a shared queue). */
MTK_UFS_IO_STATUS MtkUfsTransportReadUnitQueueDepth(MTK_UFS_TRANSPORT *T);
MTK_UFS_IO_STATUS MtkUfsTransportNop(MTK_UFS_TRANSPORT *T);
/* Read-only Windows enumeration policy. Does not broaden the UEFI BlockIo list.
 * Unknown, vendor, security, firmware, power, write and UNMAP commands fail. */
int MtkUfsTransportWriteCdb(const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes);
int MtkUfsTransportReadCdb(const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes);
MTK_UFS_IO_STATUS MtkUfsTransportScsi(MTK_UFS_TRANSPORT *T,
  const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes);
/* Explicit write/flush entry; the read-only UEFI adapter never calls this.
 * WRITE(6/10/12/16), non-IMMED SYNCHRONIZE CACHE(10/16) or UNMAP, only LU2.
 * Copies data into private common DMA before ringing the doorbell. */
MTK_UFS_IO_STATUS MtkUfsTransportWriteScsi(MTK_UFS_TRANSPORT *T,
  const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes, const void *Data);
/* One piece of a request's data as the controller sees it: a bus address
 * the operating system mapped for this request and its length. */
typedef struct {
  uint64_t Address;
  uint32_t Bytes;
} MTK_UFS_SEGMENT;
/* A block READ or WRITE (6/10/12/16) to LU2 whose data the controller moves
 * straight to or from Segments, the operating system's scatter/gather list
 * for the request: the OS maps the pages below the host's DMA limit and, for
 * a non-coherent host (ACPI _CCA 0), does the cache maintenance around the
 * transfer, as for any bus master. No data area copy. Each segment must be
 * dword aligned, a multiple of four bytes and at most MTK_UFS_PRD_MAX_BYTES,
 * below DmaLimit; together exactly Bytes, in at most MTK_UFS_PRD_ENTRIES.
 * Anything else is refused before any write. Poll completes it as usual;
 * the caller must not touch the data before the OS ends the mapping. */
MTK_UFS_IO_STATUS MtkUfsTransportScsiDirect(MTK_UFS_TRANSPORT *T,
  const uint8_t *Cdb, size_t CdbLength, uint32_t Bytes, int Write,
  const MTK_UFS_SEGMENT *Segments, uint32_t Count);
MTK_UFS_IO_STATUS MtkUfsTransportPoll(MTK_UFS_TRANSPORT *T, MTK_UFS_IO_RESULT *Result);
/* DME_GET of a local UniPro attribute (selector 0) through the UIC command
 * registers, polled with StallUs for at most MaxPolls rounds of PollUs. Only
 * while no command, UIC command or stop is in progress; Is.UCCS is cleared
 * afterwards. MtkUfsIoError when the UIC result code is not SUCCESS. */
MTK_UFS_IO_STATUS MtkUfsTransportDmeGet(MTK_UFS_TRANSPORT *T, uint16_t Attribute,
  uint32_t PollUs, uint32_t MaxPolls, uint32_t *Value);
/* Linux ufshcd_check_errors: 1 when Is carries an error that needs a host
 * reset (a fatal interrupt, or behind UIC_ERROR a DL PA_INIT error or an
 * unreadable error register). Reads, and so clears, the UIC error code
 * registers into T->Uec when UIC_ERROR is set. Does not write IS. */
int MtkUfsTransportErrorsFatal(MTK_UFS_TRANSPORT *T, uint32_t Is);
/* Narrow device-management commands; never exposed through the LU2 CDB list.
 * READ/CLEAR bAutoBkopsEn only, no arbitrary flag/attribute/descriptor writes.
 * Poll returns QueryFlagValid/Value after a complete, matching query response. */
MTK_UFS_IO_STATUS MtkUfsTransportReadAutoBkops(MTK_UFS_TRANSPORT *T);
MTK_UFS_IO_STATUS MtkUfsTransportDisableAutoBkops(MTK_UFS_TRANSPORT *T);
/* Fixed power commands to the UFS device well-known LUN, not LU2 passthru. */
MTK_UFS_IO_STATUS MtkUfsTransportPowerActive(MTK_UFS_TRANSPORT *T);
MTK_UFS_IO_STATUS MtkUfsTransportPowerDown(MTK_UFS_TRANSPORT *T);
/* Nonblocking T70 shutdown transition; caller polls link completion and probe. */
MTK_UFS_IO_STATUS MtkUfsTransportBeginHibernate8(MTK_UFS_TRANSPORT *T);
MTK_UFS_IO_STATUS MtkUfsTransportPollHibernate8(MTK_UFS_TRANSPORT *T);
/* Nonblocking stop state machine for interrupt/DPC driven callers. */
MTK_UFS_IO_STATUS MtkUfsTransportBeginStop(MTK_UFS_TRANSPORT *T);
MTK_UFS_IO_STATUS MtkUfsTransportPollStop(MTK_UFS_TRANSPORT *T);
/* Fatal/time-out/remove path. Masks interrupts, stops lists, disables HCE and
 * verifies completion. On failure DMA memory remains quarantined, never reused. */
MTK_UFS_IO_STATUS MtkUfsTransportStop(MTK_UFS_TRANSPORT *T);
/* Idle PnP stop: detach DMA lists while preserving the already-running link.
 * Restart may attach again only if all inherited hardware gates still hold. */
MTK_UFS_IO_STATUS MtkUfsTransportDetach(MTK_UFS_TRANSPORT *T);
#endif
