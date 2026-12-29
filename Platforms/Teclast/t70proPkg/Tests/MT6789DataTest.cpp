// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real removable-boot seed in the same sparse implementation as XNU.
#include "SparseDisk.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

struct Buffer {
  uint8_t data[8192] = {};
  bool fail = false;
  uint8_t *allocate() { return fail ? nullptr : static_cast<uint8_t *>(calloc(1, 4096)); }
  uint64_t read(uint64_t off, void *p, uint64_t n) {
    assert(off + n <= sizeof(data));
    memcpy(p, data + off, n);
    return n;
  }
  uint64_t copy(uint64_t off, const void *p, uint64_t n) {
    assert(off + n <= sizeof(data));
    memcpy(data + off, p, n);
    return n;
  }
};

int main(int argc, char **argv) {
  assert(argc == 2);
  std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
  assert(input && input.tellg() > 32 && input.tellg() <= (32 << 20));
  std::vector<uint8_t> encoded(input.tellg());
  input.seekg(0);
  assert(input.read(reinterpret_cast<char *>(encoded.data()), encoded.size()));
  uint64_t size = 0;
  assert(!ramPackedLayout(encoded.data(), encoded.size() - 1, &size));
  // Generic RamBlock also handles large seeds. The EFI entry point separately
  // restricts boot media to one GiB (DATA_WRONG_SIZE in XnuBootTest).
  auto boundary = encoded;
  for (uint64_t limit : {0x80001000ULL, 1ULL << 40, (1ULL << 40) + 4096}) {
    memcpy(boundary.data() + 16, &limit, sizeof(limit));
    assert(ramPackedLayout(boundary.data(), boundary.size(), &size) == (limit <= (1ULL << 40)));
  }
  assert(ramPackedLayout(encoded.data(), encoded.size(), &size) && size == 1ULL << 30);
  std::vector<uint8_t *> pages(size >> 12, nullptr);
  RamSparseDisk disk{pages.data(), size, 0};
  Buffer op;
  bool oom = false;
  assert(ramSparseImport(disk, encoded.data(), encoded.size(), op));
  assert(ramSparseIO(disk, false, 0, 4096, op, oom) == 4096 && !memcmp(op.data + 32, "NXSB", 4));
  // Differential I/O in an initially empty region, including cross-page writes.
  const uint64_t base = size / 2;
  std::vector<uint8_t> expected(64 * 4096, 0);
  for (unsigned i = 0; i < 64; ++i) assert(!pages[(base >> 12) + i]);
  op.fail = true;
  assert(!ramSparseIO(disk, true, base, 1, op, oom) && oom);
  op.fail = false;
  uint64_t state = 42;
  for (unsigned i = 0; i < 4000; ++i) {
    state = state * 6364136223846793005ULL + 1;
    uint64_t at = state % expected.size();
    uint64_t n = std::min<uint64_t>(1 + (state >> 32) % sizeof(op.data), expected.size() - at);
    bool write = i % 3;
    if (write) memset(op.data, i, n);
    assert(ramSparseIO(disk, write, base + at, n, op, oom) == n && !oom);
    if (write) memcpy(expected.data() + at, op.data, n);
    else assert(!memcmp(op.data, expected.data() + at, n));
  }
  assert(!ramSparseIO(disk, true, size - 1, 2, op, oom));
  assert(!ramSparseIO(disk, false, UINT64_MAX, 1, op, oom));
  for (auto *page : pages) free(page);
  puts("PASS: 1 GiB Data seed, format limits, 4000 RAM operations, OOM and device bounds");
}
