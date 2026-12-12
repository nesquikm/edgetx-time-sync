#include "sync_diag.h"

#include <string.h>

namespace tsync {

DiagWhy classifyJoinFailure(uint16_t reason) {
  switch (reason) {
    case 0:
      return DiagWhy::Timeout;  // no counted disconnect: the join timed out
    case 14:   // MIC_FAILURE
    case 15:   // 4WAY_HANDSHAKE_TIMEOUT
    case 23:   // 802_1X_AUTH_FAILED
    case 202:  // AUTH_FAIL
    case 204:  // HANDSHAKE_TIMEOUT
      return DiagWhy::Pass;
    case 200:  // BEACON_TIMEOUT
    case 201:  // NO_AP_FOUND
      return DiagWhy::NoAp;
    default:
      return DiagWhy::Other;
  }
}

SyncDiag::SyncDiag()
    : windows_(0),
      synced_(false),
      running_(false),
      att_(0),
      cand_(0),
      ncand_(0),
      prio_(0),
      rssi_(0),
      fail_(DiagFail::None),
      why_(DiagWhy::None),
      code_(0) {
  ssid_[0] = 0;
}

// A new window: nothing of the old one is kept.
void SyncDiag::track(uint32_t windows) {
  if (windows == windows_) return;
  windows_ = windows;
  synced_ = false;
  running_ = false;
  att_ = 0;
  clearAttempt();
  fail_ = DiagFail::None;
  why_ = DiagWhy::None;
  code_ = 0;
}

void SyncDiag::clearAttempt() {
  cand_ = 0;
  ncand_ = 0;
  prio_ = 0;
  rssi_ = 0;
  ssid_[0] = 0;
}

void SyncDiag::failed(DiagFail f) {
  running_ = false;
  fail_ = f;
  why_ = DiagWhy::None;
  code_ = 0;
}

void SyncDiag::onEvent(SyncEvent e, uint32_t windows, uint16_t reason) {
  track(windows);
  switch (e) {
    case SyncEvent::AttemptStarted:
      if (att_ < 0xFF) ++att_;
      running_ = true;
      clearAttempt();  // the failure of the latest failed attempt stays
      break;
    case SyncEvent::RadioFailed:
      failed(DiagFail::Radio);
      break;
    case SyncEvent::NoneInRange:
      failed(DiagFail::NoneInRange);
      break;
    case SyncEvent::NotJoined:
      failed(DiagFail::Join);
      why_ = classifyJoinFailure(reason);
      code_ = reason;
      break;
    case SyncEvent::NtpTimeout:
      failed(DiagFail::Ntp);
      break;
    case SyncEvent::WindowOver:
      // Between attempts (Idle) nothing was running: the earlier failure stays.
      if (running_) failed(DiagFail::Window);
      break;
    case SyncEvent::NtpSynced:
      running_ = false;
      synced_ = true;
      break;
    case SyncEvent::JoinFailed:  // the next candidate follows: the attempt goes on
    case SyncEvent::Connected:
    case SyncEvent::RetryScheduled:
    case SyncEvent::ResyncFailed:
    case SyncEvent::GaveUp:
      break;
  }
}

void SyncDiag::scanned(uint8_t count) { ncand_ = count; }

void SyncDiag::joining(uint8_t cand, uint8_t prio, int32_t rssi, const char* ssid) {
  cand_ = cand;
  prio_ = prio;
  rssi_ = rssi;
  size_t n = 0;
  if (ssid != nullptr) {
    while (n < kDiagSsidMax && ssid[n] != 0) ++n;
    memcpy(ssid_, ssid, n);
  }
  ssid_[n] = 0;
}

void SyncDiag::report(DiagReport& r, uint32_t windows, bool windowOpen, uint8_t maxAttempts) {
  track(windows);
  r.windows = windows_;
  r.res = windows_ == 0 ? DiagResult::None
          : synced_     ? DiagResult::Ok
          : windowOpen  ? DiagResult::Run
                        : DiagResult::Fail;
  r.att = att_;
  r.max = maxAttempts;
  r.cand = cand_;
  r.ncand = ncand_;
  r.prio = prio_;
  r.rssi = rssi_;
  memcpy(r.ssid, ssid_, sizeof r.ssid);
  r.fail = fail_;
  r.why = why_;
  r.code = code_;
}

}  // namespace tsync
