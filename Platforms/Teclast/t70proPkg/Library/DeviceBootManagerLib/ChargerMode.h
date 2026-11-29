// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_CHARGER_MODE_H
#define T70_CHARGER_MODE_H

// Returns at once unless LK started the tablet for power-off charging. In
// that mode it returns only if the power key cannot be read; otherwise the
// tablet leaves it by restarting or switching off.
VOID
T70ChargerMode (
  VOID
  );

#endif
