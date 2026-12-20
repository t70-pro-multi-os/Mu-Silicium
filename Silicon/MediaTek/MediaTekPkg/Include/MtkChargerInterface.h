/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_CHARGER_INTERFACE_H
#define MTK_CHARGER_INTERFACE_H

/*
 * Kernel interface between the USB-C port driver (MtkUsb) and the single
 * owner of the SC89890H charger at \_SB.I2C6 0x6A (MtkBattery on \_SB.BAT0).
 *
 * The charger owner provides the interface and MtkUsb consumes it:
 *
 *  - ReportInput: MtkUsb reports what the port offers (attach, Rp level,
 *    PD fixed or PPS contract, hard reset, data lines in use, sourcing).
 *    It calls it on every change; the call is the change notification.
 *    The owner derives the input current, input voltage limit and charge
 *    current from it with the stock limits, and never draws more than the
 *    USB default (500 mA) from a source it cannot classify.
 *  - SetVbusSource: MtkUsb asks the owner to start or stop sourcing VBUS.
 *    The owner is the only driver that writes the charger registers and
 *    the charge-enable (GPIO48) and boost (GPIO86) pins. It runs the shared
 *    MtkSc8989xOtgCore (EnableCold, Adopt, Disable, RetryCleanup) with the
 *    stock profile (REG0A 0xC3) and its ordering and read-back. Charging is
 *    off for the whole time the core is not idle: the charging loop makes
 *    no charger write other than the watchdog kick then.
 *  - The HUSB311 stays MtkUsb's. While SetVbusSource runs, the owner calls
 *    back the client's ReadTcpc for every evidence sample the core takes,
 *    and ConfirmVbusOn once immediately before it sets OTG_CONFIG (REG03
 *    bit 5). Waiting for vSafe0V after the boost is off and restoring the
 *    sink presentation stay with MtkUsb.
 *
 * The Type-C worker discovers GUID_DEVINTERFACE_MTK_CHARGER independently
 * of the root hub. Open a remote target and query GUID_MTK_CHARGER_INTERFACE with
 * Size = sizeof(MTK_CHARGER_INTERFACE) and Version =
 * MTK_CHARGER_INTERFACE_VERSION. Hold the reference (Header.InterfaceReference
 * on query) until Unbind has returned; drop it with InterfaceDereference.
 * On target query-remove or remove-complete, Unbind first.
 *
 * Every function, and every client callback, runs at PASSIVE_LEVEL. The owner
 * serializes all calls. Every wait inside a call is bounded by BudgetMs (or
 * MTK_CHARGER_DEFAULT_BUDGET_MS); a call that runs out of budget leaves the
 * boost off or in the core's restore path and reports it.
 *
 * Only one client may be bound. A second Bind fails with STATUS_DEVICE_BUSY.
 * Unbind turns off a boost the client asked for (its callbacks must still
 * work during Unbind) and discards its last input report; the owner then
 * charges as for an unknown source (USB default current).
 *
 * If the owner started before any client and found a boost left on by an
 * earlier stage, it adopts it (MtkSc8989xOtgAdopt) and reports
 * MtkChargerVbusAdopted until the client calls SetVbusSource: TRUE keeps it,
 * FALSE turns it off.
 *
 * Without its charger resources (I2C 0x6A, GPIO48 and GPIO86 in BAT0 _CRS)
 * the owner returns STATUS_NOT_SUPPORTED from SetVbusSource and does not
 * write the charger at all. Only the older USB0 resource set has local
 * charger access. A TCPC-only USB0 never falls back to that path.
 */

#include <stdint.h>

#define MTK_CHARGER_INTERFACE_VERSION 1U
#define MTK_CHARGER_DEFAULT_BUDGET_MS 1000U

/* {78852E87-9BAC-47F4-A3C1-332817BD9EEC} */
#define MTK_CHARGER_DEVINTERFACE_GUID_INIT \
  {0x78852e87,0x9bac,0x47f4,{0xa3,0xc1,0x33,0x28,0x17,0xbd,0x9e,0xec}}
/* {49BB75D3-1F43-466C-B187-C07372F46BF8} */
#define MTK_CHARGER_INTERFACE_GUID_INIT \
  {0x49bb75d3,0x1f43,0x466c,{0xb1,0x87,0xc0,0x73,0x72,0xf4,0x6b,0xf8}}

/* What the port offers. MtkChargerInputNone also covers "we source VBUS". */
typedef enum {
  MtkChargerInputNone = 0,     /* nothing attached, or a sink we power */
  MtkChargerInputVbusOnly = 1, /* VBUS without a Type-C source seen (TCPC down) */
  MtkChargerInputTypec = 2,    /* a Type-C source, no explicit PD contract */
  MtkChargerInputPdFixed = 3,  /* explicit contract on a fixed PDO */
  MtkChargerInputPdPps = 4     /* explicit contract on a PPS APDO */
} MTK_CHARGER_INPUT_KIND;

/* Rp the source presents before a PD contract. Under a contract it is
 * MtkChargerRpNone: a PD 3.0 source then uses Rp for collision avoidance. */
typedef enum {
  MtkChargerRpNone = 0,
  MtkChargerRpDefault = 1,     /* USB default */
  MtkChargerRp1500 = 2,
  MtkChargerRp3000 = 3
} MTK_CHARGER_RP;

/* A BC1.2 result MtkUsb obtained itself. The owner can also run the
 * SC89890H detection, but only while MTK_CHARGER_INPUT_DATA_ACTIVE is clear. */
typedef enum {
  MtkChargerBc12Unknown = 0,
  MtkChargerBc12Sdp = 1,
  MtkChargerBc12Cdp = 2,
  MtkChargerBc12Dcp = 3,
  MtkChargerBc12NonStandard = 4
} MTK_CHARGER_BC12;

/* The port sources VBUS (after a successful SetVbusSource(TRUE)). */
#define MTK_CHARGER_INPUT_SOURCING      0x01U
/* D+/D- carry USB data (Type-C data, or the onboard hub and cover keyboard):
 * the owner must not run BC1.2 detection, which drives D+/D-. */
#define MTK_CHARGER_INPUT_DATA_ACTIVE   0x02U
/* PD hard reset or error recovery in progress: VBUS may drop to vSafe0V and
 * return. The owner drops to the USB default input current until a new
 * report clears the flag. */
#define MTK_CHARGER_INPUT_HARD_RESET    0x04U
/* The source PDO in use carries the unconstrained-power bit. */
#define MTK_CHARGER_INPUT_UNCONSTRAINED 0x08U
/* A PD request is sent and not yet accepted: hold the previous contract. */
#define MTK_CHARGER_INPUT_REQUESTING    0x10U
/* PR_Swap or sink error recovery: isolate the charger input synchronously.
 * Use only when QuerySinkPolicy advertised MTK_CHARGER_SINK_POLICY_SUSPEND. */
#define MTK_CHARGER_INPUT_SUSPEND_SINK  0x20U
/* Before connecting the USB device pull-up, require a synchronous charger
 * read-back for the current Type-C sink attachment. Use with DATA_ACTIVE
 * only when the provider advertises MTK_CHARGER_SINK_POLICY_CONFIRM_DATA_LINES.
 * Keep DATA_ACTIVE set until the port disconnects the pull-up. Verify CC,
 * VBUS and the USB mux independently before connecting, and
 * repeat this report after detach, provider restart or a role change. */
#define MTK_CHARGER_INPUT_CONFIRM_DATA_LINES 0x40U
/* The port must not wait for the owner: a PD answer is due within 24-30 ms.
 * A report without SUSPEND_SINK and CONFIRM_DATA_LINES that finds a charger
 * poll in progress is kept and recorded when the poll ends, and the call
 * returns STATUS_SUCCESS at once. The owner does not store this flag. Older
 * owners ignore it and wait. */
#define MTK_CHARGER_INPUT_NO_WAIT       0x80U

typedef struct {
  uint32_t Size;         /* sizeof(MTK_CHARGER_INPUT) */
  uint32_t Sequence;     /* MtkUsb increments it on every report */
  uint8_t Kind;          /* MTK_CHARGER_INPUT_KIND */
  uint8_t Rp;            /* MTK_CHARGER_RP */
  uint8_t Bc12;          /* MTK_CHARGER_BC12 */
  uint8_t Flags;         /* MTK_CHARGER_INPUT_* */
  /* PdFixed: PDO voltage. PdPps: requested output voltage. Otherwise 5000
   * with VBUS present, else 0. */
  uint32_t VoltageMv;
  /* PdFixed/PdPps: operating current of the accepted request (RDO).
   * Typec: the Rp current (500/1500/3000). Otherwise 0. */
  uint32_t CurrentMa;
  /* PdPps only: the APDO range. Zero otherwise. */
  uint32_t PpsMinMv;
  uint32_t PpsMaxMv;
  uint32_t PpsMaxMa;
} MTK_CHARGER_INPUT;

#define MTK_CHARGER_SINK_POLICY_SUSPEND            0x01U
#define MTK_CHARGER_SINK_POLICY_CONFIRM_DATA_LINES 0x02U

/* What the owner will accept from a PD source: the stock "pdc" limits.
 * MtkUsb picks the PDO and RDO within them. */
typedef struct {
  uint32_t Size;           /* sizeof(MTK_CHARGER_SINK_POLICY) */
  uint32_t MinVoltageMv;   /* lowest fixed PDO to use */
  uint32_t MaxVoltageMv;   /* highest fixed PDO to use */
  uint32_t MaxCurrentMa;   /* highest operating current to request */
  uint32_t MaxPowerMw;     /* highest operating power to request */
  uint8_t AllowPps;        /* nonzero if a PPS contract may be requested */
  uint8_t Features;        /* MTK_CHARGER_SINK_POLICY_*, zero in older owners */
  uint8_t Reserved[2];
} MTK_CHARGER_SINK_POLICY;

/* One fresh HUSB311 sample, the TCPC half of MTK_SC8989X_OTG_EVIDENCE. */
typedef struct {
  uint16_t VendorId;         /* regs 0x00-0x01, little-endian */
  uint16_t DeviceId;         /* regs 0x02-0x03, little-endian */
  uint8_t PowerStatus;       /* reg 0x1E */
  uint8_t VendorStatus97;    /* reg 0x97 */
  uint8_t CcStatus;          /* reg 0x1D */
  uint8_t RoleControl;       /* reg 0x1A */
  /* While VCONN is on (Alternate Mode Adapter, Rd+Ra): TCPC_CONTROL (reg
   * 0x19, bit 0 orientation) and POWER_CONTROL (reg 0x1C, bit 0 VCONN).
   * Zero while VCONN is off. The owner copies both into the core evidence. */
  uint8_t TcpcControl;
  uint8_t PowerControl;
  uint8_t Reserved[2];
} MTK_CHARGER_TCPC_EVIDENCE;

typedef enum {
  MtkChargerVbusOff = 0,
  MtkChargerVbusOn = 1,          /* REG03 OTG_CONFIG read back set */
  MtkChargerVbusAdopted = 2,     /* on, left by an earlier stage, not yet confirmed */
  MtkChargerVbusFaulted = 3      /* core quarantined: cleanup did not finish */
} MTK_CHARGER_VBUS_STATE;

/* Why the last change happened. */
typedef enum {
  MtkChargerVbusReasonNone = 0,
  MtkChargerVbusReasonRequest = 1,      /* SetVbusSource */
  MtkChargerVbusReasonUnbind = 2,
  MtkChargerVbusReasonBoostFault = 3,   /* REG0C BOOST_FAULT */
  MtkChargerVbusReasonChargerReset = 4, /* registers lost the owned values */
  MtkChargerVbusReasonOwnerStop = 5,    /* owner D0 exit or removal */
  MtkChargerVbusReasonBudget = 6        /* a bounded wait ran out */
} MTK_CHARGER_VBUS_REASON;

/* GPIO sample byte: level bit 0, direction bit 1, output latch bit 2,
 * mode bits 7:4 (the USB0.MOTP byte layout). */
typedef struct {
  uint32_t Size;           /* sizeof(MTK_CHARGER_VBUS_RESULT) */
  uint32_t Sequence;       /* increments on every boost state change */
  int32_t Status;          /* NTSTATUS of the call (or of the change) */
  uint8_t State;           /* MTK_CHARGER_VBUS_STATE */
  uint8_t Reason;          /* MTK_CHARGER_VBUS_REASON */
  uint8_t CoreStatus;      /* MTK_SC8989X_OTG_STATUS of the last core call */
  uint8_t CoreState;       /* MTK_SC8989X_OTG_STATE */
  uint8_t OwnedMask;       /* MTK_SC8989X_OTG_CORE.OwnedMask */
  uint8_t RestoredMask;    /* MTK_SC8989X_OTG_CORE.RestoredMask */
  uint8_t ScPartId;        /* REG14 */
  uint8_t ScReg00;
  uint8_t ScReg03;
  uint8_t ScReg0A;
  uint8_t ScReg0B;         /* VBUS_STAT/CHG_STAT/PG_STAT */
  uint8_t ScReg0C;         /* faults, as read (latched; read once per sample) */
  uint8_t Gpio48;
  uint8_t Gpio86;
  /* Formerly reserved, zero on older owners. QueryVbusSource requests
   * a fresh port read and ReportInput even if the offer did not change. */
  uint8_t InputRequired;
  /* In, for QueryVbusSource: MTK_CHARGER_QUERY_*. Zero in older clients
   * (formerly reserved); older owners ignore it. */
  uint8_t Request;
} MTK_CHARGER_VBUS_RESULT;

/* While a charger poll holds the owner, QueryVbusSource returns
 * STATUS_DEVICE_BUSY at once instead of waiting for it (up to about 100 ms
 * on the tablet, and a BC1.2 detection runs for up to 920 ms). */
#define MTK_CHARGER_QUERY_NO_WAIT 0x01U

/* Client callbacks, registered by Bind. Return 0 (STATUS_SUCCESS) or an
 * NTSTATUS error. They run in the caller's thread inside SetVbusSource or
 * Unbind and must not call back into the interface. */
typedef int32_t (*MTK_CHARGER_READ_TCPC)(
  void *Context, MTK_CHARGER_TCPC_EVIDENCE *Evidence);
/* Re-read the port right before the boost write: succeed only for the same
 * CcStatus and RoleControl the core started from, port ready and vSafe0V. */
typedef int32_t (*MTK_CHARGER_CONFIRM_VBUS_ON)(
  void *Context, uint8_t CcStatus, uint8_t RoleControl);
/* Optional. The owner stopped a boost by itself (REG0C boost fault, charger
 * register reset, owner stop). Called from an owner work item, never from
 * inside a client call; the client may call SetVbusSource or Unbind from it. */
typedef void (*MTK_CHARGER_VBUS_STOPPED)(
  void *Context, const MTK_CHARGER_VBUS_RESULT *Result);

typedef struct {
  uint32_t Size;                         /* sizeof(MTK_CHARGER_CLIENT) */
  void *Context;
  MTK_CHARGER_READ_TCPC ReadTcpc;        /* required */
  MTK_CHARGER_CONFIRM_VBUS_ON ConfirmVbusOn; /* required */
  MTK_CHARGER_VBUS_STOPPED VbusStopped;  /* optional */
} MTK_CHARGER_CLIENT;

#ifdef _WDMDDK_
static const GUID GUID_DEVINTERFACE_MTK_CHARGER = MTK_CHARGER_DEVINTERFACE_GUID_INIT;
static const GUID GUID_MTK_CHARGER_INTERFACE = MTK_CHARGER_INTERFACE_GUID_INIT;

typedef struct {
  INTERFACE Header;
  /* Register the client. Token identifies it in every later call. */
  NTSTATUS (NTAPI *Bind)(PVOID Context, const MTK_CHARGER_CLIENT *Client,
                         PULONGLONG Token);
  /* Detach the client even when stopping the boost fails. The provider
   * retains responsibility for incomplete hardware cleanup. */
  NTSTATUS (NTAPI *Unbind)(PVOID Context, ULONGLONG Token, ULONG BudgetMs);
  /* Change notification: the port's current offer. Charging limits are
   * applied asynchronously. SUSPEND_SINK and CONFIRM_DATA_LINES require
   * the advertised synchronous operation to succeed before recording it. */
  NTSTATUS (NTAPI *ReportInput)(PVOID Context, ULONGLONG Token,
                                const MTK_CHARGER_INPUT *Input);
  /* Start (EnableCold, or keep an adopted boost) or stop (Disable) the
   * boost. Result is filled on success and on failure. */
  NTSTATUS (NTAPI *SetVbusSource)(PVOID Context, ULONGLONG Token,
                                  BOOLEAN Enable, ULONG BudgetMs,
                                  MTK_CHARGER_VBUS_RESULT *Result);
  /* Fresh charger/pin sample. A detected boost fault triggers shutdown.
   * With MTK_CHARGER_QUERY_NO_WAIT in Result->Request it never waits. */
  NTSTATUS (NTAPI *QueryVbusSource)(PVOID Context, ULONGLONG Token,
                                    MTK_CHARGER_VBUS_RESULT *Result);
  /* The stock PD sink limits. Constant for the owner's lifetime. */
  NTSTATUS (NTAPI *QuerySinkPolicy)(PVOID Context,
                                    MTK_CHARGER_SINK_POLICY *Policy);
} MTK_CHARGER_INTERFACE;
#endif

#endif
