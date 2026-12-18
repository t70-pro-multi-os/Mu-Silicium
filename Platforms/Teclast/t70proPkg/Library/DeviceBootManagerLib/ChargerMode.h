// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_CHARGER_MODE_H
#define T70_CHARGER_MODE_H

// Returns at once unless LK started the tablet for power-off charging. In
// that mode the tablet leaves by a power-qualified restart or shutdown.
// Missing power-key support requests shutdown and never starts the OS.
VOID
T70ChargerMode (
  VOID
  );

// Called only after the board logo was drawn successfully.
VOID
T70BootLogoDrawn (
  VOID
  );

#endif
