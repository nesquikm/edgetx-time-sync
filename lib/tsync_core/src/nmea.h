// NMEA 0183 sentence builder for a "GPS" that only knows the time.
//
// We emit two sentences per tick:
//   $GPGGA,hhmmss.ss,,,,,0,00,,,M,,M,,*CS   fix quality 0: the radio never
//                                            shows a (fake) position
//   $GPRMC,hhmmss.ss,S,,,,,,,ddmmyy,,,M*CS   S = A (valid) or V (void),
//                                            M = A or N (NMEA 2.3 mode)
//
// EdgeTX (radio/src/gps_nmea.cpp) uses GGA to lock its auto-baud detection
// and calls rtcAdjust() from an RMC with status A and a valid checksum.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "civil_time.h"
#include "sync_policy.h"

namespace tsync {

// Longest sentence we build, including "\r\n" and a terminating NUL.
constexpr size_t kNmeaMaxSentence = 83;  // NMEA limit: 82 chars incl. CRLF

// XOR of all characters of `body` (the part between '$' and '*').
uint8_t nmeaChecksum(const char* body, size_t len);

// Appends "*HH\r\n" (uppercase hex checksum of everything after the leading
// '$') to a NUL-terminated "$..." string in `buf`. Returns the new length,
// or 0 if `buf` does not start with '$' or `cap` is too small.
size_t nmeaFinish(char* buf, size_t cap);

// Builds the GGA sentence (fix quality 0, no position). Returns its length
// (including "\r\n", excluding NUL) or 0 if `cap` is too small.
size_t buildGga(char* out, size_t cap, const UtcTime& t);

// Builds the RMC sentence with the given status. Date is ddmmyy with a
// two-digit year (year % 100). Returns length or 0 on error.
size_t buildRmc(char* out, size_t cap, const UtcTime& t, FixStatus status);

// Room for one GGA + RMC pair (each at most 82 chars incl. CRLF) and a NUL.
constexpr size_t kNmeaPairMax = 2 * (kNmeaMaxSentence - 1) + 1;

// What the firmware sends every period: GGA then RMC for the clock reading
// (unixSeconds, micros), with the status decideStatus(clockSynced, ...) picks.
// Returns the total length (excluding NUL), or 0 on error.
size_t buildNmeaPair(char* out, size_t cap, int64_t unixSeconds, uint32_t micros, bool clockSynced);

}  // namespace tsync
