/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef HOST_HOOKS_H_
#define HOST_HOOKS_H_

#include <stdint.h>

/* Open (or create) the two-slot state file; load the newest valid image.
 * Returns the slot index, -1 when no valid image exists, -2 on I/O error. */
int HostStateOpen(const char *Path, uint8_t *Image);

extern unsigned long gHostCommits;

#endif
