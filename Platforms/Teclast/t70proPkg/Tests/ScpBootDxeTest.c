// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native host test of the actual ScpBootDxe with a fake MT6789 register,
// secure-monitor, device-tree and SCP model; no tablet access.
//
// Sequence, not just outcome: the model checks the stock order (calibration,
// 26 MHz hold, SCP_REQ_26M, region query, release; READY, SPM clear, ULPOSC
// sync; hold dropped; sensor READY post, op 12, bounded reply collection,
// request dropped, SCP_SLEEP_OFF), every poll's time budget, and that the
// record's signature appears only after a complete start. The secure monitor is the stock ATF
// after LK: it has the two calls below and refuses an EMI MPU set (0xC200050B
// command 0) with -2, so a start that needs one fails here.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include "../Drivers/ScpBootDxe/ScpBootDxe.c"

static unsigned Checks;
#define CHECK(x) do { Checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
#define MUST(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)


static EFI_BOOT_SERVICES Boot;
EFI_BOOT_SERVICES *gBS = &Boot;
EFI_GUID gMediaTekPmicProtocolGuid, gEfiAcpiTableProtocolGuid, gEfiEventReadyToBootGuid;
static UINT32 CoreUv, SramUv, Tune, TuneError, RailOps, FailOp;
static BOOLEAN CoreEnabled, SramEnabled, NoPmic, NoAcpi, AcpiFault;
static UINT32 IoPolicyMask, IoDisabledMask, IoWrongVoltage, IoActive, IoFailMask;
static UINT32 IoSetCount, IoSetOrder[3];
static CONST CHAR8 *CONST IoPmicNames[] = { "ldo_vio18", "ldo_vaux18", "ldo_vio28" };
static CONST CHAR8 *CONST IoDtNames[] = { "ldo-vio18", "ldo-vaux18", "ldo-vio28" };
static CONST UINT32 IoVoltages[] = { 1800000U, 1800000U, 2800000U };
static CONST UINT32 IoRamps[] = { 2700U, 270U, 270U };
static T70_SCP_STATUS Diagnostic;
static T70_SCP_OPTICAL_STATUS OpticalDiagnostic;
static BOOLEAN EnableLateOptical, OpticalEventClosed;
static EFI_EVENT_NOTIFY OpticalNotify;
static UINT8 OpticalEventToken;

static EFI_STATUS EFIAPI CreateOpticalEvent (
    UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Notify, CONST VOID *Context,
    CONST EFI_GUID *Group, EFI_EVENT *Event) {
  MUST (Type == EVT_NOTIFY_SIGNAL && Tpl == TPL_CALLBACK && !Context &&
        Group == &gEfiEventReadyToBootGuid);
  if (!EnableLateOptical) return EFI_UNSUPPORTED;
  OpticalNotify = Notify;
  *Event = &OpticalEventToken;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI CloseOpticalEvent (EFI_EVENT Event) {
  MUST (Event == &OpticalEventToken && !OpticalEventClosed);
  OpticalEventClosed = TRUE;
  return EFI_SUCCESS;
}

static int IoRailIndex (CONST CHAR8 *Name, CONST CHAR8 *CONST *Names) {
  for (unsigned I = 0; I < ARRAY_SIZE (IoPmicNames); ++I)
    if (!strcmp (Name, Names[I])) return (int)I;
  return -1;
}

static BOOLEAN IsCore (CONST CHAR8 *Name) {
  MUST (!strcmp (Name,"buck_vcore_sshub") || !strcmp (Name,"ldo_vsram_others_sshub"));
  return !strcmp (Name,"buck_vcore_sshub");
}
static EFI_STATUS EFIAPI GetUv (CONST CHAR8 *N, UINT32 *V) {
  int Id = IoRailIndex (N, IoPmicNames);
  *V = Id >= 0 ? IoVoltages[Id] : (IsCore (N) ? CoreUv : SramUv);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI GetOn (CONST CHAR8 *N, BOOLEAN *On) {
  int Id = IoRailIndex (N, IoPmicNames);
  *On = Id >= 0 ? (IoActive & (1U << Id)) != 0 : (IsCore (N) ? CoreEnabled : SramEnabled);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetUv (CONST CHAR8 *N, UINT32 V) {
  if (IsCore (N)) CoreUv = V; else SramUv = V;
  return ++RailOps == FailOp ? EFI_TIMEOUT : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI SetOn (CONST CHAR8 *N, BOOLEAN On) {
  int Id = IoRailIndex (N, IoPmicNames);
  if (Id >= 0) {
    UINT32 Bit = 1U << Id;
    MUST (On && !(IoActive & Bit) && IoSetCount < ARRAY_SIZE (IoSetOrder) && RailOps == 0);
    IoSetOrder[IoSetCount++] = (UINT32)Id;
    if (IoFailMask & Bit) return EFI_DEVICE_ERROR;
    IoActive |= Bit;
    return EFI_SUCCESS;
  }
  if (On) MUST (CoreUv >= 500000 && SramUv == 750000);
  if (IsCore (N)) CoreEnabled = On;
  else { if (On) MUST (CoreEnabled); SramEnabled = On; }
  return ++RailOps == FailOp ? EFI_TIMEOUT : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Install (EFI_ACPI_TABLE_PROTOCOL *This, VOID *Data, UINTN Bytes, UINTN *Key) {
  (void)This;
  EFI_ACPI_DESCRIPTION_HEADER *Header = Data;
  if (!memcmp (&Header->Signature, "T7SC", 4)) {
    MUST (Bytes == 56 && sizeof (Diagnostic) == Bytes);
    Diagnostic = *(T70_SCP_STATUS *)Data;
    MUST (!memcmp (&Header->OemTableId, "T70SCP01", 8) &&
          Header->Length == 56 && Header->Revision == 1);
  } else {
    MUST (!memcmp (&Header->Signature, "T7SO", 4) &&
          !memcmp (&Header->OemTableId, "T70OPT01", 8) &&
          Header->Length == 80 && Header->Revision == 4 &&
          Bytes == 80 && sizeof (OpticalDiagnostic) == Bytes);
    OpticalDiagnostic = *(T70_SCP_OPTICAL_STATUS *)Data;
  }
  *Key = 1;
  return AcpiFault ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static MTK_PMIC_PROTOCOL Pmic = { NULL, NULL, SetOn, GetOn, SetUv, GetUv };
static EFI_ACPI_TABLE_PROTOCOL Acpi = { Install, NULL };
static EFI_STATUS EFIAPI Locate (EFI_GUID *Guid, VOID *Registration, VOID **Interface) {
  MUST (!Registration);
  if (Guid == &gMediaTekPmicProtocolGuid) {
    if (NoPmic) return EFI_NOT_FOUND;
    *Interface = &Pmic;
  } else {
    MUST (Guid == &gEfiAcpiTableProtocolGuid);
    if (NoAcpi) return EFI_NOT_FOUND;
    *Interface = &Acpi;
  }
  return EFI_SUCCESS;
}

static EFI_DXE_SERVICES Dxe;
EFI_DXE_SERVICES *gDS = &Dxe;

#define SHARE_BASE 0x7E000000U
#define SHARE_BYTES 0x800000U
#define FDT_ADDR 0x47D00000ULL

// ---- Model ----------------------------------------------------------------
typedef enum { EvCal, EvHold, EvReq1, EvRegion, EvRelease, EvReady, EvSpmFF,
               EvSync, EvSensorReadySend, EvSensorReadyReply, EvHoldOff,
               EvOp12, EvReq0, EvSleep } EVENT;
static unsigned Order[64], OrderCount;
static void Note (EVENT E) { MUST (OrderCount < 64); Order[OrderCount++] = E; }
static BOOLEAN Seen (EVENT E) { for (unsigned I = 0; I < OrderCount; ++I) if (Order[I] == E) return TRUE; return FALSE; }

static UINT32 Record[MTK_SCP_HANDOFF_BYTES / 4];
static UINT64 BootSig = BOOT_SIGNATURE, DtbAddr = FDT_ADDR, DtbBytes = 0x40000;
static UINT64 TimeUs;
static UINT32 ClkCfg0 = (2U << 16) | SCP_SEL_PDN, ClkUpdates, Cali0 = 0x8000, Dbg = 0x12345, Misc = 0x00ABCDEF;
static BOOLEAN Metering, MeterStuck, Ulposc;
static UINT32 Con[3];
static BOOLEAN Released, ReadyCleared, Locked, Requested;
static UINT64 ReleaseUs, ReadyDelayUs = 80000;
static UINT32 Mbox1[0x40], Mbox1Pending, AwakeReq, SpmClearWrites[8], SpmCount;
// Stock G3D1 V1.08 sends IPI 22 on mailbox 3, slot 15. The stock
// kernel also accepts IPI 9 on mailbox 1. Model these physical addresses
// independently of the driver's choice of receive mailbox.
#define STOCK_READY_BOX 0x107FE000UL
#define OTHER_READY_BOX 0x107FC000UL
#define SENSOR_BOX      0x107FD000UL
#define READY_BIT       (1U << 15)
#define SENSOR_OUT_BIT  (1U << 8)
#define SENSOR_IN_BIT   (1U << 14)
static UINTN ReadyBox, ReadBox;
static UINT32 ReadyWord, OtherPending;
static BOOLEAN Mapped3;
static BOOLEAN AwakeStuck, SpmClear;
static unsigned SleepSends, SyncSends, AckDrop, LockWrites, NoReadyAck, DropSleepAck;
static UINT32 Mbox2[0x40], Mbox2Pending, Mbox2OutPending, SensorReplyMode;
static unsigned SensorSends, SensorReplyAcks;
static BOOLEAN SensorConsumed, SensorReplyScheduled, Mapped2, SensorStuckBusy;
static UINT32 SyncWords[3];
static UINT32 SyncDelayMs[3], BlockRequest;
static UINT64 AckDueUs;
// struct scp_region_info_st as LK registers it: loader at 0 (8 KiB), firmware at 2.
static UINT32 RegionInfo[14];
// SMC results to inject.
static UINTN FailRelease, FailReq, FailOp12;
static unsigned Done5;
// Device tree knobs.
static UINT32 TableData2 = 0x100000, TableAlign9 = 0, ShareOffset;
static int NoShareNode, BadKey;
static UINT32 ShareLength, DramDumpSize;
static BOOLEAN UseNamedDump, IncompleteNamedDump, BadNamedDump, NoLegacyDump;
static unsigned MapCalls, MapFail;
static BOOLEAN MappedOptGpio, MappedOptLog, MappedOptState, FailOptGpio, FailOptLog;
static UINT32 OpticalStatePage[SIZE_4KB / sizeof (UINT32)];
static BOOLEAN LoggerPosted, LoggerLate, LoggerRacing;
static UINT32 GpioModeWord, LoggerStart, LoggerEnd, LoggerDescriptor[6];
static UINT8 LoggerRing[SCP_LOG_BYTES];
static unsigned LoggerReads, LoggerEndReads;
#define TEST_LOG_DRAM    (SHARE_BASE + 0x3CA700U)
#define TEST_LOG_PAGE    (TEST_LOG_DRAM & ~(UINTN)(SIZE_4KB - 1U))
static BOOLEAN EnableBootLogger, MappedBootLogger, LoggerAcknowledged;
static UINT32 BootLoggerPointer, BootLoggerCommands, BootLoggerFrame[6];
static UINT32 BootLoggerData[512];
#define READY_WORD 0xC0000U   // the SCP reports its TCM size
#define SENSOR_REPLY_VALID 0U
#define SENSOR_REPLY_NONE  1U
#define SENSOR_REPLY_CRC   2U
#define SENSOR_REPLY_CMD   3U
#define SENSOR_REPLY_SEQUENCE 4U

// ULPOSC2 frequency for the current settings: slope over the 7-bit code,
// centred near code 70 for each target.
static UINT32 UlposcKhz (void) {
  UINT32 Target = (Con[0] & ~0x7FU) == 0x0038A900U ? 250000U :
                  (Con[0] & ~0x7FU) == 0x0052A900U ? 330000U :
                  (Con[0] & ~0x7FU) == 0x005EA900U ? 400000U : 0U;
  if (!Ulposc || Target == 0 || Con[1] != 0x2900 || Con[2] != 0x41) return 0;
  UINT32 Code = Con[0] & 0x7FU;
  return (UINT32)((UINT64)Target * (600U + Code * 800U / 140U) / 1000U);
}

// Fake fmeter: the count reflects ULPOSC2 only when ABIST 0x24 is selected.
static UINT32 MeterRaw (void) {
  if (((Dbg >> 16) & 0x7F) != FM_ULPOSC2 || (Misc >> 24) != 3U) return 0;
  return (UINT32)((UINT64)UlposcKhz () / 4U * 1024U / 26000U);
}

static UINT32 *Rec32 (UINTN A) {
  if (A >= REC && A < REC + MTK_SCP_HANDOFF_BYTES && !(A & 3)) return &Record[(A - REC) / 4];
  return NULL;
}

static UINT32 PendingBits (UINTN Box) {
  UINT32 Bits = Box == OTHER_READY_BOX ? Mbox1Pending : OtherPending;
  if (Box == STOCK_READY_BOX) {
    MUST (Mapped3);
    if (LoggerPosted && !LoggerAcknowledged && (!LoggerLate || SleepSends != 0)) Bits |= 1U << SCP_LOG_SLOT;
  }
  if (Box == OTHER_READY_BOX && AckDueUs && TimeUs >= AckDueUs) {
    MUST (Locked);
    Mbox1Pending |= 1U << 21;
    AckDueUs = 0;
    Bits = Mbox1Pending;
  }
  if (Box == ReadyBox && Released && !ReadyCleared && TimeUs - ReleaseUs >= ReadyDelayUs && !NoReadyAck)
    Bits |= READY_BIT;
  return Bits;
}

// SCP registers answer while scp_sel runs on 26 MHz, and once READY is taken
// (the SCP may sleep from then on) only under the awake lock.
static void ScpBus (void) { MUST (Locked || (!ReadyCleared && !(ClkCfg0 & (SCP_SEL_PDN | SCP_SEL_MASK)))); }

UINT64 EFIAPI MmioRead64 (UINTN A) {
  if (A == BOOT_SIGNATURE_ADDR) return BootSig;
  if (A == BOOT_DTB_ADDR) return DtbAddr;
  if (A == BOOT_DTB_BYTES) return DtbBytes;
  MUST (0);
  return 0;
}

UINT32 EFIAPI MmioRead32 (UINTN A) {
  UINT32 *R = Rec32 (A);
  if (R) return *R;
  switch (A) {
    case CLK_CFG_0: return ClkCfg0;
    case CLK26CALI_0: return Metering && MeterStuck ? (Cali0 | BIT4) : (Cali0 & ~BIT4);
    case CLK26CALI_1: return Metering ? MeterRaw () : 0x1234U;
    case CLK_DBG_CFG: return Dbg;
    case CLK_MISC_CFG_0: return Misc;
    case ULPOSC2_CON0: return Con[0];
    case ULPOSC2_CON1: return Con[1];
    case ULPOSC2_CON2: return Con[2];
    case AWAKE_REQ: return AwakeStuck ? AwakeReq : AwakeReq & ~(BIT0 | BIT1);
    case SCP_OPT_GPIO_MODE: MUST (MappedOptGpio && !Released); return GpioModeWord;
    case SCP_LOG_START: MUST (MappedOptLog && Locked); return LoggerStart;
    case SCP_LOG_END:
      MUST (MappedOptLog && Locked);
      return LoggerEnd + ((LoggerRacing && (LoggerEndReads++ & 1U)) ? 1U : 0U);
    case MBOX1_SET: ScpBus (); return BlockRequest && BlockRequest == SyncSends ? BIT2 : 0;
    case MBOX3_SET: ScpBus (); return 0;
    case SENSOR_BOX + 0x100: ScpBus (); return Mbox2OutPending | (SensorStuckBusy ? SENSOR_OUT_BIT : 0U);
    case SENSOR_BOX + 0x10C: ScpBus (); return Mbox2Pending;
    case OTHER_READY_BOX + 0x10C:
    case STOCK_READY_BOX + 0x10C: ScpBus (); return PendingBits (A - 0x10C);
    case OTHER_READY_BOX + 0x78:
    case STOCK_READY_BOX + 0x78:
      ScpBus ();
      ReadBox = A - 0x78;
      MUST (ReadBox == ReadyBox && (PendingBits (ReadBox) & READY_BIT));
      return ReadyWord;
  }
  if (A >= MBOX3 + SCP_LOG_SLOT * 8U && A < MBOX3 + SCP_LOG_SLOT * 8U + sizeof (LoggerDescriptor)) {
    ScpBus ();
    MUST (PendingBits (MBOX3) & (1U << SCP_LOG_SLOT));
    return LoggerDescriptor[(A - (MBOX3 + SCP_LOG_SLOT * 8U)) / 4U];
  }
  if (A >= TEST_LOG_DRAM && A < TEST_LOG_DRAM + sizeof (BootLoggerData)) {
    MUST (MappedBootLogger && (A & 3U) == 0);
    return BootLoggerData[(A - TEST_LOG_DRAM) / 4U];
  }
  if (A >= SCP_OPT_STATE && A < SCP_OPT_STATE + SIZE_4KB) {
    MUST (MappedOptState && Locked && (A & 3U) == 0);
    return OpticalStatePage[(A - SCP_OPT_STATE) / 4U];
  }
  if (A >= SCP_LOG_BUFFER && A < SCP_LOG_BUFFER + SCP_LOG_BYTES) {
    UINT32 Word;
    MUST (MappedOptLog && Locked && (A & 3U) == 0);
    ++LoggerReads;
    memcpy (&Word, LoggerRing + (A - SCP_LOG_BUFFER), sizeof (Word));
    return Word;
  }
  if (A >= SENSOR_BOX + SLOT_SENSOR_READY_IN * 8U &&
      A < SENSOR_BOX + SLOT_SENSOR_READY_IN * 8U + 7U * sizeof (UINT32)) {
    ScpBus ();
    MUST (Mbox2Pending & SENSOR_IN_BIT);
    return Mbox2[(A - SENSOR_BOX) / sizeof (UINT32)];
  }
  fprintf (stderr, "read %lx\n", (unsigned long)A);
  MUST (0);
  return 0;
}

UINT32 EFIAPI MmioWrite32 (UINTN A, UINT32 V) {
  UINT32 *R = Rec32 (A);
  if (R) { *R = V; return V; }
  if (A >= TEST_LOG_DRAM && A < TEST_LOG_DRAM + 32U) {
    MUST (MappedBootLogger && (A & 3U) == 0);
    BootLoggerData[(A - TEST_LOG_DRAM) / 4U] = V;
    return V;
  }
  if (A >= MBOX3 + 24U && A < MBOX3 + 48U) {
    ScpBus ();
    MUST (EnableBootLogger && LoggerAcknowledged);
    BootLoggerFrame[(A - MBOX3 - 24U) / 4U] = V;
    return V;
  }
  switch (A) {
    case CLK_CFG_0_SET:
      ClkCfg0 |= V;
      if (V == SCP_SEL_PDN && Released) Note (EvHoldOff);
      return V;
    case CLK_CFG_0_CLR:
      ClkCfg0 &= ~V;
      if (V == SCP_SEL_PDN && !Released) Note (EvHold);
      return V;
    case CLK_CFG_UPDATE: MUST (V == SCP_SEL_UPDATE); ClkUpdates++; return V;
    case CLK26CALI_0:
      if (V == 0x9010) Metering = TRUE;
      if (V == 0x8000) Metering = FALSE;
      Cali0 = V;
      return V;
    case CLK_DBG_CFG: Dbg = V; return V;
    case CLK_MISC_CFG_0: Misc = V; return V;
    case ULPOSC2_CON0: Con[0] = V; return V;
    case ULPOSC2_CON1: Con[1] = V; return V;
    case ULPOSC2_CON2: Con[2] = V; return V;
    case AWAKE_REQ:
      MUST (AwakeReq == 0 && ReadyCleared);
      AwakeReq = V;
      if (!AwakeStuck) Locked = V == AWAKE_LOCK;
      return V;
    case AWAKE_CLEAR: MUST (V == AwakeReq); AwakeReq = 0; LockWrites++; return V;
    case SCP_LOG_DRAM_PTR:
      ScpBus ();
      MUST (MappedBootLogger && !LoggerAcknowledged && V == TEST_LOG_DRAM);
      MUST (BootLoggerData[0] == 0x504C5402U && BootLoggerData[1] == 24U &&
            BootLoggerData[2] == 0 && BootLoggerData[3] == 24U &&
            BootLoggerData[4] == 32U && BootLoggerData[5] == 0x100000U);
      BootLoggerPointer = V;
      return V;
    case MBOX3_SET:
      ScpBus ();
      MUST (MappedBootLogger && LoggerAcknowledged && V == BIT3);
      MUST (!BootLoggerFrame[3] && !BootLoggerFrame[4] && !BootLoggerFrame[5]);
      if (BootLoggerCommands == 0) {
        MUST (BootLoggerFrame[0] == SCP_LOG_INIT && BootLoggerFrame[1] == TEST_LOG_DRAM &&
              BootLoggerFrame[2] == 0x180000U);
      } else {
        MUST (BootLoggerCommands == 1 && BootLoggerFrame[0] == SCP_LOG_ENABLE_CMD &&
              BootLoggerFrame[1] == SCP_LOG_DRAM_OFF && !BootLoggerFrame[2] &&
              BootLoggerData[2] == 0);
      }
      ++BootLoggerCommands;
      return V;
    case SCP_CFG_SPM_CLEAR:
      MUST (SpmCount < 8);
      SpmClearWrites[SpmCount++] = V;
      if (V == 0xFF) { MUST (!(ClkCfg0 & SCP_SEL_PDN)); Note (EvSpmFF); }
      else {
        ScpBus ();
        MUST (V == 1 && (ReadyCleared || ReadBox == ReadyBox || (Mbox2Pending & SENSOR_IN_BIT) ||
                         (BootLoggerPointer != 0 && !LoggerAcknowledged)));
        SpmClear = TRUE;
      }
      return V;
    case OTHER_READY_BOX + 0x10C:
    case STOCK_READY_BOX + 0x10C:
      // Only acknowledge the consumed pin, after its payload and SPM clear.
      ScpBus ();
      MUST (SpmClear && (PendingBits (A - 0x10C) & V) == V);
      SpmClear = FALSE;
      if (V == READY_BIT) {
        MUST (A == ReadBox + 0x10C && !ReadyCleared);
        ReadyCleared = TRUE;
        Note (EvReady);
      } else if (A == STOCK_READY_BOX + 0x10C && V == (1U << SCP_LOG_SLOT)) {
        MUST (MappedBootLogger && !LoggerAcknowledged && BootLoggerPointer == TEST_LOG_DRAM);
        LoggerAcknowledged = TRUE;
      } else {
        MUST (A == OTHER_READY_BOX + 0x10C && V == (1U << 21));
        Mbox1Pending &= ~V;
      }
      return V;
    case SENSOR_BOX + 0x10C:
      ScpBus ();
      MUST (SpmClear && V == SENSOR_IN_BIT && (Mbox2Pending & V));
      SpmClear = FALSE;
      Mbox2Pending &= ~V;
      SensorReplyAcks++;
      Note (EvSensorReadyReply);
      return V;
    case MBOX1_SET:
      // Mailbox SRAM and doorbell only under the awake lock.
      MUST (Locked && V == BIT2 && !AckDueUs);
      if (Mbox1[SLOT_C_SLEEP * 2] == SCP_SYNC_ULPOSC) {
        MUST (SyncSends < 3);
        SyncWords[SyncSends++] = Mbox1[SLOT_C_SLEEP * 2 + 1];
        Note (EvSync);
      } else {
        MUST (Mbox1[SLOT_C_SLEEP * 2] == SCP_SLEEP_OFF && Mbox1[SLOT_C_SLEEP * 2 + 1] == 0);
        SleepSends++;
        Note (EvSleep);
        if (DropSleepAck) return V;
      }
      if (AckDrop) AckDrop--;
      else if (!SleepSends && BlockRequest && BlockRequest == SyncSends) return V;
      else if (!SleepSends && SyncDelayMs[SyncSends - 1U])
        AckDueUs = TimeUs + (UINT64)SyncDelayMs[SyncSends - 1U] * 1000;
      else Mbox1Pending |= 1U << 21;
      return V;
    case SENSOR_BOX + 0x100:
      MUST (Mapped2 && Locked && V == SENSOR_OUT_BIT && SensorSends == 0);
      for (UINTN Index = 0; Index < 7; ++Index) {
        UINT32 Expected = Index == 0 ? 0x00040000U : Index == 1 ? 0x3BU : 0U;
        MUST (Mbox2[(SLOT_SENSOR_READY_OUT * 8U) / sizeof (UINT32) + Index] == Expected);
      }
      SensorSends++;
      SensorConsumed = TRUE;
      SensorReplyScheduled = TRUE;
      Mbox2OutPending &= ~SENSOR_OUT_BIT;
      Note (EvSensorReadySend);
      return V;
  }
  if (A >= MBOX1 && A < MBOX1 + 0x100) {
    MUST (Locked);
    Mbox1[(A - MBOX1) / 4] = V;
    return V;
  }
  if (A >= SENSOR_BOX && A < SENSOR_BOX + 0x100) {
    MUST (Mapped2 && Locked);
    Mbox2[(A - SENSOR_BOX) / sizeof (UINT32)] = V;
    return V;
  }
  fprintf (stderr, "write %lx\n", (unsigned long)A);
  MUST (0);
  return V;
}

UINTN EFIAPI MicroSecondDelay (UINTN Us) { TimeUs += Us; return Us; }
UINT64 EFIAPI GetPerformanceCounter (VOID) { return TimeUs; }
UINT64 EFIAPI GetTimeInNanoSecond (UINT64 Ticks) { return Ticks * 1000U; }
VOID *EFIAPI WriteBackDataCacheRange (VOID *Address, UINTN Length) { (void)Length; return Address; }
VOID EFIAPI DebugPrint (UINTN ErrorLevel, CONST CHAR8 *Format, ...) { (void)ErrorLevel; (void)Format; }
BOOLEAN EFIAPI DebugPrintLevelEnabled (CONST UINTN ErrorLevel) { (void)ErrorLevel; return FALSE; }
VOID EFIAPI MemoryFence (VOID) {}
VOID *EFIAPI ZeroMem (VOID *B, UINTN L) { return memset (B, 0, L); }
VOID *EFIAPI SetMem (VOID *B, UINTN L, UINT8 V) { return memset (B, V, L); }
INTN EFIAPI CompareMem (CONST VOID *A, CONST VOID *B, UINTN L) { return memcmp (A, B, L); }
INTN EFIAPI AsciiStrCmp (CONST CHAR8 *A, CONST CHAR8 *B) { return strcmp (A, B); }
UINTN EFIAPI AsciiStrLen (CONST CHAR8 *String) { return strlen (String); }
CHAR8 *EFIAPI AsciiStrStr (CONST CHAR8 *String, CONST CHAR8 *Search) { return strstr (String, Search); }
UINT64 EFIAPI DivU64x32 (UINT64 D, UINT32 S) { return D / S; }

static void DeliverSensorReply (void) {
  UINT8 Header[4];
  UINTN Word = (SLOT_SENSOR_READY_IN * 8U) / sizeof (UINT32);
  if (!SensorReplyScheduled) return;
  SensorReplyScheduled = FALSE;
  if (SensorReplyMode == SENSOR_REPLY_NONE) return;
  UINT32 First = SensorReplyMode == SENSOR_REPLY_CMD ? 0x00050000U :
                 SensorReplyMode == SENSOR_REPLY_SEQUENCE ? 0x00040007U : 0x00040000U;
  Mbox2[Word] = First;
  Header[0] = (UINT8)First;
  Header[1] = (UINT8)(First >> 8);
  Header[2] = (UINT8)(First >> 16);
  Header[3] = (UINT8)(First >> 24);
  Mbox2[Word + 1] = SensorReadyCrc8 (Header, sizeof (Header));
  if (SensorReplyMode == SENSOR_REPLY_CRC) Mbox2[Word + 1] ^= 1U;
  Mbox2Pending |= SENSOR_IN_BIT;
}

VOID EFIAPI ArmCallSmc (ARM_SMC_ARGS *Args) {
  UINTN F = Args->Arg0, Op = Args->Arg1;
  MUST (!Args->Arg3 && !Args->Arg4);
  Args->Arg0 = 0;
  if (F == SIP_SCP_DVFS) {
    MUST (!Released || Op == DVFS_RESOURCE_REQ);
    if (Op == DVFS_VCORE_ACQUIRE) {
      MUST (Args->Arg2 == 0 && RailOps == 0);
      Args->Arg0 = TuneError;
      Args->Arg1 = Tune;
      return;
    }
    MUST (CoreEnabled && SramEnabled);
    if (Op == DVFS_ULPOSC2_ON) Ulposc = TRUE;
    else if (Op == DVFS_ULPOSC2_OFF) Ulposc = FALSE;
    else if (Op == DVFS_ULPOSC2_DONE) { MUST (!Ulposc); Done5++; Note (EvCal); }
    else if (Op == DVFS_RESOURCE_REQ) {
      // SCP_REQ_26M is asked for once and then given back once.
      MUST (Args->Arg2 == (Seen (EvReq1) ? 0U : 1U) && !Seen (EvReq0));
      Note (Args->Arg2 ? EvReq1 : EvReq0);
      if (FailReq) Args->Arg0 = FailReq;
      else Requested = Args->Arg2 != 0;
    } else MUST (0);
    return;
  }
  if (F == SIP_TINYSYS_SCP) {
    if (Op == SCP_REGION_INFO) { MUST (Args->Arg2 < ARRAY_SIZE (RegionInfo)); Note (EvRegion); Args->Arg0 = RegionInfo[Args->Arg2]; return; }
    if (Op == SCP_RESET_RELEASE) {
      // Released with scp_sel ungated on 26 MHz.
      MUST (!Released && !(ClkCfg0 & SCP_SEL_PDN) && !(ClkCfg0 & SCP_SEL_MASK));
      Note (EvRelease);
      if (FailRelease) { Args->Arg0 = FailRelease; return; }
      Released = TRUE;
      ReleaseUs = TimeUs;
      return;
    }
    if (Op == SCP_START_DONE) {
      MUST (Released && ReadyCleared);
      Note (EvOp12);
      DeliverSensorReply ();
      if (FailOp12) Args->Arg0 = FailOp12;
      return;
    }
    MUST (0);
  }
  Args->Arg0 = (UINTN)-2;
}

// Device tree: big-endian property buffers.
static UINT8 RegProp[16], TblProp[14 * 12], DumpSize[4], LegacyDump[20], NamedDump[20];
STATIC UINT8 IoMin[3][4], IoMax[3][4], IoRamp[3][4];
#define IO_PMIC_NODE       300
#define IO_REGULATOR_NODE  301
#define IO_FIRST_RAIL_NODE 310
static void Put (UINT8 *P, UINT32 V) { P[0] = (UINT8)(V >> 24); P[1] = (UINT8)(V >> 16); P[2] = (UINT8)(V >> 8); P[3] = (UINT8)V; }
static void BuildTree (void) {
  static CONST UINT32 Sizes[14] = { 0, 0xCA700, 0x100000, 0x180000, 0x200000, 0xA000, 0x100, 0x19000,
                                    0x10000, 0x1000, 0x2000, 0x100, 0x100, 0x19000 };
  static CONST UINT32 DumpParts[] = { 0xC0000, 0x3C000, 0x3C00, 0x400, 0x100000 };
  Put (RegProp, 0); Put (RegProp + 4, SHARE_BASE + ShareOffset); Put (RegProp + 8, 0); Put (RegProp + 12, ShareLength);
  for (UINTN I = 0; I < ARRAY_SIZE (DumpParts); ++I) {
    Put (LegacyDump + I * 4, DumpParts[I]);
    Put (NamedDump + I * 4, DumpParts[I]);
  }
  Put (NamedDump + 16, DramDumpSize);
  for (UINT32 I = 0; I < 14; ++I) {
    Put (TblProp + I * 12, I);
    Put (TblProp + I * 12 + 4, I == 2 ? TableData2 : Sizes[I]);
    Put (TblProp + I * 12 + 8, I == 9 ? TableAlign9 : 0);
  }
  Put (DumpSize, 0x200000);
  for (UINTN I = 0; I < ARRAY_SIZE (IoVoltages); ++I) {
    Put (IoMin[I], IoVoltages[I]);
    Put (IoMax[I], IoVoltages[I] + ((IoWrongVoltage & (1U << I)) != 0));
    Put (IoRamp[I], IoRamps[I]);
  }
}
INT32 EFIAPI FdtCheckHeader (CONST VOID *Fdt) { return Fdt == (CONST VOID *)(UINTN)FDT_ADDR ? 0 : -1; }
INT32 EFIAPI FdtNodeOffsetByCompatible (CONST VOID *Fdt, INT32 Start, CONST CHAR8 *C) {
  (void)Fdt;
  if (!strcmp (C, "mediatek,reserve-memory-scp_share")) return Start < 0 && !NoShareNode ? 100 : -1;
  if (!strcmp (C, "mediatek,scp")) return Start < 0 ? 200 : -1;
  return -1;
}
INT32 EFIAPI FdtPathOffset (CONST VOID *Fdt, CONST CHAR8 *Path) {
  MUST (Fdt == (CONST VOID *)(UINTN)FDT_ADDR);
  return !strcmp (Path, "/soc/pwrap@10026000/mt6366/mt6358regulator") ? IO_REGULATOR_NODE : -1;
}
INT32 EFIAPI FdtSubnodeOffset (CONST VOID *Fdt, INT32 Parent, CONST CHAR8 *Name) {
  int Id = IoRailIndex (Name, IoDtNames);
  MUST (Fdt == (CONST VOID *)(UINTN)FDT_ADDR && Parent == IO_REGULATOR_NODE);
  return Id >= 0 ? IO_FIRST_RAIL_NODE + Id : -1;
}
INT32 EFIAPI FdtParentOffset (CONST VOID *Fdt, INT32 Node) {
  (void)Fdt;
  if (Node == IO_REGULATOR_NODE) return IO_PMIC_NODE;
  return Node == 100 ? 50 : -1;
}
INT32 EFIAPI FdtAddressCells (CONST VOID *Fdt, INT32 Node) { (void)Fdt; return Node == 50 ? 2 : -1; }
INT32 EFIAPI FdtSizeCells (CONST VOID *Fdt, INT32 Node) { (void)Fdt; return Node == 50 ? 2 : -1; }
CONST VOID *EFIAPI FdtGetProp (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Name, INT32 *Length) {
  static CONST char Key[] = "mediatek,reserve-memory-scp_share", Wrong[] = "mediatek,reserve-memory-scp_shar";
  (void)Fdt;
  if (Node == IO_REGULATOR_NODE && !strcmp (Name, "compatible")) {
    *Length = sizeof ("mediatek,mt6358-regulator");
    return "mediatek,mt6358-regulator";
  }
  if (Node == IO_PMIC_NODE && !strcmp (Name, "compatible")) {
    *Length = sizeof ("mediatek,mt6366");
    return "mediatek,mt6366";
  }
  if (Node >= IO_FIRST_RAIL_NODE && Node < IO_FIRST_RAIL_NODE + 3) {
    unsigned Id = (unsigned)(Node - IO_FIRST_RAIL_NODE);
    UINT32 Bit = 1U << Id;
    if (!strcmp (Name, "status") && (IoDisabledMask & Bit)) {
      *Length = sizeof ("disabled");
      return "disabled";
    }
    if (!strcmp (Name, "compatible")) {
      *Length = sizeof ("regulator-fixed");
      return "regulator-fixed";
    }
    if (!strcmp (Name, "regulator-always-on") && (IoPolicyMask & Bit)) {
      *Length = 0;
      return "";
    }
    if (!strcmp (Name, "regulator-min-microvolt")) { *Length = 4; return IoMin[Id]; }
    if (!strcmp (Name, "regulator-max-microvolt")) { *Length = 4; return IoMax[Id]; }
    if (!strcmp (Name, "regulator-enable-ramp-delay")) { *Length = 4; return IoRamp[Id]; }
  }
  if (Node == 100 && !strcmp (Name, "reg")) { *Length = 16; return RegProp; }
  if (Node == 200 && !strcmp (Name, "scp-mem-key")) {
    *Length = BadKey ? (INT32)sizeof (Wrong) : (INT32)sizeof (Key);
    return BadKey ? Wrong : Key;
  }
  if (Node == 200 && !strcmp (Name, "secure-dump")) { *Length = 7; return "enable"; }
  if (Node == 200 && !strcmp (Name, "secure-dump-size")) { *Length = 4; return DumpSize; }
  if (Node == 200 && !strcmp (Name, "memorydump") && !NoLegacyDump) {
    *Length = sizeof (LegacyDump); return LegacyDump;
  }
  if (Node == 200 && UseNamedDump) {
    static CONST CHAR8 *CONST Names[] = {
      "scp-sram-size", "scp-cache-dump-buf-size", "scp-reg-dump-buf-size",
      "scp-tbuf-dump-buf-size", "scp-dram-size"
    };
    for (UINTN I = 0; I < ARRAY_SIZE (Names); ++I) {
      if (!strcmp (Name, Names[I]) && !(IncompleteNamedDump && I == 4)) {
        *Length = BadNamedDump && I == 2 ? 3 : 4;
        return NamedDump + I * 4;
      }
    }
  }
  if (Node == 200 && !strcmp (Name, "scp-mem-tbl")) { *Length = sizeof (TblProp); return TblProp; }
  *Length = -1;
  return NULL;
}

static EFI_STATUS EFIAPI FakeDescriptor (EFI_PHYSICAL_ADDRESS B, EFI_GCD_MEMORY_SPACE_DESCRIPTOR *D) {
  memset (D, 0, sizeof (*D)); D->BaseAddress = B; D->Length = SIZE_4KB;
  D->GcdMemoryType = B == SCP_CFG ? EfiGcdMemoryTypeNonExistent : EfiGcdMemoryTypeMemoryMappedIo;
  if ((B == SCP_OPT_GPIO && FailOptGpio) || (B == SCP_LOG_TCM && FailOptLog)) return EFI_NOT_FOUND;
  if (B == TEST_LOG_PAGE) {
    if (EnableBootLogger) {
      D->GcdMemoryType = EfiGcdMemoryTypeSystemMemory;
      D->Length = SCP_LOG_MEM_BYTES;
      D->Capabilities = EFI_MEMORY_UC;
    }
    return EFI_SUCCESS;
  }
  if (B == SCP_OPT_GPIO || B == SCP_LOG_TCM || B == SCP_OPT_STATE) return EFI_SUCCESS;
  return MapFail && ++MapCalls >= MapFail ? EFI_NOT_FOUND : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeAdd (EFI_GCD_MEMORY_TYPE T, EFI_PHYSICAL_ADDRESS B, UINT64 L, UINT64 C) {
  MUST (T == EfiGcdMemoryTypeMemoryMappedIo && B == SCP_CFG && L == SIZE_4KB && C == EFI_MEMORY_UC); return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI FakeAttr (EFI_PHYSICAL_ADDRESS B, UINT64 L, UINT64 A) {
  if (B == TEST_LOG_PAGE) {
    MUST (EnableBootLogger && A == EFI_MEMORY_UC &&
          L == ALIGN_VALUE (TEST_LOG_DRAM - TEST_LOG_PAGE + 32U + 0x100000U, SIZE_4KB));
    MappedBootLogger = TRUE;
    return EFI_SUCCESS;
  }
  MUST (L == SIZE_4KB && A == EFI_MEMORY_UC);
  if (B == STOCK_READY_BOX) Mapped3 = TRUE;
  if (B == SENSOR_BOX) Mapped2 = TRUE;
  if (B == SCP_OPT_GPIO) MappedOptGpio = TRUE;
  if (B == SCP_LOG_TCM) MappedOptLog = TRUE;
  if (B == SCP_OPT_STATE) MappedOptState = TRUE;
  return EFI_SUCCESS;
}

static void Reset (void) {
  static const UINT32 StockLogger[] = { 0x4C4F4701U, 0xBEC08U, 0xBE008U, 0xBE004U, 0xBE000U, 0xC00U };
  memset (&Diagnostic, 0, sizeof (Diagnostic));
  memset (&OpticalDiagnostic, 0, sizeof (OpticalDiagnostic));
  memset (LoggerRing, 0, sizeof (LoggerRing));
  memcpy (LoggerDescriptor, StockLogger, sizeof (StockLogger));
  LoggerStart = LoggerEnd = 0;
  LoggerReads = LoggerEndReads = 0;
  GpioModeWord = 0x11221111U;
  LoggerPosted = LoggerLate = LoggerRacing = FALSE;
  EnableBootLogger = MappedBootLogger = LoggerAcknowledged = FALSE;
  BootLoggerPointer = BootLoggerCommands = 0;
  memset (BootLoggerFrame, 0, sizeof (BootLoggerFrame));
  memset (BootLoggerData, 0, sizeof (BootLoggerData));
  MappedOptGpio = MappedOptLog = MappedOptState = FailOptGpio = FailOptLog = FALSE;
  memset (OpticalStatePage, 0, sizeof (OpticalStatePage));
  EnableLateOptical = OpticalEventClosed = FALSE;
  OpticalNotify = NULL;
  CoreEnabled = SramEnabled = NoPmic = NoAcpi = AcpiFault = FALSE;
  IoPolicyMask = IoDisabledMask = IoWrongVoltage = IoActive = IoFailMask = 0;
  IoSetCount = 0;
  memset (IoSetOrder, 0, sizeof (IoSetOrder));
  CoreUv = SramUv = 500000; Tune = TuneError = RailOps = FailOp = 0;
  memset (Record, 0xA5, sizeof (Record));
  memset (Order, 0, sizeof (Order)); OrderCount = 0;
  BootSig = BOOT_SIGNATURE; DtbAddr = FDT_ADDR; DtbBytes = 0x40000;
  TimeUs = 0; ClkCfg0 = (2U << 16) | SCP_SEL_PDN; ClkUpdates = 0; Cali0 = 0x8000; Metering = MeterStuck = Ulposc = FALSE;
  memset (Con, 0, sizeof (Con));
  Released = ReadyCleared = Locked = Requested = AwakeStuck = SpmClear = FALSE; ReadyDelayUs = 80000;
  ReadyBox = STOCK_READY_BOX; ReadBox = 0; ReadyWord = READY_WORD; OtherPending = 0; Mapped3 = FALSE;
  memset (Mbox1, 0, sizeof (Mbox1)); Mbox1Pending = 0; AwakeReq = 0; SpmCount = 0;
  memset (Mbox2, 0, sizeof (Mbox2)); Mbox2Pending = Mbox2OutPending = 0;
  SensorReplyMode = SENSOR_REPLY_VALID; SensorSends = SensorReplyAcks = 0;
  SensorConsumed = SensorReplyScheduled = Mapped2 = SensorStuckBusy = FALSE;
  SleepSends = SyncSends = AckDrop = LockWrites = NoReadyAck = DropSleepAck = 0;
  FailRelease = FailReq = FailOp12 = 0; Done5 = 0;
  memset (SyncDelayMs, 0, sizeof (SyncDelayMs)); AckDueUs = BlockRequest = 0;
  memset (RegionInfo, 0, sizeof (RegionInfo)); RegionInfo[1] = 0x2000; RegionInfo[3] = 0xB0000;
  TableData2 = 0x100000; TableAlign9 = 0; ShareOffset = 0; NoShareNode = BadKey = 0;
  ShareLength = SHARE_BYTES; DramDumpSize = 0x100000;
  UseNamedDump = IncompleteNamedDump = BadNamedDump = NoLegacyDump = FALSE;
  MapCalls = MapFail = 0;
  mFlags = 0; memset (mCodes, 0, sizeof (mCodes));
  BuildTree ();
}

// Whatever happened, no awake request may stay up (stock clears its status).
static void Run (void) {
  CHECK (ScpBootDxeEntryPoint (NULL, NULL) == EFI_SUCCESS && AwakeReq == 0);
  if (!NoAcpi) {
    CHECK (Diagnostic.Step == Record[3] && Diagnostic.Status == (INT32)Record[4]);
    CHECK (Diagnostic.Flags == Record[2] && Diagnostic.ReadyMs == Record[12] && Diagnostic.SmcResult == Record[14]);
  }
}

static UINT32 R (unsigned Offset) { return Record[Offset / 4]; }
// Nothing of the start is left held on the AP side: scp_sel gated, no
// SCP_REQ_26M request.
static BOOLEAN Dropped (void) { return (ClkCfg0 & SCP_SEL_PDN) && !Requested; }

static UINT32 BestCode (UINT32 Mhz, UINT32 Con0) {
  UINT32 Best = 0, BestDiff = ~0U, Want = (Mhz << 9) / 26U;
  for (UINT32 Code = 0; Code < 128; ++Code) {
    Con[0] = Con0 | Code; Con[1] = 0x2900; Con[2] = 0x41; Ulposc = TRUE;
    UINT32 Khz = 4U * (UINT32)(((UINT64)((UINT64)UlposcKhz () / 4U * 1024U / 26000U) * 26000U) >> 10);
    UINT32 Count = (UINT32)(((UINT64)Khz << 9) / 26000U);
    UINT32 Diff = Count > Want ? Count - Want : Want - Count;
    if (Diff < BestDiff) { BestDiff = Diff; Best = Code; }
  }
  return Best;
}

static void Success (void) {
  Reset ();
  Run ();
  if (Diagnostic.Step != MTK_SCP_STEP_DONE)
    fprintf (stderr, "IPI 22: stage=%u status=%d flags=0x%02x, waited %llu us\n",
             Diagnostic.Step, Diagnostic.Status, Diagnostic.Flags, (unsigned long long)(TimeUs - ReleaseUs));
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (4) == (MTK_SCP_HANDOFF_VERSION | (0x40U << 16)));
  CHECK (R (8) == (MTK_SCP_HANDOFF_REQUIRED | MTK_SCP_FLAG_SENSOR_READY_SENT |
                   MTK_SCP_FLAG_SENSOR_READY) && R (0x0C) == MTK_SCP_STEP_DONE && R (0x10) == 0);
  CHECK (R (0x14) == SHARE_BASE && R (0x18) == SHARE_BYTES);
  CHECK (R (0x1C) == SHARE_BASE + 0x2CA700U && R (0x20) == MTK_SCP_DATA_BYTES);
  CHECK (R (0x24) == SHARE_BASE + 0x76D800U && R (0x28) == MTK_SCP_AUX_BYTES);
  CHECK (R (0x30) >= 80 && R (0x30) <= 82 && R (0x34) == READY_WORD && R (0x38) == 0);
  // The binary search finds the nearest code for every target.
  UINT32 Codes = R (0x2C);
  UINT32 Saved[3] = { Con[0], Con[1], Con[2] };
  BOOLEAN SavedOn = Ulposc;
  CHECK ((Codes & 0x7F) == BestCode (250, 0x0038A940U & ~0x7FU));
  CHECK (((Codes >> 8) & 0x7F) == BestCode (330, 0x0052A940U & ~0x7FU));
  CHECK (((Codes >> 16) & 0x7F) == BestCode (400, 0x005EA940U & ~0x7FU));
  Con[0] = Saved[0]; Con[1] = Saved[1]; Con[2] = Saved[2]; Ulposc = SavedOn;
  CHECK (!Ulposc && Done5 == 1 && Cali0 == 0x8000 && Dbg == 0x12345 && Misc == 0x00ABCDEF);
  // Stock order of the whole start-up.
  static CONST EVENT Expect[] = { EvCal, EvHold, EvReq1, EvRegion, EvHold, EvRelease, EvReady, EvSpmFF,
                                  EvSync, EvSync, EvSync, EvHoldOff, EvSensorReadySend, EvOp12,
                                  EvSensorReadyReply, EvReq0, EvSleep };
  CHECK (OrderCount == ARRAY_SIZE (Expect));
  for (unsigned I = 0; I < ARRAY_SIZE (Expect) && I < OrderCount; ++I) CHECK (Order[I] == Expect[I]);
  // Sync payloads: MHz | code << 16.
  CHECK (SyncWords[0] == (250U | ((Codes & 0x7F) << 16)) && SyncWords[1] == (330U | (((Codes >> 8) & 0x7F) << 16)) &&
         SyncWords[2] == (400U | (((Codes >> 16) & 0x7F) << 16)));
  CHECK (SleepSends == 1 && !Locked && LockWrites == 10);
  CHECK (SensorSends == 1 && SensorReplyAcks == 1 && SensorConsumed && Mapped2 &&
         !Mbox2OutPending && Mbox2Pending == 0);
  // SPM clear after READY, the 0xFF startup clear, each sync ack, sensor READY,
  // and sleep-off ack. Every mailbox clear writes only its consumed pin.
  CHECK (SpmCount == 7 && SpmClearWrites[0] == 1 && SpmClearWrites[1] == 0xFF && SpmClearWrites[6] == 1);
  // scp_sel left on 26 MHz and gated, as stock.
  CHECK ((ClkCfg0 & SCP_SEL_MASK) == 0 && (ClkCfg0 & SCP_SEL_PDN) && ClkUpdates == 2);
  CHECK (Mbox1Pending == 0 && ReadyCleared && ReadBox == STOCK_READY_BOX && Dropped ());
}

static void SensorReadyCases (void) {
  static CONST UINT8 DallasVector[] = "123456789";
  static CONST UINT8 ReadyHeader[] = { 0, 0, 4, 0 };
  CHECK (SensorReadyCrc8 (DallasVector, sizeof (DallasVector) - 1) == 0xA1U);
  CHECK (SensorReadyCrc8 (ReadyHeader, sizeof (ReadyHeader)) == 0x3BU);

  // The Android receiver accepts a CRC-valid READY command with a nonzero
  // sequence; it does not require the SCP to echo the AP's sequence zero.
  Reset (); SensorReplyMode = SENSOR_REPLY_SEQUENCE; Mbox2Pending = BIT13; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE &&
         (R (8) & (MTK_SCP_FLAG_SENSOR_READY_SENT | MTK_SCP_FLAG_SENSOR_READY)) ==
           (MTK_SCP_FLAG_SENSOR_READY_SENT | MTK_SCP_FLAG_SENSOR_READY));
  CHECK (SensorSends == 1 && SensorReplyAcks == 1 && Mbox2Pending == BIT13 && !Locked);
  CHECK (Order[OrderCount - 5] == EvSensorReadySend && Order[OrderCount - 4] == EvOp12 &&
         Order[OrderCount - 3] == EvSensorReadyReply && Order[OrderCount - 2] == EvReq0);

  // SCP consumes the outbound notify but sends no reply: startup completes,
  // the optional SENT bit remains diagnostic, and only pin 14 is considered.
  Reset (); SensorReplyMode = SENSOR_REPLY_NONE; Mbox2Pending = BIT13; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE &&
         (R (8) & (MTK_SCP_FLAG_SENSOR_READY_SENT | MTK_SCP_FLAG_SENSOR_READY)) ==
           MTK_SCP_FLAG_SENSOR_READY_SENT);
  CHECK (SensorConsumed && SensorSends == 1 && SensorReplyAcks == 0 &&
         Mbox2Pending == BIT13 && !Locked && TimeUs - ReleaseUs == 5080000U);

  // Never consume an inbound pin that pre-dates this post; skip the optional
  // vote and preserve both it and unrelated mailbox state for its owner.
  Reset (); Mbox2Pending = BIT13 | SENSOR_IN_BIT; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (8) == MTK_SCP_HANDOFF_REQUIRED &&
         !SensorSends && SensorReplyAcks == 0 && Mbox2Pending == (BIT13 | SENSOR_IN_BIT) && !Locked);

  // Reject bad Dallas CRC and a different command, while preserving the
  // unrelated mailbox-2 ACK pin and completing normal boot.
  for (UINT32 Mode = SENSOR_REPLY_CRC; Mode <= SENSOR_REPLY_CMD; ++Mode) {
    Reset (); SensorReplyMode = Mode; Mbox2Pending = BIT13; Run ();
    CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE &&
           (R (8) & (MTK_SCP_FLAG_SENSOR_READY_SENT | MTK_SCP_FLAG_SENSOR_READY)) ==
             MTK_SCP_FLAG_SENSOR_READY_SENT);
    CHECK (SensorSends == 1 && SensorReplyAcks == 1 && Mbox2Pending == BIT13 &&
           !Locked && TimeUs - ReleaseUs == 5080000U);
  }

  // An optional mailbox mapping or a busy notify pin cannot fail the base
  // handoff; the acquired awake vote is returned when transmit cannot start.
  Reset (); MapFail = 7; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (8) == MTK_SCP_HANDOFF_REQUIRED &&
         !SensorSends && !Mapped2 && !Locked);
  Reset (); SensorStuckBusy = TRUE; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (8) == MTK_SCP_HANDOFF_REQUIRED &&
         !SensorSends && !Locked && AwakeReq == 0);
}

static void ReadyRoutes (void) {
  Reset (); ReadyBox = OTHER_READY_BOX; ReadyDelayUs = 1000; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x30) == 1 && ReadBox == OTHER_READY_BOX);
  CHECK (SyncSends == 3 && SleepSends == 1 && Dropped ());

  // The logger (pin 12) and error channel (pin 10 on mailbox 1) are
  // independent. Neither may satisfy READY or be cleared as a side effect.
  Reset (); OtherPending = BIT12; Mbox1Pending = BIT10; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x30) == 80 && ReadyCleared);
  CHECK (OtherPending == BIT12 && Mbox1Pending == BIT10 && Dropped ());

  Reset (); ReadyDelayUs = 10000000; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x30) == 10000 && ReadBox == STOCK_READY_BOX);
}

static void ExpectFail (UINT32 Step, INT32 Reason, BOOLEAN Release) {
  CHECK (R (0) == 0 && R (0x0C) == Step && (INT32)R (0x10) == Reason);
  CHECK (Released == Release);
  CHECK ((R (8) & MTK_SCP_HANDOFF_REQUIRED) != MTK_SCP_HANDOFF_REQUIRED);
}

static void DelayedReplies (void) {
  // The observed T7SC had READY at 772 ms. These reply delays are
  // simulated: the original table did not distinguish the three sends.
  Reset (); ReadyDelayUs = 772000; SyncDelayMs[0] = 350; Run ();
  if (Diagnostic.Step != MTK_SCP_STEP_DONE)
    fprintf (stderr, "delayed IPI 5: stage=%u status=%d flags=0x%x ready=%ums\n",
             Diagnostic.Step, Diagnostic.Status, Diagnostic.Flags, Diagnostic.ReadyMs);
  CHECK (Diagnostic.Step == MTK_SCP_STEP_DONE && Diagnostic.ReadyMs == 772);
  CHECK (TimeUs - ReleaseUs == 1122000 && SyncSends == 3 && SleepSends == 1 && Dropped () && !Locked);

  // A completion exactly at each deadline is valid. Command timeouts
  // are independent, with no unbounded retry or duplicate command.
  Reset (); SyncDelayMs[0] = 5000; SyncDelayMs[1] = SyncDelayMs[2] = 500; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE &&
         R (8) == (MTK_SCP_HANDOFF_REQUIRED | MTK_SCP_FLAG_SENSOR_READY_SENT |
                  MTK_SCP_FLAG_SENSOR_READY));
  CHECK (TimeUs - ReleaseUs == 6080000 && SyncSends == 3 && SleepSends == 1 && Dropped ());
  for (UINT32 I = 0; I < 3; ++I) {
    Reset (); SyncDelayMs[I] = I ? 501 : 5001;
    Run (); ExpectFail (MTK_SCP_STEP_SYNC, E_TIMEOUT, TRUE);
    CHECK (Diagnostic.Flags == (0x1FU | ((I + 1U) << 8)) && Dropped () && !Locked);
    CHECK (SyncSends == I + 1 && !SleepSends && !Seen (EvOp12));
    CHECK (TimeUs - ReleaseUs == (I ? 580000U : 5080000U));

    Reset (); BlockRequest = I + 1;
    Run (); ExpectFail (MTK_SCP_STEP_SYNC, E_TIMEOUT, TRUE);
    CHECK (Diagnostic.Flags == (0x41FU | ((I + 1U) << 8)) && Dropped () && !Locked);
    CHECK (SyncSends == I + 1 && !SleepSends && !Seen (EvOp12));
  }
  // Stale ACK and an unrelated pin may be asserted together before the
  // first send. The stale bit must not turn a lost first reply into success.
  Reset (); Mbox1Pending = BIT21 | BIT10; AckDrop = 1;
  Run (); ExpectFail (MTK_SCP_STEP_SYNC, E_TIMEOUT, TRUE);
  CHECK (Mbox1Pending == BIT10 && SyncSends == 1 && !SleepSends && Dropped () && !Locked);
}

static void Failures (void) {
  // Table problems stop before any secure call.
  Reset (); BootSig = 0; Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_DTB, FALSE); CHECK (OrderCount == 0);
  Reset (); DtbAddr = 0x40000000; Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_DTB, FALSE);
  Reset (); NoShareNode = 1; Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE);
  Reset (); ShareOffset = 0x1000; BuildTree (); Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_ALIGN, FALSE);
  Reset (); TableData2 = 0x80000; BuildTree (); Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_TABLE, FALSE);
  Reset (); TableAlign9 = 0x1000; BuildTree (); Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_TABLE, FALSE);
  Reset (); BadKey = 1; Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_TABLE, FALSE);
  CHECK (R (8) == 0 && OrderCount == 0);
  // A reg whose 64-bit Base + Bytes wraps must not pass as below 4 GiB.
  Reset (); Put (RegProp, 0xFFFFFFFFU); Put (RegProp + 4, 0xFFFF0000U); Run ();
  ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE); CHECK (OrderCount == 0 && R (0x14) == 0);
  Reset (); Put (RegProp + 8, 0xFFFFFFFFU); Put (RegProp + 12, 0xFFFF0000U); Run ();
  ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE); CHECK (OrderCount == 0 && R (0x18) == 0);
  Reset (); ShareOffset = 0xFFF80000U - SHARE_BASE; BuildTree (); Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE);
  // scp_share over the boot handoff page, which holds this record: the
  // sensor data window would cover the record slot. Refused before any
  // secure call; regions just below and just above the page start.
  Reset (); ShareOffset = 0x43C70000U - SHARE_BASE; BuildTree (); Run ();
  ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE); CHECK (OrderCount == 0 && R (0x1C) == 0);
  Reset (); ShareOffset = 0x43F70000U - SHARE_BASE; BuildTree (); Run (); ExpectFail (MTK_SCP_STEP_TABLE, E_SHARE, FALSE);
  Reset (); ShareOffset = 0x43770000U - SHARE_BASE; BuildTree (); Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x14) == 0x43770000U && R (0x1C) == 0x43770000U + 0x2CA700U);
  Reset (); ShareOffset = 0x43F80000U - SHARE_BASE; BuildTree (); Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x14) == 0x43F80000U);
  Reset (); MapFail = 3; Run (); ExpectFail (MTK_SCP_STEP_MAP, E_MAP, FALSE);
  // LK registered no image: nothing is released and the hold is given back.
  Reset (); RegionInfo[3] = 0; Run (); ExpectFail (MTK_SCP_STEP_IMAGE, E_IMAGE, FALSE); CHECK (Dropped () && Seen (EvReq0) && !Seen (EvRelease));
  // A stuck fmeter fails within its poll budget and turns ULPOSC2 off.
  Reset (); MeterStuck = TRUE; Run (); ExpectFail (MTK_SCP_STEP_CALIBRATE, E_FMETER, FALSE);
  CHECK (!Ulposc && TimeUs < 20000 && Cali0 == 0x8000 && Dbg == 0x12345 && OrderCount == 0);
  // Stock only logs a refused SCP_REQ_26M; the record keeps the result.
  Reset (); FailReq = 3; Run (); CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x38) == 3 && Dropped ());
  // Every stop after the 26 MHz hold gives it and the request back.
  // A refused release is recorded; the missing READY then stops the start.
  Reset (); FailRelease = 1; Run (); ExpectFail (MTK_SCP_STEP_READY, E_TIMEOUT, FALSE); CHECK (R (0x38) == 1 && SyncSends == 0);
  CHECK (Dropped ());
  // READY never comes: bounded wait, nothing sent to the SCP.
  Reset (); NoReadyAck = 1; OtherPending = BIT12; Mbox1Pending = BIT10; Run ();
  ExpectFail (MTK_SCP_STEP_READY, E_TIMEOUT, TRUE);
  CHECK (!ReadBox && !SpmCount && TimeUs - ReleaseUs == 10000000U);
  CHECK (TimeUs - ReleaseUs <= 10001000U && SyncSends == 0 && SleepSends == 0);
  CHECK (Dropped () && Seen (EvHoldOff) && Seen (EvReq0) && !Seen (EvOp12));
  CHECK (Diagnostic.Step == 8 && Diagnostic.Status == -11 && Diagnostic.Flags == 0x0F);
  Reset (); MapFail = 6; Run (); ExpectFail (MTK_SCP_STEP_MAP, E_MAP, FALSE);
  CHECK (RailOps == 0 && !Released && !Mapped3);
  // A bit alone (including an all-ones read) cannot establish a running SCP.
  Reset (); ReadyWord = 0xFFFFFFFFU; Run (); ExpectFail (MTK_SCP_STEP_READY, E_IMAGE, TRUE);
  CHECK (!ReadyCleared && !SpmCount && SyncSends == 0 && Dropped ());
  Reset (); ReadyBox = OTHER_READY_BOX; ReadyWord = 0; Run ();
  ExpectFail (MTK_SCP_STEP_READY, E_IMAGE, TRUE);
  CHECK (ReadBox == OTHER_READY_BOX && !ReadyCleared && !SpmCount && Dropped ());
  // An inaccessible mailbox must never look like a completed request.
  Reset (); Mbox1Pending = MAX_UINT32; ReadyDelayUs = 0; Run ();
  ExpectFail (MTK_SCP_STEP_SYNC, E_MAP, TRUE);
  CHECK (SyncSends == 0 && SpmCount == 2 && !Locked && Dropped ());
  // A sync acknowledgement is missing.
  Reset (); AckDrop = 1; Run (); ExpectFail (MTK_SCP_STEP_SYNC, E_TIMEOUT, TRUE);
  CHECK (SyncSends == 1 && !Locked && (R (8) & MTK_SCP_FLAG_READY));
  CHECK (Dropped () && !Seen (EvOp12));
  // The SCP does not answer the awake request: bounded wait, nothing sent.
  Reset (); AwakeStuck = TRUE; Run (); ExpectFail (MTK_SCP_STEP_SYNC, E_AWAKE, TRUE);
  CHECK (SyncSends == 0 && LockWrites == 1 && Dropped () && TimeUs - ReleaseUs < 1100000U);
  // Results after READY are only recorded (stock logs them).
  Reset (); FailOp12 = 2; Run (); CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x38) == 2 && SleepSends == 1);
  // SLEEP_OFF not acknowledged: everything else done, record still rejected.
  Reset (); DropSleepAck = 1; Run (); ExpectFail (MTK_SCP_STEP_SLEEP, E_TIMEOUT, TRUE);
  CHECK (SleepSends == 1 && (R (8) & MTK_SCP_FLAG_RUNNING) && !(R (8) & MTK_SCP_FLAG_SLEEP_OFF) && !Locked);
  CHECK (Dropped ());
}

static void RealTable (void) {
  // LK's live T70 Pro tree has a smaller named DRAM dump size
  // than either of the two nominal device-tree descriptions.
  Reset ();
  ShareOffset = 0x8F000000U - SHARE_BASE;
  ShareLength = 0x6F0000;
  DramDumpSize = 0x50000;
  UseNamedDump = TRUE;
  BuildTree ();
  Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x0C) == MTK_SCP_STEP_DONE);
  CHECK (R (0x14) == 0x8F000000U && R (0x18) == 0x6F0000);
  CHECK (R (0x1C) == 0x8F21A700U && R (0x20) == MTK_SCP_DATA_BYTES);
  CHECK (R (0x24) == 0x8F6BD800U && R (0x28) == MTK_SCP_AUX_BYTES);

  // A partial named set must use every legacy size.
  Reset ();
  UseNamedDump = IncompleteNamedDump = TRUE;
  Put (NamedDump, 0x700000);
  Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && R (0x1C) == SHARE_BASE + 0x2CA700U);

  Reset ();
  UseNamedDump = IncompleteNamedDump = NoLegacyDump = TRUE;
  Run ();
  ExpectFail (MTK_SCP_STEP_TABLE, E_TABLE, FALSE);
  CHECK (OrderCount == 0);

  Reset ();
  UseNamedDump = BadNamedDump = TRUE;
  Run ();
  ExpectFail (MTK_SCP_STEP_TABLE, E_TABLE, FALSE);
  CHECK (OrderCount == 0);
}


static void PowerTest (void) {
  Reset (); Run ();
  CHECK (CoreUv == 550000 && SramUv == 750000 && RailOps == 4);
  Reset (); Tune = 568750; Run ();
  CHECK (CoreUv == 568750 && R (0) == MTK_SCP_HANDOFF_SIGNATURE);
  Reset (); Tune = 558001; Run (); CHECK (CoreUv == 562500);
  Reset (); Tune = 700000; TuneError = 1; Run (); CHECK (CoreUv == 550000);
  Reset (); Tune = 1300000; Run (); ExpectFail (MTK_SCP_STEP_POWER, E_RANGE, FALSE);
  CHECK (RailOps == 0 && !Done5);
  Reset (); NoPmic = TRUE; Run (); ExpectFail (MTK_SCP_STEP_POWER, E_PMIC, FALSE);
  Reset (); NoShareNode = 1; Run (); CHECK (!RailOps && Diagnostic.Status == E_SHARE);
  for (unsigned Op = 1; Op <= 4; Op++) {
    Reset (); FailOp = Op; Run ();
    ExpectFail (MTK_SCP_STEP_POWER, E_PMIC, FALSE);
    CHECK (!CoreEnabled && !SramEnabled && CoreUv == 500000 && SramUv == 500000);
    CHECK (!Done5 && !Released && Diagnostic.Step == 13 && Diagnostic.Status == -5);
  }
  Reset (); CoreEnabled = TRUE; FailOp = 3; Run ();
  CHECK (CoreEnabled && !SramEnabled && CoreUv == 500000 && SramUv == 500000);
  Reset (); CoreEnabled = SramEnabled = TRUE; CoreUv = 550000; SramUv = 750000; Run ();
  CHECK (RailOps == 0 && R (0) == MTK_SCP_HANDOFF_SIGNATURE);
  Reset (); AcpiFault = TRUE; Run (); CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE);
  Reset (); NoAcpi = TRUE; Run (); CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE);
}

static void AppendLoggerText (const char *Text) {
  while (*Text) {
    LoggerRing[LoggerEnd] = (UINT8)*Text++;
    LoggerEnd = (LoggerEnd + 1U) % SCP_LOG_BYTES;
  }
}

static void OpticalCapture (void) {
  Reset (); Run ();
  CHECK (OpticalDiagnostic.Data.Flags == OPT_PIN_MODE && OpticalDiagnostic.Data.PinModes == 0x22);
  CHECK (!MappedOptLog && LoggerReads == 0);

  Reset ();
  // One wrapped stock message and two errors in complete lines. Ignore a
  // similarly named non-optical log and an incomplete trailing record.
  LoggerPosted = TRUE; LoggerEnd = SCP_LOG_BYTES - 17U;
  AppendLoggerText ("I.[ALS/PS]  stk3x1x_detect 2051: deviceId: = 0x1a\n");
  AppendLoggerText ("E.i2c transfer error, ret = -2\n");
  AppendLoggerText ("E.[ALS/PS]  stk3x1x_detect 2052: i2c transfer error, ret = -121\n");
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2060: probe fail -19\n");
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2070: device register fail -5\n");
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2071: probe fail -1");
  Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR |
         OPT_LOG_SNAPSHOT | OPT_DEVICE_ID | OPT_PROBE_STATUS | OPT_I2C_STATUS | OPT_REGISTER_STATUS));
  CHECK (OpticalDiagnostic.Data.DeviceId == 0x1a && OpticalDiagnostic.Data.ProbeStatus == -19);
  CHECK (OpticalDiagnostic.Data.I2cStatus == -121 && OpticalDiagnostic.Data.RegisterStatus == -5);
  CHECK (LoggerReads != 0 && LoggerReads <= 2U * (SCP_LOG_BYTES / 4U + 1U));
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && SleepSends == 1 && LockWrites == 10);

  Reset (); LoggerPosted = LoggerLate = TRUE;
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2060: probe fail -110\n");
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2060: probe fail -2147483649\n");
  AppendLoggerText ("I.[ALS/PS]  stk3x1x_detect 2051: deviceId: = 0x100\n");
  Run ();
  CHECK ((OpticalDiagnostic.Data.Flags & (OPT_LOG_SNAPSHOT | OPT_PROBE_STATUS | OPT_DEVICE_ID)) ==
         (OPT_LOG_SNAPSHOT | OPT_PROBE_STATUS));
  CHECK (OpticalDiagnostic.Data.ProbeStatus == -110);

  Reset (); LoggerPosted = TRUE; LoggerDescriptor[2] += 4U; Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR));
  CHECK (!MappedOptLog && LoggerReads == 0);

  Reset (); LoggerPosted = TRUE; LoggerEnd = SCP_LOG_BYTES; Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR));
  CHECK (MappedOptLog && LoggerReads == 0 && Dropped ());

  Reset (); LoggerPosted = LoggerRacing = TRUE;
  AppendLoggerText ("E.[ALS/PS]  init_stk3x1x 2060: probe fail -5\n");
  Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR));
  CHECK (LoggerReads != 0 && R (0) == MTK_SCP_HANDOFF_SIGNATURE);

  Reset (); LoggerPosted = FailOptGpio = FailOptLog = TRUE; Run ();
  CHECK (OpticalDiagnostic.Data.Flags == OPT_LOG_DESCRIPTOR && LoggerReads == 0);
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && LockWrites == 10);
}

static void OpticalControllerErrors (void) {
  Reset ();
  LoggerPosted = TRUE;
  LoggerEnd = SCP_LOG_BYTES - 23U;
  AppendLoggerText ("[I2C-SCP] 770: i2c2: addr=0x48,ACK error=0x80000002\n");
  AppendLoggerText ("[I2C-SCP] 788: i2c2: addr=0x48,BUS error=0x120\n");
  AppendLoggerText ("[I2C-SCP] 770: i2c2: addr=0x2c,ACK error=0x2\n");
  AppendLoggerText ("[I2C-SCP] 788: i2c1: addr=0x48,BUS error=0x20\n");
  AppendLoggerText ("[I2C-SCP] 788: i2c2: addr=0x48,BUS error=0x100000020\n");
  AppendLoggerText ("[I2C-SCP] 770: i2c2: addr=0x48,ACK error=0x0\n");
  AppendLoggerText ("[I2C-SCP] 770: i2c2: addr=0x48,ACK error=0x4");
  Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR |
          OPT_LOG_SNAPSHOT | OPT_CONTROLLER_ACK | OPT_CONTROLLER_BUS));
  CHECK (OpticalDiagnostic.Data.ControllerAck == 0x80000002U &&
         OpticalDiagnostic.Data.ControllerBus == 0x120U);
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && SleepSends == 1 && LockWrites == 10);

  Reset ();
  LoggerPosted = TRUE;
  AppendLoggerText ("[I2C-SCP] 770: i2c2: addr=0x2c,ACK error=0x2\n");
  AppendLoggerText ("[I2C-SCP] 788: i2c12: addr=0x48,BUS error=0x120\n");
  AppendLoggerText ("[I2C-SCP] 761: i2c2: poll wait fail transfer_time:100000\n");
  AppendLoggerText ("other i2c2: addr=0x48,ACK error=0x2\n");
  Run ();
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR | OPT_LOG_SNAPSHOT));
}

static void OpticalAtReadyToBoot (void) {
  Reset (); EnableLateOptical = TRUE; Run ();
  CHECK (OpticalNotify != NULL && OpticalDiagnostic.Data.Flags == 0 &&
         R (0) == MTK_SCP_HANDOFF_SIGNATURE);
  LoggerPosted = TRUE;
  AppendLoggerText ("I.module init stk3x1x fail on task 1\n");
  AppendLoggerText ("I.dts name stk3x1x key slave_addr can't find\n");
  OpticalStatePage[0xCE4 / 4U] = 0x4D7B3U;
  OpticalStatePage[0xCE8 / 4U] = 1U;
  OpticalStatePage[0xCEC / 4U] = 0x2019ACU;
  OpticalStatePage[0x4C8 / 4U] = 0x47DBCU;
  OpticalStatePage[0x4CC / 4U] = 0x47DF6U;
  OpticalStatePage[0x4D4 / 4U] = 0x47E30U;
  OpticalNotify (&OpticalEventToken, NULL);
  CHECK (OpticalEventClosed && !Locked && LockWrites == 12);
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LOG_DESCRIPTOR | OPT_LOG_SNAPSHOT |
         OPT_STATE_LAYOUT | OPT_INIT_ENTERED | OPT_MODULE_FAILED | OPT_LOOKUP_FAILED | OPT_LATE_SAMPLE));

  Reset (); EnableLateOptical = TRUE; Run ();
  OpticalStatePage[0xCE4 / 4U] = 0x4D7B3U;
  OpticalStatePage[0xCE8 / 4U] = 1U;
  OpticalStatePage[0xCEC / 4U] = 0x2019ACU;
  OpticalStatePage[0x4C8 / 4U] = 0x47DBCU;
  OpticalStatePage[0x4CC / 4U] = 0x47DF6U;
  OpticalStatePage[0x4D4 / 4U] = 0x47E30U;
  OpticalStatePage[0x570 / 4U] = 0x4802U;
  OpticalStatePage[0x580 / 4U] = 400000U;
  OpticalStatePage[0x584 / 4U] = 11U << 16;
  OpticalStatePage[0x4E8 / 4U] = 0x13U;
  OpticalStatePage[0x504 / 4U] = 1U;
  OpticalNotify (&OpticalEventToken, NULL);
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_STATE_LAYOUT | OPT_INIT_ENTERED |
          OPT_BUS_READY | OPT_ACCEPTED_ID | OPT_SENSOR_INIT | OPT_BOARD_ROUTE | OPT_LATE_SAMPLE));
  CHECK (OpticalDiagnostic.Data.DeviceId == 0x13 && !Locked && LoggerReads == 0);

  Reset (); EnableLateOptical = TRUE; Run ();
  OpticalStatePage[0x4E8 / 4U] = 0x13U;
  OpticalNotify (&OpticalEventToken, NULL);
  CHECK (OpticalDiagnostic.Data.Flags == (OPT_PIN_MODE | OPT_LATE_SAMPLE));
  CHECK (OpticalDiagnostic.Data.DeviceId == 0);

  Reset (); EnableLateOptical = TRUE; Run ();
  UINT64 Before = TimeUs;
  AwakeStuck = TRUE;
  OpticalNotify (&OpticalEventToken, NULL);
  CHECK (OpticalDiagnostic.Data.Flags == OPT_PIN_MODE && !MappedOptState && !MappedOptLog);
  CHECK (TimeUs - Before < 5000U && !Locked && AwakeReq == 0);
}

static void StockBootLogger (void) {
  STATIC CONST CHAR8 Log[] = "[I2C-SCP] 770: i2c2: addr=0x48,ACK error=0x2\n"
                             "[I2C-SCP] 770: i2c2: addr=0x2c,ACK error=0x6\n";
  Reset (); EnableLateOptical = EnableBootLogger = LoggerPosted = TRUE;
  Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && BootLoggerCommands == 1 &&
         LoggerAcknowledged && BootLoggerData[2] == 1 && !Locked);
  memcpy ((UINT8 *)BootLoggerData + 32U, Log, sizeof (Log) - 1U);
  BootLoggerData[7] = sizeof (Log) - 1U;
  OpticalNotify (&OpticalEventToken, NULL);
  CHECK (OpticalEventClosed && BootLoggerCommands == 2 && BootLoggerData[2] == 0 && !Locked);
  CHECK ((OpticalDiagnostic.Data.Flags & (OPT_BOOT_LOGGER | OPT_DRAM_SNAPSHOT |
          OPT_CONTROLLER_ACK | OPT_CONTROLLER_BUS)) ==
         (OPT_BOOT_LOGGER | OPT_DRAM_SNAPSHOT | OPT_CONTROLLER_ACK));
  CHECK (OpticalDiagnostic.Data.ControllerAck == 2U);

  Reset (); EnableBootLogger = LoggerPosted = TRUE; LoggerDescriptor[1] += 4U; Run ();
  CHECK (!MappedBootLogger && !LoggerAcknowledged && BootLoggerCommands == 0);
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE);

  Reset (); EnableBootLogger = LoggerPosted = TRUE; AckDrop = 1U; Run ();
  CHECK (BootLoggerCommands == 1 && BootLoggerData[2] == 0 && Dropped () && !Locked);
  CHECK (R (0) == 0 && R (0x0C) == MTK_SCP_STEP_SYNC);
}

static void OpticalStockIoPolicy (void) {
  Reset (); IoPolicyMask = IoActive = 7U; Run ();
  UINT64 BaselineTime = TimeUs;
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && IoSetCount == 0);
  CHECK (OpticalDiagnostic.Data.IoPolicy == 7U && OpticalDiagnostic.Data.IoPowered == 7U &&
         OpticalDiagnostic.Data.IoStarted == 0);

  Reset (); IoPolicyMask = 7U; IoActive = 2U; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && TimeUs == BaselineTime + 2700U + 270U);
  CHECK (IoActive == 7U && IoSetCount == 2 && IoSetOrder[0] == 0 && IoSetOrder[1] == 2);
  CHECK (OpticalDiagnostic.Data.IoPolicy == 7U && OpticalDiagnostic.Data.IoPowered == 7U &&
         OpticalDiagnostic.Data.IoStarted == 5U);

  Reset (); IoPolicyMask = 7U; IoFailMask = 1U; Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && IoSetCount == 3);
  CHECK (OpticalDiagnostic.Data.IoPolicy == 7U && OpticalDiagnostic.Data.IoPowered == 6U &&
         OpticalDiagnostic.Data.IoStarted == 6U);

  Reset (); IoPolicyMask = 7U; IoDisabledMask = 1U; IoWrongVoltage = 2U; BuildTree (); Run ();
  CHECK (R (0) == MTK_SCP_HANDOFF_SIGNATURE && IoSetCount == 1 && IoSetOrder[0] == 2);
  CHECK (OpticalDiagnostic.Data.IoPolicy == 4U && OpticalDiagnostic.Data.IoPowered == 4U &&
         OpticalDiagnostic.Data.IoStarted == 4U);
}

int main (void) {
  Boot.LocateProtocol = Locate;
  Boot.CreateEventEx = CreateOpticalEvent;
  Boot.CloseEvent = CloseOpticalEvent;
  Dxe.GetMemorySpaceDescriptor = FakeDescriptor;
  Dxe.AddMemorySpace = FakeAdd;
  Dxe.SetMemorySpaceAttributes = FakeAttr;
  Success ();
  SensorReadyCases ();
  ReadyRoutes ();
  DelayedReplies ();
  PowerTest ();
  Failures ();
  RealTable ();
  OpticalCapture ();
  OpticalControllerErrors ();
  OpticalAtReadyToBoot ();
  StockBootLogger ();
  OpticalStockIoPolicy ();
  printf ("ScpBootDxeTest: %u checks passed\n", Checks);
  return 0;
}
