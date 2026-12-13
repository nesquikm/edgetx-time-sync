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

// How long to wait for the echo of our own `len`-byte frame at `baud` (8N1,
// 10 bits a byte), counted from when the UART reports TX done: the whole
// frame, plus the 2-symbol RX timeout after which the UART hands bytes over,
// plus a byte of slack, plus 300 us for task and polling latency. Before
// this, the wait was a flat 3 ms whatever the baud: at 400k, ~4x longer
// than needed to hold the line when no echo comes.
constexpr uint32_t crsfEchoWaitUs(size_t len, uint32_t baud) {
  return baud == 0 ? 0 : static_cast<uint32_t>((static_cast<uint64_t>(len) + 3) * 10 * 1000000 / baud) + 300;
}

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

// Finds the model's CRSF baud rate. EdgeTX offers several rates per model
// (its default is 115200 or 400000 depending on the radio, docs/crsf-bay.md;
// 400000 is the recommended one); a UART at the wrong rate sees garbage.
// Starts at `primary`; while no valid frame has
// arrived for `switchAfterMs`, it alternates between `primary` and
// `alternate` (0 = never switch). Pure logic: the caller changes the UART.
//
// "Valid" means kCrsfLockFrames CRC-good frames in a row (a bad-CRC frame
// restarts the count). Garbage at the wrong rate passes the 8-bit CRC about
// once in 256 candidate frames; one such fluke must neither hold the hunt at
// the wrong rate nor make us transmit there.
constexpr uint8_t kCrsfLockFrames = 2;

class CrsfBaudHunter {
 public:
  CrsfBaudHunter(uint32_t primary, uint32_t alternate, uint32_t switchAfterMs)
      : primary_(primary), alternate_(alternate), switchAfterMs_(switchAfterMs), baud_(primary) {}

  void start(uint32_t now) { lastEventMs_ = now; }
  uint32_t baud() const { return baud_; }
  bool locked() const { return locked_; }

  // Call on every complete frame, with whether its CRC was good. Returns
  // true when this frame completes the lock at the current rate (worth a log
  // line).
  bool onFrame(bool crcOk, uint32_t now) {
    if (!crcOk) {
      goodInRow_ = 0;
      return false;
    }
    if (goodInRow_ < kCrsfLockFrames) ++goodInRow_;
    if (!confirmed()) return false;
    lastEventMs_ = now;
    const bool first = !locked_;
    locked_ = true;
    return first;
  }
  // The last frame was good and ended a run of kCrsfLockFrames good ones.
  bool confirmed() const { return goodInRow_ >= kCrsfLockFrames; }

  // Returns true if the caller must switch the UART to baud() now.
  bool poll(uint32_t now) {
    if (now - lastEventMs_ < switchAfterMs_) return false;
    lastEventMs_ = now;
    locked_ = false;
    goodInRow_ = 0;
    if (alternate_ == 0 || alternate_ == primary_) return false;
    baud_ = baud_ == primary_ ? alternate_ : primary_;
    return true;
  }

 private:
  uint32_t primary_, alternate_, switchAfterMs_;
  uint32_t baud_;
  uint32_t lastEventMs_ = 0;
  uint8_t goodInRow_ = 0;
  bool locked_ = false;
};

// The bay-side reply logic, without the UART: feed it every received byte,
// then poll() it once per loop. It answers only right after the LAST byte
// read completed a valid radio frame (one that confirms the baud lock, see
// CrsfBaudHunter), with the receive buffer empty (the
// radio is now silent for most of a frame period), at most once per
// `periodMs`, and only while the caller allows transmitting.
class CrsfResponder {
 public:
  enum class Action : uint8_t { None, SwitchBaud, Send };

  CrsfResponder(uint32_t primaryBaud, uint32_t alternateBaud, uint32_t switchAfterMs, uint32_t periodMs)
      : hunter_(primaryBaud, alternateBaud, switchAfterMs), periodMs_(periodMs) {}

  void start(uint32_t now) { hunter_.start(now); }
  // Returns true when this byte completed the frame that locked the current
  // baud rate (worth a log line).
  bool onByte(uint8_t b, uint32_t now);
  // SwitchBaud: set the UART to baud(). Send: transmit now, then onSent().
  Action poll(uint32_t now, bool rxIdle, bool mayTransmit);
  // Call after sending (our echo has been dropped by the caller).
  void onSent(uint32_t now);
  uint32_t baud() const { return hunter_.baud(); }

 private:
  CrsfFrameScanner scanner_;
  CrsfBaudHunter hunter_;
  uint32_t periodMs_;
  uint32_t lastSentMs_ = 0;
  bool sentOnce_ = false;
  bool frameEnded_ = false;
};

}  // namespace tsync
