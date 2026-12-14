/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_TYPEC_ACCESSORY_INTERFACE_H
#define MTK_TYPEC_ACCESSORY_INTERFACE_H

/*
 * Kernel interface between the USB-C port driver (MtkUsb, the owner of the
 * HUSB311 TCPC) and the owner of the analog headset path: headset-lr-en
 * (GPIO46), headset-mic-sw (GPIO47), PMIC ACCDET_CON1 and the mic detection
 * that stock mt6358-accdet drives on TYPEC_ATTACHED_AUDIO.
 *
 * MtkUsb provides the interface and the headset owner consumes it. MtkUsb
 * only reports the Type-C accessory state. It never touches the headset
 * path, and an accessory never changes the USB data path.
 *
 * An Audio Adapter Accessory (Ra on both CC pins) attaches as stock
 * tcpci_typec does: Ra on both pins for the CC debounce (100-200 ms) while
 * Rp is presented, then Rp stays on both pins. There is no VCONN, and MtkUsb
 * never sources VBUS to it. It detaches once either CC pin has been open for
 * the CC debounce. If the accessory itself supplies VBUS (charge-through),
 * MTK_TYPEC_ACCESSORY_VBUS is set and the port sinks it at the USB default
 * current, as stock CONFIG_TYPEC_CAP_AUDIO_ACC_SINK_VBUS does.
 *
 * Discovery: register for GUID_DEVINTERFACE_MTK_TYPEC_ACCESSORY arrival,
 * open a remote I/O target on it and query GUID_MTK_TYPEC_ACCESSORY_INTERFACE
 * with Size = sizeof(MTK_TYPEC_ACCESSORY_INTERFACE) and Version =
 * MTK_TYPEC_ACCESSORY_INTERFACE_VERSION. Hold the reference
 * (Header.InterfaceReference on query) until Unregister has returned, then
 * drop it with InterfaceDereference. On target query-remove or
 * remove-complete, call Unregister first.
 *
 * Register, Unregister and QueryState run at PASSIVE_LEVEL. Only one client
 * may be registered; a second Register fails with STATUS_DEVICE_BUSY.
 *
 * StateChanged runs at PASSIVE_LEVEL from MtkUsb's Type-C worker, or from
 * its D0 exit once that worker has stopped, with no MtkUsb lock held. Calls
 * never overlap and come in Sequence order, one for every change after the
 * state Register returned. An attach is reported once the port presents the
 * accessory state. A detach is reported as soon as MtkUsb decides it,
 * before the port restores its sink presentation. The callback must return
 * within MTK_TYPEC_ACCESSORY_CALLBACK_MS. Longer work
 * (the mic level sample, for example) belongs in the owner's own work item.
 * The callback must not call Register or Unregister. It may call QueryState.
 * MtkUsb records every callback that overruns. Ignore a state whose Sequence
 * is not newer than the last one seen. A state returned by QueryState can
 * race with a callback.
 *
 * Unregister waits at most BudgetMs for a running callback to return. It
 * returns STATUS_TIMEOUT if the callback is still running; call it again
 * before unloading. After a successful Unregister no callback runs.
 *
 * On D0 exit MtkUsb reports None with MTK_TYPEC_ACCESSORY_STOPPED, as soon
 * as the port stops detecting. Until D0 entry it makes no other callback.
 */

#include <stdint.h>

#define MTK_TYPEC_ACCESSORY_INTERFACE_VERSION 1U
#define MTK_TYPEC_ACCESSORY_CALLBACK_MS       50U
#define MTK_TYPEC_ACCESSORY_DEFAULT_BUDGET_MS 1000U

/* {0FE983F9-5214-4B43-8DA0-44E575D5B710} */
#define MTK_TYPEC_ACCESSORY_DEVINTERFACE_GUID_INIT \
  {0x0fe983f9,0x5214,0x4b43,{0x8d,0xa0,0x44,0xe5,0x75,0xd5,0xb7,0x10}}
/* {17FB2B52-5597-4040-98CE-31DDB00D99E9} */
#define MTK_TYPEC_ACCESSORY_INTERFACE_GUID_INIT \
  {0x17fb2b52,0x5597,0x4040,{0x98,0xce,0x31,0xdd,0xb0,0x0d,0x99,0xe9}}

typedef enum {
  MtkTypecAccessoryNone = 0,   /* nothing, or something that is not an accessory */
  MtkTypecAccessoryAudio = 1,  /* Audio Adapter Accessory: Ra on both CC pins */
  MtkTypecAccessoryDebug = 2   /* Debug Accessory: Rd on both CC pins (reserved) */
} MTK_TYPEC_ACCESSORY_KIND;

/* The CC pin the partner is attached on. An audio accessory has Ra on both
 * pins, so its orientation is Unknown. */
typedef enum {
  MtkTypecOrientationUnknown = 0,
  MtkTypecOrientationCc1 = 1,
  MtkTypecOrientationCc2 = 2
} MTK_TYPEC_ORIENTATION;

/* The accessory supplies VBUS and the port sinks it (USB default current). */
#define MTK_TYPEC_ACCESSORY_VBUS    0x01U
/* MtkUsb's Type-C worker is stopped (D0 exit); Kind is None. */
#define MTK_TYPEC_ACCESSORY_STOPPED 0x02U

typedef struct {
  uint32_t Size;          /* sizeof(MTK_TYPEC_ACCESSORY_STATE) */
  uint32_t Sequence;      /* one more on every change; nonzero once registered */
  uint8_t Kind;           /* MTK_TYPEC_ACCESSORY_KIND */
  uint8_t Orientation;    /* MTK_TYPEC_ORIENTATION */
  uint8_t Flags;          /* MTK_TYPEC_ACCESSORY_* */
  uint8_t CcStatus;       /* HUSB311 CC_STATUS (0x1D) behind this state */
  uint32_t Reserved;
} MTK_TYPEC_ACCESSORY_STATE;

typedef void (*MTK_TYPEC_ACCESSORY_CHANGED)(
  void *Context, const MTK_TYPEC_ACCESSORY_STATE *State);

typedef struct {
  uint32_t Size;                       /* sizeof(MTK_TYPEC_ACCESSORY_CLIENT) */
  void *Context;
  MTK_TYPEC_ACCESSORY_CHANGED StateChanged; /* required */
} MTK_TYPEC_ACCESSORY_CLIENT;

#ifdef _WDMDDK_
static const GUID GUID_DEVINTERFACE_MTK_TYPEC_ACCESSORY =
  MTK_TYPEC_ACCESSORY_DEVINTERFACE_GUID_INIT;
static const GUID GUID_MTK_TYPEC_ACCESSORY_INTERFACE =
  MTK_TYPEC_ACCESSORY_INTERFACE_GUID_INIT;

typedef struct {
  INTERFACE Header;
  /* Register the client and return the current state. Token identifies it
   * in Unregister. State->Size must be set by the caller. */
  NTSTATUS (NTAPI *Register)(PVOID Context,
                             const MTK_TYPEC_ACCESSORY_CLIENT *Client,
                             PULONGLONG Token,
                             MTK_TYPEC_ACCESSORY_STATE *State);
  /* Forget the client once no callback runs (within BudgetMs). Safe to call
   * again with the same token after STATUS_TIMEOUT. */
  NTSTATUS (NTAPI *Unregister)(PVOID Context, ULONGLONG Token, ULONG BudgetMs);
  /* The current state. No hardware access. State->Size must be set. */
  NTSTATUS (NTAPI *QueryState)(PVOID Context, MTK_TYPEC_ACCESSORY_STATE *State);
} MTK_TYPEC_ACCESSORY_INTERFACE;
#endif

#endif
