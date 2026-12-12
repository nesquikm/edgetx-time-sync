// The Wi-Fi / NTP sync schedule, as a pure state machine.
//
// A "sync window" opens at start-up (and at each periodic re-sync). Inside it
// the machine makes up to `maxAttempts` attempts, `retryMs` apart. An attempt
// is: radio on, ONE scan-and-join of the best known network, then waiting
// (without rescanning) until the station is connected or the connect budget
// is used up, then NTP. Whatever happens, the radio is switched off no later
// than `windowMs` after the window opened, plus however long a blocking call
// into the platform takes to return.
//
// The platform (Wi-Fi driver, SNTP, clock) is behind SyncHal, so the schedule
// runs in native unit tests with a fake clock. All time comparisons are
// wrap-safe: millis() overflows every ~49.7 days.
#pragma once

#include <stdint.h>

namespace tsync {

enum class SyncState : uint8_t { Idle, Connecting, WaitNtp, Done, GaveUp, NoNetworks };

enum class SyncEvent : uint8_t {
  AttemptStarted,   // radio on, join started (attempts() is the attempt number)
  RadioFailed,      // radioOn() failed: attempt over without a scan or join
  Connected,        // station connected, NTP requested
  NotJoined,        // connect budget used up without a connection
  WindowOver,       // the sync window ended (Wi-Fi forced off)
  NtpSynced,        // clock set from NTP, Wi-Fi off
  NtpTimeout,       // connected, but no NTP answer in time
  RetryScheduled,   // attempt failed, next one after retryMs
  ResyncFailed,     // a periodic re-sync failed: old time kept, next period
  GaveUp,           // no more attempts until the next power-up
};

struct SyncConfig {
  uint8_t maxAttempts;
  uint32_t retryMs;
  uint32_t connectTimeoutMs;
  uint32_t ntpTimeoutMs;
  uint32_t windowMs;
  uint32_t resyncMs;  // 0 = never re-sync; must be < 2^31
};

class SyncHal {
 public:
  virtual ~SyncHal() = default;
  virtual uint32_t nowMs() = 0;
  // Station mode on, transmit power capped. Nothing is transmitted yet.
  // Returns false if either failed: the attempt then ends (radioOff(), as a
  // failed attempt) without a scan or join, so nothing is ever sent uncapped.
  virtual bool radioOn() = 0;
  // One scan, then join the strongest known network. May block for up to
  // `budgetMs`; it may also return early while the join goes on in the
  // background. Called once per attempt, never while a join is in progress.
  virtual void joinBest(uint32_t budgetMs) = 0;
  virtual bool connected() = 0;
  virtual void startNtp() = 0;
  // Incremented by the platform each time SNTP sets the clock.
  virtual uint32_t ntpSyncCount() = 0;
  // Stops SNTP and switches the radio off. Safe to call when already off.
  virtual void radioOff() = 0;
  virtual void onEvent(SyncEvent) {}
};

class SyncMachine {
 public:
  SyncMachine(SyncHal& hal, const SyncConfig& cfg) : hal_(hal), cfg_(cfg) {}

  // Opens the first sync window now, or parks in NoNetworks.
  void begin(bool haveNetworks);
  // Advances the schedule. Call it often (every ~20 ms).
  void step();

  SyncState state() const { return state_; }
  uint8_t attempts() const { return attempts_; }
  bool everSynced() const { return synced_; }
  // Absolute end of the current window (valid while a window is open).
  uint32_t windowEndMs() const { return windowEndMs_; }
  // True while Wi-Fi may be transmitting (radio on).
  bool radioActive() const { return state_ == SyncState::Connecting || state_ == SyncState::WaitNtp; }

 private:
  static bool reached(uint32_t now, uint32_t t) { return static_cast<int32_t>(now - t) >= 0; }
  void openWindow(uint32_t now);
  void startAttempt(uint32_t now);
  void finish(bool ok);
  void setState(SyncState s, uint32_t now) {
    state_ = s;
    sinceMs_ = now;
  }

  SyncHal& hal_;
  const SyncConfig cfg_;
  volatile SyncState state_ = SyncState::Idle;  // read by other tasks (LED, CRSF)
  uint32_t sinceMs_ = 0;
  uint8_t attempts_ = 0;
  uint32_t nextAttemptMs_ = 0;
  uint32_t windowEndMs_ = 0;
  uint32_t connectEndMs_ = 0;
  uint32_t ntpCountAtRequest_ = 0;
  bool resyncScheduled_ = false;
  bool synced_ = false;
};

}  // namespace tsync
