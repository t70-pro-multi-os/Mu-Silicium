// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "T70Platform.h"
#include "../T70Ufs/T70UfsMemory.h"
#include <IOKit/IOLib.h>

extern "C" { extern uint64_t gDramBase, gDramSize; }

namespace MT6789 {
inline IOMemoryMap *mapWindow(uint64_t base, uint64_t length, IOOptionBits access)
{
  if (!T70UfsRangeOutsideOwnedRam(base, length, gDramBase, gDramSize)) return nullptr;
  auto *memory = IODeviceMemory::withRange(base, length);
  if (!memory) return nullptr;
  auto *map = memory->map(kIOMapInhibitCache | access);
  memory->release();
  if (map && (map->getLength() != length || !map->getVirtualAddress())) {
    map->release();
    return nullptr;
  }
  return map;
}

inline IOMemoryMap *mapInfra(IOService *provider, IOOptionBits access)
{
  const uint64_t window[] = {0x10001000, 4096};
  if (!T70::property(provider, "infracfg-ao", window, sizeof(window))) return nullptr;
  return mapWindow(window[0], window[1], access);
}

inline void writeReg(IOMemoryMap *map, unsigned offset, uint32_t value)
{
  *reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + offset) = value;
  __asm__ volatile("dsb oshst" ::: "memory");
}
}
