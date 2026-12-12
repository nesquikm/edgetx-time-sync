#include "nmea.h"

#include <stdio.h>
#include <string.h>

namespace tsync {

static char hexDigit(uint8_t v) { return static_cast<char>(v < 10 ? '0' + v : 'A' + v - 10); }

uint8_t nmeaChecksum(const char* body, size_t len) {
  uint8_t cs = 0;
  for (size_t i = 0; i < len; ++i) cs ^= static_cast<uint8_t>(body[i]);
  return cs;
}

size_t nmeaFinish(char* buf, size_t cap) {
  if (buf == nullptr || buf[0] != '$') return 0;
  const size_t len = strlen(buf);
  if (len + 5 + 1 > cap) return 0;  // "*HH\r\n" + NUL
  const uint8_t cs = nmeaChecksum(buf + 1, len - 1);
  buf[len] = '*';
  buf[len + 1] = hexDigit(cs >> 4);
  buf[len + 2] = hexDigit(cs & 0x0F);
  buf[len + 3] = '\r';
  buf[len + 4] = '\n';
  buf[len + 5] = '\0';
  return len + 5;
}

static bool timeFieldsValid(const UtcTime& t) {
  return t.hour < 24 && t.minute < 60 && t.second < 60 && t.millis < 1000;
}

size_t buildGga(char* out, size_t cap, const UtcTime& t) {
  if (out == nullptr || cap == 0 || !timeFieldsValid(t)) return 0;
  const int n = snprintf(out, cap, "$GPGGA,%02u%02u%02u.%02u,,,,,0,00,,,M,,M,,",
                         static_cast<unsigned>(t.hour), static_cast<unsigned>(t.minute),
                         static_cast<unsigned>(t.second), static_cast<unsigned>(t.millis / 10));
  if (n < 0 || static_cast<size_t>(n) >= cap) return 0;
  return nmeaFinish(out, cap);
}

size_t buildRmc(char* out, size_t cap, const UtcTime& t, FixStatus status) {
  if (out == nullptr || cap == 0 || !timeFieldsValid(t)) return 0;
  if (t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31) return 0;
  // Year as two digits. For years outside 2000..2099 the date is
  // meaningless to the radio anyway; the policy forces status V for them.
  int32_t yy = t.year % 100;
  if (yy < 0) yy += 100;
  const bool active = status == FixStatus::Active;
  const int n = snprintf(out, cap, "$GPRMC,%02u%02u%02u.%02u,%c,,,,,,,%02u%02u%02u,,,%c",
                         static_cast<unsigned>(t.hour), static_cast<unsigned>(t.minute),
                         static_cast<unsigned>(t.second), static_cast<unsigned>(t.millis / 10),
                         active ? 'A' : 'V', static_cast<unsigned>(t.day),
                         static_cast<unsigned>(t.month), static_cast<unsigned>(yy),
                         active ? 'A' : 'N');
  if (n < 0 || static_cast<size_t>(n) >= cap) return 0;
  return nmeaFinish(out, cap);
}

size_t buildNmeaPair(char* out, size_t cap, int64_t unixSeconds, uint32_t micros, bool clockSynced) {
  if (out == nullptr || micros >= 1000000) return 0;
  const UtcTime t = utcFromUnix(unixSeconds, static_cast<uint16_t>(micros / 1000));
  const size_t g = buildGga(out, cap, t);
  if (g == 0) return 0;
  const size_t r = buildRmc(out + g, cap - g, t, decideStatus(clockSynced, t));
  return r == 0 ? 0 : g + r;
}

}  // namespace tsync
