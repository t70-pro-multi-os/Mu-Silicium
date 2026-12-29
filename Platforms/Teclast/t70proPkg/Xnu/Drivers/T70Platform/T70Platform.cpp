// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "T70Platform.h"
#include "T70BoardState.h"
#include "../T70Ufs/T70UfsMemory.h"
#include <IOKit/IOLib.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>

extern "C" { extern uint64_t gDramBase, gDramSize; }

namespace T70 {
uint32_t readReg(IOMemoryMap *map, unsigned offset)
{
  uint32_t value = *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset);
  __asm__ volatile("dmb oshld" ::: "memory");
  return value;
}

IOMemoryMap *mapHandoff()
{
  constexpr uint64_t address = 0x43f7f000;
  if (!T70UfsRangeOutsideOwnedRam(address, 4096, gDramBase, gDramSize)) return nullptr;
  auto *memory = IODeviceMemory::withRange(address, 4096);
  if (!memory) return nullptr;
  auto *map = memory->map(kIOMapReadOnly | kIOMapInhibitCache);
  memory->release();
  if (map && (map->getLength() != 4096 || !map->getVirtualAddress() ||
              readReg(map, 0) != 0x48303754 || readReg(map, 4) != 1)) {
    map->release();
    return nullptr;
  }
  return map;
}

// GPIO and the panel have separate ExitBootServices records in this page.
static bool readPinHandoff(T70Pins &pins)
{
  auto *map = mapHandoff();
  if (!map) return false;
  uint32_t words[8];
  for (unsigned i = 0; i < 8; ++i) words[i] = readReg(map, 0x90 + 4 * i);
  bool valid = readReg(map, 0x90) == words[0] && readReg(map, 0xa0) == words[4] &&
               t70DecodePins(words, pins);
  map->release();
  return valid;
}
}

using T70::readReg;

// Retain firmware ownership. A domain in transition must not be reported as on.
class T70ScpSys : public IOService {
  OSDeclareDefaultStructors(T70ScpSys)
  IOMemoryMap *spm = nullptr;

  T70PowerState sample() const
  {
    uint32_t first = readReg(spm, 0x16c);
    uint32_t second = readReg(spm, 0x170);
    return t70DecodePower(first, second, readReg(spm, 0x16c));
  }

public:
  bool start(IOService *provider) override
  {
    if (!T70::isBoard() || !IOService::start(provider)) return false;
    spm = T70::mapRange(provider, 0, 0x10006000, 4096, kIOMapReadOnly);
    if (!spm) {
      IOService::stop(provider);
      return false;
    }
    T70PowerState state = sample();
    if (!state.valid || !setProperty("PowerDomainsOn", state.on, 32) ||
        !setProperty("PowerDomainsTransitioning", state.changing, 32)) {
      IOService::stop(provider);
      return false;
    }
    setName("MT6789 SCPSYS");
    IOLog("MT6789 SCPSYS: domains on 0x%x, changing 0x%x\n", state.on, state.changing);
    registerService();
    return true;
  }

  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    if (!function || !function->isEqualTo("T70ReadPowerDomain"))
      return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    if (!p1 || !p2) return kIOReturnBadArgument;
    unsigned id = *static_cast<const uint32_t *>(p1);
    if (id >= sizeof(t70DomainBits)) return kIOReturnBadArgument;
    if (isInactive() || !spm) return kIOReturnOffline;
    T70PowerState state = sample();
    uint32_t bit = 1u << t70DomainBits[id];
    if (!state.valid || (state.changing & bit)) return kIOReturnNotReady;
    *static_cast<bool *>(p2) = (state.on & bit) != 0;
    return kIOReturnSuccess;
  }

  void free() override
  {
    OSSafeReleaseNULL(spm);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(T70ScpSys, IOService)

class T70Gpio : public IOService {
  OSDeclareDefaultStructors(T70Gpio)
  IOMemoryMap *gpio = nullptr;
  IOMemoryMap *rt = nullptr;
  IOMemoryMap *resetBank = nullptr;
  T70Pins pins = {};

  bool sample(unsigned pin, bool &high) const
  {
    if (pin >= pins.count) return false;
    const unsigned group = (pin / 32) * 16;
    const uint32_t bit = 1u << (pin % 32);
    const uint32_t mode = readReg(gpio, 0x300 + (pin / 8) * 16);
    if (((mode >> (pin % 8 * 4)) & 0xf) || (readReg(gpio, group) & bit)) return false;
    if (pin == 9) {
      // GPIO152 is shared with the display. Use the live pin state only.
      constexpr uint32_t reset = 1u << 24;
      if (!pins.touch || !resetBank || !(readReg(rt, 0x80) & 1) ||
          !(readReg(resetBank, 0xd0) & (1u << 22)) || (readReg(gpio, 0x430) & 15) ||
          !(readReg(gpio, 0x40) & reset) || !(readReg(gpio, 0x140) & reset) ||
          !(readReg(gpio, 0x240) & reset)) return false;
    }
    if (pin == 0 && !(readReg(rt, 0x70) & (1u << 20))) return false;
    high = (readReg(gpio, 0x200 + group) & bit) != 0;
    return true;
  }

public:
  bool start(IOService *provider) override
  {
    if (!T70::isBoard() || !T70::readPinHandoff(pins) || !IOService::start(provider)) return false;
    gpio = T70::mapRange(provider, 0, 0x10005000, 4096, kIOMapReadOnly);
    rt = T70::mapRange(provider, 6, 0x11ea0000, 4096, kIOMapReadOnly);
    if (pins.touch) resetBank = T70::mapRange(provider, 4, 0x11e20000, 4096, kIOMapReadOnly);
    if (!gpio || !rt || !setProperty("PinCount", pins.count, 32) ||
        !setProperty("HimaxHandoff", pins.touch)) {
      IOService::stop(provider);
      return false;
    }
    bool high;
    if (sample(9, high)) setProperty("HimaxIRQActiveAtStart", !high);
    if (sample(0, high)) setProperty("HallInputHighAtStart", high);
    setName("MT6789 GPIO");
    IOLog("MT6789 GPIO: %u pins, retained HX83132 %u\n", pins.count, pins.touch);
    registerService();
    return true;
  }

  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    if (!function || !function->isEqualTo("T70ReadGPIOInput"))
      return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    if (!p1 || !p2 || *static_cast<const uint32_t *>(p1) >= pins.count) return kIOReturnBadArgument;
    if (isInactive() || !gpio || !rt) return kIOReturnOffline;
    return sample(*static_cast<const uint32_t *>(p1), *static_cast<bool *>(p2)) ?
           kIOReturnSuccess : kIOReturnNotReady;
  }

  void free() override
  {
    OSSafeReleaseNULL(gpio);
    OSSafeReleaseNULL(rt);
    OSSafeReleaseNULL(resetBank);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(T70Gpio, IOService)

class T70Keypad : public IOService {
  OSDeclareDefaultStructors(T70Keypad)
  IOMemoryMap *keypad = nullptr;

  uint16_t read16(unsigned offset) const
  {
    uint16_t value = *reinterpret_cast<volatile uint16_t *>(keypad->getVirtualAddress() + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
  }

  bool sample(uint32_t &buttons) const
  {
    if (!keypad || !(read16(0x24) & 1) || (read16(0x18) & 0x3fff) != 1024) return false;
    buttons = ~read16(4) & 3u; // Active low: volume up, volume down.
    return true;
  }

public:
  bool start(IOService *provider) override
  {
    if (!T70::isBoard() || !IOService::start(provider)) return false;
    keypad = T70::mapRange(provider, 0, 0x10010000, 4096, kIOMapReadOnly);
    uint32_t buttons;
    if (!sample(buttons) || !setProperty("VolumeKeysAtStart", buttons, 32)) {
      IOService::stop(provider);
      return false;
    }
    setName("MT6789 Keypad");
    IOLog("MT6789 Keypad: retained volume keys 0x%x\n", buttons);
    registerService();
    return true;
  }

  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *function, bool wait, void *p1, void *p2,
                               void *p3, void *p4) override
  {
    if (!function || !function->isEqualTo("T70ReadVolumeKeys"))
      return IOService::callPlatformFunction(function, wait, p1, p2, p3, p4);
    if (!p1) return kIOReturnBadArgument;
    if (isInactive()) return kIOReturnOffline;
    return sample(*static_cast<uint32_t *>(p1)) ? kIOReturnSuccess : kIOReturnNotReady;
  }

  void free() override
  {
    OSSafeReleaseNULL(keypad);
    IOService::free();
  }
};
OSDefineMetaClassAndStructors(T70Keypad, IOService)

// Report the mode retained by SEC and DarwinBoot without touching panel power,
// the DSI command queue or the reset pin shared with Himax.
class T70BootDisplay : public IOService {
  OSDeclareDefaultStructors(T70BootDisplay)
public:
  bool start(IOService *provider) override
  {
    PE_Video video = {};
    if (!T70::isBoard() || !T70::hasRange(provider, 0, 0x14013000, 4096) ||
        PE_current_console(&video) != 0 || !video.v_baseAddr ||
        !t70ValidMode(video.v_width, video.v_height, video.v_rowBytes, video.v_depth) ||
        !IOService::start(provider)) return false;
    if (!setProperty("Width", video.v_width, 32) || !setProperty("Height", video.v_height, 32) ||
        !setProperty("BytesPerRow", video.v_rowBytes, 32) || !setProperty("Depth", video.v_depth, 32) ||
        !setProperty("Rotation", video.v_rotate, 8)) {
      IOService::stop(provider);
      return false;
    }
    setName("MT6789 DSI0");
    IOLog("MT6789 DSI0: retained console %lux%lu, stride %lu\n",
          video.v_width, video.v_height, video.v_rowBytes);
    registerService();
    return true;
  }
};
OSDefineMetaClassAndStructors(T70BootDisplay, IOService)
