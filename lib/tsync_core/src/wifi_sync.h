// The Wi-Fi / NTP sync schedule, as a pure state machine.
//
// A "sync window" opens at start-up (and at each periodic re-sync). Inside it
// the machine makes up to `maxAttempts` attempts, `retryMs` apart. An attempt
// is: radio on, ONE scan, then the known networks the scan saw are tried one
// by one in PRIORITY order (network_priority.h), never by signal strength:
// each gets up to `joinTimeoutMs`, all of them together up to
// `connectTimeoutMs` (counted from the end of the scan). The first one that
// connects is used for NTP. No rescans within an attempt. Whatever happens,
// the radio is switched off no later than `windowMs` after the window opened,
// plus however long a blocking call into the platform takes to return.
//
// Late retry (off unless setLateRetry() switches it on): while the machine
// has given up (GaveUp) and no sync has ever succeeded, it opens a LATE window
// every intervalMs: one attempt, limited by the late retry's own cap instead
// of windowMs, otherwise as above. The first sync ends it for good.
//
// The platform (Wi-Fi driver, SNTP, clock) is behind SyncHal, so the schedule
// runs in native unit tests with a fake clock. All time comparisons are
// wrap-safe: millis() overflows every ~49.7 days.
#pragma once

#include <stdint.h>

namespace tsync {

enum class SyncState : uint8_t { Idle, Connecting, WaitNtp, Done, GaveUp, NoNetworks };

enum class SyncEvent : uint8_t {
  AttemptStarted,   // radio on, scan next (attempts() is the attempt number)
  RadioFailed,      // radioOn() or startNtp() failed (the TX power cap): attempt over
  NoneInRange,      // the scan saw none of the known networks: attempt over
  JoinFailed,       // this candidate failed or timed out: trying the next
  Connected,        // station connected, NTP requested
  NotJoined,        // every candidate failed, or the connect budget ran out
  WindowOver,       // the sync window ended (Wi-Fi forced off)
  NtpSynced,        // clock set from NTP, Wi-Fi off
  NtpTimeout,       // connected, but no NTP answer in time
  RetryScheduled,   // attempt failed, next one after retryMs
  ResyncFailed,     // a periodic re-sync failed: old time kept, next period
  GaveUp,           // no more attempts until the next power-up, or a late retry (lateRetryDue())
};

enum class SyncRequest : uint8_t {
  Started,         // a fresh window is open: the first attempt starts at the next step()
  AlreadyRunning,  // an attempt is running: nothing changed
  NoNetworks,      // nothing to join: nothing changed
};

struct SyncConfig {
  uint8_t maxAttempts;
  uint32_t retryMs;
  uint32_t connectTimeoutMs;  // all joins of one attempt, from the end of the scan
  uint32_t ntpTimeoutMs;
  uint32_t windowMs;
  uint32_t resyncMs;       // 0 = never re-sync; must be < 2^31
  uint32_t joinTimeoutMs;  // one network; 0 = no own limit (the connect budget)
};

class SyncHal {
 public:
  virtual ~SyncHal() = default;
  virtual uint32_t nowMs() = 0;
  // Station mode on, transmit power capped. Nothing is transmitted yet.
  // Returns false if either failed: the attempt then ends (radioOff(), as a
  // failed attempt) without a scan or join, so nothing is ever sent uncapped.
  virtual bool radioOn() = 0;
  // One scan (blocking, a few seconds). Returns how many candidates to try:
  // the known networks it saw, in priority order. Called once per attempt.
  virtual uint8_t scan() = 0;
  // Starts joining candidate i (< scan()'s count; 0, 1, ... in order),
  // leaving the previous one first. Returns quickly: the join goes on in the
  // background, the machine polls connected() / joinFailed().
  virtual void join(uint8_t i) = 0;
  virtual bool connected() = 0;
  // True once the current join has failed for good (e.g. a wrong password),
  // so the next candidate needn't wait for joinTimeoutMs.
  virtual bool joinFailed() = 0;
  // Asks NTP. Returns false if the transmit power is (or can't be shown to
  // be) above the cap: the attempt then ends at once (RadioFailed).
  virtual bool startNtp() = 0;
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
  // "Sync now" (the Lua link): opens a fresh window now, exactly like the one
  // at power-up (attempts counted from 0, the radio forced off windowMs from
  // now, a scheduled re-sync replaced), whatever state the machine is in,
  // unless an attempt is running (AlreadyRunning) or there is no network
  // (NoNetworks); in those two cases nothing changes.
  SyncRequest requestSync(bool haveNetworks);
  // The network list changed (call only while no attempt runs, as its
  // networks are fixed for its duration). None left: parked in NoNetworks
  // (no window, no periodic re-sync, so the radio stays off). Networks again
  // after NoNetworks, or any change that leaves networks after GaveUp (the
  // list the window gave up on is not the list now): a fresh window opens
  // now, as in requestSync(). Any other case: nothing changes.
  void networksChanged(bool haveNetworks);
  // The late retry, changeable at any time. intervalMs (< 2^31) counts from the
  // moment the machine gave up, or from this call if it changes anything
  // while GaveUp. Off: a scheduled one is cancelled. A running attempt goes
  // on as it started; what follows it uses the new values.
  void setLateRetry(bool on, uint32_t intervalMs, uint32_t capMs);

  SyncState state() const { return state_; }
  uint8_t attempts() const { return attempts_; }
  // How many attempts the newest window may make: 1 for a late retry.
  uint8_t maxAttempts() const { return late_ ? 1 : cfg_.maxAttempts; }
  // The newest window is (or was) a late retry's.
  bool lateWindow() const { return late_; }
  // Gave up, but a late retry is scheduled.
  bool lateRetryDue() const { return state_ == SyncState::GaveUp && lateOn_ && !synced_; }
  // Sync windows opened since construction (begin(), requestSync(), the
  // first network after NoNetworks, each periodic re-sync and late retry);
  // 0 = none yet.
  uint32_t windows() const { return windows_; }
  // The candidate being joined (valid while Connecting) and their count.
  uint8_t candidate() const { return cand_; }
  uint8_t candidates() const { return candCount_; }
  // End of the current attempt's connect budget (valid while Connecting).
  uint32_t connectEndMs() const { return connectEndMs_; }
  bool everSynced() const { return synced_; }
  // Absolute end of the current window (valid while a window is open).
  uint32_t windowEndMs() const { return windowEndMs_; }
  // True while Wi-Fi may be transmitting (radio on).
  bool radioActive() const { return state_ == SyncState::Connecting || state_ == SyncState::WaitNtp; }
  // True while a window is open: an attempt runs or one is due (Idle).
  bool windowOpen() const { return state_ == SyncState::Idle || radioActive(); }
  // True while the time may still come by itself: a window is open, or a
  // late retry is scheduled.
  bool stillTrying() const { return windowOpen() || lateRetryDue(); }

 private:
  static bool reached(uint32_t now, uint32_t t) { return static_cast<int32_t>(now - t) >= 0; }
  void openWindow(uint32_t now, bool late = false);
  void startAttempt(uint32_t now);
  void startJoin(uint32_t now);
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
  uint32_t windows_ = 0;
  uint32_t nextAttemptMs_ = 0;
  uint32_t windowEndMs_ = 0;
  uint32_t connectEndMs_ = 0;
  uint32_t joinEndMs_ = 0;
  uint8_t cand_ = 0;
  uint8_t candCount_ = 0;
  uint32_t ntpCountAtRequest_ = 0;
  bool resyncScheduled_ = false;
  bool synced_ = false;
  bool late_ = false;  // the newest window is a late retry's
  bool lateOn_ = false;
  uint32_t lateIntervalMs_ = 0;
  uint32_t lateCapMs_ = 0;
  uint32_t lateFromMs_ = 0;  // the interval counts from here (valid while GaveUp)
};

}  // namespace tsync
