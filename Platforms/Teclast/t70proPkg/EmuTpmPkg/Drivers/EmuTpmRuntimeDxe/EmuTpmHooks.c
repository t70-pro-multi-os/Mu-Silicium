/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Engine hooks for firmware: time, entropy, failure trap and the C library
 * entry points OpenSSL calls. Everything here runs both at boot time and
 * from PRM handlers after the OS has remapped firmware, so nothing keeps a
 * pointer it did not get from the caller.
 */
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <EmuTpm/Engine.h>
#include "EmuTpmHeap.h"
#include "EmuTpmRuntime.h"

/* MediaTek SiP call that returns four 32-bit words from the secure RNG. */
#define MTK_SIP_GET_RANDOM  0x8200026AU

STATIC BASE_LIBRARY_JUMP_BUFFER  *mTrap;

uint64_t
EmuTpmHookNowMs (
  void
  )
{
  /* The virtual counter is readable at EL1 under any hypervisor setting. */
  UINT64  Count     = __builtin_arm_rsr64 ("cntvct_el0");
  UINT64  Frequency = __builtin_arm_rsr64 ("cntfrq_el0");

  if (Frequency == 0) {
    return 0;
  }

  return (Count / Frequency) * 1000U + ((Count % Frequency) * 1000U) / Frequency;
}

STATIC
BOOLEAN
SecureRandom (
  OUT UINT32  Words[4]
  )
{
  ARM_SMC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = MTK_SIP_GET_RANDOM;
  ArmCallSmc (&Args);
  Words[0] = (UINT32)Args.Arg0;
  Words[1] = (UINT32)Args.Arg1;
  Words[2] = (UINT32)Args.Arg2;
  Words[3] = (UINT32)Args.Arg3;
  /* An unknown call returns -1 in Arg0; all-zero output is also refused. */
  if ((Args.Arg0 == (UINTN)-1) ||
      ((Words[0] | Words[1] | Words[2] | Words[3]) == 0))
  {
    return FALSE;
  }

  return TRUE;
}

/*
 * Fallback when the secure RNG does not answer: timing jitter of the
 * counter around memory traffic. Weak on its own; the engine's DRBG derives
 * its seed from it, and the mailbox records that this source was used.
 */
STATIC
VOID
JitterRandom (
  OUT UINT32  Words[4]
  )
{
  STATIC volatile UINT8  Scratch[4096];
  UINT64                 Pool[4] = { 0 };
  UINTN                  Round;
  UINTN                  Index;

  for (Round = 0; Round < 256; Round++) {
    UINT64  Before = __builtin_arm_rsr64 ("cntvct_el0");
    for (Index = 0; Index < sizeof (Scratch); Index += 64) {
      Scratch[(Index * 7 + Round) % sizeof (Scratch)] ^= (UINT8)Round;
    }

    UINT64  Delta = __builtin_arm_rsr64 ("cntvct_el0") - Before;
    Pool[Round % 4] = (Pool[Round % 4] << 7 | Pool[Round % 4] >> 57) ^ Delta ^ (Before << 32);
  }

  CopyMem (Words, Pool, 4 * sizeof (UINT32));
  Words[0] ^= (UINT32)(Pool[2] >> 32);
  Words[1] ^= (UINT32)Pool[3];
  Words[2] ^= (UINT32)(Pool[3] >> 32);
  Words[3] ^= (UINT32)Pool[2];
}

int32_t
EmuTpmHookEntropy (
  uint8_t   *Buffer,
  uint32_t  Size
  )
{
  uint32_t  Done = 0;
  UINT32    Words[4];

  while (Done < Size) {
    UINT32  Take = MIN (Size - Done, (UINT32)sizeof (Words));
    if (SecureRandom (Words)) {
      EmuTpmRuntimeNoteEntropy (TRUE);
    } else {
      JitterRandom (Words);
      EmuTpmRuntimeNoteEntropy (FALSE);
    }

    CopyMem (Buffer + Done, Words, Take);
    Done += Take;
  }

  ZeroMem (Words, sizeof (Words));
  return (int32_t)Size;
}

int
EmuTpmHookGuarded (
  void (*Body)(void *Context),
  void *Context
  )
{
  BASE_LIBRARY_JUMP_BUFFER  Here;
  BASE_LIBRARY_JUMP_BUFFER  *Outer = mTrap;
  volatile int              Failed = 0;

  mTrap = &Here;
  if (SetJump (&Here) == 0) {
    Body (Context);
  } else {
    Failed = 1;
  }

  mTrap = Outer;
  return Failed;
}

void
EmuTpmHookFail (
  void
  )
{
  /* Every engine entry is guarded; an unguarded failure cannot return. */
  if (mTrap == NULL) {
    EmuTpmRuntimeHalt ();
  }

  LongJump (mTrap, 1);
  for ( ; ;) {
  }
}

/* OpenSSL's memory functions end here. */
void *
malloc (
  size_t  Size
  )
{
  return EmuTpmHeapAlloc (Size);
}

void *
realloc (
  void    *Pointer,
  size_t  Size
  )
{
  return EmuTpmHeapRealloc (Pointer, Size);
}

void
free (
  void  *Pointer
  )
{
  EmuTpmHeapFree (Pointer);
}

void
abort (
  void
  )
{
  EmuTpmHookFail ();
}
