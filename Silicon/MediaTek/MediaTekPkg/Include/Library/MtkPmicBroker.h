/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_PMIC_BROKER_H_
#define MTK_PMIC_BROKER_H_
#include <stdint.h>

#define MTK_PMIC_BROKER_VERSION 1U
#define MTK_PMIC_BROKER_VERSION_KEY_IRQ 2U
#define MTK_PMIC_BROKER_VERSION_SD_POWER 3U
#define MTK_PMIC_BROKER_VERSION_CONN_RAILS 4U
#define MTK_PMIC_BROKER_VERSION_GAUGE 5U
#define MTK_PMIC_BROKER_VERSION_AUDIO 6U
/* v7 borrows the v5 gauge lease for only the stock ACCDET AUXADC
 * conversion. Query v7 before use. Acquire/release remain v5. */
#define MTK_PMIC_BROKER_VERSION_ACCDET 7U
/* v8 selects the MT6366 ACCDET calibration word for reading under the
 * existing gauge lease. The row selector is a byte offset, not fuse data. */
#define MTK_PMIC_BROKER_VERSION_ACCDET_TRIM 8U
/* v9 reads ACCDET enable, interrupt and AB status under a gauge lease. */
#define MTK_PMIC_BROKER_VERSION_ACCDET_STATE 9U
/* v10 applies or restores the T70 Pro ACCDET profile under the v5 gauge
 * lease. The request value selects a profile action, never a raw register
 * value. The broker saves each original masked field across gauge leases. */
#define MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG 10U
/* v11 reuses the exclusive audio lease for the MT6366 headphone
 * downlink. The v6 uplink register allowlist is unchanged. */
#define MTK_PMIC_BROKER_VERSION_HEADPHONE 11U
/* v12 gives the T70 adapter one duplex lease across the v6 capture and v11
 * headphone fields. Windows is the sole v12 owner and refcounts shared
 * physical fields across streams. Its field policy is exactly the v6/v11
 * union, plus MICBIAS1 bit 0 on for wired capture; v10 retains VREF/low-power
 * ownership. Reads return the physical register image. */
#define MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX 12U
/* v13 requests the fixed T70 Pro modem boot voltages as one broker job.
 * The request and replies use zero address/value. The caller cannot select
 * a register or voltage. VMODEM is applied first, then VSRAM_CORE after
 * the 2 ms interval used by the MT6789 Linux modem platform driver. */
#define MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS 13U
#define MTK_PMIC_ACCDET_ENABLE_ADDRESS 0x250AU
#define MTK_PMIC_ACCDET_IRQ_ADDRESS 0x2520U
#define MTK_PMIC_ACCDET_AB_ADDRESS 0x2524U
#define MTK_PMIC_ACCDET_TRIM_ROW 0x00E6U
#define MTK_PMIC_ACCDET_REQUEST_ADDRESS 0x1108U
#define MTK_PMIC_ACCDET_REQUEST_BIT 0x0020U
#define MTK_PMIC_ACCDET_ADC_ADDRESS 0x1092U
#define MTK_PMIC_BROKER_SIGNATURE 0x504D4231U
#define MTK_PMIC_BROKER_CAP_KEY_IRQ_LEASE (1U << 0)
#define MTK_PMIC_BROKER_CAP_CAPTURED_KEY_ACK (1U << 1)
#define MTK_PMIC_BROKER_CAP_SD_POWER_LEASE (1U << 2)
#define MTK_PMIC_BROKER_CAP_CONN_RAIL_LEASE (1U << 3)
#define MTK_PMIC_BROKER_CAP_GAUGE_LEASE (1U << 4)
#define MTK_PMIC_BROKER_CAP_AUDIO_LEASE (1U << 5)
#define MTK_PMIC_BROKER_CAP_ACCDET_ADC (1U << 6)
#define MTK_PMIC_BROKER_CAP_HEADPHONE (1U << 10)
#define MTK_PMIC_BROKER_CAP_AUDIO_DUPLEX (1U << 11)
#define MTK_PMIC_BROKER_CAP_MODEM_BOOT_RAILS (1U << 12)
#define MTK_PMIC_BROKER_CAP_SD_POWER_CUT (1U << 13)
#define MTK_PMIC_BROKER_CAP_ACCDET_CONFIG (1U << 9)
#define MTK_PMIC_BROKER_CAP_ACCDET_STATE (1U << 8)
#define MTK_PMIC_BROKER_CAP_ACCDET_TRIM (1U << 7)
#define MTK_PMIC_PRM_HANDLER_GUID \
  {0x9f58ca73,0x6bc4,0x45b8,{0xb6,0x9c,0xf3,0x3c,0x62,0x61,0xd0,0x81}}

typedef enum {
  MtkPmicBrokerQuery=0, MtkPmicBrokerBeginRead, MtkPmicBrokerBeginWrite,
  MtkPmicBrokerStep, MtkPmicBrokerAck, MtkPmicBrokerBeginKeySnapshot,
  MtkPmicBrokerAcquireKeyLease=6, MtkPmicBrokerReleaseKeyLease,
  MtkPmicBrokerAckKeySnapshot,
  MtkPmicBrokerAcquireSdPower, MtkPmicBrokerReleaseSdPower,
  MtkPmicBrokerAcquireConnRails, MtkPmicBrokerReleaseConnRails,
  MtkPmicBrokerBeginConnRead, MtkPmicBrokerBeginConnWrite,
  MtkPmicBrokerAcquireGaugeLease, MtkPmicBrokerReleaseGaugeLease,
  MtkPmicBrokerBeginGaugeRead, MtkPmicBrokerBeginGaugeWrite,
  MtkPmicBrokerAcquireAudioLease, MtkPmicBrokerReleaseAudioLease,
  MtkPmicBrokerBeginAudioRead, MtkPmicBrokerBeginAudioWrite,
  /* Re-arms the deadline of the owner job after a timeout. */
  MtkPmicBrokerResume,
  MtkPmicBrokerBeginModemBootRails
} MTK_PMIC_BROKER_OPERATION;
typedef enum {
  MtkPmicBrokerStateIdle=0, MtkPmicBrokerStatePending,
  MtkPmicBrokerStateDone, MtkPmicBrokerStateFault
} MTK_PMIC_BROKER_STATE;
typedef enum {
  MtkPmicBrokerResultSuccess=0, MtkPmicBrokerResultInProgress,
  MtkPmicBrokerResultInvalid, MtkPmicBrokerResultBusy,
  MtkPmicBrokerResultWrongState, MtkPmicBrokerResultIoError,
  MtkPmicBrokerResultTimeout, MtkPmicBrokerResultStaleGeneration,
  MtkPmicBrokerResultExhausted,
  MtkPmicBrokerResultSiblingPending /* no longer returned, see AckKeySnapshot */
} MTK_PMIC_BROKER_RESULT;

/* Fixed 64-byte kernel/PRM wire. Version 1 and operations 0..5 retain their
 * original meaning. Version 1 KeySnapshot is read-only and never creates or
 * overwrites a retained IRQ capture. Version 2 Query returns capability bits
 * in Flags and performs no MMIO. Version 2 AcquireKeyLease uses generation,
 * address and value zero; its completed job generation is the lease token.
 * Version 2 KeySnapshot uses that lease token as input generation and zero
 * address/value; its returned job generation is the snapshot token. Pending
 * snapshot returns address 0x91c/value zero; Done returns group-status in
 * Value[31:16] plus TOPSTATUS in Value[15:0]. Version 2 AckKeySnapshot uses
 * the retained snapshot token as input generation and zero address/value;
 * accepted jobs return a fresh job generation for Step/metadata Ack. It reads
 * 0x91c and writes back the captured power bits 0/2 and every other bit read
 * there: no other client serves a PSC source. It retires the retained capture
 * only after metadata Ack. Firmware up to 2026-12-22 returned
 * Done/SiblingPending without a write while such another bit was set, and kept
 * the snapshot for a later attempt. Version 2 ReleaseKeyLease uses the lease
 * token as input generation and zero address/value; it restores only bits the
 * broker enabled and preserves current unrelated bits. All input
 * flags/reserved/state/result fields are zero. Firmware ResultBusy means the
 * input was not executed. Completed release and captured-ack retries are
 * cached without MMIO. Generation exhaustion is fail-closed. A faulted job
 * stays Fault until its owner's Ack (any version's Ack, same wire) finds
 * WACS2 idle: Ack answers Busy, unexecuted, while the channel is not idle
 * yet, then Idle/Success. Nothing is replayed; a key-status W1C that may
 * have been issued counts as done. A Step or Ack for a job closed without
 * its owner returns that job's Done/Ack reply. A same-bit PMIC edge can coalesce with
 * the captured W1C while that bit is set; this wire cannot promise edge counts.
 * Version 3 supports Query, AcquireSdPower, ReleaseSdPower, Step and Ack.
 * Acquire takes zero generation, address and value. After job completion and
 * metadata Ack, its generation is the lease token. Release takes that token,
 * zero address, and value 0 to restore the rails as found or, with the CUT
 * capability, 1 to switch both off for a power cycle. Both operations return
 * the job generation for Step and Ack. An acquire finished by takeover and
 * never acknowledged leaves its rails on: the next Acquire returns
 * Idle/Success with that token as generation and Value 1, without MMIO.
 * Finish power-up settling before starting the host; quiesce the slot and
 * gate its card clock before releasing power.
 * Version 4 adds a lease for the MT6789 CONN power fields. Acquire uses zero
 * generation/address/value and returns Done with the lease generation. Read
 * and Write use the lease generation, an allowed address, and zero for reads
 * or the complete 16-bit register image for writes. VS2 voter SET/CLR accept
 * only the CONN vote. Complete job Step/Ack with the returned job generation.
 * Release uses the lease generation and zero address/value. Once all changed
 * fields have been observed restored, it returns Idle with the lease generation
 * and can be retried without MMIO. Return CONN and GPIO to their saved state
 * before releasing this lease. v4 Query advertises only the CONN capability.
 * Version 6 adds a lease for the MT6366 audio codec uplink fields: the ADC,
 * PGA and MICBIAS0 controls, the codec clock and top power-down bits, the
 * MTKAIF TX pad, the four MISO pad modes, the audio clock buffer and the
 * always-on VAUD28 enable. Acquire and Release work like the gauge lease.
 * Read uses the lease generation, an allowed address and zero value. Write
 * uses the lease generation, an allowed address and Value = mask << 16 |
 * data: the broker reads the register, replaces only the masked bits with
 * data, writes only when that changes the register and verifies the masked
 * bits. Shared registers accept only their audio field, and fields with a
 * fixed stock value accept only that value. v6 Query advertises only the
 * audio capability. */
typedef struct {
  uint32_t Size;
  uint16_t Version,Operation;
  uint32_t Flags,State;
  uint64_t Generation;
  uint32_t Result,Address,Value,Reserved0;
  uint64_t Reserved[3];
} MTK_PMIC_BROKER_REQUEST;

typedef enum {
  MtkPmicBrokerIoOk=0, MtkPmicBrokerIoBusy, MtkPmicBrokerIoFailed
} MTK_PMIC_BROKER_IO_STATUS;
typedef struct {
  void *Context;
  MTK_PMIC_BROKER_IO_STATUS (*Read32)(void *,uint32_t Offset,uint32_t *Value);
  MTK_PMIC_BROKER_IO_STATUS (*Write32)(void *,uint32_t Offset,uint32_t Value);
  uint64_t (*NowUs)(void *);
} MTK_PMIC_BROKER_IO;

#define MTK_PMIC_CONN_REG_COUNT 15U

typedef enum {
  MtkAccdetRestore = 0, MtkAccdetApply, MtkAccdetAssertInit, MtkAccdetClearInit, MtkAccdetEnable, MtkAccdetDisable
} MTK_PMIC_ACCDET_ACTION;

enum {
  MtkAccdetControlIndex = 0,
  MtkAccdetClockIndex = 2,
  MtkAccdetBeforeInitCount = 10,
  MtkAccdetRegisterCount = 16
};

typedef struct {
  uint16_t Address, Mask, Value;
} MTK_PMIC_ACCDET_REGISTER;

static inline const MTK_PMIC_ACCDET_REGISTER *MtkPmicAccdetProfile(void)
{
  /* Ordered from controller disable to comparator PWM setup. Timings are
   * from the effective T70 Pro DT and the stock MT6366 ACCDET module.
   * USB-C CC replaces the PMIC insertion IRQ during this session. */
  static const MTK_PMIC_ACCDET_REGISTER Profile[MtkAccdetRegisterCount] = {
    {MTK_PMIC_ACCDET_ENABLE_ADDRESS, 0x0007U, 0x0000U}, /* CON1 */
    {0x2228U, 0x00E0U, 0x0000U}, /* AUD_TOP_INT_CON0, only ACCDET bits */
    {0x220CU, 0x0001U, 0x0000U}, /* ACCDET clock, independent of AUD/AUDIF */
    {0x239CU, 0x0074U, 0x0064U}, /* MICBIAS1 VREF=6 and low-power PWM */
    {0x239EU, 0x1C07U, 0x1C07U}, /* Mode 1 and stock internal EINT resistor */
    {0x2394U, 0x0060U, 0x0060U}, /* Analog fast discharge. ADC clocks are bits 0/1. */
    {0x250EU, 0xFFFFU, 0x04FFU}, /* PWM width = DT value - 1 */
    {0x2510U, 0xFFFFU, 0x04FFU}, /* PWM threshold = DT value - 1 */
    {0x2512U, 0xFFFFU, 0x81F0U}, /* Falling and rising delay */
    {0x2538U, 0x0014U, 0x0010U}, /* Software enable and fast discharge */
    /* Apply the remaining fields after the INIT pulse and settling. */
    {0x2514U, 0xFFFFU, 0x0800U}, /* AB=00 debounce */
    {0x2516U, 0xFFFFU, 0x0800U}, /* AB=01 debounce */
    {0x251AU, 0xFFFFU, 0x0020U}, /* AB=11 debounce */
    {0x251CU, 0xFFFFU, 0x0044U}, /* AUXADC debounce */
    {0x2522U, 0xF3FFU, 0x700EU}, /* Codec probe's ACCDET software control */
    {0x250CU, 0x0707U, 0x0707U}  /* CMP, VTH and MICBIAS PWM enable/idle */
  };
  return Profile;
}

/* A job finished without its owner's metadata Ack (see MTK_PMIC_BROKER). */
typedef struct {
  uint64_t Generation;
  uint32_t Version,Operation,Result,Address,Value,Reserved;
} MTK_PMIC_BROKER_ORPHAN;
#define MTK_PMIC_BROKER_ORPHANS 4U
/* An owner that has not called for this long has left its job. */
#define MTK_PMIC_BROKER_STALE_US 50000U

/* Scalar journal only. Firmware supplies converted MMIO callbacks each call.
 * One common firmware CAS lock encloses both this core and the UFS power core.
 * OtherOwned is the UFS WACS journal, including its unknown/faulted responses.
 * This arbitrates these two software clients; secure-world exclusion and live
 * parent supply/clock ownership still require separate platform qualification.
 *
 * No job holds the journal forever. The owner of a faulted job closes it with
 * Ack once WACS2 is idle again. When the owner has made no call for
 * MTK_PMIC_BROKER_STALE_US, any other call (and MtkPmicBrokerService) takes
 * the job over: it finishes the remaining phases exactly as the owner would,
 * never replaying an issued command, closes a fault the same way, and keeps
 * the result for the owner's late Step/Ack. An unacknowledged lease grant
 * that needed no PMIC access is withdrawn instead. */
typedef struct {
  uint32_t Signature,State,Phase,Operation,Address,RequestedValue,Value;
  uint32_t Mask,ReadValue,FinalResult,WriteCallbackActive;
  uint32_t SnapshotStage,SnapshotGroupStatus;
  uint64_t Generation,LastAckGeneration,StartedUs;
  uint32_t ProtocolVersion;
  uint32_t KeyLeaseState,KeyLeaseBaselineBits,KeyLeaseOwnedMask;
  uint32_t KeySnapshotValid,KeySnapshotStatus,KeySnapshotTopStatus;
  uint32_t KeySnapshotAckState,KeySnapshotAckMask,KeyAckWriteMayHaveEffect;
  uint32_t LastKeyAckValue;
  uint64_t KeyLeaseToken,KeySnapshotToken,KeySnapshotLeaseToken;
  uint64_t LastReleasedLeaseToken,LastReleasedJobGeneration;
  uint64_t LastAckedSnapshotToken,LastKeyAckJobGeneration;
  uint64_t SdPowerToken,SdReleasedToken,SdReleaseGeneration;
  uint32_t SdPowerFault,SdStage,SdBaseline[5],SdCut;
  uint64_t ConnLeaseToken,ConnReleasedToken;
  uint32_t ConnCaptured,ConnDirty;
  uint64_t GaugeLeaseToken,GaugeReleasedToken;
  uint32_t GaugeWriteData;
  uint64_t AudioLeaseToken,AudioReleasedToken;
  uint32_t AudioWriteData,AudioLeaseVersion;
  uint64_t AccdetInitUs;
  uint32_t AccdetCaptured,AccdetPhase;
  uint16_t AccdetBaseline[MtkAccdetRegisterCount];
  uint16_t ConnBaseline[MTK_PMIC_CONN_REG_COUNT];
  /* First cause of the current fault, and deadline re-arms granted to
   * the current job. A new job clears both. */
  uint32_t FaultCause,ResumeCount;
  /* Last call by the job's owner; set when a helper took the job over. */
  uint64_t OwnerUs;
  uint32_t TakenOver;
  /* 0x910 enable bits a failed key-lease acquire may have set. */
  uint32_t KeyLeaseResidualMask;
  /* The SD rails may differ from SdBaseline (acquire wrote, release not done). */
  uint32_t SdBaselineHeld;
  /* SdPowerToken came from an acquire finished by takeover that its owner
   * has not acknowledged: the next AcquireSdPower is given that token. */
  uint32_t SdTokenOrphaned;
  uint32_t OrphanNext;
  /* A selector of the current modem boot job did not read back. */
  uint32_t ModemRailFailed;
  MTK_PMIC_BROKER_ORPHAN Orphan[MTK_PMIC_BROKER_ORPHANS];
} MTK_PMIC_BROKER;
#define MTK_PMIC_BROKER_MAX_RESUMES 8U

void MtkPmicBrokerInitialize(MTK_PMIC_BROKER *);
int MtkPmicBrokerBlocksUfs(const MTK_PMIC_BROKER *);
/* Under the caller's WACS lock: take over a stale job (see above) and return
 * MtkPmicBrokerBlocksUfs afterwards. Never touches a live owner's job. */
int MtkPmicBrokerService(MTK_PMIC_BROKER *,const MTK_PMIC_BROKER_IO *,int OtherOwned);
MTK_PMIC_BROKER_RESULT MtkPmicBrokerHandle(
  MTK_PMIC_BROKER *,const MTK_PMIC_BROKER_IO *,int OtherOwned,
  MTK_PMIC_BROKER_REQUEST *);
/* Runtime PRM uses this as the final WACS write gate. It is deliberately
 * operation/state specific; no raw PMIC register write interface is exposed. */
int MtkPmicBrokerWacsWriteAllowed(const MTK_PMIC_BROKER *,uint32_t Offset,uint32_t Value);
int MtkPmicBrokerAccdetConfigAddressAllowed(uint32_t Address);
int MtkPmicBrokerAccdetStateAddressAllowed(uint32_t Address);
int MtkPmicBrokerHeadphoneAddressAllowed(uint32_t Address);
int MtkPmicBrokerAudioAddressAllowed(uint32_t Address);
#endif
