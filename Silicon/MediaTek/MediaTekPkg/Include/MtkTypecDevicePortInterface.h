/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_TYPEC_DEVICE_PORT_INTERFACE_H
#define MTK_TYPEC_DEVICE_PORT_INTERFACE_H

#include <stdint.h>

/* The port owner supplies live Type-C and BAT0 evidence to the USB function
 * role owner. Both methods run at PASSIVE_LEVEL. Query gets the current
 * qualified device attachment. Confirm uses that exact snapshot to request
 * and verify the charger's release of D+/D-.
 *
 * The caller owns the controller handoff and data mux. Confirm is required
 * immediately before connecting the device pull-up. Redo it on a new
 * attachment, power transition or role change. A failed Query or a changed
 * snapshot while connected requires disconnecting the pull-up. Neither call
 * grants controller access or changes which USB stack owns the port.
 */

#define MTK_TYPEC_DEVICE_PORT_INTERFACE_VERSION 1U

#define MTK_TYPEC_DEVICE_PORT_DEVINTERFACE_GUID_INIT \
  {0x859db30f,0x7fa3,0x41bd,{0x91,0xb6,0x19,0x90,0xe4,0x7d,0x25,0x8e}}
#define MTK_TYPEC_DEVICE_PORT_INTERFACE_GUID_INIT \
  {0x2940fd07,0x48b9,0x4d8b,{0xa4,0x38,0xe7,0x6d,0x25,0x3f,0x17,0x6c}}

typedef enum {
  MtkTypecDevicePartnerSdp = 1,
  MtkTypecDevicePartnerCdp,
  MtkTypecDevicePartnerPd
} MTK_TYPEC_DEVICE_PARTNER;

typedef struct {
  uint32_t Size;           /* caller sets sizeof(MTK_TYPEC_DEVICE_PORT_STATE) */
  uint8_t Orientation;     /* 1 for CC1, 2 for CC2 */
  uint8_t Partner;         /* MTK_TYPEC_DEVICE_PARTNER */
  uint16_t Reserved;
  /* The remaining fields identify the attachment and charging context.
   * Pass an unmodified snapshot to Confirm. */
  uint64_t ChargerEpoch;
  uint64_t Attachment;
  uint32_t Contracts;
  uint32_t RoleChanges;
  uint32_t HardResetsSent;
  uint32_t HardResetsReceived;
} MTK_TYPEC_DEVICE_PORT_STATE;

#ifdef _WDMDDK_
static const GUID GUID_DEVINTERFACE_MTK_TYPEC_DEVICE_PORT =
  MTK_TYPEC_DEVICE_PORT_DEVINTERFACE_GUID_INIT;
static const GUID GUID_MTK_TYPEC_DEVICE_PORT_INTERFACE =
  MTK_TYPEC_DEVICE_PORT_INTERFACE_GUID_INIT;

typedef struct {
  INTERFACE Header;
  NTSTATUS (NTAPI *Query)(PVOID Context, MTK_TYPEC_DEVICE_PORT_STATE *State);
  NTSTATUS (NTAPI *Confirm)(PVOID Context, const MTK_TYPEC_DEVICE_PORT_STATE *Expected);
} MTK_TYPEC_DEVICE_PORT_INTERFACE;
#endif

#endif
