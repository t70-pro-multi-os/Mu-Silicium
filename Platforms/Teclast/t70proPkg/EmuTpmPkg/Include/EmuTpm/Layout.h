/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared memory layout of the firmware TPM. Plain C so firmware, host tests
 * and the Windows NV helper use the same numbers. The ACPI tables repeat the
 * addresses; Tests/check-layout.py keeps both in step.
 *
 * The region is reserved, non-cacheable RAM. Windows maps it as device
 * memory, so every access must be naturally aligned (see EmuTpmIo).
 */
#ifndef EMU_TPM_LAYOUT_H_
#define EMU_TPM_LAYOUT_H_

#define EMU_TPM_REGION_BASE      0x43F5F000ULL
#define EMU_TPM_REGION_SIZE      0x00020000U

/* Start method 2 control area (TPM2 table "Address of CRB Control Area"). */
#define EMU_TPM_CRB_OFFSET       0x0000U
#define EMU_TPM_CMD_OFFSET       0x1000U
#define EMU_TPM_RSP_OFFSET       0x2000U
#define EMU_TPM_BUFFER_SIZE      0x1000U
/* Words shared with ASL (PPI, MOR, notify) through a SystemMemory region. */
#define EMU_TPM_MAILBOX_OFFSET   0x3000U
#define EMU_TPM_MAILBOX_SIZE     0x1000U
/* Two RAM copies of the NV image; the Windows helper saves them to disk. */
#define EMU_TPM_SLOT_OFFSET      0x4000U
#define EMU_TPM_SLOT_SIZE        0x9000U
#define EMU_TPM_SLOT_COUNT       2U
#define EMU_TPM_SLOT_END         (EMU_TPM_SLOT_OFFSET + EMU_TPM_SLOT_COUNT * EMU_TPM_SLOT_SIZE)

/* Pages claimed by the ACPI devices (_CRS). They never overlap. */
#define EMU_TPM_DEVICE_CRS_OFFSET  EMU_TPM_CRB_OFFSET
#define EMU_TPM_DEVICE_CRS_SIZE    0x3000U
#define EMU_TPM_STORE_CRS_OFFSET   EMU_TPM_SLOT_OFFSET
#define EMU_TPM_STORE_CRS_SIZE     (EMU_TPM_SLOT_COUNT * EMU_TPM_SLOT_SIZE)

/* Microsoft start method 2 control area. */
#define EMU_TPM_CRB_RESERVED     0x00U
#define EMU_TPM_CRB_ERROR        0x04U
#define EMU_TPM_CRB_CANCEL       0x08U
#define EMU_TPM_CRB_START        0x0CU
#define EMU_TPM_CRB_INTERRUPT    0x10U
#define EMU_TPM_CRB_CMD_SIZE     0x18U
#define EMU_TPM_CRB_CMD_LOW      0x1CU
#define EMU_TPM_CRB_CMD_HIGH     0x20U
#define EMU_TPM_CRB_RSP_SIZE     0x24U
#define EMU_TPM_CRB_RSP_LOW      0x28U
#define EMU_TPM_CRB_RSP_HIGH     0x2CU

/* Mailbox words (offsets inside the mailbox page). */
#define EMU_TPM_MB_SIGNATURE     0x00U  /* EMU_TPM_MB_MAGIC once firmware is ready */
#define EMU_TPM_MB_VERSION       0x04U
#define EMU_TPM_MB_PPI_REQUEST   0x08U  /* pending operation, written by _DSM */
#define EMU_TPM_MB_PPI_PARAMETER 0x0CU
#define EMU_TPM_MB_PPI_LAST      0x10U  /* last operation run by firmware */
#define EMU_TPM_MB_PPI_RESPONSE  0x14U
#define EMU_TPM_MB_MOR           0x18U
#define EMU_TPM_MB_NOTIFY        0x1CU  /* set after an NV commit, cleared by ASL */
#define EMU_TPM_MB_STATE         0x20U  /* EMU_TPM_STATE_* */
#define EMU_TPM_MB_LAST_STATUS   0x24U  /* last handler status (diagnostic) */
#define EMU_TPM_MB_SEQUENCE_LOW  0x28U  /* sequence of the newest RAM slot */
#define EMU_TPM_MB_SEQUENCE_HIGH 0x2CU
#define EMU_TPM_MB_COMMANDS      0x30U  /* commands run since power-on */
#define EMU_TPM_MB_LOAD_SOURCE   0x34U  /* EMU_TPM_SOURCE_* chosen at boot */
#define EMU_TPM_MB_ENTROPY       0x38U  /* bit 0 secure RNG used, bit 1 jitter fallback used */

#define EMU_TPM_MB_MAGIC         0x424D5445U  /* "ETMB" */
#define EMU_TPM_MB_LAYOUT        1U

#define EMU_TPM_STATE_OFF        0U
#define EMU_TPM_STATE_READY      1U
#define EMU_TPM_STATE_FAILURE    2U  /* engine failure mode; commands answer failure */
#define EMU_TPM_STATE_STOPPED    3U  /* runtime refused (see EmuTpmRuntimeDxe) */

#define EMU_TPM_SOURCE_NONE      0U  /* manufactured: no valid store was found */
#define EMU_TPM_SOURCE_RAM       1U  /* RAM slot kept across a warm restart */
#define EMU_TPM_SOURCE_DISK      2U  /* ESP file */

/* PRM handlers exported by EmuTpmRuntimeDxe (ACPI invokes them by GUID). */
#define EMU_TPM_PRM_START_GUID_STR "1503a67c-19a3-4a57-b3c3-c5daa3ce1071"
#define EMU_TPM_PRM_START_GUID \
  { 0x1503a67c, 0x19a3, 0x4a57, { 0xb3, 0xc3, 0xc5, 0xda, 0xa3, 0xce, 0x10, 0x71 } }
#define EMU_TPM_PRM_SYNC_GUID_STR "9488426a-ddd2-4799-a513-bf7cb1f98652"
#define EMU_TPM_PRM_SYNC_GUID \
  { 0x9488426a, 0xddd2, 0x4799, { 0xa5, 0x13, 0xbf, 0x7c, 0xb1, 0xf9, 0x86, 0x52 } }

#endif
