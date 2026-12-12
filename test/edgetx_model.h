// A small, independent model of how EdgeTX v2.12.x reads our NMEA output.
// Written from the behaviour of radio/src/gps_nmea.cpp and rtc.cpp (not
// copied): checksum = XOR of the characters between '$' and '*', compared
// against two UPPERCASE hex digits; the sentence type is recognised from
// characters 0 and 2..4 of the first field ("G?GGA" / "G?RMC"); fields go
// into a `char string[15]`; RMC time is field 1, status field 2, date field 9;
// GGA fix quality is field 6. rtcAdjust() gets year = 2000 + yy and skips the
// minutes 00:00 and 23:59. Line numbers below are gps_nmea.cpp at v2.12.6.
//
// parseLikeEdgeTx() is deliberately STRICTER than EdgeTX v2.12.6
// gps_nmea.cpp gpsNewFrameNMEA(), which:
//  - ends a sentence at a lone '\r' or '\n' (the model wants "\r\n" right
//    after the two checksum digits);
//  - checks only characters 0 and 2..4 of the sentence id, not its length
//    (the model wants exactly 5);
//  - decodes checksum digits with no range check (the model rejects non-hex);
//  - keeps up to 15 characters of a field in `static char string[15]`
//    (line 140; lines 294-295: `if (offset < 15) string[offset++] = c;`) and
//    then writes the NUL at string[offset] (line 151), i.e. string[15], one
//    past the array: a 15-character field is taken (with that out-of-bounds
//    write), a longer one is truncated to 15 (same write). The model rejects
//    any field over 14 characters. Our longest field is 9 ("hhmmss.ss").
// radioAdjustFromRmc() also ignores the g_eeGeneral.adjustRTC gate
// (gps_nmea.cpp: `if (g_eeGeneral.adjustRTC && gps_Msg.fix)`): it models a
// radio with "Adjust RTC" ON, the setting the README requires.
// Why that is safe: every difference above makes the model reject what EdgeTX
// would take, so "the model accepts" implies "EdgeTX accepts". A test that expects
// the radio to ignore a sentence first asserts that the model parsed it
// (p.ok) and then relies on the status / skip-minute rules, which are mirrored
// exactly; so strictness can't make such a test pass falsely either.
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

// Stricter than EdgeTX, which decodes each checksum digit as (c >= 'A' ?
// c - 'A' + 10 : c - '0') with no range check, so it never rejects a
// character outright. Irrelevant for our output (always 0-9, A-F).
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
    if (f.size() > 14) return p;  // EdgeTX's NUL would land past string[15] (see top)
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
  // Integer part only. strtol is more lenient than EdgeTX's grab_fields
  // (gps_nmea.cpp lines 99-118), see EdgeTxNmeaStream::intPart below.
  const long t = strtol(p.fields[1].c_str(), nullptr, 10);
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

// Byte-stream model of the EdgeTX v2.12 NMEA receiver (gps_nmea.cpp), written
// from its observable behaviour: '$' restarts a sentence (but does not clear a
// pending checksum state); ',' and '*' end a field, ',' is part of the parity
// and '*' starts the checksum field; CR or LF ends the sentence and, if a
// checksum was given and matches, a GGA counts as a valid frame (the only
// kind that drives auto-baud lock) and copies the fix flag to the radio's
// GPS state, while an RMC with fix calls rtcAdjust(). The fix flag is shared
// between GGA (quality > '0') and RMC (status 'A') while parsing, exactly as
// in EdgeTX. Fields are truncated to 15 characters; the buffer here is 16
// bytes so the NUL after a 15-character field stays in bounds (EdgeTX's
// string[15] does not, see top).
struct EdgeTxNmeaStream {
  // Observable results
  int validGgaFrames = 0;      // what gpsNewFrameNMEA() reports as frameOK
  int checksumErrors = 0;
  int radioFix = 0;            // gpsData.fix as the radio would show it
  int rtcAdjustCalls = 0;
  int lastYear = 0, lastMon = 0, lastDay = 0, lastHour = 0, lastMin = 0, lastSec = 0;

  // Parser state
  int param = 0, offset = 0;
  unsigned char parity = 0;
  bool checksumParam = false;
  int frame = 0;  // 0 none, 1 GGA, 2 RMC
  char field[16] = {0};
  int msgFix = 0;
  unsigned long msgTime = 0, msgDate = 0;

  // grab_fields(s, 0) in EdgeTX (lines 99-118) multiplies by 10 for EVERY
  // character before the '.', digit or not, and returns 0 once the index
  // reaches 15; this skips non-digits and has no length limit (strtol above
  // stops at the first non-digit). They agree on what we send: time and date
  // fields are only digits plus at most one '.', at most 9 characters
  // (test_nmea checks the exact text), so the difference is unreachable.
  static unsigned long intPart(const char* s) {
    unsigned long v = 0;
    for (; *s && *s != '.'; ++s)
      if (*s >= '0' && *s <= '9') v = v * 10 + static_cast<unsigned long>(*s - '0');
    return v;
  }

  void feed(char c) {
    switch (c) {
      case '$':
        param = 0;
        offset = 0;
        parity = 0;
        return;
      case ',':
      case '*':
        field[offset] = 0;
        if (param == 0) {
          frame = 0;
          if (field[0] == 'G' && field[2] == 'G' && field[3] == 'G' && field[4] == 'A') frame = 1;
          else if (field[0] == 'G' && field[2] == 'R' && field[3] == 'M' && field[4] == 'C') frame = 2;
        }
        if (frame == 1 && param == 6) msgFix = field[0] > '0' ? 1 : 0;
        if (frame == 2) {
          if (param == 1) msgTime = intPart(field);
          if (param == 2) msgFix = field[0] == 'A' ? 1 : 0;
          if (param == 9) msgDate = intPart(field);
        }
        ++param;
        offset = 0;
        if (c == '*') checksumParam = true;
        else parity ^= static_cast<unsigned char>(c);
        return;
      case '\r':
      case '\n':
        if (checksumParam) {
          const int hi = hexVal(field[0]), lo = hexVal(field[1]);
          if (hi >= 0 && lo >= 0 && (hi << 4 | lo) == parity) {
            if (frame == 1) {
              ++validGgaFrames;
              radioFix = msgFix;
            } else if (frame == 2 && msgFix) {
              ++rtcAdjustCalls;
              lastYear = static_cast<int>(msgDate % 100) + 2000;
              lastMon = static_cast<int>((msgDate / 100) % 100);
              lastDay = static_cast<int>(msgDate / 10000);
              lastSec = static_cast<int>(msgTime % 100);
              lastMin = static_cast<int>((msgTime / 100) % 100);
              lastHour = static_cast<int>(msgTime / 10000);
            }
          } else {
            ++checksumErrors;
          }
        }
        checksumParam = false;
        return;
      default:
        if (offset < 15) field[offset++] = c;
        if (!checksumParam) parity ^= static_cast<unsigned char>(c);
        return;
    }
  }
  void feed(const char* s) {
    while (*s) feed(*s++);
  }
};
