// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_USB_BOOT_PROFILE_H
#define T70_USB_BOOT_PROFILE_H

#include <Uefi.h>

// Separate slot in the reserved T70 boot handoff page, read by DSDT.URON.
#define T70_USB_PROFILE_ADDRESS  0x43F7F8F0U
#define T70_USB_PROFILE_URS      SIGNATURE_32 ('U', 'R', 'S', '1')

VOID T70UsbBootProfileInitialize (IN CONST EFI_GUID *BootMenuFile);
VOID T70UsbBootProfileFinish (VOID);

#endif
