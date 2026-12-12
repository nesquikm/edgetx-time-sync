// "Power-cycle N times quickly to open the Wi-Fi setup portal."
//
// Inside a closed radio the only control we have is the radio's own switch
// for the AUX port power (SYS -> Hardware -> serial port -> Port power), or the
// radio's power button. The firmware counts boots that end within a short
// "quick" window; after `threshold` quick boots in a row it opens the portal.
//
// Persistence (NVS) is the caller's job; this class is pure logic:
//   const BootPlan p = trig.planBoot(kind, loadCount());  saveCount(p.countToStore);
//   ... BOOT-button window ...
//   saveCount(0);  // the boot is no longer quick: do this BEFORE any RF activity
//   if (p.openPortal || button) openPortal();
#pragma once

#include <stdint.h>

namespace tsync {

// Why the chip reset, reduced to what matters here.
enum class ResetKind : uint8_t { PowerOn, Brownout, Software, Watchdog, Panic, Other };

// A power-on reset counts as a power-up. So does a brownout: switching the
// port power off and on may not collapse the rail fully. Crashes, watchdogs
// and software resets don't count, and they restart the sequence.
inline bool countsAsPowerUp(ResetKind k) { return k == ResetKind::PowerOn || k == ResetKind::Brownout; }

struct BootPlan {
  uint8_t countToStore;  // store this at once, before the quick window starts
  bool openPortal;       // the power-cycle gesture is complete
};

class PowerCycleTrigger {
 public:
  explicit PowerCycleTrigger(uint8_t threshold = 3) : threshold_(threshold < 2 ? 2 : threshold) {}

  // Returns the new count to store, given the count stored at boot.
  // Values beyond the threshold (e.g. corrupted storage) restart at 1.
  uint8_t onBoot(uint8_t storedCount) const {
    return storedCount >= threshold_ ? 1 : static_cast<uint8_t>(storedCount + 1);
  }

  bool shouldOpenPortal(uint8_t countAfterBoot) const { return countAfterBoot >= threshold_; }

  // The whole boot-time decision. When the gesture completes the stored count
  // goes back to 0, so the portal opens once, not on every later boot.
  BootPlan planBoot(ResetKind why, uint8_t storedCount) const {
    if (!countsAsPowerUp(why)) return {0, false};
    const uint8_t n = onBoot(storedCount);
    const bool open = shouldOpenPortal(n);
    return {open ? static_cast<uint8_t>(0) : n, open};
  }

  uint8_t threshold() const { return threshold_; }

 private:
  uint8_t threshold_;
};

}  // namespace tsync
