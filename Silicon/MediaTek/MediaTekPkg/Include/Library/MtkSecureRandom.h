// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_SECURE_RANDOM_H
#define MTK_SECURE_RANDOM_H

#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>

// SMC32 SiP function and request tag used by the stock T70 sec-rng driver.
#define MTK_SIP_GET_RANDOM  0x8200026AU
#define MTK_SECURE_RNG_TAG  SIGNATURE_32 ('g', 'n', 'r', 't')

STATIC inline EFI_STATUS
MtkSecureRandom128 (
  OUT UINT32 Words[4]
  )
{
  ARM_SMC_ARGS Args = {0};
  UINT32       Sample[4];
  EFI_STATUS   Status;

  if (Words == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Args.Arg0 = MTK_SIP_GET_RANDOM;
  Args.Arg1 = MTK_SECURE_RNG_TAG;
  ArmCallSmc (&Args);
  Sample[0] = (UINT32)Args.Arg0;
  Sample[1] = (UINT32)Args.Arg1;
  Sample[2] = (UINT32)Args.Arg2;
  Sample[3] = (UINT32)Args.Arg3;

  Status = EFI_SUCCESS;
  if ((Sample[0] == MAX_UINT32) ||
      ((Sample[0] == MTK_SIP_GET_RANDOM || Sample[0] == 0) &&
       Sample[1] == MTK_SECURE_RNG_TAG && Sample[2] == 0 && Sample[3] == 0)) {
    Status = EFI_UNSUPPORTED;
  } else if (Sample[0] >= MAX_UINT32 - 3U) {
    Status = EFI_DEVICE_ERROR;
  } else if ((Sample[0] | Sample[1] | Sample[2] | Sample[3]) == 0) {
    Status = EFI_NOT_READY;
  } else {
    CopyMem (Words, Sample, sizeof (Sample));
  }

  ZeroMem (&Args, sizeof (Args));
  ZeroMem (Sample, sizeof (Sample));
  return Status;
}

#endif
