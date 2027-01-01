// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSData.h>

namespace T70 {
IOMemoryMap *mapHandoff();
uint32_t readReg(IOMemoryMap *map, unsigned offset);

inline bool property(const IORegistryEntry *entry, const char *key, const void *value, size_t length)
{
  auto *data = OSDynamicCast(OSData, entry->getProperty(key));
  return data && data->getLength() == length && memcmp(data->getBytesNoCopy(), value, length) == 0;
}

inline bool isBoard()
{
  auto *root = IORegistryEntry::fromPath("/", gIODTPlane);
  if (!root) return false;
  const char compatible[] = "mediatek,MT6789";
  const char model[] = "Teclast T70 Pro";
  const char vmTargetType[] = "vma2macosap";
  /* The macOS userspace boot grafts the shipped 23G93 virtual-platform
   * identity onto the root so launchd finds its original apticket; the stock
   * T70 tree keeps its own root identity. Both count as this board. */
  bool match = property(root, "target-type", vmTargetType, sizeof(vmTargetType)) ||
               (property(root, "compatible", compatible, sizeof(compatible)) &&
                property(root, "model", model, sizeof(model)));
  root->release();
  return match;
}

inline bool hasRange(IOService *provider, unsigned index, uint64_t address, uint64_t bytes)
{
  auto *range = provider->getDeviceMemoryWithIndex(index);
  IOByteCount length = 0;
  return range && range->getLength() == bytes &&
         range->getPhysicalSegment(0, &length, kIOMemoryMapperNone) == address && length == bytes;
}

inline IOMemoryMap *mapRange(IOService *provider, unsigned index, uint64_t address,
                             uint64_t bytes, IOOptionBits access)
{
  if (!hasRange(provider, index, address, bytes)) return nullptr;
  auto *map = provider->mapDeviceMemoryWithIndex(index, kIOMapAnywhere | kIOMapInhibitCache | access);
  if (map && (!map->getVirtualAddress() || map->getLength() != bytes)) {
    map->release();
    return nullptr;
  }
  return map;
}
}
