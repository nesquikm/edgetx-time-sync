// A small, independent model of how EdgeTX v2.12.x reads our NMEA output.
// Written from the behaviour of radio/src/gps_nmea.cpp and rtc.cpp (not
// copied): checksum = XOR of the characters between '$' and '*', compared
// against two UPPERCASE hex digits; the sentence type is recognised from
// characters 0 and 2..4 of the first field ("G?GGA" / "G?RMC"); each field
// must fit a 15-byte buffer; RMC time is field 1, status field 2, date field 9;
// GGA fix quality is field 6. rtcAdjust() gets year = 2000 + yy and skips the
// minutes 00:00 and 23:59.
#pragma once

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

struct ParsedNmea {
  bool ok = false;           // structurally valid and checksum matches
  char type[4] = {0};        // "GGA" or "RMC" (or other)
  std::vector<std::string> fields;
};

inline int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;  // EdgeTX only decodes uppercase
}

inline ParsedNmea parseLikeEdgeTx(const char* s) {
  ParsedNmea p;
  const size_t n = strlen(s);
  if (n < 9 || s[0] != '$' || s[n - 2] != '\r' || s[n - 1] != '\n') return p;
  const char* star = strchr(s, '*');
  if (star == nullptr || star + 3 != s + n - 2) return p;
  const int hi = hexVal(star[1]), lo = hexVal(star[2]);
  if (hi < 0 || lo < 0) return p;
  unsigned char x = 0;
  for (const char* c = s + 1; c < star; ++c) x ^= static_cast<unsigned char>(*c);
  if (x != (hi << 4 | lo)) return p;
  std::string body(s + 1, star);
  size_t start = 0;
  while (true) {
    size_t comma = body.find(',', start);
    std::string f = body.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (f.size() > 14) return p;  // would overflow EdgeTX's 15-byte field buffer
    p.fields.push_back(f);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  const std::string& id = p.fields[0];
  if (id.size() != 5 || id[0] != 'G') return p;
  p.type[0] = id[2];
  p.type[1] = id[3];
  p.type[2] = id[4];
  p.ok = true;
  return p;
}

// What EdgeTX would pass to rtcAdjust() for this RMC (if status is 'A'),
// and whether rtcAdjust() would act on it (not a skip minute, year != 0).
struct RadioAdjust {
  bool called = false;   // rtcAdjust() would be called (status A, checksum ok)
  bool accepted = false; // and it would not be skipped
  int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
};

inline RadioAdjust radioAdjustFromRmc(const ParsedNmea& p) {
  RadioAdjust r;
  if (!p.ok || strcmp(p.type, "RMC") != 0 || p.fields.size() < 10) return r;
  if (p.fields[2].empty() || p.fields[2][0] != 'A') return r;
  const long t = strtol(p.fields[1].c_str(), nullptr, 10);  // integer part only
  const long d = strtol(p.fields[9].c_str(), nullptr, 10);
  r.called = true;
  r.year = static_cast<int>(d % 100) + 2000;
  r.mon = static_cast<int>((d / 100) % 100);
  r.day = static_cast<int>(d / 10000);
  r.sec = static_cast<int>(t % 100);
  r.min = static_cast<int>((t / 100) % 100);
  r.hour = static_cast<int>(t / 10000);
  r.accepted = !(r.year == 0 || (r.hour == 0 && r.min == 0) || (r.hour == 23 && r.min == 59));
  return r;
}
