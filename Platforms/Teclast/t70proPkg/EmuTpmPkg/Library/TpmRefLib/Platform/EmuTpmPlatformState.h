/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef EMU_TPM_PLATFORM_STATE_H_
#define EMU_TPM_PLATFORM_STATE_H_

#include <stdint.h>
#include <EmuTpm/NvImage.h>

/* Engine-side platform state. Plain values only (no pointers). */
typedef struct {
  _Alignas(16) uint8_t Image[EMU_TPM_NV_IMAGE_SIZE];
  uint64_t TimerBase;
  uint64_t Sequence;
  int      TimerReset;
  int      TimerStopped;
  int      PowerLost;
  int      Manufactured;
  uint8_t  Locality;
} EMU_TPM_PLATFORM_STATE;

extern EMU_TPM_PLATFORM_STATE gEmuTpm;

#endif
