// CRSF (Crossfire / ExpressLRS serial protocol) helpers for the optional
// "fake external module" route in the radio's back module bay.
//
// EdgeTX v2.12.x (radio/src/telemetry/crossfire.cpp, case GPS_TIME_ID) parses
// frame type 0x03 as: year (uint16 big-endian), month, day, hour, minute,
// second, milliseconds (uint16 big-endian, ignored), and feeds it to the
// model's GPS date/time sensor, which calls rtcAdjust() (UTC).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "civil_time.h"

namespace tsync {

constexpr uint8_t kCrsfAddrRadio = 0xEA;      // "radio transmitter" address
constexpr uint8_t kCrsfAddrSync = 0xC8;       // flight controller / sync byte
constexpr uint8_t kCrsfAddrModule = 0xEE;     // CRSF transmitter module
constexpr uint8_t kCrsfTypeGpsTime = 0x03;
constexpr size_t kCrsfGpsTimeFrameLen = 13;   // addr, len, type, 9 payload, crc
constexpr size_t kCrsfMaxFrameLen = 64;

// CRC-8, polynomial 0xD5 (x^8+x^7+x^6+x^4+x^2+1), init 0, no reflection,
// no final XOR, as used by CRSF over the type byte and payload.
uint8_t crsfCrc8(const uint8_t* data, size_t len);

// Builds the 13-byte GPS time frame addressed to the radio. Returns the frame
// length, or 0 if `cap` is too small or a field is out of range.
size_t buildCrsfGpsTime(uint8_t* out, size_t cap, const UtcTime& t);

// Incremental CRSF frame scanner. Feed it every received byte; it reports
// when a complete frame has been seen so the caller can transmit in the gap
// after the radio's frame (the bay's S.Port line is half-duplex).
class CrsfFrameScanner {
 public:
  enum class Result : uint8_t { None, FrameOk, FrameBadCrc };

  Result feed(uint8_t b);
  void reset() { state_ = State::WaitAddr; pos_ = 0; }
  // Valid after FrameOk / FrameBadCrc: the frame's type byte.
  uint8_t lastType() const { return lastType_; }

 private:
  enum class State : uint8_t { WaitAddr, WaitLen, Body };
  State state_ = State::WaitAddr;
  uint8_t len_ = 0;     // value of the length byte (type + payload + crc)
  uint8_t pos_ = 0;     // bytes of body received
  uint8_t body_[kCrsfMaxFrameLen] = {};
  uint8_t lastType_ = 0;
};

}  // namespace tsync
