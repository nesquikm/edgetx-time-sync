// Behavioural model of the TIMING side of an EdgeTX v2.12.6 radio reading a
// GPS on a serial port: the auto-baud logic and the RTC correction.
//
// Written from a reading of these EdgeTX v2.12.6 sources, NOT copied from them
// (EdgeTX is GPLv2, this project is MIT): radio/src/gps.cpp (gpsWakeup,
// autodetectProtocol, changeBaudrate, detectDisconnected, gpsNewData),
// radio/src/gps_nmea.cpp (gpsNewFrameNMEA), radio/src/rtc.cpp (rtcAdjust),
// radio/src/strhelpers.cpp (timezoneOffsetSeconds), radio/src/main.cpp
// (perMain calls gpsWakeup), radio/src/tasks.cpp (menus task, 50 ms period),
// radio/src/serial.cpp (GPS port opens at GPS_USART_BAUDRATE in AUTO mode),
// radio/src/targets/tx16smk3/CMakeLists.txt (INTERNAL_GPS_BAUDRATE 9600, SDRAM)
// and radio/src/boards/generic_stm32/aux_ports.cpp (512-byte RX buffer with
// SDRAM).
//
// What the radio does, in words:
// - Time is the 10 ms system tick (get_tmr10ms). All comparisons are strict
//   "more than N ticks".
// - Once per menus-task cycle, gpsWakeup drains the port's RX buffer and hands
//   every byte to the protocol handler. If that drain finds no byte and the
//   last byte was seen more than 20 ticks (200 ms) ago, it switches to the
//   next baud rate in the cycle 9600, 57600, 115200, 19200, 38400 (wrapping).
//   This rule applies in every protocol state, also after a lock.
// - Before a lock (protocol AUTO), each byte goes to the NMEA frame parser,
//   which reports a "valid frame" only for a GGA with a matching checksum
//   (RMC is decoded but never counts). The detector remembers the tick of the
//   first byte it handled since the last valid GGA (call it the window start).
//   On a valid GGA: if it is the first one, its window start is stored as the
//   reference; otherwise, if this window start is more than 200 ticks (2 s)
//   after the reference, the protocol becomes NMEA. Then a new window starts
//   with the next byte. On any other byte: if more than 50 ticks (500 ms) have
//   passed since the window start, the reference is cleared, the baud rate
//   moves on and a new window starts at that tick. The 500 ms rule is checked
//   per byte only, so on a silent line only the 200 ms rule fires; and the
//   200 ms hop does NOT clear the reference.
// - After a lock (protocol NMEA) the parser keeps running; if more than 500
//   ticks (5 s) pass without a valid GGA (again checked only when a byte
//   arrives) the protocol drops back to AUTO. The reference tick is not
//   cleared by a lock or by that drop.
// - The NMEA parser is shared by both states, so an RMC with status A calls
//   rtcAdjust even before the auto-baud lock.
// - rtcAdjust: if more than 6000 ticks (60 s) have passed since the last
//   call that got this far (initially tick 0, so nothing happens in the first
//   60 s after boot), it takes the window (even if it then does nothing),
//   skips the UTC minutes 00:00 and 23:59, converts the UTC time to local time
//   by ADDING timezone hours * 3600 + timezone quarter-hours * 900, and sets
//   the clock if it differs from the radio's clock by more than 20 s.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <functional>

#include "../edgetx_model.h"

namespace radio {

constexpr uint32_t kTickMs = 10;
constexpr uint32_t kSilenceHopTicks = 20;      // gpsWakeup
constexpr uint32_t kNoFrameHopTicks = 50;      // autodetectProtocol
constexpr uint32_t kLockSpanTicks = 200;       // autodetectProtocol
constexpr uint32_t kDisconnectTicks = 500;     // detectDisconnected
constexpr uint32_t kRtcWindowTicks = 60 * 100;  // rtcAdjust, RTC_ADJUST_PERIOD
constexpr int64_t kRtcThresholdS = 20;         // rtcAdjust, RTC_ADJUST_TRESHOLD
constexpr size_t kRxBufferBytes = 512;         // aux_ports.cpp with SDRAM
constexpr uint32_t kBaudCycle[5] = {9600, 57600, 115200, 19200, 38400};

// Auto-baud and protocol state of the radio's GPS port.
class GpsPort {
 public:
  enum class Mode { Auto, Nmea };

  // Called for every RMC with status A and a good checksum (rtcAdjust site).
  std::function<void(uint32_t tick, const EdgeTxNmeaStream&)> onRmcActive;

  Mode mode() const { return mode_; }
  uint32_t baud() const { return kBaudCycle[baudIndex_]; }
  int hops() const { return hops_; }
  int validGga() const { return parser_.validGgaFrames; }

  // One gpsWakeup() call at `tick` with the bytes the UART has buffered.
  void wakeup(uint32_t tick, const uint8_t* bytes, size_t n) {
    if (!wakeInit_) {  // its "last byte" tick starts at the first call
      wakeInit_ = true;
      lastByteTick_ = tick;
    }
    for (size_t i = 0; i < n; ++i) {
      onByte(tick, bytes[i]);
      lastByteTick_ = tick;
    }
    if (tick - lastByteTick_ > kSilenceHopTicks) {
      hop();
      lastByteTick_ = tick;
    }
  }

 private:
  bool parse(uint32_t tick, uint8_t c) {
    const int gga = parser_.validGgaFrames;
    const int rmc = parser_.rtcAdjustCalls;
    parser_.feed(static_cast<char>(c));
    if (parser_.rtcAdjustCalls != rmc && onRmcActive) onRmcActive(tick, parser_);
    return parser_.validGgaFrames != gga;
  }

  void onByte(uint32_t tick, uint8_t c) {
    if (mode_ == Mode::Nmea) {
      if (parse(tick, c)) {
        lastGgaTick_ = tick;
      } else if (lastGgaTick_ > 0 && tick - lastGgaTick_ > kDisconnectTicks) {
        mode_ = Mode::Auto;
        lastGgaTick_ = tick;
      }
      return;
    }
    // AUTO. Our output and our junk model never contain a UBX sync byte, so
    // the UBX branch of the detector is not modelled.
    if (!windowOpen_) {
      windowOpen_ = true;
      windowStart_ = tick;
    }
    if (parse(tick, c)) {
      if (referenceTick_ == 0) {
        referenceTick_ = windowStart_;
      } else if (windowStart_ - referenceTick_ > kLockSpanTicks) {
        mode_ = Mode::Nmea;
      }
      windowOpen_ = false;
      return;
    }
    if (tick - windowStart_ > kNoFrameHopTicks) {
      referenceTick_ = 0;
      hop();
      windowStart_ = tick;
    }
  }

  void hop() {
    baudIndex_ = (baudIndex_ + 1) % 5;
    ++hops_;
  }

  EdgeTxNmeaStream parser_;
  Mode mode_ = Mode::Auto;
  // The port opens at 9600, the first entry. Simplification: EdgeTX's
  // changeBaudrate() keeps its position in a function-static (current_rate)
  // that survives a port reopen, so after an earlier hop a re-opened port
  // moves on from where it was; each test here models one port opening.
  size_t baudIndex_ = 0;
  int hops_ = 0;
  bool wakeInit_ = false;
  uint32_t lastByteTick_ = 0;
  bool windowOpen_ = false;
  uint32_t windowStart_ = 0;
  uint32_t referenceTick_ = 0;  // 0 = no reference (as in EdgeTX)
  uint32_t lastGgaTick_ = 0;    // 0 = never (as in EdgeTX)
};

// Days since 1970-01-01 for a proleptic Gregorian date (independent of the
// firmware's civil_time code on purpose).
inline int64_t daysFromCivil(int64_t y, int64_t m, int64_t d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const int64_t yoe = y - era * 400;
  const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

inline int64_t floorDiv(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }

// The radio's local-time clock and rtcAdjust().
struct RadioRtc {
  int64_t localBaseMs = 0;  // local clock (ms since epoch) = localBaseMs + simMs
  int tzHours = 0;          // g_eeGeneral.timezone
  int tzQuarters = 0;       // g_eeGeneral.timezoneMinutes (15-minute steps)
  uint32_t lastWindowTick = 0;

  int calls = 0;         // RMC with A reached rtcAdjust
  int windowsTaken = 0;  // ... and passed the 60 s window check
  int corrections = 0;
  int64_t firstCorrectionSimMs = -1;

  int64_t clockSeconds(int64_t simMs) const { return floorDiv(localBaseMs + simMs, 1000); }

  void adjust(uint32_t tick, int64_t simMs, int year, int mon, int day, int hour, int min, int sec) {
    ++calls;
    if (tick - lastWindowTick <= kRtcWindowTicks) return;
    lastWindowTick = tick;
    ++windowsTaken;
    if (year == 0 || (hour == 0 && min == 0) || (hour == 23 && min == 59)) return;
    const int64_t utc = daysFromCivil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;
    const int64_t local = utc + tzHours * 3600 + tzQuarters * 15 * 60;
    const int64_t now = clockSeconds(simMs);
    const int64_t diff = now > local ? now - local : local - now;
    if (diff > kRtcThresholdS) {
      localBaseMs = local * 1000 - simMs;  // whole seconds, sub-second part reset
      ++corrections;
      if (firstCorrectionSimMs < 0) firstCorrectionSimMs = simMs;
    }
  }
};

}  // namespace radio
