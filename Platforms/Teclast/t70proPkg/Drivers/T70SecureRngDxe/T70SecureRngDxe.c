// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MtkSecureRandom.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Rng.h>

STATIC EFI_STATUS EFIAPI
GetInfo (
  IN EFI_RNG_PROTOCOL *This,
  IN OUT UINTN *ListSize,
  OUT EFI_RNG_ALGORITHM *List
  )
{
  (VOID)This;
  if (ListSize == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (*ListSize < sizeof (*List)) {
    *ListSize = sizeof (*List);
    return EFI_BUFFER_TOO_SMALL;
  }
  if (List == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  CopyGuid (List, &gEfiRngAlgorithmRaw);
  *ListSize = sizeof (*List);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
GetRng (
  IN EFI_RNG_PROTOCOL *This,
  IN EFI_RNG_ALGORITHM *Algorithm OPTIONAL,
  IN UINTN Length,
  OUT UINT8 *Value
  )
{
  UINT32     Words[4];
  EFI_STATUS Status;
  UINTN      Offset;
  UINTN      Count;

  (VOID)This;
  if (Value == NULL || Length == 0 || (UINTN)Value > MAX_UINTN - (Length - 1U)) {
    return EFI_INVALID_PARAMETER;
  }
  if (Algorithm != NULL && !CompareGuid (Algorithm, &gEfiRngAlgorithmRaw)) {
    return EFI_UNSUPPORTED;
  }

  for (Offset = 0; Offset < Length; Offset += Count) {
    Status = MtkSecureRandom128 (Words);
    if (EFI_ERROR (Status)) {
      ZeroMem (Value, Offset);
      ZeroMem (Words, sizeof (Words));
      return Status;
    }

    Count = MIN (Length - Offset, sizeof (Words));
    CopyMem (Value + Offset, Words, Count);
  }

  ZeroMem (Words, sizeof (Words));
  return EFI_SUCCESS;
}

STATIC EFI_RNG_PROTOCOL mRng = {
  .GetInfo = GetInfo,
  .GetRNG = GetRng
};

EFI_STATUS EFIAPI
T70SecureRngDxeEntry (
  IN EFI_HANDLE ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  UINT32     Probe[4];
  EFI_STATUS Status;

  (VOID)SystemTable;
  Status = MtkSecureRandom128 (Probe);
  ZeroMem (Probe, sizeof (Probe));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return gBS->InstallProtocolInterface (
                &ImageHandle,
                &gEfiRngProtocolGuid,
                EFI_NATIVE_INTERFACE,
                &mRng
                );
}
