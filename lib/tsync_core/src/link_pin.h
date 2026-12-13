// Auto mode of the Lua link's TX pin (docs/lua-link.md §1.1): one 4-wire
// pigtail works whether the radio's port is set to GPS or to LUA.
//
// While no valid link request (a "TS1" frame with a correct CRC, Parse::Ok)
// has come in for holdMs, and from power-up until the first one, the link's
// TX pin carries the NMEA stream (UART1 at 9600, routed to it through the
// GPIO matrix: the very signal that drives the NMEA pin). A valid request
// moves the pin to UART0 (115200) for the reply; holdMs after the last valid
// request it goes back to NMEA.
//
// Two tasks share one AutoPin, each writing only its own fields:
//   - the link side (Arduino loop(), which reads and answers the link) asks
//     for a mode: wantLink() / wantNmea(); it writes link output only while
//     linkReady(), and after a switch to the link it first sends a lone LF
//     (see needsNewline());
//   - the NMEA side (the NMEA task) applies the wish right before it queues a
//     sentence pair, when UART1 is idle: pending() says what to do, the task
//     reroutes the pin, done() records it. So a switch never cuts a sentence,
//     and the NMEA pin keeps its timing (no extra gap: the switch happens in
//     the ~18 ms pause that every 100 ms period has anyway).
// The link side switches to NMEA only once UART0 is idle (the caller flushes
// it before wantNmea()), so no reply is ever cut either.
//
// Fields shared between the tasks are volatile and each has one writer; on
// the single-core ESP32-C3 an aligned 8/32-bit store is atomic. The NMEA task
// runs at a higher priority than loop(), but it may block between pending()
// and done() (uart_wait_tx_done, if UART1 is still sending), so the link side
// can change its wish meanwhile. That is safe: done() acknowledges only the
// wish pending() saw (seenSeq_), and linkReady() stays false until the NMEA
// task has acknowledged the latest one, so no link output starts while a
// reroute may still come.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {
namespace link {

// After a switch to the link: the lone LF goes out at once, the reply at
// least this much later, so a radio that polls its port every ~50 ms (or
// worse) has read the NMEA fragments out of its RX ring (32 bytes on
// monochrome radios) before the reply arrives.
constexpr uint32_t kLinkSettleMs = 100;

// linkSend() (src/main.cpp) waits this long in one go for the NMEA task to
// hand the pin over (it does so at its next 100 ms period).
constexpr uint32_t kLinkPinWaitMs = 300;
// Output whose hand-over came later than kLinkPinWaitMs is kept (HeldOutput)
// and goes out once the pin is the link's, for up to this long: a client
// gives up after 15 s without any reply anyway.
constexpr uint32_t kLinkHeldMaxMs = 15000;

// Output (a reply, or a piece of one: Handler::reply()) that waits for the
// pin. Until 2026-12-13 linkSend() dropped it after kLinkPinWaitMs: on a
// trial boot whose confirmation (an otadata write) came during the join, the
// NMEA task was held off for longer than that, and the reply to the radio's
// HELLO was lost (bench, 2026-12-13; the tool re-sent and recovered after
// ~1 s). Now the loop keeps it and reads nothing more meanwhile (so
// Handler::reply() stays what it is), runs on (the sync schedule waits too),
// and sends it at the first poll that finds the pin ready (the lone LF and
// the settle wait first, if due, and TIME rebuilt from the clock).
class HeldOutput {
 public:
  void hold(size_t n, uint32_t nowMs) {
    n_ = n;
    sinceMs_ = nowMs;
  }
  bool held() const { return n_ > 0; }
  size_t size() const { return n_; }
  // Held for longer than kLinkHeldMaxMs: drop it (and log it).
  bool stale(uint32_t nowMs) const { return held() && nowMs - sinceMs_ >= kLinkHeldMaxMs; }
  uint32_t heldMs(uint32_t nowMs) const { return held() ? nowMs - sinceMs_ : 0; }
  void clear() { n_ = 0; }

 private:
  size_t n_ = 0;
  uint32_t sinceMs_ = 0;
};

enum class PinMode : uint8_t { Nmea, Link };
enum class PinSwitch : uint8_t { None, ToLink, ToNmea };

class AutoPin {
 public:
  explicit AutoPin(uint32_t holdMs)
      : holdMs_(holdMs), want_(PinMode::Nmea), reqSeq_(0), lastReqMs_(0), mode_(PinMode::Nmea), ackSeq_(0),
        seenSeq_(0), linkEpoch_(0), newlineEpoch_(0) {}

  uint32_t holdMs() const { return holdMs_; }

  // ---- link side (the task that reads and answers the link) ----
  // A valid request arrived at `now`: the pin is wanted for the link, and the
  // hold time starts again.
  void wantLink(uint32_t now) {
    lastReqMs_ = now;
    if (want_ != PinMode::Link) {
      want_ = PinMode::Link;
      reqSeq_ = reqSeq_ + 1;  // after want_: the NMEA side reads seq first
    }
  }
  // The link side has output for the line it just read (validRequest: a
  // Request, see LineKind). False: drop it (the pin carries NMEA, and only a
  // valid request may take it). True: wait until linkReady() (the NMEA task
  // moves the pin within one period), send a lone LF first if
  // needsNewline() and wait kLinkSettleMs, then send the output.
  bool admit(bool validRequest, uint32_t now) {
    if (validRequest) wantLink(now);
    return validRequest || linkReady();
  }
  // The hold time is over (the pin is or was wanted for the link, and no
  // valid request came for holdMs): flush UART0, then call wantNmea().
  bool holdExpired(uint32_t now) const { return want_ == PinMode::Link && now - lastReqMs_ >= holdMs_; }
  void wantNmea() {
    if (want_ != PinMode::Nmea) {
      want_ = PinMode::Nmea;
      reqSeq_ = reqSeq_ + 1;
    }
  }
  // Link output may go out now: the pin is on UART0, and the NMEA side has
  // seen the latest wish (so it won't move the pin under a reply).
  bool linkReady() const { return want_ == PinMode::Link && mode_ == PinMode::Link && ackSeq_ == reqSeq_; }
  // The first link output after a switch to the link must be a lone LF (it
  // ends the sentence fragment the radio may hold): true once per switch.
  bool needsNewline() const { return linkReady() && newlineEpoch_ != linkEpoch_; }
  void newlineSent() { newlineEpoch_ = linkEpoch_; }
  PinMode wanted() const { return want_; }

  // ---- NMEA side, right before it queues a sentence pair (UART1 idle) ----
  // What to do with the pin now. Remembers which wish it answers.
  PinSwitch pending() {
    seenSeq_ = reqSeq_;  // before want_: a wish newer than this is acked later
    const PinMode w = want_;
    if (w == mode_) return PinSwitch::None;
    return w == PinMode::Link ? PinSwitch::ToLink : PinSwitch::ToNmea;
  }
  // The pin was rerouted as pending() said (or nothing was to do).
  void done(PinSwitch s) {
    if (s == PinSwitch::ToLink) {
      linkEpoch_ = linkEpoch_ + 1;
      mode_ = PinMode::Link;
    } else if (s == PinSwitch::ToNmea) {
      mode_ = PinMode::Nmea;
    }
    ackSeq_ = seenSeq_;
  }

  // ---- either side ----
  PinMode mode() const { return mode_; }
  // Switches to the link so far (the log reports each change).
  uint32_t linkEpoch() const { return linkEpoch_; }

 private:
  const uint32_t holdMs_;
  // written by the link side
  volatile PinMode want_;
  volatile uint32_t reqSeq_;
  volatile uint32_t lastReqMs_;
  // written by the NMEA side
  volatile PinMode mode_;
  volatile uint32_t ackSeq_;
  uint32_t seenSeq_;
  volatile uint32_t linkEpoch_;
  // link side again
  uint32_t newlineEpoch_;
};

}  // namespace link
}  // namespace tsync
