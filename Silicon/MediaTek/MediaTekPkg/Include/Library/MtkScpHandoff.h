/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef T70_MTK_SCP_HANDOFF_H
#define T70_MTK_SCP_HANDOFF_H

#include <stdint.h>

/*
 * SCP (tinysys sensor hub) state published by ScpBootDxe for ACPI.
 *
 * Stock LK loads the SCP image and adds /reserved-memory
 * "mediatek,reserve-memory-scp_share"; the stock kernel (scp.ko) releases the
 * SCP from reset and completes its start-up. Without that kernel, firmware
 * replays the same AP-side sequence and records here what it reached and
 * where the sensor hub's shared-memory payloads lie. SNS0 (Sensors.asl)
 * reports present only when every MTK_SCP_HANDOFF_REQUIRED flag is set, and
 * builds its memory resources from DataBase/AuxBase.
 *
 * Slot 0x43F7F6C0..0x43F7F6FF of the reserved boot handoff page.
 * Neighbours: GPU 0x500-0x55F, 0x800 block.
 */
#define MTK_SCP_HANDOFF_ADDRESS UINT64_C(0x43f7f6c0)
#define MTK_SCP_HANDOFF_BYTES 0x40U
#define MTK_SCP_HANDOFF_SIGNATURE 0x48504353U /* "SCPH" */
#define MTK_SCP_HANDOFF_VERSION 1U

/* Flags: each bit is set only after its step completed. */
#define MTK_SCP_FLAG_TABLE      (1U << 0)  /* LK share memory and scp-mem-tbl valid */
#define MTK_SCP_FLAG_CALIBRATED (1U << 1)  /* ULPOSC2 codes for 250/330/400 MHz */
#define MTK_SCP_FLAG_MPU        (1U << 2)  /* EMI MPU region 7 opened for the SCP */
#define MTK_SCP_FLAG_RELEASED   (1U << 3)  /* reset released through the secure monitor */
#define MTK_SCP_FLAG_READY      (1U << 4)  /* SCP sent its READY IPI */
#define MTK_SCP_FLAG_SYNCED     (1U << 5)  /* ULPOSC codes acknowledged by the SCP */
#define MTK_SCP_FLAG_RUNNING    (1U << 6)  /* 26 MHz hold dropped, start-up SMCs done */
#define MTK_SCP_FLAG_SLEEP_OFF  (1U << 7)  /* SCP sleep disabled and acknowledged */
#define MTK_SCP_HANDOFF_REQUIRED 0xFFU
#define MTK_SCP_FLAG_SENSOR_READY_SENT (1U << 11) /* optional mailbox-2 READY notify posted */
#define MTK_SCP_FLAG_SENSOR_READY      (1U << 12) /* CRC-valid mailbox-2 READY reply received */

/* Failure-only T7SC diagnostics. Bits 9:8 identify the failing calibration
 * command (1/2/3 = 250/330/400 MHz, 0 = unspecified). On a timeout bit 10 indicates
 * that the AP-to-SCP request was still pending at the deadline. */
#define MTK_SCP_SYNC_INDEX_SHIFT 8U
#define MTK_SCP_FLAG_TX_PENDING (1U << 10)

/* Steps, recorded in Step; on failure Status holds a negative reason. */
#define MTK_SCP_STEP_MAP        1U
#define MTK_SCP_STEP_TABLE      2U
#define MTK_SCP_STEP_IMAGE      3U
#define MTK_SCP_STEP_CALIBRATE  4U
#define MTK_SCP_STEP_RESOURCE   5U
#define MTK_SCP_STEP_MPU        6U
#define MTK_SCP_STEP_RELEASE    7U
#define MTK_SCP_STEP_READY      8U
#define MTK_SCP_STEP_SYNC       9U
#define MTK_SCP_STEP_RUNNING    10U
#define MTK_SCP_STEP_SLEEP      11U
#define MTK_SCP_STEP_DONE       12U
#define MTK_SCP_STEP_POWER      13U  /* before calibration; preserve existing step IDs */

/*
 * Stock scp-mem-tbl (all alignments 0), after the 0x200000 secure-dump area:
 * id 2 sensor data at +0x2CA700 (0x100000); ids 8..12 (super data 0x10000,
 * list 0x1000, debug 0x2000, custom write 0x100, custom read 0x100) are
 * contiguous from +0x76D800 and published as one auxiliary window.
 */
#define MTK_SCP_DATA_BYTES 0x100000U
#define MTK_SCP_AUX_BYTES 0x13200U
#define MTK_SCP_AUX_SUPER 0x0U
#define MTK_SCP_AUX_LIST 0x10000U
#define MTK_SCP_AUX_DEBUG 0x11000U
#define MTK_SCP_AUX_CUSTOM_W 0x13000U
#define MTK_SCP_AUX_CUSTOM_R 0x13100U

typedef struct {
  uint32_t Signature;   /* 0x00, written last */
  uint16_t Version;     /* 0x04 */
  uint16_t Bytes;       /* 0x06 */
  uint32_t Flags;       /* 0x08 */
  uint32_t Step;        /* 0x0C last step reached, or the step that failed */
  int32_t Status;       /* 0x10 0, or negative reason for Step */
  uint32_t ShareBase;   /* 0x14 LK scp_share reserved memory */
  uint32_t ShareBytes;  /* 0x18 */
  uint32_t DataBase;    /* 0x1C id 2 */
  uint32_t DataBytes;   /* 0x20 */
  uint32_t AuxBase;     /* 0x24 ids 8..12 */
  uint32_t AuxBytes;    /* 0x28 */
  uint32_t UlposcCodes; /* 0x2C [6:0] 250, [14:8] 330, [22:16] 400 MHz */
  uint32_t ReadyMs;     /* 0x30 reset release to READY */
  uint32_t ReadyValue;  /* 0x34 READY IPI word */
  uint32_t SmcResult;   /* 0x38 a0 of the SMC that failed */
  uint32_t Reserved;    /* 0x3C */
} MTK_SCP_HANDOFF;

typedef char T70_SCP_HANDOFF_SIZE_CHECK[(sizeof (MTK_SCP_HANDOFF) == MTK_SCP_HANDOFF_BYTES) ? 1 : -1];

#endif
