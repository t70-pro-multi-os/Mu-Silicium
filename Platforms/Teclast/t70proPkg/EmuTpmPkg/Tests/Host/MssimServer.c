/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Test server speaking the TPM simulator TCP protocol (command port N,
 * platform port N+1) so tpm2-tools can drive the firmware engine through its
 * mssim transport. The engine runs on a painted stack whose high-water mark
 * is reported on exit together with heap statistics.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/crypto.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#include <EmuTpm/NvImage.h>
#include <EmuTpm/Engine.h>
#include "EmuTpmHeap.h"
#include "HostHooks.h"

enum {
  SIGNAL_POWER_ON = 1, SIGNAL_POWER_OFF = 2, SIGNAL_PP_ON = 3, SIGNAL_PP_OFF = 4,
  SEND_COMMAND = 8, SIGNAL_CANCEL_ON = 9, SIGNAL_CANCEL_OFF = 10, SIGNAL_NV_ON = 11,
  SIGNAL_NV_OFF = 12, REMOTE_HANDSHAKE = 15, SIGNAL_RESET = 17, SIGNAL_RESTART = 18,
  SESSION_END = 20, STOP = 21
};

#define STACK_SIZE (1024U * 1024U)
#define STACK_FILL 0xA5U

static const char *mStatePath;
static int mPort = 2321;
static int mPowered;
static unsigned long mCommands;
static uint64_t mWorstCommandMs;
static uint32_t mWorstCommandCode;

static int ReadAll(int Fd, void *Buffer, size_t Size)
{
  uint8_t *P = Buffer;
  while (Size > 0) {
    ssize_t Got = recv(Fd, P, Size, 0);
    if (Got <= 0) {
      return -1;
    }
    P += Got;
    Size -= (size_t)Got;
  }
  return 0;
}

static int WriteAll(int Fd, const void *Buffer, size_t Size)
{
  const uint8_t *P = Buffer;
  while (Size > 0) {
    ssize_t Put = send(Fd, P, Size, MSG_NOSIGNAL);
    if (Put <= 0) {
      return -1;
    }
    P += Put;
    Size -= (size_t)Put;
  }
  return 0;
}

static int ReadU32(int Fd, uint32_t *Value)
{
  uint32_t Net;
  if (ReadAll(Fd, &Net, 4) != 0) {
    return -1;
  }
  *Value = ntohl(Net);
  return 0;
}

static int WriteU32(int Fd, uint32_t Value)
{
  uint32_t Net = htonl(Value);
  return WriteAll(Fd, &Net, 4);
}

/* Power-on as firmware does it: newest valid stored image, else manufacture. */
static int PowerOn(void)
{
  static uint8_t Image[EMU_TPM_NV_IMAGE_SIZE];
  uint8_t Instance[EMU_TPM_NV_INSTANCE_SIZE];
  int Slot = HostStateOpen(mStatePath, Image);
  int Status;
  if (Slot == -2) {
    return -1;
  }
  if (Slot >= 0) {
    Status = EmuTpmEnginePowerOn(Image, NULL);
  } else {
    if (getrandom(Instance, sizeof(Instance), 0) != (ssize_t)sizeof(Instance)) {
      return -1;
    }
    Status = EmuTpmEnginePowerOn(NULL, Instance);
  }
  fprintf(stderr, "power-on: %s, status %d, sequence %llu\n",
          Slot >= 0 ? "stored image" : "manufactured", Status,
          (unsigned long long)EmuTpmEngineSequence());
  mPowered = Status == 0;
  return Status;
}

static int HandleCommand(int Fd)
{
  static uint8_t Request[8192];
  static uint8_t Response[EMU_TPM_RESPONSE_CAPACITY];
  uint8_t Locality;
  uint32_t Size, ResponseSize = 0;
  uint64_t Start;
  if (ReadAll(Fd, &Locality, 1) != 0 || ReadU32(Fd, &Size) != 0 || Size > sizeof(Request) ||
      ReadAll(Fd, Request, Size) != 0) {
    return -1;
  }
  Start = EmuTpmHookNowMs();
  if (mPowered) {
    EmuTpmEngineExecute(Locality, Request, Size, Response, &ResponseSize);
  } else {
    static const uint8_t Off[] = { 0x80, 0x01, 0, 0, 0, 10, 0, 0, 0x01, 0x01 };
    memcpy(Response, Off, sizeof(Off));
    ResponseSize = sizeof(Off);
  }
  if (EmuTpmHookNowMs() - Start > mWorstCommandMs && Size >= 10) {
    mWorstCommandMs = EmuTpmHookNowMs() - Start;
    mWorstCommandCode = ((uint32_t)Request[6] << 24) | ((uint32_t)Request[7] << 16) |
                        ((uint32_t)Request[8] << 8) | Request[9];
  }
  mCommands++;
  return WriteU32(Fd, ResponseSize) || WriteAll(Fd, Response, ResponseSize) || WriteU32(Fd, 0) ? -1 : 0;
}

/* Returns 1 to close this connection, 2 to stop the server. */
static int Serve(int Fd, int Platform)
{
  uint32_t Code;
  if (ReadU32(Fd, &Code) != 0) {
    return 1;
  }
  switch (Code) {
  case SEND_COMMAND:
    return Platform || HandleCommand(Fd) != 0 ? 1 : 0;
  case REMOTE_HANDSHAKE: {
    uint32_t Version;
    if (ReadU32(Fd, &Version) != 0) {
      return 1;
    }
    return WriteU32(Fd, 1) || WriteU32(Fd, 0) || WriteU32(Fd, 0) ? 1 : 0;
  }
  case SIGNAL_POWER_ON:
    if (!mPowered) {
      PowerOn();
    }
    break;
  case SIGNAL_RESET:
  case SIGNAL_RESTART:
    PowerOn();
    break;
  case SIGNAL_POWER_OFF:
    mPowered = 0;
    break;
  case SESSION_END:
    return 1;
  case STOP:
    WriteU32(Fd, 0);
    return 2;
  default:
    break;  /* NV, presence, cancel and the rest are accepted and ignored */
  }
  return WriteU32(Fd, 0) ? 1 : 0;
}

static int Listen(int Port)
{
  struct sockaddr_in Address = { .sin_family = AF_INET, .sin_port = htons((uint16_t)Port),
                                 .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
  int One = 1;
  int Fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (Fd < 0 || setsockopt(Fd, SOL_SOCKET, SO_REUSEADDR, &One, sizeof(One)) != 0 ||
      bind(Fd, (struct sockaddr *)&Address, sizeof(Address)) != 0 || listen(Fd, 4) != 0) {
    perror("listen");
    exit(1);
  }
  return Fd;
}

static void *ServerMain(void *Unused)
{
  struct pollfd Fds[4];
  int Clients[2] = { -1, -1 };
  (void)Unused;
  Fds[0].fd = Listen(mPort);
  Fds[1].fd = Listen(mPort + 1);
  if (PowerOn() != 0) {
    fprintf(stderr, "engine did not start\n");
    exit(1);
  }
  fprintf(stderr, "ready\n");
  for (;;) {
    int Index;
    for (Index = 0; Index < 4; Index++) {
      Fds[Index].events = POLLIN;
      Fds[Index].revents = 0;
    }
    Fds[2].fd = Clients[0];
    Fds[3].fd = Clients[1];
    if (poll(Fds, 4, -1) < 0) {
      continue;
    }
    for (Index = 0; Index < 2; Index++) {
      if ((Fds[Index].revents & POLLIN) && Clients[Index] < 0) {
        Clients[Index] = accept4(Fds[Index].fd, NULL, NULL, SOCK_CLOEXEC);
      }
    }
    for (Index = 0; Index < 2; Index++) {
      if (Clients[Index] >= 0 && (Fds[2 + Index].revents & (POLLIN | POLLHUP | POLLERR))) {
        int Result = Serve(Clients[Index], Index == 1);
        if (Result != 0) {
          close(Clients[Index]);
          Clients[Index] = -1;
        }
        if (Result == 2) {
          return NULL;
        }
      }
    }
  }
}

static void *HeapMalloc(size_t Size, const char *File, int Line)
{
  (void)File;
  (void)Line;
  return EmuTpmHeapAlloc(Size);
}

static void *HeapRealloc(void *Pointer, size_t Size, const char *File, int Line)
{
  (void)File;
  (void)Line;
  return EmuTpmHeapRealloc(Pointer, Size);
}

static void HeapFree(void *Pointer, const char *File, int Line)
{
  (void)File;
  (void)Line;
  EmuTpmHeapFree(Pointer);
}

int main(int Argc, char **Argv)
{
  pthread_attr_t Attributes;
  pthread_t Thread;
  uint8_t *Stack;
  size_t Used = 0;
  int Index;
  for (Index = 1; Index + 1 < Argc; Index += 2) {
    if (strcmp(Argv[Index], "--state") == 0) {
      mStatePath = Argv[Index + 1];
    } else if (strcmp(Argv[Index], "--port") == 0) {
      mPort = atoi(Argv[Index + 1]);
    }
  }
  if (mStatePath == NULL) {
    fprintf(stderr, "usage: %s --state FILE [--port N]\n", Argv[0]);
    return 2;
  }
  /* All OpenSSL memory comes from the same arena the firmware uses. */
  if (!CRYPTO_set_mem_functions(HeapMalloc, HeapRealloc, HeapFree)) {
    fprintf(stderr, "OpenSSL allocated before the arena was installed\n");
    return 1;
  }
  Stack = aligned_alloc(4096, STACK_SIZE);
  memset(Stack, STACK_FILL, STACK_SIZE);
  pthread_attr_init(&Attributes);
  pthread_attr_setstack(&Attributes, Stack, STACK_SIZE);
  pthread_create(&Thread, &Attributes, ServerMain, NULL);
  pthread_join(Thread, NULL);
  while (Used < STACK_SIZE && Stack[Used] == STACK_FILL) {
    Used++;
  }
  printf("{\"stack_used\": %zu, \"heap_peak\": %u, \"heap_leaked_resets\": %u, "
         "\"commands\": %lu, \"commits\": %lu, \"worst_ms\": %llu, \"worst_cc\": %u, "
         "\"failed\": %d}\n",
         (size_t)(STACK_SIZE - Used), EmuTpmHeapPeak(), EmuTpmHeapLeakedResets(), mCommands,
         gHostCommits, (unsigned long long)mWorstCommandMs, mWorstCommandCode,
         EmuTpmEngineFailed());
  return 0;
}
