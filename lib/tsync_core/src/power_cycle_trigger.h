// "Power-cycle N times quickly to open the Wi-Fi setup portal."
//
// Inside a closed radio the only control we have is the radio's own switch
// for the AUX port power (SYS -> Hardware -> serial port -> Power), or the
// radio's power button. The firmware counts boots that end within a short
// "quick" window; after `threshold` quick boots in a row it opens the portal.
//
// Persistence (NVS) is the caller's job; this class is pure logic:
//   uint8_t n = trig.onBoot(loadCount());  saveCount(n);
//   if (trig.shouldOpenPortal(n)) { saveCount(0); openPortal(); }
//   ... after kQuickWindowMs of uptime: saveCount(0);
#pragma once

#include <stdint.h>

namespace tsync {

class PowerCycleTrigger {
 public:
  explicit PowerCycleTrigger(uint8_t threshold = 3) : threshold_(threshold < 2 ? 2 : threshold) {}

  // Returns the new count to store, given the count stored at boot.
  // Values beyond the threshold (e.g. corrupted storage) restart at 1.
  uint8_t onBoot(uint8_t storedCount) const {
    return storedCount >= threshold_ ? 1 : static_cast<uint8_t>(storedCount + 1);
  }

  bool shouldOpenPortal(uint8_t countAfterBoot) const { return countAfterBoot >= threshold_; }

  uint8_t threshold() const { return threshold_; }

 private:
  uint8_t threshold_;
};

}  // namespace tsync
