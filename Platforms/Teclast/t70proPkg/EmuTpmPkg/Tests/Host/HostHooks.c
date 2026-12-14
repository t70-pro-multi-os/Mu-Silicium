/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host implementation of the engine hooks: the same engine and platform code
 * as the firmware, with the RAM slots replaced by a two-slot state file.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>
#include <EmuTpm/NvImage.h>
#include <EmuTpm/Engine.h>
#include "HostHooks.h"

static int mStateFd = -1;
static int mNewest = -1;
static jmp_buf *mTrap;
unsigned long gHostCommits;

uint64_t EmuTpmHookNowMs(void)
{
  struct timespec Now;
  clock_gettime(CLOCK_MONOTONIC, &Now);
  return (uint64_t)Now.tv_sec * 1000U + (uint64_t)Now.tv_nsec / 1000000U;
}

int32_t EmuTpmHookEntropy(uint8_t *Buffer, uint32_t Size)
{
  uint32_t Done = 0;
  while (Done < Size) {
    ssize_t Got = getrandom(Buffer + Done, Size - Done, 0);
    if (Got <= 0) {
      return -1;
    }
    Done += (uint32_t)Got;
  }
  return (int32_t)Size;
}

int EmuTpmHookGuarded(void (*Body)(void *Context), void *Context)
{
  jmp_buf Here;
  jmp_buf *Outer = mTrap;
  volatile int Failed = 0;
  mTrap = &Here;
  if (setjmp(Here) == 0) {
    Body(Context);
  } else {
    Failed = 1;
  }
  mTrap = Outer;
  return Failed;
}

void EmuTpmHookFail(void)
{
  if (mTrap == NULL) {
    fprintf(stderr, "engine failure outside a guarded call\n");
    abort();
  }
  longjmp(*mTrap, 1);
}

static int FileRead(void *Context, unsigned Slot, uint32_t Offset, void *Buffer, uint32_t Size)
{
  (void)Context;
  ssize_t Got = pread(mStateFd, Buffer, Size, (off_t)Slot * EMU_TPM_NV_IMAGE_SIZE + Offset);
  if (Got == (ssize_t)Size) {
    return 0;
  }
  memset(Buffer, 0, Size);  /* short file: treated as an empty slot */
  return Got < 0 ? -1 : 0;
}

static int FileWrite(void *Context, unsigned Slot, uint32_t Offset, const void *Buffer, uint32_t Size)
{
  (void)Context;
  return pwrite(mStateFd, Buffer, Size, (off_t)Slot * EMU_TPM_NV_IMAGE_SIZE + Offset) == (ssize_t)Size ? 0 : -1;
}

static int FileFlush(void *Context, unsigned Slot)
{
  (void)Context;
  (void)Slot;
  return fdatasync(mStateFd);
}

static const EMU_TPM_NV_SLOTS mFileSlots = { NULL, FileRead, FileWrite, FileFlush };

int EmuTpmHookCommit(const uint8_t *Image)
{
  int Written = EmuTpmNvSlotsStore(&mFileSlots, Image, mNewest);
  if (Written < 0) {
    return -1;
  }
  mNewest = Written;
  gHostCommits++;
  return 0;
}

int HostStateOpen(const char *Path, uint8_t *Image)
{
  static uint8_t Scratch[EMU_TPM_NV_IMAGE_SIZE];
  if (mStateFd >= 0) {
    close(mStateFd);
  }
  mStateFd = open(Path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (mStateFd < 0) {
    return -2;
  }
  mNewest = EmuTpmNvSlotsLoad(&mFileSlots, Image, Scratch);
  return mNewest;
}
