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
 * alert or fault byte. MTK_HUSB311_TYPEC_OPTION_RUNTIME adds FAULT_STATUS and
 * any VENDOR_ALERT bits with mask=value, ALERT_HIGH mask=value=02 and a masked
 * clear of BMC_CTRL bit 5. */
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
  /* MTK_HUSB311_TYPEC_OPTION_RUNTIME: faults cleared, and every FAULT_STATUS
   * bit seen. */
  MTK_HUSB311_U32 Faults;
  MTK_HUSB311_U8 FaultBits;
  /* The observation that ended the last probe, taken before its cleanup
   * reads replace Diagnostic. Cleared when a probe begins. */
  MTK_HUSB311_TYPEC_DIAGNOSTIC ProbeAbort;
  /* RECEIVE_DETECT a PD layer runs with; zero while it does not. */
  MTK_HUSB311_U8 PdRx;
  /* VBUS from another supply is no reason to refuse: set by the accessory
   * probe and for an attached audio accessory, cleared back at idle. The
   * SC8989x boost must still be off. */
  MTK_HUSB311_U8 VbusExternal;
  /* Nonzero while the lease is a sink's (MtkHusb311TypecAcquireSink): the
   * role is never written, VBUS belongs to the source. */
  MTK_HUSB311_U8 Sink;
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
#define MTK_HUSB311_TYPEC_CC_PIN_BOTH         3U  // an accessory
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
#define MTK_HUSB311_TYPEC_FAULT_VCONN_OV_MASK 0x80U
#define MTK_HUSB311_TYPEC_BMC_DISCHARGE_MASK  0x20U
#define MTK_HUSB311_TYPEC_ALERT_FAULT_MASK    0x0200U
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
 * instead of refused. */
#define MTK_HUSB311_TYPEC_OPTION_VCONN        0x01U
/* RUNTIME: the owner runs the port the way the stock driver does. Latched
 * vendor alerts, FAULT_STATUS and ALERT.Fault bits are cleared as the stock
 * alert handler does (husb311_alert_status_clear, tcpci_alert_fault) and never
 * refuse a step or end an attachment; faults are counted. A source attachment
 * is judged by its own CC pin alone. */
#define MTK_HUSB311_TYPEC_OPTION_RUNTIME      0x02U
/* PD: a sink on CC2 also gets the plug orientation (stock set_polarity on
 * every attach) so the TCPC talks BMC on its pin, and MtkHusb311TypecSetPdRx
 * may hand message reception and the PD alert bits to a PD layer. */
#define MTK_HUSB311_TYPEC_OPTION_PD           0x04U
/* ACCESSORY: Ra on both pins (Audio Adapter Accessory) and Rd on both pins
 * (Debug Accessory) attach after the CC debounce with Rp kept on both pins,
 * as stock tcpci_typec typec_audio_acc_attached_entry and
 * typec_debug_acc_attached_entry (CONFIG_TYPEC_CAP_DBGACC). Neither gets
 * VCONN or a plug orientation; the attached pin is
 * MTK_HUSB311_TYPEC_CC_PIN_BOTH. The source checks then hold both pins at
 * that termination, the stock typec_is_cc_attach rule for those states.
 * MtkHusb311TypecBeginAccessoryProbe also finds an audio accessory while
 * VBUS from another supply is present: stock attaches Ra on both pins
 * whatever VBUS does and then sinks it (CONFIG_TYPEC_CAP_AUDIO_ACC_SINK_VBUS). */
#define MTK_HUSB311_TYPEC_OPTION_ACCESSORY    0x08U

/* RECEIVE_DETECT for a PD layer: SOP and Hard Reset, plus SOP' while this
 * port is the VCONN source, or Hard Reset alone (stock PD_RX_CAP_PE_*). */
#define MTK_HUSB311_TYPEC_RX_PD_SOP           0x21U
#define MTK_HUSB311_TYPEC_RX_PD_SOP_CABLE     0x23U
#define MTK_HUSB311_TYPEC_RX_PD_HARD_RESET    0x20U
/* ALERT bits a PD layer owns: RX status, received Hard Reset, the transmit
 * results and RX buffer overflow. */
#define MTK_HUSB311_TYPEC_ALERT_PD_MASK       0x047CU

#define MTK_HUSB311_TYPEC_PARTNER_NONE        0U  // open
#define MTK_HUSB311_TYPEC_PARTNER_SINK        1U  // Rd and open
#define MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK  2U  // Rd and Ra
#define MTK_HUSB311_TYPEC_PARTNER_CABLE       3U  // Ra and open
#define MTK_HUSB311_TYPEC_PARTNER_AUDIO       4U  // Ra and Ra
#define MTK_HUSB311_TYPEC_PARTNER_DEBUG       5U  // Rd and Rd
#define MTK_HUSB311_TYPEC_PARTNER_LOOKING     6U  // CC status not valid yet
#define MTK_HUSB311_TYPEC_PARTNER_SOURCE      7U  // Rp on one pin of the sink presentation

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

/* Turn VCONN back on for the owned Rd+Ra source after StopVconn (PD hard
 * reset recovery, VCONN_Swap back to this port): VCONN and auto idle off,
 * then the VCONN source checks (steps 17 and 18). */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecResumeVconn(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

/* With MTK_HUSB311_TYPEC_OPTION_PD, the Rp level of the owned source for PD
 * 3.0 collision avoidance (stock pd_set_sink_tx): MTK_HUSB311_TYPEC_RP_DEFAULT,
 * MTK_HUSB311_TYPEC_RP_1500 (SinkTxNG) or MTK_HUSB311_TYPEC_RP_3000
 * (SinkTxOk), written to the ROLE_CONTROL level field only. The CC fields stay
 * as the probe set them, the source checks hold the level this sets, and the
 * cleanup gives the level found at the probe back. A sink or an Rd+Ra partner
 * only; an accessory keeps the default level. */
#define MTK_HUSB311_TYPEC_RP_DEFAULT          0U
#define MTK_HUSB311_TYPEC_RP_1500             1U
#define MTK_HUSB311_TYPEC_RP_3000             2U

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetSourceRp(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token,
  MTK_HUSB311_U8 Level
  );

/* The sink presentation: Rd on both CC pins, no DRP toggling. */
#define MTK_HUSB311_TYPEC_ROLE_SINK           0x0AU

/* With MTK_HUSB311_TYPEC_OPTION_PD, a lease for PD as a sink (stock
 * typec_sink_attach_entry, then the PD sink policy): the sink presentation
 * with a source's Rp on exactly one CC pin and VBUS present. The plug
 * orientation goes to that pin and the header roles to sink and UFP. The role
 * is checked and never written; VBUS belongs to the source, and the cleanup
 * (MtkHusb311TypecStepCleanup or MtkHusb311TypecReleaseSource) gives back
 * only the fields the lease took, without waiting for 0 V. The SC8989x boost
 * must be off. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecAcquireSink(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN *Token
  );

/* While a sink lease is held: the role is still the sink presentation and
 * RECEIVE_DETECT is what the lease set (or zero after a Hard Reset). Only the
 * attached pin is judged, as in stock typec_get_cc_res. RpLevel receives its
 * CC_STATUS as a sink reads it: 0 open, 1 default, 2 1.5 A, 3 3.0 A
 * (SinkTxOk). */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecValidateSink(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token,
  MTK_HUSB311_U8 *RpLevel
  );

/* With MTK_HUSB311_TYPEC_OPTION_PD, PR_Swap of an owned source (stock
 * pe_prs_src_snk_assert_rd_entry): once the boost is off, Rd goes on the
 * attached CC pin, and on the other pin too unless VCONN is on there. The
 * lease is then a sink's (MtkHusb311TypecValidateSink); VCONN stays as it
 * was, and the cleanup gives the role found at the probe back without
 * opening it first. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPresentSink(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

/* Turn a DFP sink into the new source after the previous source withdrew
 * VBUS. The power provider still checks fresh Rd and vSafe0V before boost. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPresentSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

/* Apply VCONN to the unused pin or turn it off, preserving PD orientation. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetPdVconn(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token,
  int Enable
  );

/* Error recovery after stopping RX. The caller holds Open/Open before release. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecOpenSink(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  );

/* With MTK_HUSB311_TYPEC_OPTION_PD, the MESSAGE_HEADER_INFO roles the TCPC's
 * GoodCRC carries. A source lease keeps source and DFP; a sink lease is a
 * sink and either UFP or DFP (after a DR_Swap). PowerRole and DataRole are 0
 * or 1, as the PD header has them. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetPdRoles(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token,
  MTK_HUSB311_U8 PowerRole,
  MTK_HUSB311_U8 DataRole
  );

/* With MTK_HUSB311_TYPEC_OPTION_PD, set RECEIVE_DETECT of the owned source
 * or sink lease to Rx (0 or MTK_HUSB311_TYPEC_RX_PD_*)
 * and read it back. While it is nonzero the PD alert bits and transmit
 * results belong to the caller; a TCPC that cleared RECEIVE_DETECT on a Hard
 * Reset is accepted. Setting zero takes the transmit results found then as
 * the new baseline: clear the PD alert bits first. */
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetPdRx(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token,
  MTK_HUSB311_U8 Rx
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

// The same probe with VBUS from another supply present (OPTION_ACCESSORY):
// only an audio accessory attaches; anything else ends it as a timeout.
// Poll it with MtkHusb311TypecPollSourceProbe.
MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecBeginAccessoryProbe(MTK_HUSB311_TYPEC_CORE *Core);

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
