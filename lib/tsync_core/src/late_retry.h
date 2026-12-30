// The late retry's settings: after the power-up sync window gave up, try
// again every `minutes` until the first sync (wifi_sync.h setLateRetry()),
// each time for at most `capS` seconds. Off by default: a late retry
// switches Wi-Fi on at an arbitrary moment, maybe in flight.
//
// Stored format, version 1 (one NVS blob, beside the network list):
//   'T' 'R' version on minutes capS | CRC-32 (LE, over the bytes before it)
// Absent means the compile-time defaults; a blob that fails any check
// (length, magic, version, CRC, a value out of range) means OFF, never a
// guess: nothing unreadable may switch the radio on.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {

constexpr int32_t kLateRetryMinMinutes = 5;
constexpr int32_t kLateRetryMaxMinutes = 240;
constexpr int32_t kLateRetryMinCapS = 30;
constexpr int32_t kLateRetryMaxCapS = 150;

constexpr bool lateRetryMinutesOk(int32_t m) { return m >= kLateRetryMinMinutes && m <= kLateRetryMaxMinutes; }
constexpr bool lateRetryCapOk(int32_t s) { return s >= kLateRetryMinCapS && s <= kLateRetryMaxCapS; }

struct LateRetry {
  bool on;
  uint8_t minutes;  // from giving up to the next try
  uint8_t capS;     // Wi-Fi is off this long after a try started

  constexpr LateRetry() : on(false), minutes(30), capS(90) {}
  constexpr LateRetry(bool o, uint8_t m, uint8_t c) : on(o), minutes(m), capS(c) {}
  constexpr bool valid() const { return lateRetryMinutesOk(minutes) && lateRetryCapOk(capS); }
  constexpr bool operator==(const LateRetry& r) const {
    return on == r.on && minutes == r.minutes && capS == r.capS;
  }
};

constexpr uint8_t kLateRetryBlobVersion = 1;
constexpr size_t kLateRetryBlobLen = 10;

void serializeLateRetry(const LateRetry& r, uint8_t (&out)[kLateRetryBlobLen]);
// False, and `r` untouched, unless every check passes.
bool deserializeLateRetry(const uint8_t* in, size_t len, LateRetry& r);

}  // namespace tsync
