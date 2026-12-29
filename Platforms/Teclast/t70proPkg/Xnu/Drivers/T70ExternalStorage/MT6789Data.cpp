// SPDX-License-Identifier: BSD-2-Clause-Patent
// Volatile APFS Data for external boot. No UFS or removable writes.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <sys/errno.h>
#include <sys/param.h>

extern "C" {
// XNU statically links the optional store callbacks even in volatile mode.
// Mode zero means no store. Refuse every operation including probe and sync.
unsigned native_ufs_store_mode(void) { return 0; }
unsigned native_ufs_store_gpt_check(void) { return 0; }
int native_ufs_store_open(uint64_t, uint64_t *, const char **why) {
  if (why) *why = "external boot has volatile Data";
  return 0;
}
int native_ufs_store_read(uint64_t, uint32_t, void *) { return 0; }
int native_ufs_store_write(uint64_t, uint32_t, const void *) { return 0; }
int native_ufs_store_sync(void) { return 0; }

int native_ram_block_volume_seed(const char *, dev_t *, char *, size_t,
                                 uint64_t *, uint64_t *, uint8_t *);

// Select only a unique IOMedia whose provider is NativeRamBlock. The
// digest ties the launch request to the exact initial disk expanded in RAM.
int mt6789_data_volume(dev_t *device, char *path, size_t size) {
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  if (!chosen) return ENOENT;
  auto *identity = OSDynamicCast(OSData, chosen->getProperty("data-volume-uuid"));
  auto *digest = OSDynamicCast(OSData, chosen->getProperty("data-seed-sha256"));
  char uuid[37];
  uint8_t expected[32];
  if (!identity || identity->getLength() != sizeof(uuid) ||
      !digest || digest->getLength() != sizeof(expected)) {
    chosen->release();
    return ENOENT;
  }
  memcpy(uuid, identity->getBytesNoCopy(), sizeof(uuid));
  memcpy(expected, digest->getBytesNoCopy(), sizeof(expected));
  chosen->release();
  if (uuid[36] || strnlen(uuid, sizeof(uuid)) != 36) return EINVAL;

  for (unsigned attempt = 0; attempt < 200; ++attempt) {
    uint64_t base, bytes;
    uint8_t actual[32];
    if (native_ram_block_volume_seed(uuid, device, path, size, &base, &bytes, actual)) {
      if (bytes != (1ULL << 30) || memcmp(expected, actual, sizeof(actual))) return EINVAL;
      IOLog("APFS Data: selected RAM volume %s on %s\n", uuid, path);
      return 0;
    }
    IOSleep(50);
  }
  return ETIMEDOUT;
}
}
