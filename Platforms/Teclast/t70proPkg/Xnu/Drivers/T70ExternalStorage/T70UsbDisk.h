/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef T70_USB_DISK_H_
#define T70_USB_DISK_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <Library/MusbHostCore.h>
#include "../../../Library/T70ExternalBootMedia.h"

#define T70_USB_HANDOFF_PAGE 0x43f7f000ULL
#define T70_USB_HANDOFF_OFFSET 0x100U
#define T70_USB_HANDOFF_WORDS 16U
#define T70_USB_HANDOFF_MAGIC 0x0000000148303754ULL

/* Consumers verify BootShim's magic and take a stable snapshot before decoding. */
bool T70UsbDecodeFirmwareRecord(const uint32_t Words[T70_USB_HANDOFF_WORDS],
                                MUSB_HOST_CONFIG *Config, uint16_t *Port, uint16_t *Changes);

typedef struct {
  MUSB_HOST *Host;
  MUSB_HOST_ROUTE Route;
  uint32_t LastLba;
  uint32_t BlockBytes;
  uint32_t Tag;
  uint8_t Address;
  uint8_t Speed;
  uint8_t AttachStage;
  uint32_t AttachDetail;
  uint8_t InPipe;
  uint8_t OutPipe;
  uint8_t ControlPacketBytes;
  uint8_t InToggle;
  uint8_t OutToggle;
  uint16_t InPacketBytes;
  uint16_t OutPacketBytes;
} T70_USB_DISK;

/* The caller retains firmware power and owns the host for the whole boot session. */
MUSB_STATUS T70UsbDiskAttach(T70_USB_DISK *Disk, MUSB_HOST *Host, uint8_t HubPort,
                            uint8_t Interface, uint8_t *Scratch);
MUSB_STATUS T70UsbDiskRead(T70_USB_DISK *Disk, uint32_t Lba, uint16_t Blocks,
                          uint8_t *Buffer, uint32_t BufferBytes);
#if defined(T70_QEMU_USB_WRITES)
MUSB_STATUS T70UsbDiskWrite(T70_USB_DISK *Disk, uint32_t Lba, uint16_t Blocks,
                           uint8_t *Buffer, uint32_t BufferBytes);
MUSB_STATUS T70UsbDiskSync(T70_USB_DISK *Disk);
#endif

#ifdef __cplusplus
}
#endif

#endif
