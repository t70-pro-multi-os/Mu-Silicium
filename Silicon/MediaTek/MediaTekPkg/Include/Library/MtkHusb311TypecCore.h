// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_HUSB311_TYPEC_CORE_H
#define MTK_HUSB311_TYPEC_CORE_H

typedef unsigned char      MTK_HUSB311_U8;
typedef unsigned short     MTK_HUSB311_U16;
typedef unsigned int       MTK_HUSB311_U32;
typedef unsigned long long MTK_HUSB311_TOKEN;

typedef enum {
  MtkHusb311TypecSuccess = 0,
  MtkHusb311TypecInvalid,
  MtkHusb311TypecNotReady,
  MtkHusb311TypecIoError,
  MtkHusb311TypecConflict,
  MtkHusb311TypecTimeout,
  MtkHusb311TypecBusy,
  MtkHusb311TypecStaleToken,
  MtkHusb311TypecQuarantined,
  MtkHusb311TypecPending
} MTK_HUSB311_TYPEC_STATUS;

typedef struct {
  /* Fresh board state; MUSB session is the raw DEVCTL register value. */
  MTK_HUSB311_U8 PowerBusLeaseHeld;
  MTK_HUSB311_U8 TcpcInitialized;
  MTK_HUSB311_U8 CcDetectionEnabled;
  MTK_HUSB311_U8 ScBoostEnabled;
  MTK_HUSB311_U8 HusbVbusSafe0V;
  MTK_HUSB311_U8 MusbDevCtl;
  MTK_HUSB311_U8 MusbControllerIdle;
  /* An independent board mux already owns the controller role. */
  MTK_HUSB311_U8 IndependentControllerRole;
} MTK_HUSB311_TYPEC_GUARDS;

typedef MTK_HUSB311_TYPEC_STATUS (*MTK_HUSB311_TYPEC_READ_REGISTERS)(
  void *Context,
  MTK_HUSB311_U8 FirstRegister,
  MTK_HUSB311_U8 Length,
  MTK_HUSB311_U8 *Bytes
  );

/* ROLE/RX/HEADER use masked updates. VENDOR_ALERT accepts mask=value=02 (and,
 * during MtkHusb311TypecPowerUp only, mask FF like ALERT, ALERT_HIGH and
 * FAULT_STATUS): write the literal W1C value, never a read/modify/write of an
 * alert or fault byte. */
typedef MTK_HUSB311_TYPEC_STATUS (*MTK_HUSB311_TYPEC_UPDATE_REGISTER)(
  void *Context,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Value
  );

typedef MTK_HUSB311_TYPEC_STATUS (*MTK_HUSB311_TYPEC_DELAY_MS)(
  void *Context,
  MTK_HUSB311_U32 Milliseconds
  );

typedef MTK_HUSB311_TYPEC_STATUS (*MTK_HUSB311_TYPEC_READ_GUARDS)(
  void *Context,
  MTK_HUSB311_TYPEC_GUARDS *Guards
  );

typedef struct {
  void *Context;
  MTK_HUSB311_TYPEC_READ_REGISTERS ReadRegisters;
  MTK_HUSB311_TYPEC_UPDATE_REGISTER UpdateRegister;
  MTK_HUSB311_TYPEC_DELAY_MS DelayMs;
  MTK_HUSB311_TYPEC_READ_GUARDS ReadGuards;
} MTK_HUSB311_TYPEC_IO;

typedef enum {
  MtkHusb311TypecStateUninitialized = 0,
  MtkHusb311TypecStateIdle,
  MtkHusb311TypecStatePreparing,
  MtkHusb311TypecStateOwned,
  MtkHusb311TypecStateCleaning,
  MtkHusb311TypecStateQuarantined
} MTK_HUSB311_TYPEC_STATE;

/* Read observations only; the first failed acquire is retained through cleanup.
 * Step: 1 guards, 2 identity, 3 voltage, 4 control, 5 fault, 6 alert,
 * 7 saved fields, 8 RX stop, 9 CC open, 10 quiet, 11 Rp, 12 attach,
 * 13 header, 14 final validation; with a VCONN partner then 15 plug
 * orientation, 16 Ra pin open, 17 VCONN on, 18 VCONN validation, and 19 when
 * VCONN is turned off again. Register is the rejected observation when
 * identified, otherwise the last attempted read. Length zero means no read.
 * GuardFlags records seven fresh conditions; FF means the callback failed. */
typedef struct {
  MTK_HUSB311_U8 Step;
  MTK_HUSB311_U8 Register;
  MTK_HUSB311_U8 Length;
  MTK_HUSB311_U8 GuardFlags;
  MTK_HUSB311_U16 Value;
  MTK_HUSB311_U8 OpenAttempts;
  MTK_HUSB311_U8 OpenWriteStatus;
  MTK_HUSB311_TYPEC_STATUS ReadStatus;
  MTK_HUSB311_TYPEC_STATUS Status;
} MTK_HUSB311_TYPEC_DIAGNOSTIC;

typedef struct {
  /* Initialize once after zero-initialization; repeat calls are rejected. */
  MTK_HUSB311_U32 Signature;
  MTK_HUSB311_TYPEC_IO Io;
  MTK_HUSB311_TYPEC_STATE State;
  MTK_HUSB311_U8 OriginalRoleControl;
  MTK_HUSB311_U8 OriginalRxDetect;
  MTK_HUSB311_U8 OriginalMessageHeader;
  MTK_HUSB311_U8 ExpectedRoleControl;
  MTK_HUSB311_U8 ExpectedRxDetect;
  MTK_HUSB311_U8 ExpectedMessageHeader;
  MTK_HUSB311_U8 RoleOwnedMask;
  MTK_HUSB311_U8 OwnedFields;
  MTK_HUSB311_U8 AttachedCcPin;
  MTK_HUSB311_U8 ConflictActive;
  MTK_HUSB311_U8 ConflictRegister;
  MTK_HUSB311_U8 ConflictMask;
  MTK_HUSB311_U8 ConflictExpected;
  MTK_HUSB311_U8 ConflictTarget;
  MTK_HUSB311_U8 ConflictField;
  MTK_HUSB311_U8 ConflictRoleMask;
  MTK_HUSB311_U8 ConflictWriteAttempted;
  MTK_HUSB311_U8 ConflictRestoring;
  MTK_HUSB311_TYPEC_STATUS LastError;
  MTK_HUSB311_U16 TxResultBaseline;
  MTK_HUSB311_U16 ProbeElapsedMs;
  MTK_HUSB311_U16 ProbeStableMs;
  MTK_HUSB311_U8 ProbeCcPin;
  MTK_HUSB311_U8 ProbeWaitingForAttach;
  MTK_HUSB311_TYPEC_STATUS ProbeFailure;
  MTK_HUSB311_TYPEC_STATUS CleanupFirstError;
  MTK_HUSB311_U16 CleanupTxResult;
  MTK_HUSB311_U16 CleanupElapsedMs;
  MTK_HUSB311_U16 CleanupQuietMs;
  MTK_HUSB311_TOKEN TokenCounter;
  MTK_HUSB311_TOKEN ActiveToken;
  MTK_HUSB311_TYPEC_DIAGNOSTIC Diagnostic;
  MTK_HUSB311_TYPEC_DIAGNOSTIC FirstFailure;
  /* MtkHusb311TypecPowerUp: last step reached (9 = done), its result, and the
   * POWER_STATUS and FAULT_STATUS found on entry (FF: not read). */
  MTK_HUSB311_U8 PowerUpStep;
  MTK_HUSB311_TYPEC_STATUS PowerUpStatus;
  MTK_HUSB311_U8 PowerUpEntryPower;
  MTK_HUSB311_U8 PowerUpEntryFault;
  /* MTK_HUSB311_TYPEC_OPTION_* (MtkHusb311TypecSetOptions); zero keeps the
   * sink-only source: one Rd and an open pin, nothing else. */
  MTK_HUSB311_U8 Options;
  /* MTK_HUSB311_TYPEC_PARTNER_* the last attach sample saw, its CC_STATUS,
   * and the partner the owned source serves. */
  MTK_HUSB311_U8 ProbePartner;
  MTK_HUSB311_U8 ProbeCcStatus;
  MTK_HUSB311_U8 Partner;
  /* TCPC_CONTROL plug orientation, POWER_CONTROL VCONN and IDLE_CTRL auto
   * idle: the fields a VCONN source owns, like the role, RX and header. */
  MTK_HUSB311_U8 OriginalTcpcControl;
  MTK_HUSB311_U8 OriginalPowerControl;
  MTK_HUSB311_U8 OriginalIdleControl;
  MTK_HUSB311_U8 ExpectedTcpcControl;
  MTK_HUSB311_U8 ExpectedPowerControl;
  MTK_HUSB311_U8 ExpectedIdleControl;
  /* VCONN over-current faults found latched when VCONN was turned off. */
  MTK_HUSB311_U8 VconnFaults;
  /* The observation that ended the last probe, taken before its cleanup
   * reads replace Diagnostic. Cleared when a probe begins. */
  MTK_HUSB311_TYPEC_DIAGNOSTIC ProbeAbort;
} MTK_HUSB311_TYPEC_CORE;

#define MTK_HUSB311_TYPEC_REG_VENDOR_ID       0x00U
#define MTK_HUSB311_TYPEC_REG_DEVICE_ID       0x02U
#define MTK_HUSB311_TYPEC_REG_ALERT           0x10U
#define MTK_HUSB311_TYPEC_REG_TCPC_CONTROL    0x19U
#define MTK_HUSB311_TYPEC_REG_ROLE_CONTROL    0x1AU
#define MTK_HUSB311_TYPEC_REG_POWER_CONTROL   0x1CU
#define MTK_HUSB311_TYPEC_REG_CC_STATUS       0x1DU
#define MTK_HUSB311_TYPEC_REG_POWER_STATUS    0x1EU
#define MTK_HUSB311_TYPEC_REG_FAULT_STATUS    0x1FU
#define MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER  0x2EU
#define MTK_HUSB311_TYPEC_REG_RX_DETECT       0x2FU
#define MTK_HUSB311_TYPEC_REG_VENDOR_STATUS  0x97U
#define MTK_HUSB311_TYPEC_REG_ALERT_HIGH      0x11U
#define MTK_HUSB311_TYPEC_REG_COMMAND         0x23U
#define MTK_HUSB311_TYPEC_REG_BMC_CTRL        0x90U
#define MTK_HUSB311_TYPEC_REG_VCONN_CLIMITEN  0x95U
#define MTK_HUSB311_TYPEC_REG_IDLE_CTRL       0x9BU
#define MTK_HUSB311_TYPEC_REG_TTCPC_FILTER    0xA1U

/* The operating state the stock driver gives the chip when it starts it
 * (tcpc_husb311.c husb311_tcpc_init and husb311_set_low_power_mode(false),
 * built with CONFIG_USB_PD_REV30). */
#define MTK_HUSB311_TYPEC_BMC_RUN             0x07U  // bandgap, VBUS detection, oscillator
#define MTK_HUSB311_TYPEC_IDLE_RUN            0x38U  // shipping off, ext. messages, auto idle, 6.4 ms
#define MTK_HUSB311_TYPEC_TTCPC_FILTER_RUN    0x0FU  // CC debounce 15 * 26.7 us
#define MTK_HUSB311_TYPEC_VCONN_CLIMIT_RUN    0x01U  // VCONN over-current limit on
#define MTK_HUSB311_TYPEC_CMD_ENABLE_VBUS_DETECT 0x33U
#define MTK_HUSB311_TYPEC_POWER_UNINIT_MASK   0x40U
#define MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK 0x08U
#define MTK_HUSB311_TYPEC_POWER_UP_POLLS      50U
#define MTK_HUSB311_TYPEC_POWER_UP_POLL_MS    2U

#define MTK_HUSB311_TYPEC_ALERT_ALLOWED_MASK  0x0003U
#define MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK 0x0070U
#define MTK_HUSB311_TYPEC_REG_VENDOR_ALERT    0x98U
#define MTK_HUSB311_TYPEC_ALERT_VBUS_80_MASK  0x02U
#define MTK_HUSB311_TYPEC_TCPC_BIST_MASK      0x02U
#define MTK_HUSB311_TYPEC_POWER_VCONN_MASK    0x01U
#define MTK_HUSB311_TYPEC_ROLE_DRP_MASK       0x40U
#define MTK_HUSB311_TYPEC_ROLE_CC_MASK        0x0FU
#define MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK  0x30U
#define MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK  0x80U
#define MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS    0x0FU
#define MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT  0x05U
#define MTK_HUSB311_TYPEC_HEADER_ROLE_MASK    0x09U
#define MTK_HUSB311_TYPEC_HEADER_DFP_SOURCE   0x09U
#define MTK_HUSB311_TYPEC_MUSB_SESSION_MASK  0x01U
#define MTK_HUSB311_TYPEC_CC_OPEN             0U
#define MTK_HUSB311_TYPEC_CC_RD               2U
#define MTK_HUSB311_TYPEC_CC_PIN_NONE         0U
#define MTK_HUSB311_TYPEC_CC_PIN_1            1U
#define MTK_HUSB311_TYPEC_CC_PIN_2            2U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_RX      0x01U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE    0x02U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER  0x04U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT  0x08U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN   0x10U
#define MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE    0x20U

#define MTK_HUSB311_TYPEC_CC_RA               1U
#define MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK    0x01U  // VCONN on CC1, CC2 carries the plug
#define MTK_HUSB311_TYPEC_IDLE_AUTO_MASK      0x08U
#define MTK_HUSB311_TYPEC_IDLE_VCONN          0x30U  // stock set_vconn(true): auto idle off
#define MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK 0x02U
/* Vendor alert events that only report a CC change: wake-up from auto idle
 * (bit 0) and Ra detach (bit 5). */
#define MTK_HUSB311_TYPEC_VENDOR_CC_EVENTS    0x21U
/* ROLE_CONTROL of a VCONN source: Rp (default level) on the Rd pin, the Ra
 * pin open for VCONN (stock husb311_set_cc in attached_src, mainline
 * tcpci_set_polarity). */
#define MTK_HUSB311_TYPEC_ROLE_VCONN_CC1      0x0DU  // Rd on CC1, VCONN on CC2
#define MTK_HUSB311_TYPEC_ROLE_VCONN_CC2      0x07U  // Rd on CC2, VCONN on CC1

/* Options. VCONN: an Rd+Ra partner (a powered cable or an alternate mode
 * adapter such as a USB-C dock) is a sink that also gets VCONN on its Ra pin,
 * turned on after the plug orientation and before VBUS, as the stock
 * tcpci_typec typec_source_attached_entry and mainline tcpm_src_attach do.
 * Ra alone (a cable with nothing at the far end), Ra+Ra (audio adapter
 * accessory) and Rd+Rd (debug accessory) are then seen and left unattached
 * instead of refused. CC_EVENTS: the CC event bits are cleared like VBUS_80
 * whenever the alert check finds them, so a presentation change never
 * refuses a step. */
#define MTK_HUSB311_TYPEC_OPTION_VCONN        0x01U
#define MTK_HUSB311_TYPEC_OPTION_CC_EVENTS    0x02U

#define MTK_HUSB311_TYPEC_PARTNER_NONE        0U  // open
#define MTK_HUSB311_TYPEC_PARTNER_SINK        1U  // Rd and open
#define MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK  2U  // Rd and Ra
#define MTK_HUSB311_TYPEC_PARTNER_CABLE       3U  // Ra and open
#define MTK_HUSB311_TYPEC_PARTNER_AUDIO       4U  // Ra and Ra
#define MTK_HUSB311_TYPEC_PARTNER_DEBUG       5U  // Rd and Rd
#define MTK_HUSB311_TYPEC_PARTNER_LOOKING     6U  // CC status not valid yet

#define MTK_HUSB311_TYPEC_ERROR_RECOVERY_MS   25U
#define MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS  200U
#define MTK_HUSB311_TYPEC_ATTACH_TIMEOUT_MS   5000U
#define MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS    5U
#define MTK_HUSB311_TYPEC_TX_QUIESCENCE_MS    100U
#define MTK_HUSB311_TYPEC_TX_QUIESCENCE_TIMEOUT_MS 1000U

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecInitialize(
  MTK_HUSB311_TYPEC_CORE *Core,
  const MTK_HUSB311_TYPEC_IO *Io
  );

/*
 * Bring the chip to the state the stock driver runs it in, from whatever the
 * last owner left: the stock driver parks it on shutdown and reboot
 * (husb311_tcpc_deinit: CC open, masks cleared, BMC_CTRL 0, so the analog
 * front end and VBUS detection are off; RT1711H-family drivers also reset
 * it, latching FAULT_STATUS and ALERT). Writes the front end, idle control,
 * CC filter and VCONN current limit, turns VCONN and BIST off, enables VBUS
 * detection, waits for the TCPC to report it initialised, and clears latched
 * fault and alert bits. No software reset (keeps the VBUS calibration the OS
 * wrote), no role, PD, discharge or VBUS command. Idle only; repeatable.
 * Uses UpdateRegister with Mask FF as a plain write; ALERT, ALERT_HIGH,
 * FAULT_STATUS and VENDOR_ALERT with Mask FF are write-one-to-clear and must
 * be written as given, without a read-modify-write.
 */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPowerUp(
  MTK_HUSB311_TYPEC_CORE *Core
  );

/* Set MTK_HUSB311_TYPEC_OPTION_* while idle. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetOptions(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Options
  );

/* Turn VCONN off for an owned source and give back auto idle, before the
 * source is released and as soon as VBUS is off (mainline tcpm_reset_port
 * order). A latched VCONN over-current fault is cleared once VCONN is off.
 * No guard is needed: it only removes power. Success when nothing is left
 * on; the release turns off whatever this could not. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecStopVconn(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecAcquireSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN *Token
  );

// A bounded open-CC probe for periodic discovery. Connected partners retain
// normal debounce and readiness checks; clean timeout restores owned state.
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecProbeSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN *Token
  );

// Advance an open-CC probe once per sample period while VBUS is off.
// Pending includes rollback. Drop the bus lease between samples, and poll
// until the probe returns its original failure or an ownership error.
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecBeginSourceProbe(MTK_HUSB311_TYPEC_CORE *Core);

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPollSourceProbe(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN *Token
  );

// Cancel a pending probe or release an owned source. From Pending, call
// again after one sample period with a new bus lease.
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecStepCleanup(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecCancelSourceProbe(MTK_HUSB311_TYPEC_CORE *Core);

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecValidateSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecReleaseSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecRetryCleanup(
  MTK_HUSB311_TYPEC_CORE *Core
  );

int
MtkHusb311TypecTokenActive(
  const MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

#endif
