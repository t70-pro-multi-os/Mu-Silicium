// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_USB_BOOT_READY_PROTOCOL_H
#define T70_USB_BOOT_READY_PROTOCOL_H

#include <Uefi.h>

// BDS publishes this marker after its battery admission and charging modes
// return. I2C charger telemetry is available before this marker. USB host
// enumeration, the pogo hub and USB-C source probing start after it.
#define T70_USB_BOOT_READY_REVISION 1U
extern EFI_GUID gT70UsbBootReadyProtocolGuid;

#endif
