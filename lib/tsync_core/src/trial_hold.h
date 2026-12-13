// The boot's sync attempt on a trial boot (docs/lua-link.md §5, §7.4).
//
// After UAPPLY the new firmware boots "on trial" and the first link request
// confirms it: an otadata flash write. Started at once, the boot's sync
// attempt (Wi-Fi on, a 7-8 s blocking scan, then the join) put that request
// behind the scan, so the confirmation landed in the join (bench round 3,
// 2026-12-13): 3 of 4 such boots wrote flash while the join ran, the first
// NTP after them was slow or failed, and once the reply to the confirming
// request was dropped (the NMEA task, which hands the link's pin over, was
// held off for more than 300 ms). One boot whose request came before the
// scan confirmed with Wi-Fi off: an instant hand-over, NTP in 0.8 s.
//
// So on a trial boot the attempt waits until the confirming request has been
// answered, or kTrialSyncHoldMs after boot at most (a radio that never asks
// must not delay the clock for long; nothing else is held: the trial's
// 5-minute rollback deadline is unchanged). Once confirmed it waits on while
// the radio keeps talking: until kTrialFollowUpMs pass without a request, at
// most kTrialFollowUpMaxMs after the confirmation. The tool's next question
// comes right after the confirming reply (update.lua: UINFO one run() later;
// lua_link.py: UINFO after its HELLO), and with the attempt started at once it
// waited out the 7-8 s scan (the emulator: reboot -> UINFO 8.7 s with the
// confirm alone, ~1.3 s with the follow-up). A tool that polls (STATUS every
// 2 s) releases it 1 s after a request; one that never pauses, after 3 s.
//
// kTrialSyncHoldMs = 2000 (from setup()'s trialBegin(), ~0.2-0.3 s after the
// restart): the radio tool's update.lua sends its first HELLO 0.2 s after
// UAPPLY's OK (it usually falls into the boot, and is lost or answered at
// once) and then one every 1 s (its link timeout), so the second HELLO arrives
// at ~1.2 s, the third at ~2.2 s (the update.lua of bench round 3 and before:
// first at 1 s). The ESP32 restarts ~0.03 s after the OK (the reply's flush).
// So 2 s from setup() covers the 0.2 s and the 1.2 s HELLO of the current tool
// and the 1 s HELLO of the older one, with ~0.8 s to spare for a radio whose
// run() ticks come late or a slower boot, and costs a boot no client talks to
// at most 2 s of its first attempt (a window lasts minutes).
// tools/lua_link.py's update sends its first HELLO 1 s after UAPPLY's OK:
// within the hold too.
#pragma once

#include <stdint.h>

namespace tsync {

constexpr uint32_t kTrialSyncHoldMs = 2000;
constexpr uint32_t kTrialFollowUpMs = 1000;
constexpr uint32_t kTrialFollowUpMaxMs = 3000;

class TrialSyncHold {
 public:
  // At boot: trial = this boot runs an image waiting for its confirmation.
  void begin(bool trial, uint32_t nowMs) {
    state_ = trial ? State::WaitConfirm : State::Off;
    expired_ = false;
    startMs_ = lastMs_ = nowMs;
  }
  // Every valid link request (the confirming one included).
  void request(uint32_t nowMs) { lastMs_ = nowMs; }
  // The image is confirmed (the first call counts; later ones do nothing):
  // the follow-up starts.
  void confirmed(uint32_t nowMs) {
    if (state_ != State::WaitConfirm) return;
    state_ = State::FollowUp;
    startMs_ = lastMs_ = nowMs;
  }
  // The trial ended some other way: the attempt may start now.
  void release() { state_ = State::Off; }
  // True while the boot's sync attempt must wait. Ends by itself (see above)
  // and stays ended.
  bool holding(uint32_t nowMs) {
    if (state_ == State::WaitConfirm && nowMs - startMs_ >= kTrialSyncHoldMs) {
      state_ = State::Off;
      expired_ = true;
    } else if (state_ == State::FollowUp &&
               (nowMs - lastMs_ >= kTrialFollowUpMs || nowMs - startMs_ >= kTrialFollowUpMaxMs)) {
      state_ = State::Off;
    }
    return state_ != State::Off;
  }
  // The hold ran out before a request confirmed the image (for the log).
  bool expired() const { return expired_; }
  // ms from the confirmation to the end of the follow-up (for the log; valid
  // once holding() returned false after a confirmation).
  uint32_t sinceConfirm(uint32_t nowMs) const { return nowMs - startMs_; }

 private:
  enum class State : uint8_t { Off, WaitConfirm, FollowUp };
  State state_ = State::Off;
  bool expired_ = false;
  uint32_t startMs_ = 0, lastMs_ = 0;
};

}  // namespace tsync
