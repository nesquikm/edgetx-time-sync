#include "crsf.h"

namespace tsync {

uint8_t crsfCrc8(const uint8_t* data, size_t len) {
  uint8_t crc = 0;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0xD5) : static_cast<uint8_t>(crc << 1);
    }
  }
  return crc;
}

size_t buildCrsfGpsTime(uint8_t* out, size_t cap, const UtcTime& t) {
  if (out == nullptr || cap < kCrsfGpsTimeFrameLen) return 0;
  // EdgeTX keeps year - 2000 in a uint8_t (telemetry/crossfire.cpp,
  // GPS_TIME_ID), and its RTC year - 1900 in another (rtc.h struct gtm: "Limited
  // to the year 2155"). Unreachable in practice: decideStatus() stops at 2099.
  if (t.year < 2000 || t.year > 2155 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 ||
      t.hour > 23 || t.minute > 59 || t.second > 59 || t.millis > 999) {
    return 0;
  }
  out[0] = kCrsfAddrRadio;
  out[1] = 11;  // type + 9 payload bytes + crc
  out[2] = kCrsfTypeGpsTime;
  out[3] = static_cast<uint8_t>((t.year >> 8) & 0xFF);
  out[4] = static_cast<uint8_t>(t.year & 0xFF);
  out[5] = t.month;
  out[6] = t.day;
  out[7] = t.hour;
  out[8] = t.minute;
  out[9] = t.second;
  out[10] = static_cast<uint8_t>(t.millis >> 8);
  out[11] = static_cast<uint8_t>(t.millis & 0xFF);
  out[12] = crsfCrc8(&out[2], 10);
  return kCrsfGpsTimeFrameLen;
}

CrsfFrameScanner::Result CrsfFrameScanner::feed(uint8_t b) {
  switch (state_) {
    case State::WaitAddr:
      if (b == kCrsfAddrSync || b == kCrsfAddrModule || b == kCrsfAddrRadio) {
        state_ = State::WaitLen;
      }
      return Result::None;

    case State::WaitLen:
      // Length covers type + payload + crc: at least 2, and the whole frame
      // (addr + len + body) must fit in kCrsfMaxFrameLen.
      if (b < 2 || b > kCrsfMaxFrameLen - 2) {
        // Not a frame; this byte might itself be an address byte.
        state_ = State::WaitAddr;
        return feed(b);
      }
      len_ = b;
      pos_ = 0;
      state_ = State::Body;
      return Result::None;

    case State::Body:
      body_[pos_++] = b;
      if (pos_ < len_) return Result::None;
      state_ = State::WaitAddr;
      lastType_ = body_[0];
      return crsfCrc8(body_, len_ - 1) == body_[len_ - 1] ? Result::FrameOk : Result::FrameBadCrc;
  }
  return Result::None;
}

bool CrsfResponder::onByte(uint8_t b, uint32_t now) {
  const CrsfFrameScanner::Result res = scanner_.feed(b);
  if (res == CrsfFrameScanner::Result::None) {
    frameEnded_ = false;
    return false;
  }
  const bool lockedNow = hunter_.onFrame(res == CrsfFrameScanner::Result::FrameOk, now);
  frameEnded_ = hunter_.confirmed();
  return lockedNow;
}

CrsfResponder::Action CrsfResponder::poll(uint32_t now, bool rxIdle, bool mayTransmit) {
  const bool ended = frameEnded_;
  frameEnded_ = false;
  if (hunter_.poll(now)) {
    scanner_.reset();
    return Action::SwitchBaud;
  }
  if (ended && rxIdle && mayTransmit && (!sentOnce_ || now - lastSentMs_ >= periodMs_)) return Action::Send;
  return Action::None;
}

void CrsfResponder::onSent(uint32_t now) {
  scanner_.reset();
  lastSentMs_ = now;
  sentOnce_ = true;
}

}  // namespace tsync
