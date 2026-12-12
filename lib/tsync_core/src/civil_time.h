// Calendar conversion between Unix time and UTC date/time.
// Pure C++, no Arduino or ESP-IDF dependencies, so it runs in native unit tests.
#pragma once

#include <stdint.h>

namespace tsync {

struct UtcTime {
  int32_t year;     // full year, e.g. 2026
  uint8_t month;    // 1..12
  uint8_t day;      // 1..31
  uint8_t hour;     // 0..23
  uint8_t minute;   // 0..59
  uint8_t second;   // 0..59 (Unix time has no leap seconds)
  uint16_t millis;  // 0..999
};

bool isLeapYear(int32_t year);

// Days in a given month (1..12) of a given year; 0 for an invalid month.
uint8_t daysInMonth(int32_t year, uint8_t month);

// Converts seconds since 1970-01-01T00:00:00Z (may be negative) plus a
// millisecond part to a UTC calendar time. Proleptic Gregorian calendar.
UtcTime utcFromUnix(int64_t unixSeconds, uint16_t millis = 0);

// Inverse of utcFromUnix (ignores millis). Fields must be in range.
int64_t unixFromUtc(const UtcTime& t);

}  // namespace tsync
