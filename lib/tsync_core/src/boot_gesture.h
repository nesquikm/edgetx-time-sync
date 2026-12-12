// The BOOT button gesture in the first seconds after power-up:
//   - a press registered (held >= pressMs) before `windowMs` is over,
//     released before `wipeMs`                          -> Portal
//   - the same press held on until `wipeMs` after it began -> Wipe (recovery:
//     forget the portal password and the portal's networks, then the portal)
//   - no press registered within the window           -> NoPress
// "Held" means continuously; a release shorter than releaseMs is contact
// bounce and doesn't end the press. All times are wrap-safe.
// BOOT is GPIO9, a strapping pin: held at reset it starts the ROM bootloader
// instead of this firmware, so the gesture can only begin after the boot.
#pragma once

#include <stdint.h>

namespace tsync {

class BootGesture {
 public:
  enum class Result : uint8_t { Waiting, NoPress, Portal, Wipe };

  BootGesture(uint32_t start, uint32_t windowMs, uint32_t pressMs, uint32_t releaseMs, uint32_t wipeMs)
      : start_(start), windowMs_(windowMs), pressMs_(pressMs), releaseMs_(releaseMs), wipeMs_(wipeMs) {}

  // Feed every sample (e.g. every 10 ms). Once it returns something other
  // than Waiting, the result stays.
  Result update(bool pressed, uint32_t now) {
    if (result_ != Result::Waiting) return result_;
    if (!registered_) {
      if (pressed) {
        if (!down_) {
          down_ = true;
          downSince_ = now;
        }
        if (now - downSince_ >= pressMs_) registered_ = true;
      } else {
        down_ = false;
      }
      if (!registered_ && now - start_ >= windowMs_) result_ = Result::NoPress;
      if (!registered_) return result_;
    }
    // Registered: downSince_ is when the press began.
    if (pressed) {
      releasing_ = false;
    } else if (!releasing_) {
      releasing_ = true;
      upSince_ = now;
    }
    if (now - downSince_ >= wipeMs_ && (!releasing_ || upSince_ - downSince_ >= wipeMs_)) {
      result_ = Result::Wipe;
    } else if (releasing_ && now - upSince_ >= releaseMs_) {
      result_ = Result::Portal;
    }
    return result_;
  }

  // A press is registered and still held (LED: "keep holding to reset").
  bool held() const { return registered_ && !releasing_ && result_ == Result::Waiting; }

 private:
  uint32_t start_, windowMs_, pressMs_, releaseMs_, wipeMs_;
  uint32_t downSince_ = 0, upSince_ = 0;
  bool down_ = false, registered_ = false, releasing_ = false;
  Result result_ = Result::Waiting;
};

}  // namespace tsync
