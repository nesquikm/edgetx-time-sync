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

void SyncMachine::openWindow(uint32_t now, bool late) {
  ++windows_;
  late_ = late;
  attempts_ = 0;
  nextAttemptMs_ = now;
  windowEndMs_ = now + (late ? lateCapMs_ : cfg_.windowMs);
  resyncScheduled_ = false;
  setState(SyncState::Idle, now);
}

void SyncMachine::startAttempt(uint32_t now) {
  ++attempts_;
  cand_ = 0;
  candCount_ = 0;
  connectEndMs_ = now;
  joinEndMs_ = now;
  setState(SyncState::Connecting, now);
  hal_.onEvent(SyncEvent::AttemptStarted);
  if (!hal_.radioOn()) {
    hal_.onEvent(SyncEvent::RadioFailed);
    finish(false);
    return;
  }
  candCount_ = hal_.scan();  // blocks: re-read the clock
  now = hal_.nowMs();
  if (reached(now, windowEndMs_)) {
    hal_.onEvent(SyncEvent::WindowOver);
    finish(false);
    return;
  }
  if (candCount_ == 0) {
    hal_.onEvent(SyncEvent::NoneInRange);
    finish(false);
    return;
  }
  const uint32_t left = windowEndMs_ - now;  // > 0: checked above
  connectEndMs_ = now + (left < cfg_.connectTimeoutMs ? left : cfg_.connectTimeoutMs);
  startJoin(now);
}

// Joins candidate cand_ until the earlier of its own timeout and the end of
// the connect budget (which never extends past the window).
void SyncMachine::startJoin(uint32_t now) {
  const uint32_t budgetLeft = connectEndMs_ - now;
  const bool ownLimit = cfg_.joinTimeoutMs > 0 && cfg_.joinTimeoutMs < budgetLeft;
  joinEndMs_ = ownLimit ? now + cfg_.joinTimeoutMs : connectEndMs_;
  hal_.join(cand_);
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
  } else if (attempts_ >= maxAttempts() || reached(now, windowEndMs_)) {
    if (synced_ && cfg_.resyncMs > 0) {
      setState(SyncState::Done, now);
      resyncScheduled_ = true;
      nextAttemptMs_ = now + cfg_.resyncMs;
      hal_.onEvent(SyncEvent::ResyncFailed);
    } else {
      setState(SyncState::GaveUp, now);
      lateFromMs_ = now;
      hal_.onEvent(SyncEvent::GaveUp);
    }
  } else {
    setState(SyncState::Idle, now);
    nextAttemptMs_ = now + cfg_.retryMs;
    hal_.onEvent(SyncEvent::RetryScheduled);
  }
}

SyncRequest SyncMachine::requestSync(bool haveNetworks) {
  if (radioActive()) return SyncRequest::AlreadyRunning;
  if (!haveNetworks) return SyncRequest::NoNetworks;
  openWindow(hal_.nowMs());
  return SyncRequest::Started;
}

void SyncMachine::networksChanged(bool haveNetworks) {
  if (radioActive()) return;
  const uint32_t now = hal_.nowMs();
  if (!haveNetworks) {
    if (state_ != SyncState::NoNetworks) setState(SyncState::NoNetworks, now);  // step() then does nothing
  } else if (state_ == SyncState::NoNetworks || state_ == SyncState::GaveUp) {
    openWindow(now);  // new networks, or new passwords: worth another window
  }
}

void SyncMachine::setLateRetry(bool on, uint32_t intervalMs, uint32_t capMs) {
  if (on == lateOn_ && intervalMs == lateIntervalMs_ && capMs == lateCapMs_) return;
  lateOn_ = on;
  lateIntervalMs_ = intervalMs;
  lateCapMs_ = capMs;
  lateFromMs_ = hal_.nowMs();  // finish() sets it again if an attempt runs now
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
        if (!hal_.startNtp()) {
          hal_.onEvent(SyncEvent::RadioFailed);
          finish(false);
        }
      } else if (hal_.joinFailed() || reached(now, joinEndMs_)) {
        if (cand_ + 1 < candCount_ && !reached(now, connectEndMs_)) {
          hal_.onEvent(SyncEvent::JoinFailed);
          ++cand_;
          startJoin(now);
        } else {
          hal_.onEvent(SyncEvent::NotJoined);
          finish(false);
        }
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
      if (lateRetryDue() && now - lateFromMs_ >= lateIntervalMs_) {
        openWindow(now, true);
        startAttempt(now);  // at once: no settings change can come in between
      }
      break;
    case SyncState::NoNetworks:
      break;
  }
}

}  // namespace tsync
