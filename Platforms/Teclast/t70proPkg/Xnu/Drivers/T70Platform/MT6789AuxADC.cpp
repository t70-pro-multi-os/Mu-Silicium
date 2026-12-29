// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MT6789SensorIO.h"
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
extern "C" {
#include <Library/MtkThermalCore.h>
}

using T70::readReg;
using MT6789::writeReg;

class MT6789AuxADC : public IOService {
  OSDeclareDefaultStructors(MT6789AuxADC)
  IOMemoryMap *adc = nullptr;
  IOMemoryMap *infra = nullptr;
  IOLock *gate = nullptr;
  int gain = 0;
  int offset = 0;

  bool waitSample(unsigned reg, bool ready, uint32_t &raw)
  {
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
      raw = readReg(adc, reg);
      if (raw == UINT32_MAX) return false;
      if (((raw & 0x1000u) != 0) == ready) return true;
      IODelay(10);
    }
    return false;
  }

  bool measure(unsigned channel, int &temperature)
  {
    // INFRACFG_AO bank 1, bit 10, controlled by firmware. Do not touch a gated ADC.
    if (channel > 1 || (readReg(infra, 0x94) & (1u << 10))) return false;
    const uint32_t power = 1u << 14;
    uint32_t original = readReg(adc, 0x94);
    if (original == UINT32_MAX || readReg(adc, 4) || readReg(adc, 0x10)) return false;
    if (!(original & power)) {
      writeReg(adc, 0x94, original | power);
      IODelay(1000);
    }
    const uint32_t trigger = 1u << channel;
    unsigned reg = 0x14 + 4 * channel;
    uint32_t code = 0;
    uint32_t state = readReg(adc, 0x94);
    bool valid = state != UINT32_MAX && (state & power) && waitSample(reg, false, code);
    if (valid) {
      writeReg(adc, 8, trigger);
      IODelay(25);
      valid = waitSample(reg, true, code);
      writeReg(adc, 0xc, trigger);
    }
    if (!(original & power)) {
      uint32_t current = readReg(adc, 0x94);
      if (current != UINT32_MAX && !readReg(adc, 4)) writeReg(adc, 0x94, current & ~power);
    }
    if (!valid) return false;
    int adjusted = 4096 * (static_cast<int>(code & 0xfff) - offset) / (4096 + gain);
    MTK_THERMAL_SAMPLE sample = {};
    if (!MtkThermalApNtcConvert(adjusted * 1500 / 4096, &sample) || sample.Clamped) return false;
    temperature = sample.MilliCelsius;
    return true;
  }

public:
  bool start(IOService *provider) override
  {
    uint32_t trim = 0;
    if (!T70::isBoard() || !PE_parse_boot_argn("mt6789-adc", &trim, sizeof(trim)) ||
        trim > 0x1fffff || !IOService::start(provider)) return false;
    if (trim & (1u << 20)) {
      gain = static_cast<int>((trim >> 10) & 1023) - 512;
      offset = static_cast<int>(trim & 1023) - 512;
    }
    gate = IOLockAlloc();
    infra = MT6789::mapInfra(provider, kIOMapReadOnly);
    adc = T70::mapRange(provider, 0, 0x11001000, 4096, 0);
    if (!gate || !infra || !adc) {
      IOService::stop(provider);
      return false;
    }
    setName("MT6789 AUXADC");
    for (unsigned channel = 0; channel < 2; ++channel) {
      int value;
      if (measure(channel, value)) {
        setProperty(channel ? "LTENTCMilliCelsius" : "BoardNTCMilliCelsius", value, 32);
        IOLog("MT6789 AUXADC: %s NTC %d mC\n", channel ? "LTE" : "board", value);
      }
    }
    registerService();
    return true;
  }

  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *key, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    if (!key || !key->isEqualTo("MT6789ReadNTC"))
      return IOService::callPlatformFunction(key, wait, p1, p2, p3, p4);
    if (!p1 || !p2 || *static_cast<unsigned *>(p1) > 1) return kIOReturnBadArgument;
    if (!gate || isInactive()) return kIOReturnOffline;
    IOLockLock(gate);
    bool valid = measure(*static_cast<unsigned *>(p1), *static_cast<int *>(p2));
    IOLockUnlock(gate);
    return valid ? kIOReturnSuccess : kIOReturnNotReady;
  }

  void free() override
  {
    if (gate) IOLockFree(gate);
    OSSafeReleaseNULL(infra);
    OSSafeReleaseNULL(adc);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(MT6789AuxADC, IOService)
