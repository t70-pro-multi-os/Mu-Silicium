// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_CAMERA_DMA_HOB_H
#define T70_CAMERA_DMA_HOB_H

#define T70_CAMERA_DMA_HOB_GUID \
  { 0x2E9AB64D, 0xA20D, 0x4E76, { 0x91, 0x53, 0x54, 0x37, 0x43, 0x44, 0x4D, 0x41 } }
#define T70_CAMERA_DMA_HOB_SIGNATURE SIGNATURE_32 ('T', '7', 'C', 'D')
#define T70_CAMERA_DMA_HOB_VERSION   1U
#define T70_CAMERA_DMA_BYTES         0x01000000ULL
#define T70_CAMERA_DMA_MIN_BASE      0x40000000ULL
#define T70_CAMERA_DMA_LIMIT         0x100000000ULL

typedef struct {
  UINT32 Signature;
  UINT16 Version;
  UINT16 RecordBytes;
  UINT64 Base;
  UINT64 Bytes;
} T70_CAMERA_DMA_MEMORY_HOB;

#endif
