// Debounces a push button sampled now and then (e.g. every 10 ms).
// update() returns true once the button has been held down continuously for
// at least `holdMs`. Wrap-safe; any timestamp (even 0) works.
#pragma once

#include <stdint.h>

namespace tsync {

class ButtonDebouncer {
 public:
  explicit ButtonDebouncer(uint32_t holdMs) : holdMs_(holdMs) {}

  bool update(bool pressed, uint32_t now) {
    if (!pressed) {
      held_ = false;
      return false;
    }
    if (!held_) {
      held_ = true;
      since_ = now;
    }
    return now - since_ >= holdMs_;
  }

 private:
  uint32_t holdMs_;
  uint32_t since_ = 0;
  bool held_ = false;
};

}  // namespace tsync
