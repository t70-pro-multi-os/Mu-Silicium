// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power-on, command execution and remap preparation around the reference
// engine. Mirrors what the reference simulator does (TPMCmds.c, RunCommand.c)
// without files, sockets or a C library.
// OBJECT_C exposes s_objects; sequence objects are fixed up before a remap.
#define OBJECT_C
#include "Tpm.h"
#include <platform_interface/platform_to_tpm_interface.h>
#include <EmuTpm/Engine.h>
#include "EmuTpmPlatformState.h"
#include "EmuTpmHeap.h"

#define OFF_INSTANCE 0x18U

static void Fill(uint8_t* to, uint8_t value, uint32_t size)
{
    while(size--)
        *to++ = value;
}

static void CopyIn(uint8_t* to, const uint8_t* from, uint32_t size)
{
    while(size--)
        *to++ = *from++;
}

static void ManufactureBody(void* context)
{
    *(int*)context = TPM_Manufacture(MANUF_FIRST_TIME);
}

static void InitBody(void* context)
{
    NOT_REFERENCED(context);
    _TPM_Init();
}

static void SignalPowerOn(void)
{
    gEmuTpm.TimerBase    = EmuTpmHookNowMs();
    gEmuTpm.TimerReset   = TRUE;
    gEmuTpm.TimerStopped = TRUE;
    gEmuTpm.PowerLost    = TRUE;
    gEmuTpm.Locality     = 0;
}

int EmuTpmEnginePowerOn(const uint8_t* Image, const uint8_t* InstanceId)
{
    int status = MANUF_INVALID_CONFIG;
    EmuTpmHeapReset();
    gEmuTpm.Manufactured = FALSE;
    if(Image != NULL)
    {
        if(!EmuTpmNvValid(Image))
            return -1;
        CopyIn(gEmuTpm.Image, Image, EMU_TPM_NV_IMAGE_SIZE);
        gEmuTpm.Sequence = EmuTpmNvSequence(Image);
    }
    else
    {
        if(InstanceId == NULL)
            return -1;
        Fill(gEmuTpm.Image, 0, EMU_TPM_NV_ENGINE_OFFSET);
        Fill(&gEmuTpm.Image[EMU_TPM_NV_ENGINE_OFFSET], 0xFF, EMU_TPM_NV_ENGINE_SIZE);
        CopyIn(&gEmuTpm.Image[OFF_INSTANCE], InstanceId, EMU_TPM_NV_INSTANCE_SIZE);
        gEmuTpm.Sequence = 0;
    }
    SignalPowerOn();
    if(Image == NULL)
    {
        // TPM_Manufacture draws the primary seeds from the DRBG, which is
        // seeded from EmuTpmHookEntropy, and commits the first image.
        if(EmuTpmHookGuarded(ManufactureBody, &status) != 0 || status != MANUF_OK)
            return -2;
        gEmuTpm.Manufactured = TRUE;
        SignalPowerOn();
    }
    if(EmuTpmHookGuarded(InitBody, NULL) != 0 || g_inFailureMode)
        return -3;
    EmuTpmHeapReset();
    return 0;
}

typedef struct
{
    uint32_t       RequestSize;
    unsigned char* Request;
    uint32_t       ResponseSize;
    unsigned char* Response;
} EXEC_ARGS;

static void ExecBody(void* context)
{
    EXEC_ARGS* args    = context;
    args->ResponseSize = EMU_TPM_RESPONSE_CAPACITY;
    ExecuteCommand(args->RequestSize, args->Request, &args->ResponseSize, &args->Response);
}

void EmuTpmEngineExecute(uint8_t Locality, const uint8_t* Command, uint32_t CommandSize,
                         uint8_t* Response, uint32_t* ResponseSize)
{
    // ExecuteCommand may unmarshal in place; it gets its own copy.
    static _Alignas(16) uint8_t request[EMU_TPM_RESPONSE_CAPACITY];
    EXEC_ARGS args;
    if(CommandSize > sizeof(request))
        CommandSize = sizeof(request);
    CopyIn(request, Command, CommandSize);
    gEmuTpm.Locality  = Locality;
    args.RequestSize  = CommandSize;
    args.Request      = request;
    args.Response     = Response;
    args.ResponseSize = 0;
    if(EmuTpmHookGuarded(ExecBody, &args) != 0)
    {
        // Failure mode was entered mid-command: answer as the engine does
        // for every later command.
        args.Response = Response;
        if(EmuTpmHookGuarded(ExecBody, &args) != 0)
        {
            static const uint8_t failure[] = {0x80, 0x01, 0, 0, 0, 10, 0, 0, 0x01, 0x01};
            CopyIn(Response, failure, sizeof(failure));
            args.Response     = Response;
            args.ResponseSize = sizeof(failure);
        }
    }
    if(args.ResponseSize > EMU_TPM_RESPONSE_CAPACITY)
        args.ResponseSize = 0;
    if(args.Response != Response)
        CopyIn(Response, args.Response, args.ResponseSize);
    *ResponseSize = args.ResponseSize;
    // Nothing outlives a command; a failure mid-command may leave blocks.
    EmuTpmHeapReset();
}

uint8_t* EmuTpmEngineImage(void)
{
    return gEmuTpm.Image;
}

int EmuTpmEngineCommit(void)
{
    gEmuTpm.Sequence++;
    EmuTpmNvSeal(gEmuTpm.Image, gEmuTpm.Sequence);
    return EmuTpmHookCommit(gEmuTpm.Image);
}

uint64_t EmuTpmEngineSequence(void)
{
    return gEmuTpm.Sequence;
}

int EmuTpmEngineFailed(void)
{
    return g_inFailureMode ? 1 : 0;
}

int EmuTpmEngineManufactured(void)
{
    return gEmuTpm.Manufactured;
}

static void ConvertHashState(HASH_STATE* state, void (*Convert)(void**))
{
    if(state->type == HASH_STATE_EMPTY)
        return;
    if(state->def != NULL)
        Convert((void**)&state->def);
#if SMAC_IMPLEMENTED
    if(state->type == HASH_STATE_SMAC)
    {
        Convert((void**)&state->state.smac.smacMethods.data);
        Convert((void**)&state->state.smac.smacMethods.end);
    }
#endif
}

int EmuTpmEnginePrepareRemap(void (*Convert)(void** Pointer))
{
    unsigned i, j;
    int      live = (int)EmuTpmHeapLive();
    EmuTpmHeapReset();
    // The NV index cache keeps a pointer into RAM-backed index data.
    NvIndexCacheInit();
    // Hash, HMAC/MAC and event sequences keep pointers to method tables.
    for(i = 0; i < MAX_LOADED_OBJECTS; i++)
    {
        OBJECT*      object = &s_objects[i];
        HASH_OBJECT* hash   = (HASH_OBJECT*)object;
        if(!object->attributes.occupied)
            continue;
        if(object->attributes.hmacSeq)
            ConvertHashState(&hash->state.hmacState.hashState, Convert);
        else if(object->attributes.eventSeq)
            for(j = 0; j < HASH_COUNT; j++)
                ConvertHashState(&hash->state.hashState[j], Convert);
        else if(object->attributes.hashSeq)
            ConvertHashState(&hash->state.hashState[0], Convert);
    }
    return live == 0 ? 0 : -1;
}
