/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef EMU_TPM_RUNTIME_H_
#define EMU_TPM_RUNTIME_H_

#include <Uefi.h>

/* Records whether entropy came from the secure RNG (mailbox diagnostics). */
VOID
EmuTpmRuntimeNoteEntropy (
  IN BOOLEAN  Secure
  );

/* Engine failure outside a guarded call: stop for good. */
VOID
EmuTpmRuntimeHalt (
  VOID
  ) __attribute__ ((noreturn));

#endif
