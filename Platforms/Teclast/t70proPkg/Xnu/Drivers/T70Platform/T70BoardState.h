// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// DT power-domain IDs in mt6789-power.h -> SPM PWR_STATUS bits.
constexpr uint8_t t70DomainBits[] = {0, 1, 2, 3, 4, 5, 13, 15, 16, 18, 21, 22, 23, 24, 25};

struct T70PowerState {
  uint32_t on;
  uint32_t changing;
  bool valid;
};

inline T70PowerState t70DecodePower(uint32_t first, uint32_t second, uint32_t last)
{
  if (first == UINT32_MAX || second == UINT32_MAX || last == UINT32_MAX) return {};
  uint32_t mask = 0;
  for (uint8_t bit : t70DomainBits) mask |= 1u << bit;
  return {first & second & last & mask, ((first ^ second) | (second ^ last)) & mask, true};
}

struct T70Pins {
  uint32_t count;
  bool touch;
};

inline bool t70DecodePins(const uint32_t words[8], T70Pins &pins)
{
  pins = {};
  if (words[0] != 1 || words[1] != 188 || words[2] != 126 || words[3] != 1) return false;
  pins.count = words[1];
  pins.touch = words[4] == 1 && words[5] == 0x48 && words[6] == 9 && words[7] == 1;
  return true;
}

inline bool t70ValidMode(uint64_t width, uint64_t height, uint64_t stride, uint64_t depth)
{
  const bool panel = (width == 1400 && height == 2240) || (width == 2240 && height == 1400);
  return panel && depth == 32 && stride >= width * 4 && stride <= UINT32_MAX && !(stride & 3);
}
