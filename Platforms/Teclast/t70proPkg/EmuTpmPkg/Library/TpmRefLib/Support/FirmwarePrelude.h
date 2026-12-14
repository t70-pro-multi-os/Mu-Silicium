/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Forced first include of every TpmRefLib source in firmware builds.
 *
 * The OpenSSL C library shims pull in DebugLib.h, whose function-like
 * DEBUG() would replace the engine's DEBUG switch (0 or 1) halfway through
 * a source file. DebugLib.h is taken here, once, and its DEBUG dropped; the
 * include guard keeps it from coming back. The engine never logs through
 * DebugLib.
 */
#ifndef EMU_TPM_FIRMWARE_PRELUDE_H_
#define EMU_TPM_FIRMWARE_PRELUDE_H_

#include <Library/DebugLib.h>
#undef DEBUG

/*
 * The hash glue passes memcpy itself as the state copy method. The C library
 * shims make memcpy a function-like macro, so a bare memcpy names no
 * function; declare the IntrinsicLib one. The parentheses stop any macro
 * defined later from expanding here.
 */
void *(memcpy)(void *Destination, const void *Source, UINTN Length);

#endif
