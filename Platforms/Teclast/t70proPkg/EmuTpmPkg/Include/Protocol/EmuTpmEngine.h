/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Boot-time interface of EmuTpmRuntimeDxe. Only firmware drivers use it,
 * and only before ExitBootServices; Windows reaches the engine through ACPI.
 */
#ifndef EMU_TPM_ENGINE_PROTOCOL_H_
#define EMU_TPM_ENGINE_PROTOCOL_H_

#include <Uefi.h>
#include <EmuTpm/NvImage.h>

#define EMU_TPM_ENGINE_PROTOCOL_REVISION  1U

typedef struct _EMU_TPM_ENGINE_PROTOCOL EMU_TPM_ENGINE_PROTOCOL;

/* Newest valid image in the reserved RAM slots, or EFI_NOT_FOUND. */
typedef EFI_STATUS (EFIAPI *EMU_TPM_READ_RAM_IMAGE)(
  IN  EMU_TPM_ENGINE_PROTOCOL *This,
  OUT UINT8                   *Image
  );

/*
 * Start the engine from Image, or manufacture a new instance when Image is
 * NULL (InstanceId must then hold EMU_TPM_NV_INSTANCE_SIZE random bytes).
 * Source is recorded in the mailbox (EMU_TPM_SOURCE_*). On success the
 * control area and mailbox are published and the image is committed to the
 * RAM slots. EFI_DEVICE_ERROR leaves the device absent (_STA 0).
 */
typedef EFI_STATUS (EFIAPI *EMU_TPM_POWER_ON)(
  IN EMU_TPM_ENGINE_PROTOCOL *This,
  IN CONST UINT8             *Image      OPTIONAL,
  IN CONST UINT8             *InstanceId OPTIONAL,
  IN UINT32                  Source
  );

/* Run one command at locality 0. */
typedef EFI_STATUS (EFIAPI *EMU_TPM_SUBMIT)(
  IN     EMU_TPM_ENGINE_PROTOCOL *This,
  IN     CONST UINT8             *Command,
  IN     UINT32                  CommandSize,
  OUT    UINT8                   *Response,
  IN OUT UINT32                  *ResponseSize
  );

/* Firmware-owned platform words of the running image (PPI, MOR). */
typedef EFI_STATUS (EFIAPI *EMU_TPM_GET_PLATFORM)(
  IN  EMU_TPM_ENGINE_PROTOCOL *This,
  OUT EMU_TPM_NV_PLATFORM     *Platform
  );

/* Replace them, mirror them into the mailbox and commit the image. */
typedef EFI_STATUS (EFIAPI *EMU_TPM_SET_PLATFORM)(
  IN EMU_TPM_ENGINE_PROTOCOL   *This,
  IN CONST EMU_TPM_NV_PLATFORM *Platform
  );

struct _EMU_TPM_ENGINE_PROTOCOL {
  UINT32                 Revision;
  EMU_TPM_READ_RAM_IMAGE ReadRamImage;
  EMU_TPM_POWER_ON       PowerOn;
  EMU_TPM_SUBMIT         Submit;
  EMU_TPM_GET_PLATFORM   GetPlatform;
  EMU_TPM_SET_PLATFORM   SetPlatform;
};

extern EFI_GUID  gEmuTpmEngineProtocolGuid;
extern EFI_GUID  gEmuTpmReadyProtocolGuid;

#endif
