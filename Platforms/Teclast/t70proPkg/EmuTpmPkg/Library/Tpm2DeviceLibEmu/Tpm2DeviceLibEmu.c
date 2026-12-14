/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/Tpm2DeviceLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EmuTpmEngine.h>

STATIC
EMU_TPM_ENGINE_PROTOCOL *
Engine (
  VOID
  )
{
  STATIC EMU_TPM_ENGINE_PROTOCOL  *Engine;

  if (Engine == NULL) {
    (VOID)gBS->LocateProtocol (&gEmuTpmEngineProtocolGuid, NULL, (VOID **)&Engine);
  }

  return Engine;
}

EFI_STATUS
EFIAPI
Tpm2SubmitCommand (
  IN     UINT32  InputParameterBlockSize,
  IN     UINT8   *InputParameterBlock,
  IN OUT UINT32  *OutputParameterBlockSize,
  IN     UINT8   *OutputParameterBlock
  )
{
  EMU_TPM_ENGINE_PROTOCOL  *Tpm = Engine ();

  if (Tpm == NULL) {
    return EFI_DEVICE_ERROR;
  }

  return Tpm->Submit (Tpm, InputParameterBlock, InputParameterBlockSize, OutputParameterBlock, OutputParameterBlockSize);
}

/* Present only when the store driver started the engine successfully. */
EFI_STATUS
EFIAPI
Tpm2RequestUseTpm (
  VOID
  )
{
  EMU_TPM_ENGINE_PROTOCOL  *Tpm = Engine ();
  EMU_TPM_NV_PLATFORM      Platform;

  if ((Tpm == NULL) || EFI_ERROR (Tpm->GetPlatform (Tpm, &Platform))) {
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
Tpm2RegisterTpm2DeviceLib (
  IN TPM2_DEVICE_INTERFACE  *Tpm2Device
  )
{
  (VOID)Tpm2Device;
  return EFI_UNSUPPORTED;
}
