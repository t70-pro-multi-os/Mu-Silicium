/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Boundary between the TPM reference engine and its environment (firmware
 * or the host test server). Plain C: neither TPM nor UEFI headers appear here,
 * because their type and macro names collide.
 */
#ifndef EMU_TPM_ENGINE_H_
#define EMU_TPM_ENGINE_H_

#include <stddef.h>
#include <stdint.h>

#define EMU_TPM_RESPONSE_CAPACITY 4096U

/* ---- Provided by the environment ---------------------------------------- */

/* Monotonic milliseconds; only differences are used. */
uint64_t EmuTpmHookNowMs(void);
/* Fill Buffer with fresh entropy. Returns bytes written, or -1 on failure. */
int32_t EmuTpmHookEntropy(uint8_t *Buffer, uint32_t Size);
/* Persist a sealed image (EMU_TPM_NV_IMAGE_SIZE bytes). 0 on success. */
int EmuTpmHookCommit(const uint8_t *Image);
/*
 * Run Body. Returns 0 when Body returned, 1 when the engine entered failure
 * mode inside it and left through EmuTpmHookFail.
 */
int EmuTpmHookGuarded(void (*Body)(void *Context), void *Context);
__attribute__((noreturn)) void EmuTpmHookFail(void);

/* ---- Provided by the engine --------------------------------------------- */

/*
 * Start the engine from a stored image, or create a new TPM when Image is
 * NULL: fresh primary seeds come from EmuTpmHookEntropy and InstanceId names
 * the new store. Ends with _TPM_Init; TPM2_Startup is the caller's command.
 * Returns 0, or a negative value when the engine could not start.
 */
int EmuTpmEnginePowerOn(const uint8_t *Image, const uint8_t *InstanceId);

/*
 * Run one command. Response must hold EMU_TPM_RESPONSE_CAPACITY bytes.
 * Always produces a response (failure-mode responses included).
 */
void EmuTpmEngineExecute(uint8_t Locality, const uint8_t *Command, uint32_t CommandSize,
                         uint8_t *Response, uint32_t *ResponseSize);

/* In-RAM image (header, platform area, engine NV). */
uint8_t *EmuTpmEngineImage(void);
/* Reseal and persist the image after the platform area changed. 0 on success. */
int EmuTpmEngineCommit(void);
uint64_t EmuTpmEngineSequence(void);
int EmuTpmEngineFailed(void);
int EmuTpmEngineManufactured(void);

/*
 * Prepare for the OS remapping firmware memory: drop caches that hold
 * pointers and convert live hash-sequence state with Convert (which rewrites
 * one pointer in place). Returns 0 when no heap memory is live.
 */
int EmuTpmEnginePrepareRemap(void (*Convert)(void **Pointer));

#endif
