/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Persistent image of the firmware TPM: one header, a platform area owned by
 * firmware (physical presence, memory overwrite request) and the engine NV.
 * The same bytes are kept in two RAM slots and in two ESP files.
 *
 * An image is valid only when magic, sizes and the CRC-32 all match. Copies
 * are written to the slot or file that does not hold the newest valid image:
 * the magic is cleared first and written last, so a cut at any point leaves
 * the previous image as the newest valid one.
 *
 * Plain C99: shared by firmware, host tests and the Windows helper.
 */
#ifndef EMU_TPM_NV_IMAGE_H_
#define EMU_TPM_NV_IMAGE_H_

#include <stddef.h>
#include <stdint.h>

#define EMU_TPM_NV_MAGIC            0x564E5445U  /* "ETNV" */
#define EMU_TPM_NV_VERSION          1U
#define EMU_TPM_NV_IMAGE_SIZE       0x9000U
#define EMU_TPM_NV_HEADER_SIZE      0x40U
#define EMU_TPM_NV_PLATFORM_OFFSET  0x40U
#define EMU_TPM_NV_PLATFORM_SIZE    0x0FC0U
#define EMU_TPM_NV_ENGINE_OFFSET    0x1000U
#define EMU_TPM_NV_ENGINE_SIZE      0x8000U
#define EMU_TPM_NV_INSTANCE_SIZE    16U

typedef struct {
  uint32_t Magic;
  uint16_t Version;
  uint16_t HeaderSize;
  uint32_t ImageSize;
  uint32_t Crc32;          /* over the image with this field read as zero */
  uint64_t Sequence;       /* +1 per commit; the larger valid one wins */
  uint8_t  InstanceId[EMU_TPM_NV_INSTANCE_SIZE];  /* random, set at manufacture */
  uint32_t EngineSize;
  uint32_t Flags;
  uint8_t  Reserved[16];
} EMU_TPM_NV_HEADER;

/* Firmware-owned words of the platform area (little-endian). */
typedef struct {
  uint32_t PpiRequest;         /* pending TCG PPI operation, 0 = none */
  uint32_t PpiParameter;
  uint32_t PpiLastRequest;     /* last operation firmware ran */
  uint32_t PpiResponse;        /* its result (0 success, 0xFFFFFFF1 failure) */
  uint32_t MorControl;         /* last MOR bits written through _DSM */
  uint32_t ManufactureCount;   /* images created on this device so far */
  uint32_t Reserved[10];
} EMU_TPM_NV_PLATFORM;

typedef char EmuTpmNvHeaderSizeCheck[sizeof(EMU_TPM_NV_HEADER) == EMU_TPM_NV_HEADER_SIZE ? 1 : -1];
typedef char EmuTpmNvLayoutCheck[EMU_TPM_NV_ENGINE_OFFSET + EMU_TPM_NV_ENGINE_SIZE == EMU_TPM_NV_IMAGE_SIZE ? 1 : -1];
typedef char EmuTpmNvPlatformCheck[sizeof(EMU_TPM_NV_PLATFORM) <= EMU_TPM_NV_PLATFORM_SIZE ? 1 : -1];

/* Standard CRC-32 (reflected 0xEDB88320, as zlib and UEFI CalculateCrc32). */
uint32_t EmuTpmCrc32(const void *Data, size_t Size);

/* Fill magic, sizes, sequence and CRC; the instance id is left as it is. */
void EmuTpmNvSeal(uint8_t *Image, uint64_t Sequence);

/* 1 when the image is complete and consistent, 0 otherwise. */
int EmuTpmNvValid(const uint8_t *Image);

uint64_t EmuTpmNvSequence(const uint8_t *Image);
int EmuTpmNvSameInstance(const uint8_t *Left, const uint8_t *Right);

/*
 * Slot storage: two places that each hold one image. Read and Write move
 * bytes in order; Flush makes earlier writes durable. All return 0 on success.
 */
typedef struct {
  void *Context;
  int (*Read)(void *Context, unsigned Slot, uint32_t Offset, void *Buffer, uint32_t Size);
  int (*Write)(void *Context, unsigned Slot, uint32_t Offset, const void *Buffer, uint32_t Size);
  int (*Flush)(void *Context, unsigned Slot);
} EMU_TPM_NV_SLOTS;

/*
 * Copy the newest valid image into Image (EMU_TPM_NV_IMAGE_SIZE bytes).
 * Returns the slot index (0 or 1) or -1 when neither slot is valid.
 * Scratch must hold EMU_TPM_NV_IMAGE_SIZE bytes.
 */
int EmuTpmNvSlotsLoad(const EMU_TPM_NV_SLOTS *Slots, uint8_t *Image, uint8_t *Scratch);

/*
 * Store a sealed image into the slot that does not hold the newest valid
 * image (Newest is that slot index, or -1 when none is valid). Returns the
 * slot written, or -1 on an I/O error.
 */
int EmuTpmNvSlotsStore(const EMU_TPM_NV_SLOTS *Slots, const uint8_t *Image, int Newest);

/*
 * Boot choice. The image on disk is the authority; the copy left in the
 * reserved RAM region is used only when it continues the same instance with
 * a later sequence (a warm restart before the helper wrote it out), or when
 * no valid disk image exists. Either argument may be NULL.
 */
#define EMU_TPM_NV_USE_NONE  0
#define EMU_TPM_NV_USE_DISK  1
#define EMU_TPM_NV_USE_RAM   2
int EmuTpmNvChoose(const uint8_t *Disk, const uint8_t *Ram);

/*
 * 1 when Next may replace the stored image Current (NULL or invalid when
 * there is none): same instance and a later sequence. A different instance
 * never overwrites a valid store.
 */
int EmuTpmNvMayReplace(const uint8_t *Current, const uint8_t *Next);

#endif
