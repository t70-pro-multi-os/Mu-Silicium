/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Crash consistency of the two-slot NV store.
 *
 * The storage model keeps, per slot, the durable bytes and the writes issued
 * since the last flush. A power cut keeps the durable bytes and applies any
 * subset of the pending writes, each one whole, cut short, or not at all.
 * The cut is placed before every write and flush and inside every write, and
 * for each cut several pending-write outcomes are tried. After the cut, a
 * load must return the image of the last completed store or of the one being
 * stored, and nothing else.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EmuTpm/NvImage.h>

#define SLOT_SIZE EMU_TPM_NV_IMAGE_SIZE
#define MAX_PENDING 8

typedef struct {
  unsigned Slot;
  uint32_t Offset;
  uint32_t Size;
  uint8_t *Data;
} PENDING;

typedef struct {
  uint8_t Durable[2][SLOT_SIZE];
  PENDING Pending[MAX_PENDING];
  unsigned PendingCount;
  long Budget;        /* bytes and flushes the device still accepts; -1 = unlimited */
  int Cut;            /* set once the budget ran out */
} DEVICE;

static unsigned long mChecks;
static uint32_t mRandom = 0x12345678;

static uint32_t Random(void)
{
  mRandom ^= mRandom << 13;
  mRandom ^= mRandom >> 17;
  mRandom ^= mRandom << 5;
  return mRandom;
}

static void Fail(const char *What, long Detail)
{
  fprintf(stderr, "FAIL %s (%ld)\n", What, Detail);
  exit(1);
}

static int DevRead(void *Context, unsigned Slot, uint32_t Offset, void *Buffer, uint32_t Size)
{
  DEVICE *Dev = Context;
  memcpy(Buffer, Dev->Durable[Slot] + Offset, Size);
  return 0;
}

static int DevWrite(void *Context, unsigned Slot, uint32_t Offset, const void *Buffer, uint32_t Size)
{
  DEVICE *Dev = Context;
  uint32_t Accepted = Size;
  PENDING *P;
  if (Dev->Cut) {
    return -1;
  }
  if (Dev->Budget >= 0 && (long)Size > Dev->Budget) {
    Accepted = (uint32_t)Dev->Budget;
    Dev->Cut = 1;
  }
  if (Dev->Budget >= 0) {
    Dev->Budget -= Accepted;
  }
  if (Dev->PendingCount == MAX_PENDING) {
    Fail("too many pending writes", 0);
  }
  P = &Dev->Pending[Dev->PendingCount++];
  P->Slot = Slot;
  P->Offset = Offset;
  P->Size = Accepted;
  P->Data = malloc(Accepted + 1);
  memcpy(P->Data, Buffer, Accepted);
  return Dev->Cut ? -1 : 0;
}

static void ApplyPending(DEVICE *Dev, unsigned Index, uint32_t Size)
{
  PENDING *P = &Dev->Pending[Index];
  memcpy(Dev->Durable[P->Slot] + P->Offset, P->Data, Size);
}

static void DropPending(DEVICE *Dev)
{
  unsigned Index;
  for (Index = 0; Index < Dev->PendingCount; Index++) {
    free(Dev->Pending[Index].Data);
  }
  Dev->PendingCount = 0;
}

static int DevFlush(void *Context, unsigned Slot)
{
  DEVICE *Dev = Context;
  unsigned Index;
  (void)Slot;
  if (Dev->Cut) {
    return -1;
  }
  if (Dev->Budget == 0) {
    Dev->Cut = 1;
    return -1;
  }
  if (Dev->Budget > 0) {
    Dev->Budget--;
  }
  for (Index = 0; Index < Dev->PendingCount; Index++) {
    ApplyPending(Dev, Index, Dev->Pending[Index].Size);
  }
  DropPending(Dev);
  return 0;
}

/* Power cut: pending writes land in any order, whole, partly or not at all. */
static void PowerCut(DEVICE *Dev, unsigned Pattern)
{
  unsigned Index;
  for (Index = 0; Index < Dev->PendingCount; Index++) {
    unsigned Index2 = Pattern == 3 ? Dev->PendingCount - 1 - Index : Index;
    PENDING *P = &Dev->Pending[Index2];
    switch (Pattern) {
    case 0:  /* nothing of the pending writes survives */
      break;
    case 1:  /* all of them survive */
    case 3:  /* all, newest first */
      ApplyPending(Dev, Index2, P->Size);
      break;
    default: /* each survives whole, cut short or not at all */
      switch (Random() % 3) {
      case 0:
        break;
      case 1:
        ApplyPending(Dev, Index2, P->Size);
        break;
      default:
        ApplyPending(Dev, Index2, P->Size ? Random() % P->Size : 0);
        break;
      }
    }
  }
  DropPending(Dev);
  Dev->Budget = -1;
  Dev->Cut = 0;
}

static void MakeImage(uint8_t *Image, const uint8_t *Instance, uint64_t Sequence, uint8_t Fill)
{
  memset(Image, 0, EMU_TPM_NV_HEADER_SIZE);
  memset(Image + EMU_TPM_NV_HEADER_SIZE, Fill, SLOT_SIZE - EMU_TPM_NV_HEADER_SIZE);
  /* make every byte matter for the comparison */
  Image[SLOT_SIZE - 1] = (uint8_t)Sequence;
  Image[EMU_TPM_NV_ENGINE_OFFSET + 17] = (uint8_t)(Sequence >> 3);
  memcpy(Image + 0x18, Instance, EMU_TPM_NV_INSTANCE_SIZE);
  EmuTpmNvSeal(Image, Sequence);
}

static int Load(DEVICE *Dev, uint8_t *Out)
{
  static uint8_t Scratch[SLOT_SIZE];
  EMU_TPM_NV_SLOTS Slots = { Dev, DevRead, DevWrite, DevFlush };
  return EmuTpmNvSlotsLoad(&Slots, Out, Scratch);
}

/*
 * Run a store of Next over a device whose newest image is Previous, with
 * the device accepting only Budget bytes, then cut power with Pattern.
 */
static void CutDuringStore(const DEVICE *Start, const uint8_t *Previous, const uint8_t *Next,
                           long Budget, unsigned Pattern)
{
  static DEVICE Dev;
  static uint8_t Loaded[SLOT_SIZE];
  EMU_TPM_NV_SLOTS Slots = { &Dev, DevRead, DevWrite, DevFlush };
  int Newest, Result, Slot;
  memcpy(&Dev, Start, sizeof(Dev));
  Newest = Load(&Dev, Loaded);
  Dev.Budget = Budget;
  Result = EmuTpmNvSlotsStore(&Slots, Next, Newest);
  PowerCut(&Dev, Pattern);
  Slot = Load(&Dev, Loaded);
  mChecks++;
  if (Slot < 0) {
    Fail("no valid image after cut", Budget);
  }
  if (memcmp(Loaded, Next, SLOT_SIZE) == 0) {
    return;
  }
  if (memcmp(Loaded, Previous, SLOT_SIZE) != 0) {
    Fail("loaded image is neither the old nor the new one", Budget);
  }
  if (Result >= 0) {
    Fail("store reported success but the old image loads", Budget);
  }
}

int main(void)
{
  static DEVICE Base;
  static uint8_t Images[6][SLOT_SIZE];
  static uint8_t Loaded[SLOT_SIZE];
  EMU_TPM_NV_SLOTS Slots = { &Base, DevRead, DevWrite, DevFlush };
  const uint8_t InstanceA[16] = "instance-aaaaaa";
  const uint8_t InstanceB[16] = "instance-bbbbbb";
  const long Total = 4 + 1 + (SLOT_SIZE - 4) + 1 + 4 + 1;  /* bytes plus flushes */
  unsigned Step, Pattern;
  long Budget;
  int Newest;

  /* Empty device: nothing valid, firmware manufactures. */
  memset(Base.Durable, 0xFF, sizeof(Base.Durable));
  Base.Budget = -1;
  if (Load(&Base, Loaded) != -1) {
    Fail("blank device reported an image", 0);
  }
  memset(Base.Durable, 0x00, sizeof(Base.Durable));
  if (Load(&Base, Loaded) != -1) {
    Fail("zeroed device reported an image", 0);
  }
  mChecks += 2;

  /* A series of stores, each cut at every interesting point. */
  MakeImage(Images[0], InstanceA, 1, 0x11);
  for (Step = 1; Step < 6; Step++) {
    MakeImage(Images[Step], InstanceA, Step + 1, (uint8_t)(0x11 * (Step + 1)));
  }
  memset(Base.Durable, 0xFF, sizeof(Base.Durable));
  /* First store onto a blank device: a cut leaves nothing or the image. */
  for (Budget = 0; Budget <= Total; Budget += (Budget < 16 || Budget > Total - 16) ? 1 : 997) {
    for (Pattern = 0; Pattern < 8; Pattern++) {
      static DEVICE Dev;
      memcpy(&Dev, &Base, sizeof(Dev));
      Dev.Budget = Budget;
      EmuTpmNvSlotsStore(&(EMU_TPM_NV_SLOTS){ &Dev, DevRead, DevWrite, DevFlush }, Images[0], -1);
      PowerCut(&Dev, Pattern);
      Newest = Load(&Dev, Loaded);
      mChecks++;
      if (Newest >= 0 && memcmp(Loaded, Images[0], SLOT_SIZE) != 0) {
        Fail("first store produced a foreign image", Budget);
      }
    }
  }
  if (EmuTpmNvSlotsStore(&Slots, Images[0], -1) != 0) {
    Fail("first store", 0);
  }
  for (Step = 1; Step < 6; Step++) {
    for (Budget = 0; Budget <= Total; Budget++) {
      /* every point around the magic writes and flushes, sampled inside the body */
      if (!(Budget < 16 || Budget > Total - 16 || Budget % 509 == 0)) {
        continue;
      }
      for (Pattern = 0; Pattern < 8; Pattern++) {
        CutDuringStore(&Base, Images[Step - 1], Images[Step], Budget, Pattern);
      }
    }
    Newest = Load(&Base, Loaded);
    if (EmuTpmNvSlotsStore(&Slots, Images[Step], Newest) < 0 || Load(&Base, Loaded) < 0 ||
        memcmp(Loaded, Images[Step], SLOT_SIZE) != 0) {
      Fail("uninterrupted store", Step);
    }
  }

  /* Bit rot: any flipped bit in the newest slot falls back to the older one. */
  Newest = Load(&Base, Loaded);
  for (Step = 0; Step < 4000; Step++) {
    static DEVICE Dev;
    uint32_t Bit = Random() % (SLOT_SIZE * 8U);
    memcpy(&Dev, &Base, sizeof(Dev));
    Dev.Durable[Newest][Bit / 8] ^= (uint8_t)(1U << (Bit % 8));
    if (Load(&Dev, Loaded) != !Newest || memcmp(Loaded, Images[4], SLOT_SIZE) != 0) {
      Fail("bit flip not caught", (long)Bit);
    }
    Dev.Durable[!Newest][(Random() % SLOT_SIZE)] ^= 0x80;
    if (Load(&Dev, Loaded) != -1) {
      Fail("both slots damaged but an image loaded", (long)Bit);
    }
    mChecks += 2;
  }

  /* Boot choice and replacement rules. */
  {
    static uint8_t OtherInstance[SLOT_SIZE], Broken[SLOT_SIZE];
    MakeImage(OtherInstance, InstanceB, 99, 0x77);
    memcpy(Broken, Images[5], SLOT_SIZE);
    Broken[100] ^= 1;
    struct { const uint8_t *Disk, *Ram; int Want; } Cases[] = {
      { NULL, NULL, EMU_TPM_NV_USE_NONE },
      { Broken, Broken, EMU_TPM_NV_USE_NONE },
      { Images[3], NULL, EMU_TPM_NV_USE_DISK },
      { Images[3], Broken, EMU_TPM_NV_USE_DISK },
      { NULL, Images[3], EMU_TPM_NV_USE_RAM },
      { Broken, Images[3], EMU_TPM_NV_USE_RAM },
      { Images[3], Images[4], EMU_TPM_NV_USE_RAM },     /* warm restart, RAM is ahead */
      { Images[4], Images[3], EMU_TPM_NV_USE_DISK },    /* RAM is stale */
      { Images[4], Images[4], EMU_TPM_NV_USE_DISK },
      { Images[3], OtherInstance, EMU_TPM_NV_USE_DISK }, /* other instance never wins */
      { OtherInstance, Images[5], EMU_TPM_NV_USE_DISK },
    };
    struct { const uint8_t *Current, *Next; int Want; } Replace[] = {
      { NULL, Images[0], 1 },
      { Broken, Images[0], 1 },
      { Images[2], Images[3], 1 },
      { Images[3], Images[3], 0 },
      { Images[3], Images[2], 0 },
      { Images[3], OtherInstance, 0 },
      { Images[3], Broken, 0 },
      { NULL, NULL, 0 },
    };
    for (Step = 0; Step < sizeof(Cases) / sizeof(Cases[0]); Step++, mChecks++) {
      if (EmuTpmNvChoose(Cases[Step].Disk, Cases[Step].Ram) != Cases[Step].Want) {
        Fail("boot choice", Step);
      }
    }
    for (Step = 0; Step < sizeof(Replace) / sizeof(Replace[0]); Step++, mChecks++) {
      if (EmuTpmNvMayReplace(Replace[Step].Current, Replace[Step].Next) != Replace[Step].Want) {
        Fail("replace rule", Step);
      }
    }
  }

  /* CRC is the standard one: "123456789" -> CBF43926. */
  if (EmuTpmCrc32("123456789", 9) != 0xCBF43926U) {
    Fail("crc32 check value", 0);
  }
  printf("{\"nv_crash_checks\": %lu}\n", mChecks + 1);
  return 0;
}
