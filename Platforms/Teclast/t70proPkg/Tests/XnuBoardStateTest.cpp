// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../Xnu/Drivers/T70Platform/T70BoardState.h"
#include "../Xnu/Drivers/T70Platform/T70Calendar.h"
#include <cassert>
#include <cstdio>

int main()
{
  constexpr uint32_t display = 1u << 21;
  auto stable = t70DecodePower(display, display, display);
  assert(stable.valid && stable.on == display && !stable.changing);
  for (unsigned position = 0; position < 3; ++position) {
    uint32_t values[] = {display, display, display};
    values[position] = 0;
    auto state = t70DecodePower(values[0], values[1], values[2]);
    assert(state.valid && !state.on && state.changing == display);
    values[position] = UINT32_MAX;
    assert(!t70DecodePower(values[0], values[1], values[2]).valid);
  }
  T70Pins pins = {};
  uint32_t record[] = {1, 188, 126, 1, 1, 0x48, 9, 1};
  assert(t70DecodePins(record, pins) && pins.touch && pins.count == 188);
  for (unsigned i = 0; i < 8; ++i) {
    record[i] ^= 1;
    assert(t70DecodePins(record, pins) == (i >= 4));
    assert(!pins.touch);
    record[i] ^= 1;
  }
  assert(t70ValidMode(2240, 1400, 8960, 32));
  assert(t70ValidMode(1400, 2240, 5600, 32));
  assert(!t70ValidMode(2240, 1400, 8956, 32));
  assert(!t70ValidMode(2240, 1400, 8960, 16));

  uint16_t fields[] = {59, 59, 23, 29, 0, 2, 32}; // 2000-02-29
  assert(t70CalendarSeconds(fields) == 951868799);
  fields[6] = 33;
  assert(!t70CalendarSeconds(fields));
  fields[6] = 32;
  unsigned reads = 0;
  auto clock = [&](unsigned reg, uint16_t &value) {
    assert(reg == 0x592 + 2 * (reads % 8 % 7));
    value = fields[(reg - 0x592) / 2];
    if (++reads == 8) value = 0; // seconds rolled over during the first sample
    return true;
  };
  assert(t70ReadCalendar(clock) == 951868799 && reads == 16);
  reads = 0;
  assert(!t70ReadCalendar([&](unsigned, uint16_t &value) {
    value = (++reads % 8 == 0);
    return true;
  }));
  assert(reads == 24);
  assert(!t70ReadCalendar([](unsigned, uint16_t &) { return false; }));
  puts("PASS: T70 power transitions, pin handoff, retained display and RTC rollover");
}
