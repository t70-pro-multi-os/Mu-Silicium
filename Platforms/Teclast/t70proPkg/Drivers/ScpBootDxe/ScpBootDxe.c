// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// SCP (sensor hub) start-up for the Teclast T70 Pro (MT6789).
//
// Stock LK only loads the SCP image; the stock kernel modules finish the
// job. This driver replays their AP-side sequence so that a Windows driver
// can talk to the running sensor hub over mailbox 2:
//
//   stock scp-dvfs probe, module init and SCP probe
//     ULPOSC2 calibration for 250/330/400 MHz (algorithm v0, fmeter ABIST 36,
//     ULPOSC2 on/off through the secure monitor), scp_sel on 26 MHz,
//     SCP_REQ_26M, region query, then the reset release;
//   stock scp_A_notify_ws, as soon as the SCP reports READY (IPI 22 or 9)
//     SPM clear 0xFF, ULPOSC code sync (IPI 5) under the awake lock,
//     scp_sel gated, sensor READY notify (mailbox 2) under the awake lock,
//     secure op 12, optional reply collection, then SCP_REQ_26M dropped.
//
// Stock set_scp_mpu has no counterpart here: LK's scp_sharedram_alloc reserves
// scp_share and opens EMI MPU region 7 over it for domains 0 and 3. The kernel
// asks for the same words again, the stock ATF answers -2 because only LK may
// set regions, and the kernel logs that and goes on.
//
// It then disables SCP sleep (C_SLEEP SCP_SLEEP_OFF, IPI 5). Stock keeps the
// SCP asleep when idle and wraps every mailbox access in the infracfg_ao
// awake lock; Windows has no owner for that page in the sensor device, so the
// SCP stays awake instead. No DVFS vote is made: the SCP keeps its default
// operating point.
//
// Stock mt_pmic_sshub_init runs before calibration. Only the two
// dedicated regulator votes apply on this board (no-pmic-rg-access).
//
// Every step is recorded in the MtkScpHandoff record; SNS0 reports present
// only when all steps completed. A missing table, image or acknowledgement
// stops the sequence before anything further is changed; a stop after the
// 26 MHz hold was taken gives the hold and the SCP_REQ_26M request back.
//
#include <PiDxe.h>
#include <IndustryStandard/Acpi10.h>
#include <Guid/EventGroup.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/MtkPmic.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/MtkScpHandoff.h>

#define REC                 ((UINTN)MTK_SCP_HANDOFF_ADDRESS)

// LK DTB published by the boot shim (MemoryMapLib reads the same words).
#define BOOT_SIGNATURE_ADDR 0x43F7F000UL
#define BOOT_SIGNATURE      0x0000000148303754ULL
#define BOOT_DTB_ADDR       0x43F7F008UL
#define BOOT_DTB_BYTES      0x43F7F010UL
#define DTB_LOW             0x47C80000ULL
#define DTB_END             0x48080000ULL
// The page holding those words and this driver's record (MtkScpHandoff.h).
#define HANDOFF_PAGE        BOOT_SIGNATURE_ADDR

// Stock /soc/scp@10500000 reg entries.
#define SCP_CFG             0x10724000UL
#define SCP_CFG_SPM_CLEAR   (SCP_CFG + 0x94)
#define MBOX1               0x107FC000UL
#define MBOX1_SET           (MBOX1 + 0x100)
#define MBOX2               0x107FD000UL
#define MBOX2_SET           (MBOX2 + 0x100)
#define MBOX3               0x107FE000UL
#define MBOX3_SET           (MBOX3 + 0x100)
#define MBOX_CLR(Base)      ((Base) + 0x10C)
// Stock send/recv tables allocate 8-byte slots. Both READY routes
// land at slot 15. C_SLEEP stays on mailbox 1 regardless of READY.
#define SLOT_C_SLEEP        2U    // mailbox 1, IPI 5 out, 2 words
#define SLOT_READY          15U   // mailbox 3, IPI 22 or mailbox 1, IPI 9
#define SLOT_C_SLEEP_ACK    21U   // mailbox 1, IPI 5 ack in, 1 word
#define SLOT_SENSOR_READY_OUT 8U  // mailbox 2, IPI 31 out, 7 words
#define SLOT_SENSOR_READY_IN  14U // mailbox 2, IPI 32 in, 7 words
#define SCP_TCM_BYTES       0xC0000U

// Optical boot diagnosis, G3D1 V1.08. BL2 gpio_init_default leaves these
// two four-bit mux fields in the stock GPIO register at SCP reset release.
// The RV55_A logger advertises its local ring in mailbox 3 (IPI 21, slot 12).
#define SCP_OPT_GPIO        0x10005000UL
#define SCP_OPT_GPIO_MODE   (SCP_OPT_GPIO + 0x420U)
#define SCP_LOG_TCM         0x105BE000UL
#define SCP_LOG_SLOT        12U
#define SCP_LOG_INIT        0x4C4F4701U
#define SCP_LOG_BYTES       0xC00U
#define SCP_LOG_END         (SCP_LOG_TCM + 0U)
#define SCP_LOG_START       (SCP_LOG_TCM + 4U)
#define SCP_LOG_BUFFER      (SCP_LOG_TCM + 8U)
#define SCP_LOG_DRAM_PTR    (SCP_LOG_TCM + 0xC08U)
#define SCP_LOG_CMD_SLOT    3U
#define SCP_LOG_ENABLE_CMD  0x4C4F4702U
#define SCP_LOG_DRAM_OFF    2U
#define SCP_LOG_MEM_ID      3U
#define SCP_LOG_MEM_BYTES   0x180000U
#define SCP_LOG_CTL_MAGIC   0x504C5402U
#define SCP_LOG_CTL_BYTES   24U
#define SCP_LOG_DATA_OFFSET 32U
#define SCP_LOG_DATA_BYTES  0x100000U
#define SCP_LOG_SCAN_BYTES  0x10000U
#define SCP_OPT_STATE       0x1057B000UL
#define SCP_OPT_AWAKE_TRIES 500U

// Clocks (clk-mt6789 scp_sel, clk-fmeter-mt6789).
#define TOPCKGEN            0x10000000UL
#define CLK_CFG_UPDATE      (TOPCKGEN + 0x004)
#define CLK_CFG_0           (TOPCKGEN + 0x010)
#define CLK_CFG_0_SET       (TOPCKGEN + 0x014)
#define CLK_CFG_0_CLR       (TOPCKGEN + 0x018)
#define SCP_SEL_MASK        (0x7U << 16)
#define SCP_SEL_PDN         BIT23
#define SCP_SEL_UPDATE      BIT2
#define CLK_MISC_CFG_0      (TOPCKGEN + 0x140)
#define CLK_DBG_CFG         (TOPCKGEN + 0x17C)
#define CLK26CALI_0         (TOPCKGEN + 0x220)
#define CLK26CALI_1         (TOPCKGEN + 0x224)
#define FM_ULPOSC2          0x24U
#define APMIXED             0x1000C000UL
#define ULPOSC2_CON0        (APMIXED + 0x2C0)
#define ULPOSC2_CON1        (APMIXED + 0x2C4)
#define ULPOSC2_CON2        (APMIXED + 0x2C8)
#define ULPOSC_CODE_MASK    0x7FU

// Awake lock in infracfg_ao (stock scp_awake_lock, direct MMIO path).
#define INFRACFG_AO         0x10001000UL
#define AWAKE_REQ           (INFRACFG_AO + 0xB14)
#define AWAKE_CLEAR         (INFRACFG_AO + 0xB18)
#define AWAKE_LOCK          0xA1U
#define AWAKE_UNLOCK        0xA2U
#define AWAKE_TRIES         100000U

// Secure monitor calls (SMC64 fast calls).
#define SIP_SCP_DVFS        0xC2000232UL
#define DVFS_VCORE_ACQUIRE  0U
#define DVFS_RESOURCE_REQ   1U
#define DVFS_ULPOSC2_ON     2U
#define DVFS_ULPOSC2_OFF    3U
#define DVFS_ULPOSC2_DONE   5U
#define SIP_TINYSYS_SCP     0xC2000528UL
#define SCP_RESET_RELEASE   3U
#define SCP_REGION_INFO     10U
#define SCP_FIRMWARE_SIZE   3U    // word index in struct scp_region_info_st
#define SCP_START_DONE      12U

// IPI 5 C_SLEEP commands.
#define SCP_SLEEP_OFF       0U
#define SCP_SYNC_ULPOSC     7U

#define READY_MS            10000U   // stock SCP_READY_TIMEOUT (10 * HZ), scp_helper.c:74
// RV55_A sends READY before starting its scheduler. IPI 5 is handled
// by an ISR, but its answer is sent by the slp_ipi_debug task. Allow
// startup time for the first answer and use the reference scp_dvfs.c
// 500 ms budget once that task is running. Return on the first reply.
#define FIRST_SYNC_ACK_MS   5000U
#define SYNC_ACK_MS         500U
#define SLEEP_ACK_MS        500U
#define SENSOR_READY_ACK_MS 5000U
#define MBOX_BUSY_US        10000U

// Failure reasons recorded in Status.
#define E_MAP               (-1)
#define E_DTB               (-2)
#define E_SHARE             (-3)
#define E_TABLE             (-4)
#define E_PMIC              (-5)
#define E_IMAGE             (-6)
#define E_FMETER            (-7)
#define E_RANGE             (-8)
#define E_ALIGN             (-10)
#define E_TIMEOUT           (-11)
#define E_AWAKE             (-12)
#define E_BUSY              (-13)

typedef struct {
  UINT32 Id;
  UINT32 Bytes;
} SCP_MEM_ENTRY;

// Stock sizes for the payloads the sensor hub shares with the AP.
STATIC CONST SCP_MEM_ENTRY mExpected[] = {
  { 2, MTK_SCP_DATA_BYTES }, { 8, 0x10000 }, { 9, 0x1000 }, { 10, 0x2000 }, { 11, 0x100 }, { 12, 0x100 }
};

// DT ulposc-cali-config, one row per target.
typedef struct {
  UINT32 Mhz;
  UINT32 Con0;
  UINT32 Con1;
  UINT32 Con2;
} ULPOSC_TARGET;

STATIC CONST ULPOSC_TARGET mTargets[3] = {
  { 250, 0x0038A940, 0x2900, 0x41 },
  { 330, 0x0052A940, 0x2900, 0x41 },
  { 400, 0x005EA940, 0x2900, 0x41 },
};

STATIC UINT32 mFlags;
STATIC UINT32 mCodes[3];

// T7SO optical probe fields. Keep only values attributable to this chip.
#define OPT_PIN_MODE        BIT0
#define OPT_LOG_DESCRIPTOR  BIT1
#define OPT_LOG_SNAPSHOT    BIT2
#define OPT_DEVICE_ID       BIT3
#define OPT_PROBE_STATUS    BIT4
#define OPT_I2C_STATUS      BIT5
#define OPT_REGISTER_STATUS BIT6
#define OPT_STATE_LAYOUT    BIT7
#define OPT_INIT_ENTERED    BIT8
#define OPT_BUS_READY       BIT9
#define OPT_ACCEPTED_ID     BIT10
#define OPT_MODULE_FAILED   BIT11
#define OPT_LOOKUP_FAILED   BIT12
#define OPT_LATE_SAMPLE     BIT13
#define OPT_SENSOR_INIT     BIT14
#define OPT_BOARD_ROUTE     BIT15
#define OPT_CONTROLLER_ACK  BIT16
#define OPT_CONTROLLER_BUS  BIT17
#define OPT_BOOT_LOGGER     BIT18
#define OPT_DRAM_SNAPSHOT   BIT19

typedef struct {
  UINT32 Flags;
  UINT32 PinModes;
  UINT32 DeviceId;
  INT32  ProbeStatus;
  INT32  I2cStatus;
  INT32  RegisterStatus;
  UINT32 ControllerAck;
  UINT32 ControllerBus;
  UINT32 IoPolicy;
  UINT32 IoPowered;
  UINT32 IoStarted;
} SCP_OPTICAL_STATUS;

STATIC SCP_OPTICAL_STATUS mOptical;
STATIC UINTN mBootLogBase;

STATIC VOID Rec (UINTN Offset, UINT32 Value) { MmioWrite32 (REC + Offset, Value); }

STATIC VOID
Publish (VOID)
{
  Rec (0x08, mFlags);
  WriteBackDataCacheRange ((VOID *)REC, MTK_SCP_HANDOFF_BYTES);
}

STATIC VOID
Step (UINT32 Number)
{
  Rec (0x0C, Number);
  Publish ();
}

STATIC VOID
Fail (UINT32 Number, INT32 Reason)
{
  Rec (0x0C, Number);
  Rec (0x10, (UINT32)Reason);
  Publish ();
  DEBUG ((DEBUG_WARN, "T70 SCP: step %u failed (%d), flags 0x%x\n", Number, Reason, mFlags));
}

STATIC EFI_STATUS
MapMmio (EFI_PHYSICAL_ADDRESS Base, UINT64 Bytes)
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR D;
  EFI_STATUS Status = gDS->GetMemorySpaceDescriptor (Base, &D);
  if (EFI_ERROR (Status)) return Status;
  if (D.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeMemoryMappedIo, Base, Bytes, EFI_MEMORY_UC);
    if (EFI_ERROR (Status)) return Status;
  } else if (D.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) {
    return EFI_UNSUPPORTED;
  }
  return gDS->SetMemorySpaceAttributes (Base, Bytes, EFI_MEMORY_UC);
}

STATIC VOID
CaptureOpticalPins (VOID)
{
  UINT32 Value;

  if (EFI_ERROR (MapMmio (SCP_OPT_GPIO, SIZE_4KB))) return;
  Value = MmioRead32 (SCP_OPT_GPIO_MODE);
  if (Value == MAX_UINT32) return;
  mOptical.PinModes = (Value >> 16) & 0xFFU;
  mOptical.Flags |= OPT_PIN_MODE;
}

STATIC BOOLEAN
ReadProbeNumber (CONST CHAR8 *Line, CONST CHAR8 *Marker, BOOLEAN Hex, INT64 *Number)
{
  CONST CHAR8 *P = AsciiStrStr (Line, Marker);
  BOOLEAN Negative;
  UINT32 Value = 0, Digit, Limit, Base = Hex ? 16U : 10U;

  if (P == NULL) return FALSE;
  P += AsciiStrLen (Marker);
  Negative = !Hex && *P == '-';
  if (Negative) ++P;
  if (*P == '\0') return FALSE;
  Limit = Hex ? MAX_UINT32 : (Negative ? 0x80000000U : 0x7FFFFFFFU);
  for (; *P != '\0'; ++P) {
    if (*P >= '0' && *P <= '9') {
      Digit = (UINT32)(*P - '0');
    } else if (Hex && *P >= 'a' && *P <= 'f') {
      Digit = (UINT32)(*P - 'a') + 10U;
    } else if (Hex && *P >= 'A' && *P <= 'F') {
      Digit = (UINT32)(*P - 'A') + 10U;
    } else {
      return FALSE;
    }
    if (Value > (Limit - Digit) / Base) return FALSE;
    Value = Value * Base + Digit;
  }
  *Number = Negative ? -(INT64)Value : (INT64)Value;
  return TRUE;
}

STATIC VOID
DecodeOpticalLog (CHAR8 *Log)
{
  CHAR8 *End;
  INT64 Number;

  for (CHAR8 *Line = Log; *Line != '\0'; Line = End + 1) {
    End = Line;
    while (*End != '\0' && *End != '\n') ++End;
    if (*End == '\0') break;
    *End = '\0';
    if (AsciiStrStr (Line, "module init stk3x1x fail on task ") != NULL)
      mOptical.Flags |= OPT_MODULE_FAILED;
    if (AsciiStrStr (Line, "dts name stk3x1x key ") != NULL &&
        AsciiStrStr (Line, "can't find") != NULL)
      mOptical.Flags |= OPT_LOOKUP_FAILED;
    if (AsciiStrStr (Line, "[I2C-SCP]") != NULL) {
      // The controller logs the unshifted slave address. Untargeted timeout
      // lines and failures on other devices cannot identify the optical probe.
      if (ReadProbeNumber (Line, "i2c2: addr=0x48,ACK error=0x", TRUE, &Number) && Number != 0) {
        mOptical.ControllerAck = (UINT32)Number;
        mOptical.Flags |= OPT_CONTROLLER_ACK;
      }
      if (ReadProbeNumber (Line, "i2c2: addr=0x48,BUS error=0x", TRUE, &Number) && Number != 0) {
        mOptical.ControllerBus = (UINT32)Number;
        mOptical.Flags |= OPT_CONTROLLER_BUS;
      }
    }
    if (AsciiStrStr (Line, "[ALS/PS]") == NULL) continue;
    if (ReadProbeNumber (Line, "deviceId: = 0x", TRUE, &Number) && Number <= 0xFFU) {
      mOptical.DeviceId = (UINT32)Number;
      mOptical.Flags |= OPT_DEVICE_ID;
    }
    if (ReadProbeNumber (Line, "probe fail ", FALSE, &Number)) {
      mOptical.ProbeStatus = (INT32)Number;
      mOptical.Flags |= OPT_PROBE_STATUS;
    }
    if (ReadProbeNumber (Line, "i2c transfer error, ret = ", FALSE, &Number)) {
      mOptical.I2cStatus = (INT32)Number;
      mOptical.Flags |= OPT_I2C_STATUS;
    }
    if (ReadProbeNumber (Line, "device register fail ", FALSE, &Number)) {
      mOptical.RegisterStatus = (INT32)Number;
      mOptical.Flags |= OPT_REGISTER_STATUS;
    }
  }
}

STATIC BOOLEAN
StockLogDescriptor (UINT32 Pending)
{
  STATIC CONST UINT32 Descriptor[] = { SCP_LOG_INIT, 0xBEC08U, 0xBE008U, 0xBE004U, 0xBE000U, SCP_LOG_BYTES };
  CONST UINTN Message = MBOX3 + SCP_LOG_SLOT * 8U;

  if (Pending == MAX_UINT32 || !(Pending & (1U << SCP_LOG_SLOT))) return FALSE;
  if (MmioRead32 (Message) != Descriptor[0]) return FALSE;
  mOptical.Flags |= OPT_LOG_DESCRIPTOR;
  for (UINTN Word = 1; Word < ARRAY_SIZE (Descriptor); ++Word) {
    if (MmioRead32 (Message + Word * sizeof (UINT32)) != Descriptor[Word]) return FALSE;
  }
  return TRUE;
}

// Called only with the existing awake vote held. Retain the local SRAM
// snapshot as a fallback for a missing or unsupported DRAM logger region.
STATIC VOID
CaptureOpticalLog (VOID)
{
  UINT32 Start, End;
  UINTN Cursor, Index = 0;
  CHAR8 Log[SCP_LOG_BYTES + 1U];

  if (!(mOptical.Flags & OPT_BOOT_LOGGER) && !StockLogDescriptor (MmioRead32 (MBOX_CLR (MBOX3)))) return;
  if (EFI_ERROR (MapMmio (SCP_LOG_TCM, SIZE_4KB))) return;

  Start = MmioRead32 (SCP_LOG_START);
  End = MmioRead32 (SCP_LOG_END);
  if (Start >= SCP_LOG_BYTES || End >= SCP_LOG_BYTES) return;
  // As in scp_A_get_last_log, start after the producer index and stop
  // before it after one wrap. Convert unused bytes to separators.
  Cursor = End + 1U;
  if (Cursor == SCP_LOG_BYTES) Cursor = 0;
  while (Index < SCP_LOG_BYTES - 1U) {
    UINT32 Word = MmioRead32 (SCP_LOG_BUFFER + (Cursor & ~(UINTN)3U));
    do {
      UINT8 Byte = (UINT8)(Word >> ((Cursor & 3U) * 8U));
      Log[Index++] = Byte >= 0x20U && Byte <= 0x7EU ? (CHAR8)Byte : '\n';
      ++Cursor;
    } while ((Cursor & 3U) != 0 && Index < SCP_LOG_BYTES - 1U);
    if (Cursor == SCP_LOG_BYTES) Cursor = 0;
  }
  if (MmioRead32 (SCP_LOG_START) != Start || MmioRead32 (SCP_LOG_END) != End) return;
  Log[Index] = '\0';
  mOptical.Flags |= OPT_LOG_SNAPSHOT;
  DecodeOpticalLog (Log);
}

// The stock module table entry fingerprints the G3D1 V1.08 layout before
// reading the state that init_stk3x1x leaves behind, even after the log wraps.
STATIC VOID
CaptureOpticalState (VOID)
{
  UINT32 Id;

  if (EFI_ERROR (MapMmio (SCP_OPT_STATE, SIZE_4KB))) return;
  if (MmioRead32 (SCP_OPT_STATE + 0xCE4) != 0x4D7B3U ||
      MmioRead32 (SCP_OPT_STATE + 0xCE8) != 1U ||
      MmioRead32 (SCP_OPT_STATE + 0xCEC) != 0x2019ACU) return;
  mOptical.Flags |= OPT_STATE_LAYOUT;

  // init_stk3x1x writes these three callbacks before reading board keys.
  if (MmioRead32 (SCP_OPT_STATE + 0x4C8) != 0x47DBCU ||
      MmioRead32 (SCP_OPT_STATE + 0x4CC) != 0x47DF6U ||
      MmioRead32 (SCP_OPT_STATE + 0x4D4) != 0x47E30U) return;
  mOptical.Flags |= OPT_INIT_ENTERED;

  // The 400 kHz setting is stored after the required keys and before the
  // I2C open and register 0x3e read. The board supplies bus, address and EINT.
  if (MmioRead32 (SCP_OPT_STATE + 0x580) == 400000U) {
    mOptical.Flags |= OPT_BUS_READY;
    if ((MmioRead32 (SCP_OPT_STATE + 0x570) & 0xFFFFU) == 0x4802U &&
        ((MmioRead32 (SCP_OPT_STATE + 0x584) >> 16) & 0xFFU) == 11U) {
      mOptical.Flags |= OPT_BOARD_ROUTE;
    }
  }

  // The ID byte is zero at load and is written only on an ID-table match.
  Id = MmioRead32 (SCP_OPT_STATE + 0x4E8);
  if (Id != MAX_UINT32 && (Id & 0xFFU) != 0) {
    mOptical.DeviceId = Id & 0xFFU;
    mOptical.Flags |= OPT_ACCEPTED_ID;
    if ((MmioRead32 (SCP_OPT_STATE + 0x504) & 0xFFU) == 1U)
      mOptical.Flags |= OPT_SENSOR_INIT;
  }
}

STATIC UINTN
Smc (UINTN Function, UINTN Operation, UINTN Argument)
{
  ARM_SMC_ARGS Args;
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = Function;
  Args.Arg1 = Operation;
  Args.Arg2 = Argument;
  ArmCallSmc (&Args);
  return Args.Arg0;
}

// Stock goes on after a refusal of these calls; the record keeps the first one.
STATIC VOID
SmcLogged (UINTN Function, UINTN Operation, UINTN Argument)
{
  CONST UINT32 Result = (UINT32)Smc (Function, Operation, Argument);
  if (Result != 0 && MmioRead32 (REC + 0x38) == 0) Rec (0x38, Result);
}

STATIC UINT32
Be32 (CONST UINT8 *P)
{
  return ((UINT32)P[0] << 24) | ((UINT32)P[1] << 16) | ((UINT32)P[2] << 8) | P[3];
}

// ---- LK share memory and scp-mem-tbl --------------------------------------

// The stock SCP driver uses the complete set of named sizes when present.
// LK can change scp-dram-size without changing the legacy memorydump array.
STATIC BOOLEAN
ReadDumpPrefix (CONST VOID *Fdt, INT32 Node, UINT64 *Bytes)
{
  STATIC CONST CHAR8 *CONST Names[] = {
    "scp-sram-size", "scp-cache-dump-buf-size", "scp-reg-dump-buf-size",
    "scp-tbuf-dump-buf-size", "scp-dram-size"
  };
  CONST UINT8 *Value;
  INT32 Length;
  UINTN Index;
  UINT64 Total = 0;

  for (Index = 0; Index < ARRAY_SIZE (Names); ++Index) {
    Value = FdtGetProp (Fdt, Node, Names[Index], &Length);
    if (Value == NULL) break;
    if (Length != (INT32)sizeof (UINT32)) return FALSE;
    Total += Be32 (Value);
  }
  if (Index != ARRAY_SIZE (Names)) {
    Value = FdtGetProp (Fdt, Node, "memorydump", &Length);
    if (Value == NULL || Length < (INT32)(ARRAY_SIZE (Names) * sizeof (UINT32)) ||
        Length % (INT32)sizeof (UINT32) != 0) {
      return FALSE;
    }
    Total = 0;
    for (Index = 0; Index < ARRAY_SIZE (Names); ++Index) {
      Total += Be32 (Value + Index * sizeof (UINT32));
    }
  }
  *Bytes = Total;
  return Total != 0;
}

STATIC INT32
ReadTable (OUT CONST VOID **BoardFdt)
{
  CONST VOID *Fdt;
  CONST UINT8 *Value;
  INT32 Length, Node, Parent;
  UINT64 Address, Size, Base, Bytes, Offset, LogOffset = MAX_UINT64;

  if (MmioRead64 (BOOT_SIGNATURE_ADDR) != BOOT_SIGNATURE) return E_DTB;
  Address = MmioRead64 (BOOT_DTB_ADDR);
  Size = MmioRead64 (BOOT_DTB_BYTES);
  if (Address < DTB_LOW || Address >= DTB_END || (Address & 7U) || Size < 0x28U ||
      Size > DTB_END - Address) {
    return E_DTB;
  }
  Fdt = (CONST VOID *)(UINTN)Address;
  if (FdtCheckHeader (Fdt) != 0) return E_DTB;

  // LK adds the node at boot; stock reads it through scp-mem-key.
  Node = FdtNodeOffsetByCompatible (Fdt, -1, "mediatek,reserve-memory-scp_share");
  if (Node < 0 || FdtNodeOffsetByCompatible (Fdt, Node, "mediatek,reserve-memory-scp_share") >= 0) {
    return E_SHARE;
  }
  Parent = FdtParentOffset (Fdt, Node);
  if (Parent < 0 || FdtAddressCells (Fdt, Parent) != 2 || FdtSizeCells (Fdt, Parent) != 2) return E_SHARE;
  Value = FdtGetProp (Fdt, Node, "reg", &Length);
  if (Value == NULL || Length != 16) return E_SHARE;
  Base = ((UINT64)Be32 (Value) << 32) | Be32 (Value + 4);
  Bytes = ((UINT64)Be32 (Value + 8) << 32) | Be32 (Value + 12);
  // The SCP addresses the region with 32 bits; the MPU needs 64 KiB units.
  // Compared without forming Base + Bytes, which a bad tree can wrap.
  if (Base == 0 || Bytes == 0 || Base >= BASE_4GB || Bytes > BASE_4GB - Base) return E_SHARE;
  if ((Base & 0xFFFFU) || (Bytes & 0xFFFFU)) return E_ALIGN;
  // The SCP writes into the region: it must not cover the boot handoff page,
  // where this record and the boot shim's words live.
  if (Base < HANDOFF_PAGE + SIZE_4KB && HANDOFF_PAGE < Base + Bytes) return E_SHARE;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, "mediatek,scp");
  if (Node < 0) return E_TABLE;
  Value = FdtGetProp (Fdt, Node, "scp-mem-key", &Length);
  if (Value == NULL || Length != (INT32)sizeof ("mediatek,reserve-memory-scp_share") ||
      AsciiStrCmp ((CONST CHAR8 *)Value, "mediatek,reserve-memory-scp_share") != 0) {
    return E_TABLE;
  }
  // Secure dump puts its calculated SCP area first. The T70 Pro has no SAP.
  Value = FdtGetProp (Fdt, Node, "secure-dump", &Length);
  if (Value == NULL || Length != (INT32)sizeof ("enable") || AsciiStrCmp ((CONST CHAR8 *)Value, "enable") != 0) {
    return E_TABLE;
  }
  if (!ReadDumpPrefix (Fdt, Node, &Offset)) return E_TABLE;

  Value = FdtGetProp (Fdt, Node, "scp-mem-tbl", &Length);
  if (Value == NULL || Length <= 0 || Length % 12) return E_TABLE;
  UINT64 Found[13];
  SetMem (Found, sizeof (Found), 0xFF);
  for (INT32 Index = 0; Index < Length / 12; ++Index) {
    UINT32 Id = Be32 (Value + Index * 12);
    UINT32 EntryBytes = Be32 (Value + Index * 12 + 4);
    UINT32 Align = Be32 (Value + Index * 12 + 8);
    // The stock table has no alignment; refuse a layout this code cannot place.
    if (Id != (UINT32)Index || Align != 0) return E_TABLE;
    if (Id < ARRAY_SIZE (Found)) Found[Id] = Offset;
    if (Id == SCP_LOG_MEM_ID && EntryBytes == SCP_LOG_MEM_BYTES) LogOffset = Offset;
    Offset += EntryBytes;
    for (UINTN Want = 0; Want < ARRAY_SIZE (mExpected); ++Want) {
      if (mExpected[Want].Id == Id && mExpected[Want].Bytes != EntryBytes) return E_TABLE;
    }
  }
  if (Offset > Bytes) return E_TABLE;
  for (UINTN Want = 0; Want < ARRAY_SIZE (mExpected); ++Want) {
    if (mExpected[Want].Id >= ARRAY_SIZE (Found) || Found[mExpected[Want].Id] == MAX_UINT64) return E_TABLE;
  }
  // Ids 8..12 must be one window in the auxiliary layout order.
  if (Found[9] != Found[8] + MTK_SCP_AUX_LIST || Found[10] != Found[8] + MTK_SCP_AUX_DEBUG ||
      Found[11] != Found[8] + MTK_SCP_AUX_CUSTOM_W || Found[12] != Found[8] + MTK_SCP_AUX_CUSTOM_R) {
    return E_TABLE;
  }
  Rec (0x14, (UINT32)Base);
  Rec (0x18, (UINT32)Bytes);
  Rec (0x1C, (UINT32)(Base + Found[2]));
  Rec (0x20, MTK_SCP_DATA_BYTES);
  Rec (0x24, (UINT32)(Base + Found[8]));
  Rec (0x28, MTK_SCP_AUX_BYTES);
  if (LogOffset != MAX_UINT64) mBootLogBase = (UINTN)(Base + LogOffset);
  *BoardFdt = Fdt;
  return 0;
}

// ---- 26 MHz hold on scp_sel (stock scp_pll_ctrl_set(·, 26)) ---------------

STATIC VOID
Hold26M (BOOLEAN Enable)
{
  if (!Enable) {
    MmioWrite32 (CLK_CFG_0_SET, SCP_SEL_PDN);
    return;
  }
  MmioWrite32 (CLK_CFG_0_CLR, SCP_SEL_PDN);
  if (MmioRead32 (CLK_CFG_0) & SCP_SEL_MASK) {
    MmioWrite32 (CLK_CFG_0_CLR, SCP_SEL_MASK);
    MmioWrite32 (CLK_CFG_0_SET, 0);   // parent index 0: tck_26m_mx9
  }
  MmioWrite32 (CLK_CFG_UPDATE, SCP_SEL_UPDATE);
}

// A start that stops once the 26 MHz hold is taken gives it and the SCP_REQ_26M
// request back (stock scp_init, "remember to release scp_dvfs resource").
STATIC VOID
FailHeld (UINT32 Number, INT32 Reason)
{
  Hold26M (FALSE);
  SmcLogged (SIP_SCP_DVFS, DVFS_RESOURCE_REQ, 0);
  Fail (Number, Reason);
}

// ---- ULPOSC2 calibration (stock ulposc_cali_process, algorithm v0) --------

// One fmeter ABIST measurement of ULPOSC2 in kHz; 0 if the meter is busy.
STATIC UINT32
MeasureKhz (VOID)
{
  UINT32 Tries, Dbg, Misc, Raw;
  BOOLEAN Done = FALSE;

  for (Tries = 0; (MmioRead32 (CLK26CALI_0) & BIT4) && Tries < 31U; ++Tries) MicroSecondDelay (10);
  if (MmioRead32 (CLK26CALI_0) & BIT4) return 0;
  MmioWrite32 (CLK26CALI_0, MmioRead32 (CLK26CALI_0) & ~BIT15);
  MemoryFence ();
  MmioWrite32 (CLK26CALI_0, MmioRead32 (CLK26CALI_0) | BIT15);
  MemoryFence ();
  Dbg = MmioRead32 (CLK_DBG_CFG);
  Misc = MmioRead32 (CLK_MISC_CFG_0);
  MmioWrite32 (CLK_DBG_CFG, (Dbg & 0xFF80FFFCU) | (FM_ULPOSC2 << 16));
  MmioWrite32 (CLK_MISC_CFG_0, (Misc & 0x00FFFFFFU) | 0x03000000U);
  (VOID)MmioRead32 (CLK26CALI_1);
  MmioWrite32 (CLK26CALI_0, 0x9000);
  MmioWrite32 (CLK26CALI_0, 0x9010);
  for (Tries = 0; Tries < 30U; ++Tries) {
    MicroSecondDelay (10);
    if (!(MmioRead32 (CLK26CALI_0) & BIT4)) { Done = TRUE; break; }
  }
  Raw = MmioRead32 (CLK26CALI_1) & 0xFFFFU;
  MmioWrite32 (CLK_DBG_CFG, Dbg);
  MmioWrite32 (CLK_MISC_CFG_0, Misc);
  MmioWrite32 (CLK26CALI_0, 0x8000);
  if (!Done) return 0;
  return 4U * (UINT32)(((UINT64)Raw * 26000U) >> 10);
}

// Counts of a 26 MHz reference window (stock units): f * 512 / 26 MHz.
STATIC UINT32
MeasureCount (UINT32 Code)
{
  MmioWrite32 (ULPOSC2_CON0, (MmioRead32 (ULPOSC2_CON0) & ~ULPOSC_CODE_MASK) | (Code & ULPOSC_CODE_MASK));
  MicroSecondDelay (50);
  return (UINT32)(((UINT64)MeasureKhz () << 9) / 26000U);
}

STATIC UINT32
Distance (UINT32 A, UINT32 B)
{
  return A > B ? A - B : B - A;
}

STATIC INT32
CalibrateOne (CONST ULPOSC_TARGET *Target, UINT32 *Code)
{
  CONST UINT32 Want = (Target->Mhz << 9) / 26U;
  UINT32 Lo = 0, Hi = ULPOSC_CODE_MASK, Mid, Measured, AtLo, AtHi;

  (VOID)Smc (SIP_SCP_DVFS, DVFS_ULPOSC2_OFF, 0);
  MicroSecondDelay (50);
  MmioWrite32 (ULPOSC2_CON0, Target->Con0);
  MmioWrite32 (ULPOSC2_CON1, Target->Con1);
  MmioWrite32 (ULPOSC2_CON2, Target->Con2);
  (VOID)Smc (SIP_SCP_DVFS, DVFS_ULPOSC2_ON, 0);
  MicroSecondDelay (50);

  for (;;) {
    Mid = (Lo + Hi) >> 1;
    if (Mid == Lo) break;
    Measured = MeasureCount (Mid);
    if (Measured == 0) return E_FMETER;
    if (Measured > Want) Hi = Mid; else Lo = Mid;
  }
  AtLo = MeasureCount (Lo);
  AtHi = MeasureCount (Hi);
  *Code = Distance (AtLo, Want) < Distance (AtHi, Want) ? Lo : Hi;
  Measured = MeasureCount (*Code);
  if (Measured == 0) return E_FMETER;
  // Strict +-2 % (stock pass test).
  if (!(Measured > (Want * 980U) / 1000U && Measured < (Want * 1020U) / 1000U)) return E_RANGE;
  return 0;
}

STATIC INT32
Calibrate (VOID)
{
  for (UINTN Index = 0; Index < ARRAY_SIZE (mTargets); ++Index) {
    INT32 Reason = CalibrateOne (&mTargets[Index], &mCodes[Index]);
    if (Reason != 0) {
      (VOID)Smc (SIP_SCP_DVFS, DVFS_ULPOSC2_OFF, 0);
      MicroSecondDelay (50);
      return Reason;
    }
  }
  (VOID)Smc (SIP_SCP_DVFS, DVFS_ULPOSC2_OFF, 0);
  MicroSecondDelay (50);
  (VOID)Smc (SIP_SCP_DVFS, DVFS_ULPOSC2_DONE, 0);
  Rec (0x2C, mCodes[0] | (mCodes[1] << 8) | (mCodes[2] << 16));
  return 0;
}

// ---- Mailboxes and the awake lock -----------------------------------------

// Stock scp_awake_lock/unlock: the status is cleared whether or not the SCP
// took the request.
STATIC BOOLEAN
AwakeRequestBounded (UINT32 Value, UINT32 Busy, UINT32 Limit)
{
  UINT32 State, Tries = 0;

  MmioWrite32 (AWAKE_REQ, Value);
  for (;;) {
    State = MmioRead32 (AWAKE_REQ) & (0xA0U | Busy);
    if (State != (0xA0U | Busy) || ++Tries == Limit) break;
    MicroSecondDelay (10);
  }
  MmioWrite32 (AWAKE_CLEAR, Value);
  return State == 0xA0U;
}

STATIC BOOLEAN
AwakeRequest (UINT32 Value, UINT32 Busy)
{
  return AwakeRequestBounded (Value, Busy, AWAKE_TRIES);
}

// mtk_mbox_isr: take the payload before clearing the SPM wake source,
// then acknowledge only the consumed pin on the originating mailbox.
STATIC VOID
Acknowledge (UINTN Box, UINT32 Slot)
{
  MmioWrite32 (SCP_CFG_SPM_CLEAR, 1);
  MmioWrite32 (MBOX_CLR (Box), 1U << Slot);
}

STATIC BOOLEAN
MapBootLogger (VOID)
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR D;
  CONST UINTN Base = mBootLogBase & ~(UINTN)(SIZE_4KB - 1U);
  CONST UINTN Bytes = ALIGN_VALUE (mBootLogBase - Base + SCP_LOG_DATA_OFFSET + SCP_LOG_DATA_BYTES,
                                    SIZE_4KB);

  // LK reserves id 3 in normal SCP shared DRAM. PEI leaves reserved RAM
  // unmapped. Use its existing GCD range and establish an uncached AP view.
  if ((mBootLogBase & 3U) != 0 ||
      EFI_ERROR (gDS->GetMemorySpaceDescriptor (Base, &D)) ||
      D.GcdMemoryType != EfiGcdMemoryTypeSystemMemory ||
      !(D.Capabilities & EFI_MEMORY_UC) || Base < D.BaseAddress ||
      Base - D.BaseAddress >= D.Length || Bytes > D.Length - (Base - D.BaseAddress)) return FALSE;
  return !EFI_ERROR (gDS->SetMemorySpaceAttributes (Base, Bytes, EFI_MEMORY_UC));
}

STATIC BOOLEAN
LoggerMailboxFree (VOID)
{
  UINT32 Pending = MmioRead32 (MBOX3_SET);
  return Pending != MAX_UINT32 && !(Pending & (1U << SCP_LOG_CMD_SLOT));
}

STATIC VOID
PostLoggerCommand (UINT32 Command, UINT32 Arg, UINT32 Bytes)
{
  CONST UINTN Slot = MBOX3 + SCP_LOG_CMD_SLOT * 8U;

  MmioWrite32 (Slot, Command);
  MmioWrite32 (Slot + 4U, Arg);
  MmioWrite32 (Slot + 8U, Bytes);
  for (UINTN Offset = 12U; Offset < 24U; Offset += 4U) MmioWrite32 (Slot + Offset, 0);
  MemoryFence ();
  MmioWrite32 (MBOX3_SET, 1U << SCP_LOG_CMD_SLOT);
}

// Stock scp_logger_init_handler completes this exchange while the SCP
// waits for the AP's DRAM address. Use only the stock descriptor and id 3,
// and service it inside the existing clock/awake windows.
STATIC VOID
StartBootLogger (UINT32 Pending)
{
  if (mBootLogBase == 0 || (mOptical.Flags & OPT_BOOT_LOGGER)) return;
  if (!StockLogDescriptor (Pending)) {
    if (mOptical.Flags & OPT_LOG_DESCRIPTOR) mBootLogBase = 0;
    return;
  }
  if (!LoggerMailboxFree ()) return;
  if (!MapBootLogger () || EFI_ERROR (MapMmio (SCP_LOG_TCM, SIZE_4KB))) {
    mBootLogBase = 0;
    return;
  }

  MmioWrite32 (mBootLogBase, SCP_LOG_CTL_MAGIC);
  MmioWrite32 (mBootLogBase + 4U, SCP_LOG_CTL_BYTES);
  MmioWrite32 (mBootLogBase + 8U, 0);
  MmioWrite32 (mBootLogBase + 12U, SCP_LOG_CTL_BYTES);
  MmioWrite32 (mBootLogBase + 16U, SCP_LOG_DATA_OFFSET);
  MmioWrite32 (mBootLogBase + 20U, SCP_LOG_DATA_BYTES);
  MmioWrite32 (mBootLogBase + 24U, 0);
  MmioWrite32 (mBootLogBase + 28U, 0);
  MemoryFence ();
  MmioWrite32 (SCP_LOG_DRAM_PTR, (UINT32)mBootLogBase);
  MemoryFence ();
  Acknowledge (MBOX3, SCP_LOG_SLOT);
  PostLoggerCommand (SCP_LOG_INIT, (UINT32)mBootLogBase, SCP_LOG_MEM_BYTES);
  MmioWrite32 (mBootLogBase + 8U, 1);
  mOptical.Flags |= OPT_BOOT_LOGGER;
}

STATIC VOID
PollBootLogger (VOID)
{
  if (mBootLogBase != 0 && !(mOptical.Flags & OPT_BOOT_LOGGER))
    StartBootLogger (MmioRead32 (MBOX_CLR (MBOX3)));
}

STATIC VOID
FinishBootLogger (BOOLEAN Awake)
{
  UINT32 Start, End, Cursor, Remaining;
  UINTN Used = 0;
  BOOLEAN Complete = TRUE;
  CHAR8 Line[256];
  SCP_OPTICAL_STATUS Before;

  if (!(mOptical.Flags & OPT_BOOT_LOGGER)) return;
  MmioWrite32 (mBootLogBase + 8U, 0);
  if (Awake) {
    for (UINTN Try = 0; Try < 100; ++Try) {
      if (LoggerMailboxFree ()) {
        PostLoggerCommand (SCP_LOG_ENABLE_CMD, SCP_LOG_DRAM_OFF, 0);
        break;
      }
      MicroSecondDelay (10);
    }
  }

  Start = MmioRead32 (mBootLogBase + 24U);
  End = MmioRead32 (mBootLogBase + 28U);
  if (Start >= SCP_LOG_DATA_BYTES || End >= SCP_LOG_DATA_BYTES || Start == End) return;
  Remaining = (End >= Start) ? End - Start : SCP_LOG_DATA_BYTES - Start + End;
  Remaining = MIN (Remaining, SCP_LOG_SCAN_BYTES);
  Cursor = Start;
  Before = mOptical;
  while (Remaining != 0) {
    UINT32 Word = MmioRead32 (mBootLogBase + SCP_LOG_DATA_OFFSET + (Cursor & ~3U));
    do {
      UINT8 Byte = (UINT8)(Word >> ((Cursor & 3U) * 8U));
      if (Byte == '\n') {
        if (Complete && Used != 0) {
          Line[Used] = '\n';
          Line[Used + 1U] = '\0';
          DecodeOpticalLog (Line);
        }
        Used = 0;
        Complete = TRUE;
      } else if (Complete && Byte >= 0x20U && Byte <= 0x7EU && Used < sizeof (Line) - 2U) {
        Line[Used++] = (CHAR8)Byte;
      } else {
        Complete = FALSE;
      }
      ++Cursor;
      --Remaining;
    } while ((Cursor & 3U) != 0 && Remaining != 0);
    if (Cursor == SCP_LOG_DATA_BYTES) Cursor = 0;
  }
  // The producer must not have lapped the range while it was being read.
  if (MmioRead32 (mBootLogBase + 24U) != Start) {
    mOptical = Before;
    return;
  }
  mOptical.Flags |= OPT_DRAM_SNAPSHOT;
}

// G3D1 V1.08 scp.img sends IPI_IN_SCP_READY_1 (22). Stock scp.ko
// registers the same handler for READY_0 (9). Poll both within one
// deadline: waiting for the wrong route first can miss the awake window.
STATIC INT32
ReceiveReady (UINT32 *Value)
{
  STATIC CONST UINTN Boxes[] = { MBOX3, MBOX1 };
  for (UINT32 Waited = 0; ; ++Waited) {
    for (UINTN Index = 0; Index < ARRAY_SIZE (Boxes); ++Index) {
      UINTN Box = Boxes[Index];
      UINT32 Pending = MmioRead32 (MBOX_CLR (Box));
      if (Box == MBOX3) StartBootLogger (Pending);
      if (!(Pending & (1U << SLOT_READY))) continue;
      *Value = MmioRead32 (Box + SLOT_READY * 8U);
      if (*Value != SCP_TCM_BYTES) return E_IMAGE;
      Acknowledge (Box, SLOT_READY);
      return 0;
    }
    if (Waited >= READY_MS) return E_TIMEOUT;
    MicroSecondDelay (1000);
  }
}

STATIC INT32
ReceiveSleepAck (UINT32 TimeoutMs)
{
  for (UINT32 Waited = 0; ; ++Waited) {
    UINT32 Pending = MmioRead32 (MBOX_CLR (MBOX1));
    if (Pending == MAX_UINT32) return E_MAP;
    PollBootLogger ();
    if (Pending & (1U << SLOT_C_SLEEP_ACK)) break;
    if (Waited >= TimeoutMs) {
      // Snapshot delivery while we still own the awake lock. The request
      // bit clears when the SCP consumes it, not when its task replies.
      if (MmioRead32 (MBOX1_SET) & (1U << SLOT_C_SLEEP)) {
        mFlags |= MTK_SCP_FLAG_TX_PENDING;
      }
      return E_TIMEOUT;
    }
    MicroSecondDelay (1000);
  }
  Acknowledge (MBOX1, SLOT_C_SLEEP_ACK);
  return 0;
}

// IPI 5 send and its 1-word acknowledgement. The awake lock is held until the
// answer is in: the SCP bus is only safe to poll while the SCP is awake (stock
// scp_request_freq_vcore, "Keep SCP active to read").
STATIC INT32
SendCSleep (UINT32 Word0, UINT32 Word1, UINT32 AckMs)
{
  INT32 Reason = 0;
  UINT32 Waited;

  if (!AwakeRequest (AWAKE_LOCK, BIT0)) return E_AWAKE;
  for (Waited = 0; MmioRead32 (MBOX1_SET) & (1U << SLOT_C_SLEEP); Waited += 10U) {
    if (Waited >= MBOX_BUSY_US) { Reason = E_BUSY; break; }
    MicroSecondDelay (10);
  }
  if (Reason == 0) {
    // IPI 5 has no sequence number. No command is outstanding here, so
    // discard an old completion before issuing the new command exactly once.
    UINT32 Pending = MmioRead32 (MBOX_CLR (MBOX1));
    if (Pending == MAX_UINT32) Reason = E_MAP;
    else if (Pending & (1U << SLOT_C_SLEEP_ACK)) Acknowledge (MBOX1, SLOT_C_SLEEP_ACK);
  }
  if (Reason == 0) {
    MmioWrite32 (MBOX1 + SLOT_C_SLEEP * 8U, Word0);
    MmioWrite32 (MBOX1 + SLOT_C_SLEEP * 8U + 4U, Word1);
    MemoryFence ();
    MmioWrite32 (MBOX1_SET, 1U << SLOT_C_SLEEP);
    Reason = ReceiveSleepAck (AckMs);
  }
  // Sample near the start of the SCP scheduler and again after startup.
  // These are existing awake windows and require no additional IPI or wait.
  if (Reason == 0 &&
      (Word0 == SCP_SLEEP_OFF || (Word0 == SCP_SYNC_ULPOSC && (Word1 & 0xFFFFU) == mTargets[0].Mhz))) {
    CaptureOpticalLog ();
  }
  if (!AwakeRequest (AWAKE_UNLOCK, BIT1) && Reason == 0) Reason = E_AWAKE;
  return Reason;
}

// Stock sensorhub READY is a 28-byte IPI 31 notify: {seq=0, type=0,
// command=4, length=0, Dallas CRC-8}, followed by zeroed padding. The SCP
// answers with the same READY command on IPI 32. This optional early exchange
// runs while SCP_REQ_26M is still held, before START_DONE releases startup.
STATIC UINT8
SensorReadyCrc8 (CONST UINT8 *Bytes, UINTN Count)
{
  UINT8 Crc = 0;
  for (UINTN Index = 0; Index < Count; ++Index) {
    Crc ^= Bytes[Index];
    for (UINTN Bit = 0; Bit < 8; ++Bit) {
      Crc = (UINT8)((Crc >> 1) ^ ((Crc & 1U) ? 0x8CU : 0U));
    }
  }
  return Crc;
}

STATIC BOOLEAN
SensorReadyFrameValid (CONST UINT32 *Words)
{
  UINT8 Header[4] = {
    (UINT8)Words[0], (UINT8)(Words[0] >> 8),
    (UINT8)(Words[0] >> 16), (UINT8)(Words[0] >> 24)
  };

  return Header[2] == 4U && (UINT8)Words[1] == SensorReadyCrc8 (Header, sizeof (Header));
}

// Post stock scp_A_notify_ws's sensor-ready notify before START_DONE. Keep the
// awake vote across START_DONE so a reply scheduled by the running task remains
// readable. A failed post drops the vote here and leaves Windows as fallback.
STATIC BOOLEAN
BeginSensorReady (VOID)
{
  STATIC CONST UINT32 Frame[7] = { 0x00040000U, 0x3BU, 0, 0, 0, 0, 0 };
  UINT32 Pending;
  UINT32 Waited;

  if (EFI_ERROR (MapMmio (MBOX2, SIZE_4KB))) return FALSE;
  if (!AwakeRequest (AWAKE_LOCK, BIT0)) return FALSE;

  // Do not replace an unconsumed notify. Bound both the old transmit and the
  // reply wait; only mailbox-2 notify pins owned by this exchange are touched.
  for (Waited = 0; MmioRead32 (MBOX2_SET) & (1U << SLOT_SENSOR_READY_OUT); Waited += 10U) {
    if (Waited >= MBOX_BUSY_US) goto Unlock;
    MicroSecondDelay (10);
  }

  Pending = MmioRead32 (MBOX_CLR (MBOX2));
  // A pre-existing inbound pin is not ours to consume. Skip the optional
  // exchange in that case and leave every existing mailbox-2 message intact.
  if (Pending == MAX_UINT32 || (Pending & (1U << SLOT_SENSOR_READY_IN))) goto Unlock;

  for (UINTN Index = 0; Index < ARRAY_SIZE (Frame); ++Index) {
    MmioWrite32 (MBOX2 + SLOT_SENSOR_READY_OUT * 8U + Index * sizeof (UINT32), Frame[Index]);
  }
  MemoryFence ();
  MmioWrite32 (MBOX2_SET, 1U << SLOT_SENSOR_READY_OUT);
  mFlags |= MTK_SCP_FLAG_SENSOR_READY_SENT;
  return TRUE;

Unlock:
  (VOID)AwakeRequest (AWAKE_UNLOCK, BIT1);
  return FALSE;
}

STATIC VOID
CollectSensorReady (VOID)
{
  UINT32 Pending, Words[7];

  for (UINT32 Waited = 0; ; ++Waited) {
    Pending = MmioRead32 (MBOX_CLR (MBOX2));
    if (Pending == MAX_UINT32) break;
    PollBootLogger ();
    if (Pending & (1U << SLOT_SENSOR_READY_IN)) {
      for (UINTN Index = 0; Index < ARRAY_SIZE (Words); ++Index) {
        Words[Index] = MmioRead32 (MBOX2 + SLOT_SENSOR_READY_IN * 8U + Index * sizeof (UINT32));
      }
      Acknowledge (MBOX2, SLOT_SENSOR_READY_IN);
      if (SensorReadyFrameValid (Words)) {
        mFlags |= MTK_SCP_FLAG_SENSOR_READY;
        break;
      }
    }
    if (Waited >= SENSOR_READY_ACK_MS) break;
    MicroSecondDelay (1000);
  }
}

STATIC VOID
EndSensorReady (VOID)
{
  // Always release the optional vote, including malformed and timeout paths.
  // This exchange never resets the SCP or changes interrupt routing.
  (VOID)AwakeRequest (AWAKE_UNLOCK, BIT1);
}


// Android's MT6366 regulator probe runs before SCP startup. Mirror its
// fixed I/O regulator constraints in registration order on the same board.
typedef struct {
  CONST CHAR8 *Node;
  CONST CHAR8 *Name;
  UINT32 Microvolts;
  UINT32 RampUs;
} STOCK_IO_RAIL;

STATIC CONST STOCK_IO_RAIL mStockIoRails[] = {
  { "ldo-vio18",   "ldo_vio18",   1800000U, 2700U },
  { "ldo-vaux18",  "ldo_vaux18",  1800000U,  270U },
  { "ldo-vio28",   "ldo_vio28",   2800000U,  270U }
};

STATIC BOOLEAN
NodeActive (CONST VOID *Fdt, INT32 Node)
{
  INT32 Length;
  CONST VOID *Value;

  if (Node < 0) return FALSE;
  Value = FdtGetProp (Fdt, Node, "status", &Length);
  return Value == NULL ||
    (Length == (INT32)sizeof ("okay") && CompareMem (Value, "okay", sizeof ("okay")) == 0) ||
    (Length == (INT32)sizeof ("ok") && CompareMem (Value, "ok", sizeof ("ok")) == 0);
}

STATIC BOOLEAN
FdtExactString (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Property, CONST CHAR8 *Expected, UINTN Bytes)
{
  INT32 Length;
  CONST VOID *Value = FdtGetProp (Fdt, Node, Property, &Length);

  return Value != NULL && Length == (INT32)Bytes && CompareMem (Value, Expected, Bytes) == 0;
}

STATIC BOOLEAN
FdtExactCell (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Property, UINT32 Expected)
{
  INT32 Length;
  CONST UINT8 *Value = FdtGetProp (Fdt, Node, Property, &Length);

  return Value != NULL && Length == (INT32)sizeof (UINT32) && Be32 (Value) == Expected;
}

STATIC VOID
ApplyStockIoPower (CONST VOID *Fdt, MTK_PMIC_PROTOCOL *Pmic)
{
  INT32 Regulators = FdtPathOffset (Fdt, "/soc/pwrap@10026000/mt6366/mt6358regulator");
  INT32 Parent;

  if (!NodeActive (Fdt, Regulators) ||
      !FdtExactString (Fdt, Regulators, "compatible", "mediatek,mt6358-regulator",
                       sizeof ("mediatek,mt6358-regulator"))) return;
  Parent = FdtParentOffset (Fdt, Regulators);
  if (!NodeActive (Fdt, Parent) ||
      !FdtExactString (Fdt, Parent, "compatible", "mediatek,mt6366", sizeof ("mediatek,mt6366"))) return;

  for (UINTN Index = 0; Index < ARRAY_SIZE (mStockIoRails); ++Index) {
    CONST STOCK_IO_RAIL *Rail = &mStockIoRails[Index];
    CONST UINT32 Bit = 1U << Index;
    INT32 Node = FdtSubnodeOffset (Fdt, Regulators, Rail->Node);
    INT32 Length;
    UINT32 Voltage;
    BOOLEAN Enabled;

    if (!NodeActive (Fdt, Node) ||
        FdtGetProp (Fdt, Node, "regulator-always-on", &Length) == NULL || Length != 0 ||
        !FdtExactString (Fdt, Node, "compatible", "regulator-fixed", sizeof ("regulator-fixed")) ||
        !FdtExactCell (Fdt, Node, "regulator-min-microvolt", Rail->Microvolts) ||
        !FdtExactCell (Fdt, Node, "regulator-max-microvolt", Rail->Microvolts) ||
        !FdtExactCell (Fdt, Node, "regulator-enable-ramp-delay", Rail->RampUs)) continue;
    mOptical.IoPolicy |= Bit;
    if (EFI_ERROR (Pmic->RegulatorGetVoltage (Rail->Name, &Voltage)) || Voltage != Rail->Microvolts ||
        EFI_ERROR (Pmic->RegulatorIsEnabled (Rail->Name, &Enabled))) continue;
    if (!Enabled) {
      if (EFI_ERROR (Pmic->RegulatorSetEnable (Rail->Name, TRUE))) continue;
      MicroSecondDelay (Rail->RampUs);
      if (EFI_ERROR (Pmic->RegulatorIsEnabled (Rail->Name, &Enabled)) || !Enabled) continue;
      mOptical.IoStarted |= Bit;
    }
    mOptical.IoPowered |= Bit;
  }
}

// /soc/scp-dvfs: pmic-sshub-support, no-pmic-rg-access, dvfs-opp[0].
// scp_dvfs.c scp_get_vcore_table returns the tuned voltage in a1 on
// success, or uses the DT default. The two selectors are linear 6.25 mV
// steps starting at 500 mV. regulator_map_voltage_linear_range rounds up.
#define SSHUB_VCORE     "buck_vcore_sshub"
#define SSHUB_VSRAM     "ldo_vsram_others_sshub"
#define SSHUB_CORE_UV   550000U
#define SSHUB_SRAM_UV   750000U
#define SSHUB_MAX_OPP_UV 725000U

STATIC INT32
PowerHub (CONST VOID *Fdt)
{
  MTK_PMIC_PROTOCOL *Pmic;
  ARM_SMC_ARGS Args;
  UINT32 Vcore = SSHUB_CORE_UV;
  UINT32 OldCore, OldSram;
  BOOLEAN CoreOn, SramOn;
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&Pmic);
  if (EFI_ERROR (Status) || Pmic == NULL) return E_PMIC;
  ApplyStockIoPower (Fdt, Pmic);
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = SIP_SCP_DVFS;
  Args.Arg1 = DVFS_VCORE_ACQUIRE;
  Args.Arg2 = 0; // OPP 0, DVFSRC gear 0
  ArmCallSmc (&Args);
  if (Args.Arg0 == 0 && (INT32)Args.Arg1 > 0) {
    // A successful but out-of-range response must never program a rail.
    if (Args.Arg1 < 500000U || Args.Arg1 > SSHUB_MAX_OPP_UV) return E_RANGE;
    Vcore = (((UINT32)Args.Arg1 + 6249U) / 6250U) * 6250U;
  }
  if (EFI_ERROR (Pmic->RegulatorGetVoltage (SSHUB_VCORE, &OldCore)) ||
      EFI_ERROR (Pmic->RegulatorGetVoltage (SSHUB_VSRAM, &OldSram)) ||
      EFI_ERROR (Pmic->RegulatorIsEnabled (SSHUB_VCORE, &CoreOn)) ||
      EFI_ERROR (Pmic->RegulatorIsEnabled (SSHUB_VSRAM, &SramOn))) return E_PMIC;

  // mt_pmic_sshub_init: program both selectors before either enable.
  // Do not touch the AP selectors or the PMIC mode/PMRC registers.
  if (OldCore != Vcore && EFI_ERROR (Pmic->RegulatorSetVoltage (SSHUB_VCORE, Vcore))) goto RestoreCore;
  if (OldSram != SSHUB_SRAM_UV &&
      EFI_ERROR (Pmic->RegulatorSetVoltage (SSHUB_VSRAM, SSHUB_SRAM_UV))) goto RestoreSram;
  if (!CoreOn && EFI_ERROR (Pmic->RegulatorSetEnable (SSHUB_VCORE, TRUE))) goto RestoreCoreEnable;
  if (!SramOn && EFI_ERROR (Pmic->RegulatorSetEnable (SSHUB_VSRAM, TRUE))) {
    // A failed transaction may already have reached the PMIC.
    (VOID)Pmic->RegulatorSetEnable (SSHUB_VSRAM, FALSE);
    goto RestoreCoreEnable;
  }
  return 0;

RestoreCoreEnable:
  if (!CoreOn) (VOID)Pmic->RegulatorSetEnable (SSHUB_VCORE, FALSE);
RestoreSram:
  if (OldSram != SSHUB_SRAM_UV) (VOID)Pmic->RegulatorSetVoltage (SSHUB_VSRAM, OldSram);
RestoreCore:
  if (OldCore != Vcore) (VOID)Pmic->RegulatorSetVoltage (SSHUB_VCORE, OldCore);
  return E_PMIC;
}

// ---- Sequence -------------------------------------------------------------

STATIC VOID
Start (VOID)
{
  STATIC CONST struct { UINTN Base; UINTN Bytes; } Windows[] = {
    { TOPCKGEN, SIZE_4KB }, { INFRACFG_AO, SIZE_4KB }, { APMIXED, SIZE_4KB },
    { SCP_CFG, SIZE_4KB }, { MBOX1, SIZE_4KB }, { MBOX3, SIZE_4KB },
  };
  INT32 Reason;
  UINT32 Value;
  UINT64 Released;
  BOOLEAN SensorVote;
  CONST VOID *Fdt;

  for (UINTN Index = 0; Index < ARRAY_SIZE (Windows); ++Index) {
    if (EFI_ERROR (MapMmio (Windows[Index].Base, Windows[Index].Bytes))) {
      Fail (MTK_SCP_STEP_MAP, E_MAP);
      return;
    }
  }
  Step (MTK_SCP_STEP_TABLE);
  Reason = ReadTable (&Fdt);
  if (Reason != 0) { Fail (MTK_SCP_STEP_TABLE, Reason); return; }
  mFlags |= MTK_SCP_FLAG_TABLE | MTK_SCP_FLAG_MPU;   // LK's share comes with its MPU region

  Step (MTK_SCP_STEP_POWER);
  Reason = PowerHub (Fdt);
  if (Reason != 0) { Fail (MTK_SCP_STEP_POWER, Reason); return; }

  Step (MTK_SCP_STEP_CALIBRATE);
  Reason = Calibrate ();
  if (Reason != 0) { Fail (MTK_SCP_STEP_CALIBRATE, Reason); return; }
  mFlags |= MTK_SCP_FLAG_CALIBRATED;

  // Stock scp_init: "pll maybe gate, request pll before access any scp reg/sram".
  Step (MTK_SCP_STEP_RESOURCE);
  Hold26M (TRUE);
  SmcLogged (SIP_SCP_DVFS, DVFS_RESOURCE_REQ, 1);

  // Stock scp_region_info_init; LK saves these words once it has loaded the image.
  Step (MTK_SCP_STEP_IMAGE);
  if (Smc (SIP_TINYSYS_SCP, SCP_REGION_INFO, SCP_FIRMWARE_SIZE) == 0) { FailHeld (MTK_SCP_STEP_IMAGE, E_IMAGE); return; }

  Step (MTK_SCP_STEP_RELEASE);
  Hold26M (FALSE);
  Hold26M (TRUE);
  CaptureOpticalPins ();
  SmcLogged (SIP_TINYSYS_SCP, SCP_RESET_RELEASE, 0);
  Released = GetPerformanceCounter ();
  mFlags |= MTK_SCP_FLAG_RELEASED;

  // Only READY proves the release. An idle SCP may sleep, so it is taken here
  // and not at a later event.
  Step (MTK_SCP_STEP_READY);
  Reason = ReceiveReady (&Value);
  if (Reason != 0) { FailHeld (MTK_SCP_STEP_READY, Reason); return; }
  Rec (0x30, (UINT32)DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter () - Released), 1000000U));
  Rec (0x34, Value);
  MmioWrite32 (SCP_CFG_SPM_CLEAR, 0xFF);
  mFlags |= MTK_SCP_FLAG_READY;

  Step (MTK_SCP_STEP_SYNC);
  for (UINTN Index = 0; Index < ARRAY_SIZE (mTargets); ++Index) {
    Reason = SendCSleep (SCP_SYNC_ULPOSC, mTargets[Index].Mhz | (mCodes[Index] << 16),
                         Index == 0 ? FIRST_SYNC_ACK_MS : SYNC_ACK_MS);
    if (Reason != 0) {
      mFlags |= (UINT32)(Index + 1U) << MTK_SCP_SYNC_INDEX_SHIFT;
      FailHeld (MTK_SCP_STEP_SYNC, Reason);
      return;
    }
  }
  mFlags |= MTK_SCP_FLAG_SYNCED;

  Step (MTK_SCP_STEP_RUNNING);
  Hold26M (FALSE);
  // Linux posts sensor READY before START_DONE. Its reply may be scheduled by
  // the newly running task, so retain the optional awake vote across the SMC.
  SensorVote = BeginSensorReady ();
  SmcLogged (SIP_TINYSYS_SCP, SCP_START_DONE, 0);
  if (SensorVote) {
    CollectSensorReady ();
    EndSensorReady ();
  }
  SmcLogged (SIP_SCP_DVFS, DVFS_RESOURCE_REQ, 0);
  mFlags |= MTK_SCP_FLAG_RUNNING;

  Step (MTK_SCP_STEP_SLEEP);
  Reason = SendCSleep (SCP_SLEEP_OFF, 0, SLEEP_ACK_MS);
  if (Reason != 0) { Fail (MTK_SCP_STEP_SLEEP, Reason); return; }
  mFlags |= MTK_SCP_FLAG_SLEEP_OFF;

  Step (MTK_SCP_STEP_DONE);
  // ACPI accepts the record only with the signature, written last.
  MemoryFence ();
  Rec (0x00, MTK_SCP_HANDOFF_SIGNATURE);
  WriteBackDataCacheRange ((VOID *)REC, MTK_SCP_HANDOFF_BYTES);
  DEBUG ((DEBUG_INFO, "T70 SCP: running, READY after %u ms\n", MmioRead32 (REC + 0x30)));
}


// A failed handoff must leave SNS0 absent. Export only status fields so
// Windows GetSystemFirmwareTable can still diagnose the failed stage.
typedef struct {
  EFI_ACPI_DESCRIPTION_HEADER Header;
  UINT32 Step;
  INT32  Status;
  UINT32 Flags;
  UINT32 ReadyMs;
  UINT32 SmcResult;
} T70_SCP_STATUS;

typedef struct {
  EFI_ACPI_DESCRIPTION_HEADER Header;
  SCP_OPTICAL_STATUS Data;
} T70_SCP_OPTICAL_STATUS;

STATIC VOID
PublishStatus (VOID)
{
  EFI_ACPI_TABLE_PROTOCOL *Acpi;
  UINTN Key;
  T70_SCP_STATUS Table = {
    { SIGNATURE_32 ('T','7','S','C'), sizeof (T70_SCP_STATUS), 1, 0,
      { 'T','7','0','P','R','O' }, SIGNATURE_64 ('T','7','0','S','C','P','0','1'), 1,
      SIGNATURE_32 ('T','7','0','P'), 1 },
    0, 0, 0, 0, 0
  };
  if (EFI_ERROR (gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&Acpi)) ||
      Acpi == NULL) return;
  Table.Step = MmioRead32 (REC + 0x0C);
  Table.Status = (INT32)MmioRead32 (REC + 0x10);
  Table.Flags = MmioRead32 (REC + 0x08);
  Table.ReadyMs = MmioRead32 (REC + 0x30);
  Table.SmcResult = MmioRead32 (REC + 0x38);
  // InstallAcpiTable copies the table and computes its checksum.
  if (EFI_ERROR (Acpi->InstallAcpiTable (Acpi, &Table, sizeof (Table), &Key))) {
    DEBUG ((DEBUG_WARN, "T70 SCP: status table unavailable\n"));
  }
}

STATIC VOID
PublishOpticalStatus (VOID)
{
  EFI_ACPI_TABLE_PROTOCOL *Acpi;
  UINTN Key;
  T70_SCP_OPTICAL_STATUS Optical = {
    { SIGNATURE_32 ('T','7','S','O'), sizeof (T70_SCP_OPTICAL_STATUS), 4, 0,
      { 'T','7','0','P','R','O' }, SIGNATURE_64 ('T','7','0','O','P','T','0','1'), 1,
      SIGNATURE_32 ('T','7','0','P'), 1 },
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
  };

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&Acpi)) ||
      Acpi == NULL) return;
  Optical.Data = mOptical;
  if (EFI_ERROR (Acpi->InstallAcpiTable (Acpi, &Optical, sizeof (Optical), &Key))) {
    DEBUG ((DEBUG_WARN, "T70 SCP: optical status table unavailable\n"));
  }
}

STATIC VOID EFIAPI
OpticalReadyToBoot (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Context;
  (VOID)gBS->CloseEvent (Event);
  // The two earlier snapshots share the startup lock. A final bounded
  // read here can see the sensor task's state after that window.
  if (AwakeRequestBounded (AWAKE_LOCK, BIT0, SCP_OPT_AWAKE_TRIES)) {
    mOptical.Flags |= OPT_LATE_SAMPLE;
    CaptureOpticalLog ();
    CaptureOpticalState ();
    FinishBootLogger (TRUE);
    (VOID)AwakeRequestBounded (AWAKE_UNLOCK, BIT1, SCP_OPT_AWAKE_TRIES);
  } else {
    FinishBootLogger (FALSE);
  }
  PublishOpticalStatus ();
}

EFI_STATUS EFIAPI
ScpBootDxeEntryPoint (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_EVENT Event;

  (VOID)ImageHandle;
  (VOID)SystemTable;
  // No previous boot's record may survive into this one.
  ZeroMem (&mOptical, sizeof (mOptical));
  mBootLogBase = 0;
  for (UINTN Offset = 0; Offset < MTK_SCP_HANDOFF_BYTES; Offset += 4U) Rec (Offset, 0);
  Rec (0x04, MTK_SCP_HANDOFF_VERSION | (MTK_SCP_HANDOFF_BYTES << 16));
  mFlags = 0;
  Step (MTK_SCP_STEP_MAP);
  Start ();
  PublishStatus ();
  if (!(mFlags & MTK_SCP_FLAG_SLEEP_OFF) ||
      EFI_ERROR (gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OpticalReadyToBoot,
                                     NULL, &gEfiEventReadyToBootGuid, &Event))) {
    FinishBootLogger (FALSE);
    PublishOpticalStatus ();
  }
  return EFI_SUCCESS;
}
