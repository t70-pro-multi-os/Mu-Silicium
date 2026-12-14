// SPDX-License-Identifier: BSD-2-Clause-Patent
// Platform services the TPM reference engine calls (_plat__*). The engine NV
// lives inside the persistent image (EmuTpm/NvImage.h); a commit seals the
// whole image and hands it to the environment.
#include <TpmConfiguration/TpmBuildSwitches.h>
#include <TpmConfiguration/TpmProfile.h>
#include <public/BaseTypes.h>
#include <public/MinMax.h>
#include <platform_interface/tpm_to_platform_interface.h>
#include <platform_interface/platform_to_tpm_interface.h>
#include <EmuTpm/NvImage.h>
#include <EmuTpm/Engine.h>
#include "EmuTpmPlatformState.h"

MUST_BE(NV_MEMORY_SIZE == EMU_TPM_NV_ENGINE_SIZE);
#if ACT_SUPPORT || VENDOR_PERMANENT_AUTH_ENABLED || FW_LIMITED_SUPPORT || SVN_LIMITED_SUPPORT
#  error profile option without platform support
#endif

// Reported through TPM2_GetCapability(TPM_PT_MANUFACTURER, TPM_PT_VENDOR_*).
// Not a registered vendor id: this is an emulator, not a product.
#define EMU_MANUFACTURER "EMU "
#define EMU_VENDOR_1     "Emul"
#define EMU_VENDOR_2     "ated"
#define EMU_VENDOR_3     " TPM"
#define EMU_FIRMWARE_V1  0x20240125U  // engine release (spec 1.83)
#define EMU_FIRMWARE_V2  0x00010000U  // platform layer 1.0

EMU_TPM_PLATFORM_STATE gEmuTpm;

static uint32_t Code(const char s[4])
{
    const uint8_t* b = (const uint8_t*)s;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static uint8_t* EngineNv(void)
{
    return &gEmuTpm.Image[EMU_TPM_NV_ENGINE_OFFSET];
}

// ---- Time ------------------------------------------------------------------

LIB_EXPORT int _plat__IsCanceled(void)
{
    return FALSE;  // commands run to completion inside one invocation
}

LIB_EXPORT uint64_t _plat__TimerRead(void)
{
    return EmuTpmHookNowMs() - gEmuTpm.TimerBase;
}

LIB_EXPORT int _plat__TimerWasReset(void)
{
    int was               = gEmuTpm.TimerReset;
    gEmuTpm.TimerReset    = FALSE;
    return was;
}

LIB_EXPORT int _plat__TimerWasStopped(void)
{
    int was               = gEmuTpm.TimerStopped;
    gEmuTpm.TimerStopped  = FALSE;
    return was;
}

LIB_EXPORT void _plat__ClockRateAdjust(_plat__ClockAdjustStep adjustment)
{
    // The counter is the architectural timer; its rate is not adjustable.
    NOT_REFERENCED(adjustment);
}

// ---- Entropy, locality, presence ---------------------------------------------

LIB_EXPORT int32_t _plat__GetEntropy(unsigned char* entropy, uint32_t amount)
{
    if(amount == 0)
        return 0;
    return EmuTpmHookEntropy(entropy, amount);
}

LIB_EXPORT unsigned char _plat__LocalityGet(void)
{
    return gEmuTpm.Locality;
}

LIB_EXPORT int _plat__PhysicalPresenceAsserted(void)
{
    // No physical-presence signal exists; firmware uses platform authorization.
    return FALSE;
}

LIB_EXPORT int _plat__WasPowerLost(void)
{
    int was           = gEmuTpm.PowerLost;
    gEmuTpm.PowerLost = FALSE;
    return was;
}

LIB_EXPORT NORETURN void _plat__Fail(void)
{
    EmuTpmHookFail();
}

// ---- NV ------------------------------------------------------------------------

static int InRange(unsigned int offset, unsigned int size)
{
    return offset <= NV_MEMORY_SIZE && size <= NV_MEMORY_SIZE - offset;
}

static void Copy(void* to, const void* from, unsigned int size)
{
    uint8_t*       t = to;
    const uint8_t* f = from;
    if(t < f)
        while(size--)
            *t++ = *f++;
    else
        while(size--)
            t[size] = f[size];
}

LIB_EXPORT int _plat__NVEnable(void* platParameter, size_t paramSize)
{
    NOT_REFERENCED(platParameter);
    NOT_REFERENCED(paramSize);
    return 0;  // the image is loaded before the engine starts
}

LIB_EXPORT int _plat__GetNvReadyState(void)
{
    return NV_READY;
}

LIB_EXPORT int _plat__NvMemoryRead(unsigned int startOffset, unsigned int size, void* data)
{
    if(!InRange(startOffset, size))
        return FALSE;
    Copy(data, EngineNv() + startOffset, size);
    return TRUE;
}

LIB_EXPORT int _plat__NvGetChangedStatus(unsigned int startOffset, unsigned int size, void* data)
{
    const uint8_t* nv = EngineNv() + startOffset;
    const uint8_t* d  = data;
    unsigned int   i;
    if(!InRange(startOffset, size))
        return NV_INVALID_LOCATION;
    for(i = 0; i < size; i++)
        if(nv[i] != d[i])
            return NV_HAS_CHANGED;
    return NV_IS_SAME;
}

LIB_EXPORT int _plat__NvMemoryWrite(unsigned int startOffset, unsigned int size, void* data)
{
    if(!InRange(startOffset, size))
        return FALSE;
    Copy(EngineNv() + startOffset, data, size);
    return TRUE;
}

LIB_EXPORT int _plat__NvMemoryClear(unsigned int startOffset, unsigned int size)
{
    uint8_t* nv = EngineNv() + startOffset;
    if(!InRange(startOffset, size))
        return FALSE;
    while(size--)
        *nv++ = 0xFF;
    return TRUE;
}

LIB_EXPORT int _plat__NvMemoryMove(unsigned int sourceOffset, unsigned int destOffset, unsigned int size)
{
    if(!InRange(sourceOffset, size) || !InRange(destOffset, size))
        return FALSE;
    Copy(EngineNv() + destOffset, EngineNv() + sourceOffset, size);
    return TRUE;
}

LIB_EXPORT int _plat__NvCommit(void)
{
    // 0 is success; anything else puts the engine into failure mode.
    return EmuTpmEngineCommit() == 0 ? 0 : 1;
}

LIB_EXPORT void _plat__TearDown(void) {}

// ---- Identity --------------------------------------------------------------

LIB_EXPORT void _plat__GetPlatformManufactureData(uint8_t* pPlatformPersistentData,
                                                  uint32_t bufferSize)
{
    while(bufferSize--)
        *pPlatformPersistentData++ = 0xFF;
}

LIB_EXPORT uint32_t _plat__GetManufacturerCapabilityCode(void)
{
    return Code(EMU_MANUFACTURER);
}

LIB_EXPORT uint32_t _plat__GetVendorCapabilityCode(int index)
{
    switch(index)
    {
        case 1:
            return Code(EMU_VENDOR_1);
        case 2:
            return Code(EMU_VENDOR_2);
        case 3:
            return Code(EMU_VENDOR_3);
        default:
            return 0;
    }
}

LIB_EXPORT uint32_t _plat__GetTpmFirmwareVersionHigh(void)
{
    return EMU_FIRMWARE_V1;
}

LIB_EXPORT uint32_t _plat__GetTpmFirmwareVersionLow(void)
{
    return EMU_FIRMWARE_V2;
}

LIB_EXPORT uint16_t _plat__GetTpmFirmwareSvn(void)
{
    return 0;
}

LIB_EXPORT uint16_t _plat__GetTpmFirmwareMaxSvn(void)
{
    return 0;
}

LIB_EXPORT uint32_t _plat__GetTpmType(void)
{
    return 1;
}
