// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <string.h>

namespace MT6789 {
struct RestoreWindow {
  uint32_t first;
  uint32_t count;
};

static uint64_t restoreU64(const uint8_t *p) {
  uint64_t n;
  memcpy(&n, p, sizeof(n));
  return n;
}

static uint32_t restoreU32(const uint8_t *p) {
  uint32_t n;
  memcpy(&n, p, sizeof(n));
  return n;
}

// A whole external disk has an ESP followed by one userdata partition, in
// 512-byte sectors. No physical UFS geometry is used. Caller checks both CRCs.
static bool locateUserdata(const uint8_t *gpt, uint32_t last, RestoreWindow &out) {
  const uint8_t *entry = gpt + 512 + 128;
  const uint8_t linuxData[] = {0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47,
                               0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4};
  const uint16_t name[] = {'u','s','e','r','d','a','t','a',0};
  const uint64_t start = restoreU64(entry + 32), end = restoreU64(entry + 40);
  if (memcmp(entry, linuxData, sizeof(linuxData)) || memcmp(entry + 56, name, sizeof(name)) ||
      restoreU64(gpt + 32) != last || restoreU64(gpt + 48) >= last ||
      start <= restoreU64(gpt + 512 + 40) || start < restoreU64(gpt + 40) ||
      end > restoreU64(gpt + 48) || end < start || end - start + 1 != 9382658048ULL / 512) return false;
  const uint8_t empty[16] = {};
  for (unsigned i = 2; i < 128; ++i)
    if (memcmp(gpt + 512 + i * 128, empty, sizeof(empty))) return false;
  out = {static_cast<uint32_t>(start), static_cast<uint32_t>(end - start + 1)};
  return true;
}

// The caller pins the entire SHNGROOT layout header before publishing any disk.
// This is geometry validation only. Filesystem authentication remains in APFS.
static bool parseRestore(const uint8_t *header, RestoreWindow data, RestoreWindow disks[2]) {
  if (memcmp(header, "SHNGROOT", 8) || restoreU32(header + 8) != 1 ||
      restoreU32(header + 12) != 2 || restoreU64(header + 16) != uint64_t(data.count) * 512 ||
      uint64_t(data.first) + data.count > (1ULL << 32)) return false;
  uint64_t cursor = 1 << 20;
  for (unsigned i = 0; i < 2; ++i) {
    const uint8_t *p = header + 24 + 128 * i;
    const uint64_t offset = restoreU64(p + 32), bytes = restoreU64(p + 40);
    if (memcmp(p, i ? "SystemOS" : "OS", i ? 9 : 3) ||
        restoreU32(p + 48) != 512 || restoreU32(p + 52) != 1 ||
        offset < cursor || (offset & 0xfffff) || !bytes || (bytes & 511) ||
        offset > uint64_t(data.count) * 512 || bytes > uint64_t(data.count) * 512 - offset) return false;
    disks[i] = {static_cast<uint32_t>(data.first + offset / 512), static_cast<uint32_t>(bytes / 512)};
    cursor = offset + bytes;
  }
  return true;
}
}
