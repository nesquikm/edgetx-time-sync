#include "civil_time.h"

namespace tsync {

bool isLeapYear(int32_t year) {
  return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

uint8_t daysInMonth(int32_t year, uint8_t month) {
  static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 0;
  if (month == 2 && isLeapYear(year)) return 29;
  return kDays[month - 1];
}

// Days-from-civil / civil-from-days, after Howard Hinnant's public-domain
// algorithms (http://howardhinnant.github.io/date_algorithms.html).
static int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);              // [0, 399]
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;    // [0, 365]
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;             // [0, 146096]
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

static void civilFromDays(int64_t z, int32_t& y, uint8_t& m, uint8_t& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);                 // [0, 146096]
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;   // [0, 399]
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);                 // [0, 365]
  const unsigned mp = (5 * doy + 2) / 153;                                      // [0, 11]
  d = static_cast<uint8_t>(doy - (153 * mp + 2) / 5 + 1);
  m = static_cast<uint8_t>(mp < 10 ? mp + 3 : mp - 9);
  y = static_cast<int32_t>(static_cast<int64_t>(yoe) + era * 400 + (m <= 2));
}

UtcTime utcFromUnix(int64_t unixSeconds, uint16_t millis) {
  int64_t days = unixSeconds / 86400;
  int64_t secOfDay = unixSeconds % 86400;
  if (secOfDay < 0) {
    secOfDay += 86400;
    days -= 1;
  }
  UtcTime t{};
  civilFromDays(days, t.year, t.month, t.day);
  t.hour = static_cast<uint8_t>(secOfDay / 3600);
  t.minute = static_cast<uint8_t>((secOfDay % 3600) / 60);
  t.second = static_cast<uint8_t>(secOfDay % 60);
  t.millis = millis > 999 ? 999 : millis;
  return t;
}

int64_t unixFromUtc(const UtcTime& t) {
  return daysFromCivil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 +
         t.second;
}

}  // namespace tsync
