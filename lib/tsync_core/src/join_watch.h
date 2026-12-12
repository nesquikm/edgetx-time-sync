// Which station disconnects end the current join, so the sync machine can
// move on before TSYNC_WIFI_JOIN_TIMEOUT_S (wifi_sync.h: joinFailed()).
//
// On the ESP32 the Wi-Fi event task calls onDisconnect() and the loop task
// the rest, so every field is a single volatile word (the C3 has one core).
//   - Our own disconnect (ASSOC_LEAVE) never counts; it is counted in
//     leaves(), which tells the loop that every event queued before it has
//     been handled (the events come through one queue, in order).
//   - With auto-reconnect off, the Arduino core still retries once, after
//     the first disconnect of the boot (any reason but ASSOC_LEAVE:
//     WiFiGeneric.cpp "first_connect"); that one is mirrored here and not
//     counted.
//   - Only a disconnect from the access point being joined counts (when the
//     join is pinned to one), and only for the join that was current when
//     it was handled: each begin() starts a new generation, so a failure
//     handled for an older join can't fail the next one, even on the same
//     access point (the same SSID with another password is tried next).
//   - The driver's reason of the disconnect that failed the current join is
//     kept for the diagnosis (failReason()). It is written before the
//     failure is published, so a loop that sees failed() sees its reason.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {

class JoinWatch {
 public:
  JoinWatch();

  // A new join, to this access point (nullptr: not pinned, any counts).
  void begin(const uint8_t* bssid);
  // A station disconnect. ownLeave: the reason is ASSOC_LEAVE (ours).
  // reason: the driver's (wifi_err_reason_t), kept if this one counts.
  void onDisconnect(bool ownLeave, const uint8_t* bssid, uint16_t reason = 0);

  // The current join has failed for good.
  bool failed() const { return failedGen_ == gen_; }
  // The driver's reason of the disconnect that failed the current join; 0
  // while it hasn't failed (a join that only times out never has one).
  uint16_t failReason() const { return failed() ? reason_ : 0; }
  // How many of our own disconnects have been handled so far.
  uint32_t leaves() const { return leaves_; }

 private:
  volatile uint32_t gen_;
  volatile uint32_t failedGen_;
  volatile uint32_t leaves_;
  volatile uint16_t reason_;
  volatile bool coreRetryPending_;
  volatile bool pinned_;
  volatile uint8_t bssid_[6];
};

}  // namespace tsync
