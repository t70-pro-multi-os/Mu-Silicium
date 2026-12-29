/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef T70_EXTERNAL_BOOT_MEDIA_H_
#define T70_EXTERNAL_BOOT_MEDIA_H_

#define T70_DISK_SD 1U
#define T70_DISK_USB 2U
#define T70_DISK_MAX_BLOCK_BYTES 4096U
#define T70_SD_BLOCK_BYTES 512U
/* Firmware can use byte addresses only through the end of a 4 GiB card. */
#define T70_SD_MAX_BYTE_ADDRESSED_LBA 0x007fffffU
#define T70_SD_MSDC_BASE 0x11240000U
#define T70_SD_MSDC_SIZE 0x1000U
#define T70_USB_MUSB_BASE 0x11200000U
#define T70_USB_MUSB_SIZE 0x10000U
#define T70_USB_PHY_BASE 0x11f40000U
#define T70_USB_PHY_SIZE 0x10000U
#define T70_USB_HUB_MAX_PORTS 15U

#endif
