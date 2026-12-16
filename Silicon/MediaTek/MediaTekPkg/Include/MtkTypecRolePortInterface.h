/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_TYPEC_ROLE_PORT_INTERFACE_H
#define MTK_TYPEC_ROLE_PORT_INTERFACE_H

#include <MtkTypecDevicePortInterface.h>

/* The persistent HUSB311 connector publishes this interface. The URS
 * controller consumes it throughout the lifetime of either role child. */
#define MTK_TYPEC_ROLE_PORT_VERSION 1U
#define MTK_TYPEC_ROLE_PORT_DEVINTERFACE_GUID_INIT \
  {0x56568248,0xbc13,0x4b11,{0xb7,0x3d,0x3a,0xd0,0xf1,0x9d,0x1e,0xb4}}
#define MTK_TYPEC_ROLE_PORT_INTERFACE_GUID_INIT \
  {0x19d8107d,0xbfd2,0x47a9,{0xbd,0x44,0xcf,0x57,0xd4,0xf8,0x2d,0x79}}

typedef enum {
  MtkTypecRoleUnavailable = 0, /* stopped, initializing or missing evidence */
  MtkTypecRoleDetached,        /* fresh safe-zero VBUS and idle Type-C state */
  MtkTypecRoleHost,            /* DFP with live local or external power evidence */
  MtkTypecRoleFunction         /* UFP with external data-capable power source */
} MTK_TYPEC_PORT_ROLE;

typedef struct {
  uint32_t Size;
  uint32_t Role;           /* MTK_TYPEC_PORT_ROLE */
  uint64_t Generation;     /* changes when any published evidence changes */
  uint64_t Attachment;     /* nonzero for a host or function attachment */
  uint32_t HostPowerSample; /* power and polarity evidence for the host lease */
  uint32_t Reserved;
  MTK_TYPEC_DEVICE_PORT_STATE Device; /* present only for the function role */
} MTK_TYPEC_ROLE_PORT_STATE;

#ifdef _WDMDDK_
static const GUID GUID_DEVINTERFACE_MTK_TYPEC_ROLE_PORT =
  MTK_TYPEC_ROLE_PORT_DEVINTERFACE_GUID_INIT;
static const GUID GUID_MTK_TYPEC_ROLE_PORT_INTERFACE =
  MTK_TYPEC_ROLE_PORT_INTERFACE_GUID_INIT;

/* Called under the publisher's lock at DISPATCH_LEVEL. Only record the
 * update and schedule work. Do not call back into the interface, perform I/O
 * or take a lock held across interface calls. State is valid for this call. */
typedef VOID (NTAPI MTK_TYPEC_ROLE_PORT_CHANGED)(
  PVOID Context, const MTK_TYPEC_ROLE_PORT_STATE *State);

typedef struct {
  INTERFACE Header;
  /* PASSIVE_LEVEL. One subscriber. Subscribe returns the initial state.
   * Unsubscribe drains the callback before returning. Token is required. */
  NTSTATUS (NTAPI *Subscribe)(PVOID Context, MTK_TYPEC_ROLE_PORT_CHANGED *Changed,
                              PVOID ClientContext, PULONGLONG Token,
                              MTK_TYPEC_ROLE_PORT_STATE *Initial);
  NTSTATUS (NTAPI *Unsubscribe)(PVOID Context, ULONGLONG Token);
  /* Cached snapshot, callable through DISPATCH_LEVEL. Caller sets Size. */
  NTSTATUS (NTAPI *GetState)(PVOID Context, MTK_TYPEC_ROLE_PORT_STATE *State);
  /* PASSIVE_LEVEL. With the exact subscribed snapshot, verify the data
   * connection and the charger's D+/D- release before granting a lease. */
  NTSTATUS (NTAPI *ConfirmFunction)(PVOID Context, const MTK_TYPEC_ROLE_PORT_STATE *Expected);
} MTK_TYPEC_ROLE_PORT_INTERFACE;
#endif

#endif
