// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_IDLE_RECORD_H
#define MTK_IDLE_RECORD_H

/* Deep-idle record page shared by three owners:
 *
 *   +0x000  always-on timer status, written by the HAL extension (SYST_DIAG)
 *   +0x100  boot header, written by the firmware once per boot
 *   +0x200  idle session, written by the CPU PEP
 *
 * The page is reserved, uncached RAM. The CSRT always-on timer descriptor
 * names it (DiagAddress), so Windows finds it without a fixed address. The
 * firmware leaves the session of the previous boot in place, so a warm reset
 * after a hang keeps the per-CPU "inside state N" markers readable. Plain
 * integer types: this header is built by EDK2, the Windows kernel and the
 * host tests.
 */

#define MTK_IDLE_PAGE_SIZE        0x1000u
#define MTK_IDLE_TIMER_OFFSET     0x000u
#define MTK_IDLE_TIMER_SIZE       0x100u
#define MTK_IDLE_BOOT_OFFSET      0x100u
#define MTK_IDLE_SESSION_OFFSET   0x200u

#define MTK_IDLE_BOOT_MAGIC       0x544F4F42454C4449ull   /* "IDLEBOOT" */
#define MTK_IDLE_BOOT_VERSION     1u

typedef struct {
  unsigned long long Magic;
  unsigned long long Sequence;          /* bumped by the firmware on every boot */
  unsigned long long Inverse;           /* ~Sequence */
  unsigned long long PreviousSequence;  /* Sequence of the boot before, 0 if unknown */
  unsigned int Version;
  unsigned int Retained;                /* 1 when the page survived the last reset */
} MTK_IDLE_BOOT_HEADER;

/* Processor idle states offered by the CPU PEP, in kernel index order. */
#define MTK_IDLE_STATE_WFI        0u
#define MTK_IDLE_STATE_CPU_OFF    1u
#define MTK_IDLE_STATE_CLUSTER_OFF 2u
#define MTK_IDLE_STATE_MCUSYS_OFF 3u
#define MTK_IDLE_STATES           4u
#define MTK_IDLE_CPUS             8u

typedef struct {
  unsigned int Entries;
  unsigned int Resumed;        /* entered; woke through the restart entry (WFI: woke) */
  unsigned int Returned;       /* PSCI returned without powering down (wake pending) */
  unsigned int Failed;         /* ProcessorHalt or PSCI refused the request */
  unsigned int Short;          /* stayed less than the break-even time */
  unsigned int Reserved;
  unsigned long long Ticks;    /* residency in system counter ticks */
} MTK_IDLE_STATE_COUNTERS;

typedef struct {
  unsigned int Current;        /* state + 1 while inside a request, 0 when running */
  unsigned int Last;           /* last state requested */
  unsigned long long EnterCounter;
  unsigned long long ExitCounter;
  MTK_IDLE_STATE_COUNTERS State[MTK_IDLE_STATES];
} MTK_IDLE_CPU_RECORD;

#define MTK_IDLE_SESSION_MAGIC    0x4E4F495353454C44ull   /* "DLESSION" */
#define MTK_IDLE_SESSION_VERSION  1u

/* GuardFlags */
#define MTK_IDLE_GUARD_FALLBACK      0x01u  /* this boot fell back to WFI only */
#define MTK_IDLE_GUARD_NO_TIMER      0x02u  /* always-on timer not active this boot */
#define MTK_IDLE_GUARD_ARM_FAILED    0x04u  /* durable marker could not be written */
#define MTK_IDLE_GUARD_SHUTDOWN      0x08u  /* clean shutdown reached */
#define MTK_IDLE_GUARD_PREVIOUS      0x10u  /* previous boot's session was retained */

typedef struct {
  unsigned long long Magic;
  unsigned long long Sequence;          /* boot that owns this session */
  unsigned int Version;
  unsigned int Size;
  unsigned int Level;                   /* deepest state allowed this boot */
  unsigned int Armed;                   /* 1 once the guard marker is durable */
  unsigned long long CounterFrequency;
  unsigned long long ArmedCounter;
  unsigned int GuardFlags;
  unsigned int Reserved;
  MTK_IDLE_CPU_RECORD Cpu[MTK_IDLE_CPUS];
} MTK_IDLE_SESSION;

/* Firmware step, once per boot before any OS code: keep the previous session
 * when the header proves the page survived, otherwise start from zero.
 * Returns 1 when the previous contents were retained. */
static inline int MtkIdleBootAdvance(volatile unsigned char *Page)
{
  volatile MTK_IDLE_BOOT_HEADER *Header =
    (volatile MTK_IDLE_BOOT_HEADER *)(Page + MTK_IDLE_BOOT_OFFSET);
  unsigned long long Sequence = Header->Sequence;
  int Retained = Header->Magic == MTK_IDLE_BOOT_MAGIC &&
                 Header->Version == MTK_IDLE_BOOT_VERSION &&
                 Header->Inverse == ~Sequence && Sequence != 0 &&
                 Sequence != ~0ull;
  unsigned int Index;

  if (!Retained) {
    for (Index = 0; Index < MTK_IDLE_PAGE_SIZE; Index++) {
      Page[Index] = 0;
    }
    Sequence = 0;
  }
  /* The timer status always belongs to the boot that is starting. */
  for (Index = MTK_IDLE_TIMER_OFFSET; Index < MTK_IDLE_TIMER_OFFSET + MTK_IDLE_TIMER_SIZE; Index++) {
    Page[Index] = 0;
  }
  Header->Inverse = 0;
  Header->Magic = MTK_IDLE_BOOT_MAGIC;
  Header->Version = MTK_IDLE_BOOT_VERSION;
  Header->PreviousSequence = Sequence;
  Header->Retained = (unsigned int)Retained;
  Header->Sequence = Sequence + 1;
  Header->Inverse = ~(Sequence + 1);
  return Retained;
}

/* Reader side: the header is valid and belongs to the running boot. */
static inline int MtkIdleBootHeaderValid(const volatile MTK_IDLE_BOOT_HEADER *Header)
{
  return Header->Magic == MTK_IDLE_BOOT_MAGIC && Header->Version == MTK_IDLE_BOOT_VERSION &&
         Header->Sequence != 0 && Header->Inverse == ~Header->Sequence;
}

#endif
