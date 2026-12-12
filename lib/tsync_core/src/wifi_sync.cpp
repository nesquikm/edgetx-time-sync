#include "wifi_sync.h"

namespace tsync {

void SyncMachine::begin(bool haveNetworks) {
  const uint32_t now = hal_.nowMs();
  if (haveNetworks) {
    openWindow(now);
  } else {
    setState(SyncState::NoNetworks, now);
  }
}

void SyncMachine::openWindow(uint32_t now) {
  attempts_ = 0;
  nextAttemptMs_ = now;
  windowEndMs_ = now + cfg_.windowMs;
  resyncScheduled_ = false;
  setState(SyncState::Idle, now);
}

void SyncMachine::startAttempt(uint32_t now) {
  ++attempts_;
  const uint32_t left = windowEndMs_ - now;  // > 0: checked by the caller
  const uint32_t budget = left < cfg_.connectTimeoutMs ? left : cfg_.connectTimeoutMs;
  connectEndMs_ = now + budget;
  setState(SyncState::Connecting, now);
  hal_.onEvent(SyncEvent::AttemptStarted);
  if (!hal_.radioOn()) {
    hal_.onEvent(SyncEvent::RadioFailed);
    finish(false);
    return;
  }
  hal_.joinBest(budget);  // may block; the next step() re-reads the clock
}

void SyncMachine::finish(bool ok) {
  hal_.radioOff();
  const uint32_t now = hal_.nowMs();  // radioOff() may take a while
  if (ok) {
    synced_ = true;
    attempts_ = 0;
    setState(SyncState::Done, now);
    resyncScheduled_ = cfg_.resyncMs > 0;
    nextAttemptMs_ = now + cfg_.resyncMs;
  } else if (attempts_ >= cfg_.maxAttempts || reached(now, windowEndMs_)) {
    if (synced_ && cfg_.resyncMs > 0) {
      setState(SyncState::Done, now);
      resyncScheduled_ = true;
      nextAttemptMs_ = now + cfg_.resyncMs;
      hal_.onEvent(SyncEvent::ResyncFailed);
    } else {
      setState(SyncState::GaveUp, now);
      hal_.onEvent(SyncEvent::GaveUp);
    }
  } else {
    setState(SyncState::Idle, now);
    nextAttemptMs_ = now + cfg_.retryMs;
    hal_.onEvent(SyncEvent::RetryScheduled);
  }
}

void SyncMachine::step() {
  const uint32_t now = hal_.nowMs();
  switch (state_) {
    case SyncState::Idle:
      if (reached(now, windowEndMs_)) {
        hal_.onEvent(SyncEvent::WindowOver);
        finish(false);
      } else if (reached(now, nextAttemptMs_)) {
        startAttempt(now);
      }
      break;
    case SyncState::Connecting:
      if (reached(now, windowEndMs_)) {  // the hard limit wins, connected or not
        hal_.onEvent(SyncEvent::WindowOver);
        finish(false);
      } else if (hal_.connected()) {
        ntpCountAtRequest_ = hal_.ntpSyncCount();
        setState(SyncState::WaitNtp, now);
        hal_.onEvent(SyncEvent::Connected);
        hal_.startNtp();
      } else if (reached(now, connectEndMs_)) {
        hal_.onEvent(SyncEvent::NotJoined);
        finish(false);
      }
      // Otherwise keep waiting: never rescan while a join may be in progress.
      break;
    case SyncState::WaitNtp:
      if (hal_.ntpSyncCount() != ntpCountAtRequest_) {
        hal_.onEvent(SyncEvent::NtpSynced);
        finish(true);
      } else if (reached(now, windowEndMs_)) {
        hal_.onEvent(SyncEvent::WindowOver);
        finish(false);
      } else if (now - sinceMs_ >= cfg_.ntpTimeoutMs) {
        hal_.onEvent(SyncEvent::NtpTimeout);
        finish(false);
      }
      break;
    case SyncState::Done:
      if (resyncScheduled_ && reached(now, nextAttemptMs_)) openWindow(now);
      break;
    case SyncState::GaveUp:
    case SyncState::NoNetworks:
      break;
  }
}

}  // namespace tsync
