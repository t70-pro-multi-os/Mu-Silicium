// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// MT6366 retains UTC in the MT6358 calendar layout, year zero is 1968.
inline bool t70Leap(unsigned year)
{
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

inline uint64_t t70CalendarSeconds(const uint16_t fields[7])
{
  const unsigned second = fields[0] & 63;
  const unsigned minute = fields[1] & 63;
  const unsigned hour = fields[2] & 31;
  const unsigned day = fields[3] & 31;
  const unsigned month = fields[5] & 15;
  const unsigned year = 1968 + (fields[6] & 127);
  if (year < 1970 || month < 1 || month > 12 || day < 1 ||
      hour > 23 || minute > 59 || second > 59) return 0;
  const unsigned lengths[] = {31, t70Leap(year) ? 29u : 28u, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (day > lengths[month - 1]) return 0;
  uint64_t days = day - 1;
  for (unsigned i = 1970; i < year; ++i) days += 365 + t70Leap(i);
  for (unsigned i = 1; i < month; ++i) days += lengths[i - 1];
  return ((days * 24 + hour) * 60 + minute) * 60 + second;
}

template<class Reader>
uint64_t t70ReadCalendar(Reader read)
{
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    uint16_t fields[7], second;
    for (unsigned i = 0; i < 7; ++i) {
      if (!read(0x592 + 2 * i, fields[i])) return 0;
    }
    if (!read(0x592, second)) return 0;
    if ((second & 63) == (fields[0] & 63)) return t70CalendarSeconds(fields);
  }
  return 0;
}
