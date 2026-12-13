// "Power-cycle N times quickly to open the Wi-Fi setup portal."
//
// Inside a closed radio the only control we have is the radio's own switch
// for the AUX port power (SYS -> Hardware -> serial port -> Port power), or the
// radio's power button. The firmware counts boots that end within a short
// "quick" window; after `threshold` quick boots in a row it opens the portal.
//
// The firmware's boot flow, with storage behind BootStore (NVS on the ESP32):
//   const BootPlan p = beginBoot(store, trig, resetKindFromEspReason(esp_reset_reason()));
//   ... BOOT-button window ...
//   endQuickWindow(store);  // the boot is no longer quick: BEFORE any RF activity
//   if (p.openPortal || button) openPortal();
#pragma once

#include <stdint.h>

namespace tsync {

// Why the chip reset, reduced to what matters here.
enum class ResetKind : uint8_t { PowerOn, Brownout, Software, Watchdog, Panic, Other };

// ESP-IDF esp_reset_reason_t values (esp_system.h, IDF 4.4), mirrored here so
// the mapping is testable; main.cpp static_asserts that they match.
namespace esp_reason {
constexpr int kUnknown = 0, kPowerOn = 1, kExternal = 2, kSoftware = 3, kPanic = 4, kIntWdt = 5, kTaskWdt = 6,
              kWdt = 7, kDeepSleep = 8, kBrownout = 9, kSdio = 10;
}

inline ResetKind resetKindFromEspReason(int why) {
  switch (why) {
    case esp_reason::kPowerOn:
      return ResetKind::PowerOn;
    case esp_reason::kBrownout:
      return ResetKind::Brownout;
    case esp_reason::kSoftware:
      return ResetKind::Software;
    case esp_reason::kIntWdt:
    case esp_reason::kTaskWdt:
    case esp_reason::kWdt:
      return ResetKind::Watchdog;
    case esp_reason::kPanic:
      return ResetKind::Panic;
    default:
      return ResetKind::Other;
  }
}

// A power-on reset counts as a power-up. So does a brownout: switching the
// port power off and on may not collapse the rail fully. (So a brownout in the
// first ~3 s, e.g. capacitor inrush on a weak rail, counts as one too.)
// Crashes, watchdogs and software resets don't count, and they restart the
// sequence.
inline bool countsAsPowerUp(ResetKind k) { return k == ResetKind::PowerOn || k == ResetKind::Brownout; }

// Whether this boot waits for the BOOT button (the 3 s window, boot_gesture.h).
// Every boot does but a software reset: the firmware's own restarts (UAPPLY,
// a rollback, the portal's end), where nobody stands at the board with a
// finger on BOOT, and the 3 s would only delay the first link reply. A
// software reset never counts as a power-up either, so the gestures (BOOT
// after a power-up or a RESET press, which the C3 reports as power-on; three
// quick power-ups) are unchanged. Crashes, watchdogs, brownouts and the USB
// port's reset (reported as "unknown" on the C3) keep the window.
inline bool bootButtonWindow(ResetKind k) { return k != ResetKind::Software; }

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

// Where the quick-boot count lives between boots.
class BootStore {
 public:
  virtual ~BootStore() = default;
  virtual uint8_t loadCount() = 0;
  virtual void saveCount(uint8_t n) = 0;
};

// At reset: plan this boot and store its count at once (only if it changed,
// to spare the flash: e.g. a stored 0 stays 0 across software resets).
inline BootPlan beginBoot(BootStore& store, const PowerCycleTrigger& trig, ResetKind why) {
  const uint8_t stored = store.loadCount();
  const BootPlan p = trig.planBoot(why, stored);
  if (p.countToStore != stored) store.saveCount(p.countToStore);
  return p;
}

// When the quick window is over (before any RF activity): this boot no longer
// counts as quick. Writes only if needed, to spare the flash.
inline void endQuickWindow(BootStore& store) {
  if (store.loadCount() != 0) store.saveCount(0);
}

}  // namespace tsync
