// How long the NMEA task went between two sentence pairs (docs/lua-link.md
// §5, "Flash writes and the NMEA stream" and "Wi-Fi and the NMEA task").
//
// EdgeTX switches its GPS baud rate after ~200 ms without a byte. A pair
// (~79 bytes, ~82 ms at 9600) is queued every 100 ms, so the line idles ~18
// ms a period; pairs queued G ms apart leave it idle for about G - 82 ms. A
// gap of more than kNmeaQuietGapMs therefore means the radio's GPS port saw
// ~200 ms of silence. Nobody could capture GPIO21 on the bench (bench, 2026-12-13), so
// the firmware measures its own side: the NMEA task calls pair() each time it
// has queued one, and loop() logs every gap over kNmeaQuietGapMs and the
// longest one of each sync attempt.
//
// Two tasks: pair() runs in the NMEA task only, restart() and the readers in
// loop() only; each field has one writer (single-core ESP32-C3: an aligned
// 32-bit store is atomic). After restart() the longest gap counts from the
// NMEA task's next pair (the gap that ends there included).
#pragma once

#include <stdint.h>

namespace tsync {

// One GGA+RMC pair on the wire at 9600 8N1 (79 bytes; nmea.h).
constexpr uint32_t kNmeaPairAirMs = 82;
// ~200 ms of idle line after a pair (the airtime), rounded.
constexpr uint32_t kNmeaQuietGapMs = 280;

class NmeaGapMeter {
 public:
  // ---- NMEA task: a pair was queued at nowMs ----
  void pair(uint32_t nowMs) {
    if (seenReset_ != resetSeq_) {
      seenReset_ = resetSeq_;
      longest_ = 0;
    }
    if (pairs_ > 0) {
      const uint32_t gap = nowMs - lastMs_;
      if (gap > longest_) longest_ = gap;
      if (gap > kNmeaQuietGapMs) {
        quietLast_ = gap;
        quietCount_ = quietCount_ + 1;  // after quietLast_: the reader checks the count first
      }
    }
    lastMs_ = nowMs;
    pairs_ = pairs_ + 1;
  }

  // ---- loop() ----
  // Starts a new "longest" (e.g. at a sync attempt's start).
  void restart() { resetSeq_ = resetSeq_ + 1; }
  // The longest gap since restart() (0 until the NMEA task has seen it).
  uint32_t longest() const { return seenReset_ == resetSeq_ ? longest_ : 0; }
  // Gaps over kNmeaQuietGapMs so far, and the newest one's length.
  uint32_t quietCount() const { return quietCount_; }
  uint32_t quietLast() const { return quietLast_; }
  uint32_t pairs() const { return pairs_; }

 private:
  // written by the NMEA task
  volatile uint32_t lastMs_ = 0;
  volatile uint32_t pairs_ = 0;
  volatile uint32_t longest_ = 0;
  volatile uint32_t quietLast_ = 0;
  volatile uint32_t quietCount_ = 0;
  volatile uint32_t seenReset_ = 0;
  // written by loop()
  volatile uint32_t resetSeq_ = 0;
};

}  // namespace tsync
