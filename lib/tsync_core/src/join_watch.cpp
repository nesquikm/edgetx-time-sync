#include "join_watch.h"

namespace tsync {

JoinWatch::JoinWatch()
    : gen_(0), failedGen_(0xFFFFFFFFu), leaves_(0), reason_(0), coreRetryPending_(true), pinned_(false) {
  for (int k = 0; k < 6; ++k) bssid_[k] = 0;
}

void JoinWatch::begin(const uint8_t* bssid) {
  // The access point first, the generation last: an event handled with the
  // new generation then also sees the new access point.
  pinned_ = bssid != nullptr;
  for (int k = 0; k < 6; ++k) bssid_[k] = bssid != nullptr ? bssid[k] : 0;
  gen_ = gen_ + 1;
}

void JoinWatch::onDisconnect(bool ownLeave, const uint8_t* bssid, uint16_t reason) {
  if (ownLeave) {
    leaves_ = leaves_ + 1;
    return;
  }
  if (coreRetryPending_) {
    coreRetryPending_ = false;
    return;
  }
  const uint32_t gen = gen_;  // before the access point: see begin()
  if (pinned_) {
    if (bssid == nullptr) return;
    for (int k = 0; k < 6; ++k) {
      if (bssid[k] != bssid_[k]) return;
    }
  }
  reason_ = reason;  // before the failure: see failReason()
  failedGen_ = gen;
}

}  // namespace tsync
