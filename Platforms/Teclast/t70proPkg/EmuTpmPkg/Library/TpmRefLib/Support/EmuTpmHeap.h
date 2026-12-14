/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef EMU_TPM_HEAP_H_
#define EMU_TPM_HEAP_H_

#include <stddef.h>
#include <stdint.h>

#define EMU_TPM_HEAP_SIZE  0x40000U

void *EmuTpmHeapAlloc(size_t Size);
void *EmuTpmHeapRealloc(void *Pointer, size_t Size);
void EmuTpmHeapFree(void *Pointer);
/* Drop every block. Only valid when no caller holds heap memory. */
void EmuTpmHeapReset(void);
uint32_t EmuTpmHeapLive(void);
uint32_t EmuTpmHeapPeak(void);
/* Resets that found blocks still live (a failure left them behind). */
uint32_t EmuTpmHeapLeakedResets(void);

#endif
