// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <Uefi.h>

/* The boot FDT validated by SEC's platform memory map. */
CONST VOID *
T70GetBootFdt (
  VOID
  );
