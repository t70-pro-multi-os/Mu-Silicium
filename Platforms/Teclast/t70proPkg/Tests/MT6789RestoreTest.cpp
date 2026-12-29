// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MT6789Restore.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <vector>

static void put64(uint8_t *p, uint64_t n) { memcpy(p, &n, 8); }

int main(int argc, char **argv) {
  assert(argc == 2);
  std::ifstream f(argv[1], std::ios::binary | std::ios::ate);
  assert(f);
  auto last = static_cast<uint32_t>(f.tellg() / 512 - 1);
  std::vector<uint8_t> gpt(33 * 512), header(4096);
  f.seekg(512);
  assert(f.read(reinterpret_cast<char *>(gpt.data()), gpt.size()));
  MT6789::RestoreWindow data = {}, disks[2] = {};
  assert(MT6789::locateUserdata(gpt.data(), last, data));
  assert(!MT6789::locateUserdata(gpt.data(), last - 1, data));
  for (size_t i : {640, 672, 680, 696, 768}) {
    auto bad = gpt;
    bad[i] ^= 1;
    assert(!MT6789::locateUserdata(bad.data(), last, data));
  }
  f.seekg(uint64_t(data.first) * 512);
  assert(f.read(reinterpret_cast<char *>(header.data()), header.size()));
  assert(MT6789::parseRestore(header.data(), data, disks));
  assert(disks[0].count == 11870275 && disks[1].count == 6451200);
  assert(disks[0].first == 528384 && disks[1].first == 12400640);
  for (size_t i : {0, 8, 12, 16, 24, 56, 64, 72, 76, 152, 184, 192, 200, 204}) {
    auto bad = header;
    bad[i] ^= 1;
    assert(!MT6789::parseRestore(bad.data(), data, disks));
  }
  for (uint64_t offset : {0ULL, 1048576ULL, 1ULL << 63}) {
    auto bad = header;
    put64(bad.data() + 184, offset);
    assert(!MT6789::parseRestore(bad.data(), data, disks));
  }
  data.first = UINT32_MAX;
  assert(!MT6789::parseRestore(header.data(), data, disks));
  puts("PASS: 21H461 whole disks, GPT bounds, duplicate/overlapping and malformed inputs");
}
