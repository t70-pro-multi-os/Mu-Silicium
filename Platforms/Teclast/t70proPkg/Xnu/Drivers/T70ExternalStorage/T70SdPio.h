/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef T70_SD_PIO_H_
#define T70_SD_PIO_H_

#include <stdint.h>
#include "../../../Library/T70ExternalBootMedia.h"

#define T70_SD_MAX_READ_BLOCKS 64U

typedef struct {
  void *Context;
  uint32_t (*Read32)(void *, uint32_t);
  uint8_t (*Read8)(void *, uint32_t);
  void (*Write32)(void *, uint32_t, uint32_t);
  void (*Delay)(void *, uint32_t);
} T70_SD_IO;

typedef enum {
  T70SdReadSuccess = 0,
  T70SdReadBadArgument,
  T70SdReadNotReady,
  T70SdReadTimeout,
  T70SdReadError
} T70_SD_READ_STATUS;

#ifdef __cplusplus
extern "C" {
#endif

/* The caller owns the already initialized host and serializes all requests. */
T70_SD_READ_STATUS T70SdPioRead(const T70_SD_IO *Io, uint32_t LastLba,
                              uint32_t FirstLba, uint32_t Blocks, uint8_t *Data);

#ifdef __cplusplus
}
#endif

#endif
