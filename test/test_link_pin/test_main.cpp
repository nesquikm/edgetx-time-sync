// Auto mode of the Lua link's TX pin (link_pin.h, docs/lua-link.md §1.1): a
// timed model of the firmware and of a radio on the far end of the pigtail.
//
// The firmware side runs the real AutoPin and the real link Handler, driven
// like src/main.cpp drives them: the NMEA task (one GGA+RMC pair per 100 ms
// period, the pin wish applied first, after waiting for UART1 to go idle) and
// the loop task (reads the link every 20 ms, AutoPin::admit, the lone LF, the
// settle delay, the hold-time expiry with a flush of UART0 first). Time runs
// in nanoseconds; a UART sends 10 bits per byte back to back.
//
// The link's TX pin (GPIO6) carries UART1 (NMEA, 9600) or UART0 (the link,
// 115200), as the routing events say. A byte that is being sent while its
// UART is switched away from the pin would be cut: the model records it.
//
// What a receiver at a given baud rate makes of the pin is decoded bit by bit
// (start-bit edge, samples mid-bit, a framing error still yields its byte, as
// an STM32 USART with DMA does). The monochrome radio's LUA port is a 32-byte
// ring filled by circular DMA (an overflow silently wraps) that the Lua
// script drains every ~50 ms; a GPS-mode radio is test_edgetx_timing's model
// of EdgeTX's auto-baud logic.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../test_edgetx_timing/radio_model.h"
#include "link_handler.h"
#include "link_pin.h"
#include "lua_link.h"
#include "network_manager.h"
#include "nmea.h"

using namespace tsync;
using namespace tsync::link;

void setUp() {}
void tearDown() {}

namespace {

constexpr int64_t kMs = 1000000;  // ns
constexpr int64_t kSec = 1000 * kMs;
constexpr uint32_t kHoldMs = 90000;  // TSYNC_LINK_AUTO_HOLD_S default
constexpr int64_t kPeriod = 100 * kMs;
constexpr int64_t kLoopDelay = 20 * kMs;

int64_t byteNs(uint32_t baud) { return 10LL * 1000000000LL / baud; }

struct Lcg {
  uint32_t s;
  uint32_t next() {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
  }
  int64_t range(int64_t lo, int64_t hi) { return lo + static_cast<int64_t>(next() % static_cast<uint32_t>(hi - lo + 1)); }
};

struct Byte {
  int64_t start;
  int64_t end;
  uint8_t b;
  uint32_t baud;
  char src;  // 'N' (UART1, NMEA), 'L' (UART0, the link), 'R' (the radio)
};

struct Uart {
  uint32_t baud;
  char src;
  int64_t busyUntil = 0;
  std::vector<Byte> sent;
  Uart(uint32_t b, char s) : baud(b), src(s) {}
  void write(int64_t now, const std::string& data) {
    int64_t t = std::max(now, busyUntil);
    for (unsigned char c : data) {
      sent.push_back(Byte{t, t + byteNs(baud), c, baud, src});
      t += byteNs(baud);
    }
    busyUntil = t;
  }
};

// What a UART receiver at `baud` decodes from bytes put on one wire (each with
// its own baud rate): idle high; a byte = start bit (low), 8 data bits LSB
// first, stop bit (high). The receiver waits for a falling edge, samples the
// data bits mid-bit, and keeps the byte whatever its stop bit says. Each byte
// comes with the time its stop bit was sampled. Bytes are added in time
// order; take(upTo) decodes what can't change any more.
struct RxByte {
  int64_t at;
  uint8_t b;
};
class WireRx {
 public:
  explicit WireRx(uint32_t baud) : bit_(byteNs(baud) / 10) {}
  void add(const Byte& x) {
    const int64_t bit = byteNs(x.baud) / 10;
    for (int i = 0; i < 10; ++i) {
      const int l = i == 0 ? 0 : i == 9 ? 1 : (x.b >> (i - 1)) & 1;
      if (l != level_) {
        edges_.push_back({x.start + i * bit, l});
        level_ = l;
      }
    }
  }
  std::vector<RxByte> take(int64_t upTo) {
    std::vector<RxByte> out;
    while (scan_ < edges_.size()) {
      const auto& e = edges_[scan_];
      if (e.second != 0 || e.first < from_) {
        ++scan_;
        continue;
      }
      const int64_t t0 = e.first;
      const int64_t stop = t0 + bit_ * 19 / 2;
      if (stop > upTo) break;  // more of the wire may still come
      ++scan_;
      if (levelAt(t0 + bit_ / 2) != 0) continue;  // a glitch, not a start bit
      uint8_t v = 0;
      for (int k = 0; k < 8; ++k) v |= static_cast<uint8_t>(levelAt(t0 + bit_ * (3 + 2 * k) / 2) << k);
      out.push_back(RxByte{stop, v});
      from_ = stop;
    }
    return out;
  }

 private:
  int levelAt(int64_t t) const {
    auto it = std::upper_bound(edges_.begin(), edges_.end(), std::make_pair(t, 2));
    return it == edges_.begin() ? 1 : std::prev(it)->second;
  }
  int64_t bit_;
  std::vector<std::pair<int64_t, int>> edges_;  // (time, level from then on)
  int level_ = 1;
  size_t scan_ = 0;
  int64_t from_ = INT64_MIN;
};

std::vector<RxByte> decodeWire(const std::vector<Byte>& wire, uint32_t baud) {
  WireRx rx(baud);
  for (const Byte& b : wire) rx.add(b);
  return rx.take(INT64_MAX);
}

// --------------------------------------------------------------- firmware --

class MemStore : public NetStore {
 public:
  Read loadList(uint8_t*, size_t, size_t*) override { return Read::Absent; }
  bool saveList(const uint8_t*, size_t) override { return true; }
  Read loadPortalPassword(char*, size_t) override { return Read::Absent; }
  bool savePortalPassword(const char*) override { return true; }
  bool clearPortalPassword() override { return true; }
  bool migrated() override { return true; }
  bool setMigrated() override { return true; }
  bool wipe() override { return true; }
};

// The ESP32's clock: synced, UTC = utcAtZero + sim time.
class Host : public LinkHost {
 public:
  int64_t simNs = 0;
  int64_t utcAtZero = 1765000000;
  uint32_t nowMs() override { return static_cast<uint32_t>(simNs / kMs); }
  bool portalRunning() override { return false; }
  void status(Status& s) override {
    s.synced = true;
    s.utc = static_cast<int32_t>(utcAtZero + simNs / kSec);
    s.last = static_cast<int32_t>(utcAtZero);
    s.state = SyncState::Done;
  }
  void timeNow(TimeNow& t) override {
    t.synced = true;
    t.sec = utcAtZero + simNs / kSec;
    t.usec = static_cast<uint32_t>(simNs % kSec / 1000);
    t.lastSync = utcAtZero;
  }
  void diag(Diag&) override {}
  ScanStart startScan() override { return ScanStart::Busy; }
  ScanState scanState() override { return ScanState::None; }
  size_t scanCount() override { return 0; }
  bool scanEntry(size_t, ScanResult&) override { return false; }
  SyncNow requestSync() override { return SyncNow::Busy; }
  PortalOpen openPortal() override { return PortalOpen::Busy; }
  void listChanged() override {}
  bool wifiInUse() override { return false; }
};

const LinkInfo kInfo = {"1.0.0", "XIAO", "NMEA"};

struct Esp {
  struct Options {
    int64_t nmeaJitterMax = 0;  // the NMEA task runs up to this late each period
    bool newline = true;        // the lone LF + settle after a switch (control runs turn it off)
    uint32_t seed = 7;
    // The NMEA task can't run in [stallAt, stallAt + stallLen) (higher-priority
    // Wi-Fi work at a join's start, bench, 2026-12-13); 0 = never.
    int64_t stallAt = 0, stallLen = 0;
    bool dropLate = false;  // control: the firmware before 2026-12-13 dropped output after kLinkPinWaitMs
  };
  Options opt;
  Lcg rnd;
  MemStore store;
  Host host;
  NetworkManager nets;
  Handler h;
  AutoPin pin;
  Uart u0{115200, 'L'};
  Uart u1{9600, 'N'};
  // The link TX pin's routing: (time, mode from then on). Power-up: NMEA.
  std::vector<std::pair<int64_t, PinMode>> route{{0, PinMode::Nmea}};
  std::vector<RxByte> rx;  // what UART0 RX decoded (GPIO20), in time order
  size_t rxNext = 0;
  int64_t nextPeriod = 0;
  int64_t periodAt = -1;
  int64_t nextLoop = 0;
  int requests = 0;  // valid requests seen
  int dropped = 0;   // outputs dropped in NMEA mode
  int lateDropped = 0;  // outputs dropped because the hand-over came late (dropLate only)
  int heldCount = 0;  // outputs held for a late hand-over (link_pin.h HeldOutput)
  int readWhileHeld = 0;  // bytes fed while output was held (must stay 0)
  int replies = 0;   // outputs sent
  std::vector<int64_t> newlineAt, replyAt;
  // The loop task's state while it blocks in linkSend().
  enum class Wait { None, Pin, Settle } wait = Wait::None;
  HeldOutput heldOut;
  int64_t waitSince = 0;
  std::string held;
  bool lfBeforeReply = false;
  bool waitedForPin = false;

  explicit Esp(const Options& o)
      : opt(o), rnd{o.seed}, nets(store, nullptr), h(host, nets, nullptr, 0, kInfo), pin(kHoldMs) {
    nets.load();
  }

  uint32_t ms(int64_t t) const { return static_cast<uint32_t>(t / kMs); }

  // The NMEA task: one period (src/main.cpp nmeaTask + applyLinkPinWish), at
  // t, once UART1 is idle if the pin must move (the task blocks in
  // uart_wait_tx_done meanwhile: runUntil calls this again then).
  // Returns false if it has to wait until u1.busyUntil.
  bool period(int64_t t) {
    const PinSwitch s = pin.pending();
    if (s != PinSwitch::None) {
      if (u1.busyUntil > t) return false;  // uart_wait_tx_done(UART_NUM_1)
      route.push_back({t, s == PinSwitch::ToLink ? PinMode::Link : PinMode::Nmea});
    }
    pin.done(s);
    char buf[kNmeaPairMax];
    const int64_t utc = host.utcAtZero + t / kSec;
    const size_t n = buildNmeaPair(buf, sizeof buf, utc, static_cast<uint32_t>(t % kSec / 1000), true);
    u1.write(t, std::string(buf, n));
    return true;
  }

  void send(int64_t t) {
    // The first output after a switch: one more LF right before it (the
    // first may have been lost in a wrapped ring).
    if (opt.newline && lfBeforeReply) u0.write(t, "\n");
    if (lfBeforeReply || waitedForPin) {  // TIME: the clock as it is now
      host.simNs = t;
      const size_t m = h.refreshTime();
      if (m > 0) held.assign(h.reply(), m);
    }
    lfBeforeReply = false;
    waitedForPin = false;
    u0.write(t, held);
    replyAt.push_back(t);
    ++replies;
    held.clear();
    wait = Wait::None;
  }

  // The loop task at time t: returns when it runs next.
  int64_t loop(int64_t t) {
    host.simNs = t;
    if (wait == Wait::Settle) {
      if (t < waitSince + static_cast<int64_t>(kLinkSettleMs) * kMs) return waitSince + kLinkSettleMs * kMs;
      send(t);
    }
    if (wait == Wait::Pin) {
      if (!pin.linkReady()) {
        if (t - waitSince < static_cast<int64_t>(kLinkPinWaitMs) * kMs) return t + kMs;  // delay(1)
        wait = Wait::None;
        if (opt.dropLate) {
          ++lateDropped;
          held.clear();
        } else {
          // linkSend() keeps it: the loop goes on, reads nothing more
          heldOut.hold(held.size(), ms(t));
          ++heldCount;
          return t + kLoopDelay;
        }
      } else if (!afterReady(t)) {
        return waitSince + kLinkSettleMs * kMs;
      }
    }
    if (heldOut.held()) {  // linkPoll(): flushHeldOutput()
      if (pin.linkReady()) {
        heldOut.clear();
        waitedForPin = true;
        if (!afterReady(t)) return waitSince + kLinkSettleMs * kMs;
      } else if (heldOut.stale(ms(t))) {
        heldOut.clear();
        held.clear();
        ++lateDropped;
      } else {
        return t + kLoopDelay;  // nothing is read, the partial-line timer doesn't run either
      }
    }
    while (rxNext < rx.size() && rx[rxNext].at <= t) {
      if (heldOut.held()) ++readWhileHeld;
      const size_t n = h.feed(rx[rxNext++].b);
      if (n == 0) continue;
      const bool request = h.lastLine() == LineKind::Request;
      if (request) ++requests;
      if (!pin.admit(request, ms(t))) {
        ++dropped;
        continue;
      }
      held.assign(h.reply(), n);
      if (!pin.linkReady()) {
        waitedForPin = true;
        wait = Wait::Pin;
        waitSince = t;
        return t + kMs;
      }
      if (!afterReady(t)) return waitSince + kLinkSettleMs * kMs;
    }
    h.idle();
    if (pin.holdExpired(ms(t))) {
      t = std::max(t, u0.busyUntil);  // LinkSerial.flush()
      pin.wantNmea();
    }
    return t + kLoopDelay;
  }

  // The pin is the link's: the lone LF if this is the first output since
  // the switch (then the settle wait: false), else the output now (true).
  bool afterReady(int64_t t) {
    if (opt.newline && pin.needsNewline()) {
      u0.write(t, "\n");
      newlineAt.push_back(t);
      pin.newlineSent();
      lfBeforeReply = true;
      wait = Wait::Settle;
      waitSince = t;
      return false;
    }
    if (!opt.newline && pin.needsNewline()) pin.newlineSent();
    send(t);
    return true;
  }

  // Runs both tasks up to `until`. The NMEA task has the higher priority, so
  // at the same instant it goes first.
  void runUntil(int64_t until) {
    for (;;) {
      if (periodAt < 0) {  // when the task really runs this period
        const int64_t late = opt.nmeaJitterMax > 0 ? rnd.range(0, opt.nmeaJitterMax / kMs) * kMs : 0;
        periodAt = nextPeriod + late;
        if (opt.stallLen > 0 && periodAt >= opt.stallAt && periodAt < opt.stallAt + opt.stallLen) {
          periodAt = opt.stallAt + opt.stallLen;  // held off: it runs once the stall ends
        }
      }
      const int64_t p = periodAt;
      const int64_t l = nextLoop;
      if (std::min(p, l) > until) return;
      if (p <= l) {
        if (period(p)) {
          nextPeriod += kPeriod;  // vTaskDelayUntil: the schedule doesn't drift
          periodAt = -1;
        } else {
          periodAt = u1.busyUntil;
        }
      } else {
        nextLoop = loop(l);
      }
    }
  }

  // The bytes that went out on the link pin since the last call and ended by
  // t (whole bytes of the UART the pin carried when they started; cut bytes
  // are caught by linkPin()).
  struct Tap {
    size_t i0 = 0, i1 = 0;
  };
  std::vector<Byte> tap(Tap& k, int64_t t) const {
    std::vector<Byte> out;
    for (; k.i1 < u1.sent.size() && u1.sent[k.i1].end <= t; ++k.i1) {
      if (routeAt(u1.sent[k.i1].start) == PinMode::Nmea) out.push_back(u1.sent[k.i1]);
    }
    for (; k.i0 < u0.sent.size() && u0.sent[k.i0].end <= t; ++k.i0) {
      if (routeAt(u0.sent[k.i0].start) == PinMode::Link) out.push_back(u0.sent[k.i0]);
    }
    std::sort(out.begin(), out.end(), [](const Byte& a, const Byte& b) { return a.start < b.start; });
    return out;
  }

  PinMode routeAt(int64_t t) const {
    PinMode m = PinMode::Nmea;
    for (const auto& r : route) {
      if (r.first <= t) m = r.second;
    }
    return m;
  }

  // GPIO6: the bytes of the UART it was routed to while they were sent.
  // Bytes cut by a switch go to *cut.
  std::vector<Byte> linkPin(std::vector<Byte>* cut = nullptr) const {
    std::vector<Byte> out;
    auto take = [&](const Uart& u, PinMode m) {
      for (const Byte& b : u.sent) {
        const bool atStart = routeAt(b.start) == m;
        bool whole = atStart;
        for (const auto& r : route) {
          if (r.first > b.start && r.first < b.end && r.second != m) whole = false;
        }
        if (whole) {
          out.push_back(b);
        } else if (cut != nullptr && (atStart || routeAt(b.end - 1) == m)) {
          cut->push_back(b);
        }
      }
    };
    take(u1, PinMode::Nmea);
    take(u0, PinMode::Link);
    std::sort(out.begin(), out.end(), [](const Byte& a, const Byte& b) { return a.start < b.start; });
    return out;
  }
};

// ------------------------------------------------------------------ radios --

// A monochrome radio's LUA port: a 32-byte ring filled by circular DMA (only
// the newest (n mod 32) of n unread bytes survive; 32 or 64 read back as none),
// drained by the Lua script.
struct Ring32 {
  uint8_t buf[32] = {0};
  uint64_t written = 0;  // DMA position (bytes ever written)
  uint64_t readPos = 0;  // as an index: ridx = readPos % 32
  int overflows = 0;
  void push(uint8_t b) {
    buf[written % 32] = b;
    ++written;
    if (written - readPos > 31) ++overflows;
  }
  // stm32_serial_get_byte: widx = written % 32; empty when ridx == widx.
  bool pop(uint8_t* b) {
    if (readPos % 32 == written % 32) {
      readPos = written - (written - readPos) % 32;  // where the reader really is
      return false;
    }
    *b = buf[readPos % 32];
    ++readPos;
    return true;
  }
};

// The Lua script's line assembler (link.lua M.assembler): splits at LF/CR,
// drops lines over 199 bytes.
struct Assembler {
  std::string buf;
  bool skipping = false;
  std::vector<std::string> feed(uint8_t c) {
    std::vector<std::string> out;
    if (c == '\n' || c == '\r') {
      if (!skipping && !buf.empty()) out.push_back(buf);
      buf.clear();
      skipping = false;
    } else if (!skipping) {
      buf += static_cast<char>(c);
      if (buf.size() > 199) {
        buf.clear();
        skipping = true;
      }
    }
    return out;
  }
};

std::string request(uint16_t id, const char* cmd) {
  char body[64];
  snprintf(body, sizeof body, "TS1 %04X %s", id, cmd);
  char line[80];
  snprintf(line, sizeof line, "%s*%04X\n", body, crc16(reinterpret_cast<const uint8_t*>(body), strlen(body)));
  return line;
}

// A monochrome radio with its port in LUA mode and a background script that
// asks for TIME every `every` (link.lua's rules: drain first, 1 s timeout,
// 3 tries). Its TX reaches GPIO20 at 115200.
struct LuaRadio {
  std::vector<int64_t> asks;  // when the script starts a request
  int64_t pollMin = 40 * kMs, pollMax = 60 * kMs;
  uint32_t seed = 3;
  // results
  int ok = 0, firstTryOk = 0, timeouts = 0, foreignLines = 0;
  std::vector<std::string> replies;
  std::vector<int64_t> replyRx;  // when each good reply was read

  // Runs against `esp` until `until`; the ESP's pin output is decoded at
  // 115200 as the radio's UART sees it.
  void run(Esp& esp, int64_t until) {
    Lcg rnd{seed};
    Uart tx{115200, 'R'};
    Ring32 ring;
    Assembler as;
    Esp::Tap tap;
    WireRx ear(115200);
    uint16_t id = 0x0100;
    size_t ask = 0;
    bool busy = false;
    std::string line;
    int tries = 0;
    int64_t deadline = 0;
    int64_t t = 0;
    while (t < until) {
      // Let the ESP32 run up to now, then see what reached the radio.
      esp.runUntil(t);
      for (const Byte& x : esp.tap(tap, t)) ear.add(x);
      // Bytes still on the wire at t can't start before t - one 9600 byte.
      for (const RxByte& x : ear.take(t - byteNs(9600))) ring.push(x.b);
      // The script runs: drain the ring into the assembler.
      uint8_t b;
      while (ring.pop(&b)) {
        for (const std::string& l : as.feed(b)) {
          Frame f;
          if (busy && parseLine(l.data(), l.size(), kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok && f.id == id) {
            busy = false;
            ++ok;
            if (tries == 1) ++firstTryOk;
            replies.push_back(l);
            replyRx.push_back(t);
            id = static_cast<uint16_t>(id + 1);
          } else {
            ++foreignLines;
          }
        }
      }
      if (busy && t >= deadline) {
        if (tries < 3) {
          ++tries;
          deadline = t + kSec;
          sendLine(esp, tx, t, line);
        } else {
          busy = false;
          ++timeouts;
          id = static_cast<uint16_t>(id + 1);
        }
      }
      if (!busy && ask < asks.size() && t >= asks[ask]) {
        ++ask;
        // Drain first (the verify report's rule), then the request. The
        // assembler keeps any partial line (stricter than a client that drops it).
        while (ring.pop(&b)) {
          for (const std::string& l : as.feed(b)) {
            (void)l;
            ++foreignLines;
          }
        }
        line = request(id, "TIME");
        busy = true;
        tries = 1;
        deadline = t + kSec;
        sendLine(esp, tx, t, line);
      }
      t += rnd.range(pollMin / kMs, pollMax / kMs) * kMs;
    }
    esp.runUntil(until);
  }

  static void sendLine(Esp& esp, Uart& tx, int64_t t, const std::string& l) {
    const size_t from = tx.sent.size();
    tx.write(t, l);
    for (size_t i = from; i < tx.sent.size(); ++i) esp.rx.push_back(RxByte{tx.sent[i].end, tx.sent[i].b});
  }
};

// The GPS-mode radio's configuration bursts (EdgeTX gps_ubx.cpp configureGps
// during auto-detection, gps_nmea.cpp's "$PUBX,40,..." for other sentences).
std::string ubxBurst() {
  auto ubx = [](uint16_t type, std::vector<uint8_t> payload) {
    std::string m;
    uint8_t a = 0, b = 0;
    auto put = [&](uint8_t c, bool ck) {
      m += static_cast<char>(c);
      if (ck) {
        a = static_cast<uint8_t>(a + c);
        b = static_cast<uint8_t>(b + a);
      }
    };
    put(0xB5, false);
    put(0x62, false);
    put(static_cast<uint8_t>(type >> 8), true);
    put(static_cast<uint8_t>(type & 0xFF), true);
    put(static_cast<uint8_t>(payload.size() & 0xFF), true);
    put(static_cast<uint8_t>(payload.size() >> 8), true);
    for (uint8_t c : payload) put(c, true);
    m += static_cast<char>(a);
    m += static_cast<char>(b);
    return m;
  };
  std::string s = ubx(0x0A04, {}) + ubx(0x0601, {0x01, 0x07, 0x01}) + ubx(0x0601, {0x01, 0x04, 0x01});
  for (const char* body : {"PUBX,40,GSV,0,0,0,0", "PUBX,40,GSA,0,0,0,0", "PUBX,40,VTG,0,0,0,0"}) {
    char line[48];
    snprintf(line, sizeof line, "$%s*%02X\r\n", body, nmeaChecksum(body, strlen(body)));
    s += line;
  }
  return s;
}

// ------------------------------------------------------------------ checks --

// Gaps between bytes on a pin, ns, over [from, to).
int64_t longestGap(const std::vector<Byte>& bytes, char src, int64_t from, int64_t to) {
  int64_t last = from, worst = 0;
  for (const Byte& b : bytes) {
    if (b.src != src || b.start < from || b.start >= to) continue;
    worst = std::max(worst, b.start - last);
    last = b.end;
  }
  return std::max(worst, to - last);
}

// The NMEA bytes on the pin, per stretch of NMEA routing, must be whole
// sentences: '$' ... "\r\n", no fragment at either end.
void checkWholeSentences(const Esp& esp, const std::vector<Byte>& pin) {
  std::string cur;
  PinMode m = PinMode::Nmea;
  auto close = [&]() {
    if (cur.empty()) return;
    TEST_ASSERT_EQUAL_CHAR('$', cur.front());
    TEST_ASSERT_TRUE(cur.size() >= 2 && cur.compare(cur.size() - 2, 2, "\r\n") == 0);
    size_t dollars = 0, ends = 0;
    for (size_t i = 0; i < cur.size(); ++i) {
      if (cur[i] == '$') ++dollars;
      if (cur[i] == '\n') ++ends;
    }
    TEST_ASSERT_EQUAL_UINT(dollars, ends);
    TEST_ASSERT_EQUAL_UINT(0, dollars % 2);  // whole GGA+RMC pairs
    cur.clear();
  };
  size_t r = 1;
  for (const Byte& b : pin) {
    while (r < esp.route.size() && esp.route[r].first <= b.start) {
      if (esp.route[r].second != m) close();
      m = esp.route[r].second;
      ++r;
    }
    if (b.src == 'N') cur += static_cast<char>(b.b);
  }
  close();
}

void checkNoCutBytes(const Esp& esp) {
  std::vector<Byte> cut;
  esp.linkPin(&cut);
  TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cut.size(), "a switch cut a byte on the link pin");
  // and every switch happened with the UART it left idle
  for (size_t i = 1; i < esp.route.size(); ++i) {
    const int64_t t = esp.route[i].first;
    const Uart& left = esp.route[i].second == PinMode::Link ? esp.u1 : esp.u0;
    for (const Byte& b : left.sent) TEST_ASSERT_FALSE(b.start < t && b.end > t);
  }
}

}  // namespace

// ------------------------------------------------------------------- tests --

static void test_auto_pin_state_machine() {
  AutoPin p(kHoldMs);
  TEST_ASSERT_TRUE(p.mode() == PinMode::Nmea);
  TEST_ASSERT_FALSE(p.linkReady());
  TEST_ASSERT_TRUE(p.pending() == PinSwitch::None);
  p.done(PinSwitch::None);
  // Only a valid request is admitted while the pin carries NMEA.
  TEST_ASSERT_FALSE(p.admit(false, 1000));
  TEST_ASSERT_TRUE(p.wanted() == PinMode::Nmea);
  TEST_ASSERT_TRUE(p.admit(true, 1000));
  TEST_ASSERT_FALSE(p.linkReady());  // the NMEA task hasn't moved the pin yet
  TEST_ASSERT_TRUE(p.pending() == PinSwitch::ToLink);
  p.done(PinSwitch::ToLink);
  TEST_ASSERT_TRUE(p.linkReady());
  TEST_ASSERT_TRUE(p.needsNewline());
  p.newlineSent();
  TEST_ASSERT_FALSE(p.needsNewline());
  TEST_ASSERT_EQUAL_UINT32(1, p.linkEpoch());
  // On the link, damaged lines and "+" lines are answered too.
  TEST_ASSERT_TRUE(p.admit(false, 2000));
  // The hold time counts from the last VALID request.
  TEST_ASSERT_FALSE(p.holdExpired(1000 + kHoldMs - 1));
  TEST_ASSERT_TRUE(p.holdExpired(1000 + kHoldMs));
  TEST_ASSERT_TRUE(p.admit(true, 5000));
  TEST_ASSERT_FALSE(p.holdExpired(1000 + kHoldMs));
  TEST_ASSERT_TRUE(p.holdExpired(5000 + kHoldMs));
  // Back to NMEA: link output stops at once (before the NMEA task acts).
  p.wantNmea();
  TEST_ASSERT_FALSE(p.linkReady());
  TEST_ASSERT_FALSE(p.admit(false, 6000));
  TEST_ASSERT_FALSE(p.holdExpired(1000000));
  // A valid request before the NMEA task got to it: the pin stays, no LF,
  // but the link waits until the NMEA task has seen the newer wish.
  TEST_ASSERT_TRUE(p.admit(true, 7000));
  TEST_ASSERT_FALSE(p.linkReady());
  TEST_ASSERT_TRUE(p.pending() == PinSwitch::None);
  p.done(PinSwitch::None);
  TEST_ASSERT_TRUE(p.linkReady());
  TEST_ASSERT_FALSE(p.needsNewline());
  // A wish that changes between pending() and the next period is acked only
  // then: pending() remembered the older sequence number.
  p.wantNmea();
  const PinSwitch s = p.pending();  // the NMEA task reads the wish ...
  TEST_ASSERT_TRUE(s == PinSwitch::ToNmea);
  // ... and blocks in uart_wait_tx_done (src/main.cpp applyLinkPinWish), so
  // the loop task runs: a valid request wants the link back. The pin is still
  // on UART0, but the NMEA task is about to move it: no link output now, or
  // the reroute would cut it.
  p.wantLink(8000);
  TEST_ASSERT_FALSE(p.linkReady());
  TEST_ASSERT_FALSE(p.needsNewline());
  p.done(s);
  TEST_ASSERT_FALSE(p.linkReady());
  TEST_ASSERT_TRUE(p.pending() == PinSwitch::ToLink);
  p.done(PinSwitch::ToLink);
  TEST_ASSERT_TRUE(p.linkReady());
  TEST_ASSERT_TRUE(p.needsNewline());
  TEST_ASSERT_EQUAL_UINT32(2, p.linkEpoch());
  // Millisecond wrap-around of the hold time.
  AutoPin w(kHoldMs);
  w.wantLink(0xFFFFFF00u);
  TEST_ASSERT_FALSE(w.holdExpired(0xFFFFFF00u + kHoldMs - 1));
  TEST_ASSERT_TRUE(w.holdExpired(0xFFFFFF00u + kHoldMs));
}

// The receiver model itself: right baud = the bytes; a framing error still
// yields a byte; 9600 bytes heard at 115200 are junk.
static void test_wire_decoder() {
  Uart u(115200, 'L');
  u.write(1000, "TS1 0001 OK*1234\n");
  std::vector<RxByte> r = decodeWire(u.sent, 115200);
  std::string s;
  for (const RxByte& x : r) s += static_cast<char>(x.b);
  TEST_ASSERT_EQUAL_STRING("TS1 0001 OK*1234\n", s.c_str());
  TEST_ASSERT_INT64_WITHIN(20, u.sent.back().end - byteNs(115200) / 20, r.back().at);
  Uart slow(9600, 'N');
  slow.write(0, "$GPGGA");
  r = decodeWire(slow.sent, 115200);
  TEST_ASSERT_TRUE(r.size() >= 6);
  s.clear();
  for (const RxByte& x : r) s += static_cast<char>(x.b);
  TEST_ASSERT_TRUE(s.find("$GPGGA") == std::string::npos);
  r = decodeWire(slow.sent, 9600);
  s.clear();
  for (const RxByte& x : r) s += static_cast<char>(x.b);
  TEST_ASSERT_EQUAL_STRING("$GPGGA", s.c_str());
}

// From power-up the link pin carries exactly the NMEA stream of the NMEA pin,
// with its timing: no gap near 200 ms, whole sentences, and a GPS-mode radio
// on it locks and never hops, also while it keeps sending its UBX and PUBX
// configuration at every baud rate it tries, which never moves the pin.
static void test_gps_mode_radio_locks_and_never_triggers_the_link() {
  Esp::Options o;
  o.nmeaJitterMax = 15 * kMs;
  Esp esp(o);
  // The radio's TX: configuration bursts every 40 ms at each of its baud
  // rates in turn (the worst case: EdgeTX only sends them while detecting).
  Uart radioTx(9600, 'R');
  std::vector<Byte> radioWire;
  const std::string burst = ubxBurst();
  const uint32_t bauds[] = {9600, 57600, 115200, 19200, 38400};
  int k = 0;
  int64_t wireFree = 0;
  for (int64_t t = 50 * kMs; t < 300 * kSec; t += 40 * kMs, ++k) {
    Uart u(bauds[(k / 10) % 5], 'R');
    u.busyUntil = wireFree;  // one wire: a burst starts once the last one is out
    u.write(t, burst);
    wireFree = u.busyUntil;
    radioWire.insert(radioWire.end(), u.sent.begin(), u.sent.end());
  }
  // GPIO20 decodes all of it at 115200.
  esp.rx = decodeWire(radioWire, 115200);
  TEST_ASSERT_TRUE(esp.rx.size() > 100000);
  // The radio's GPS port polls every 50 ms and sees the pin at its own baud.
  radio::GpsPort port;
  int64_t lockAt = -1;
  int hopsAtLock = 0;
  Esp::Tap tap;
  for (int64_t t = 0; t < 300 * kSec; t += 50 * kMs) {
    esp.runUntil(t);
    std::vector<uint8_t> got;
    for (const Byte& x : esp.tap(tap, t)) {
      if (port.baud() == 9600) {
        got.push_back(x.b);
      } else {  // junk at a wrong baud (any byte but the UBX sync byte will do)
        const uint8_t j = static_cast<uint8_t>(x.b ^ 0x55);
        got.push_back(j == 0xB5 ? 0 : j);
      }
    }
    port.wakeup(static_cast<uint32_t>(t / (10 * kMs)), got.data(), got.size());
    if (lockAt < 0 && port.mode() == radio::GpsPort::Mode::Nmea) {
      lockAt = t;
      hopsAtLock = port.hops();
    }
  }
  TEST_ASSERT_TRUE(lockAt > 0 && lockAt < 5 * kSec);
  TEST_ASSERT_EQUAL_INT(hopsAtLock, port.hops());
  TEST_ASSERT_TRUE(port.mode() == radio::GpsPort::Mode::Nmea);
  // Nothing the radio sent was a valid request; nothing went out on UART0.
  TEST_ASSERT_EQUAL_INT(0, esp.requests);
  TEST_ASSERT_EQUAL_UINT(0, esp.u0.sent.size());
  TEST_ASSERT_EQUAL_UINT(1, esp.route.size());
  TEST_ASSERT_TRUE(esp.pin.mode() == PinMode::Nmea);
  // The link pin = the NMEA pin, byte for byte, gaps far below 200 ms.
  const std::vector<Byte> pin = esp.linkPin();
  TEST_ASSERT_EQUAL_UINT(esp.u1.sent.size(), pin.size());
  TEST_ASSERT_TRUE(longestGap(pin, 'N', 0, 299 * kSec) <= 40 * kMs);
  checkWholeSentences(esp, pin);
}

// Random bytes at random baud rates into GPIO20 never make a valid request.
static void test_noise_never_takes_the_pin() {
  Esp esp(Esp::Options{});
  Lcg rnd{12345};
  std::vector<Byte> wire;
  const uint32_t bauds[] = {9600, 19200, 38400, 57600, 115200, 230400, 4800};
  int64_t t = 10 * kMs;
  for (int burst = 0; burst < 4000; ++burst) {
    Uart u(bauds[rnd.next() % 7], 'R');
    std::string s;
    const int n = static_cast<int>(rnd.range(1, 60));
    for (int i = 0; i < n; ++i) {
      // Biased towards the frame's own characters, to make it harder.
      const char* alphabet = "TS1 0123456789ABCDEF*\n+TIMEHLO";
      s += rnd.next() % 3 == 0 ? static_cast<char>(rnd.next() & 0xFF) : alphabet[rnd.next() % 30];
    }
    u.write(t, s);
    wire.insert(wire.end(), u.sent.begin(), u.sent.end());
    t = u.busyUntil + rnd.range(0, 20) * kMs;
  }
  esp.rx = decodeWire(wire, 115200);
  esp.runUntil(t + kSec);
  TEST_ASSERT_EQUAL_INT(0, esp.requests);
  TEST_ASSERT_EQUAL_UINT(0, esp.u0.sent.size());
  TEST_ASSERT_TRUE(esp.pin.mode() == PinMode::Nmea);
}

// The first valid request, at every phase of the NMEA period: the pin moves at
// the next period boundary with UART1 idle (no sentence cut), the lone LF
// goes out first, the reply >= 100 ms later; a monochrome radio (32-byte ring,
// NMEA junk filling it until then) reads that reply on the first try.
static void test_first_request_switch_at_every_phase() {
  int cases = 0;
  for (int64_t phase = 0; phase < 100 * kMs; phase += 7 * kMs) {
    for (uint32_t seed : {1u, 2u, 3u}) {
      Esp::Options o;
      o.nmeaJitterMax = 10 * kMs;
      o.seed = seed;
      Esp esp(o);
      LuaRadio radio;
      radio.seed = seed;
      radio.asks = {3 * kSec + phase};
      radio.run(esp, 6 * kSec);
      TEST_ASSERT_EQUAL_INT(1, radio.ok);
      TEST_ASSERT_EQUAL_INT(1, radio.firstTryOk);
      TEST_ASSERT_EQUAL_INT(1, esp.requests);
      TEST_ASSERT_EQUAL_UINT(2, esp.route.size());
      TEST_ASSERT_TRUE(esp.route[1].second == PinMode::Link);
      checkNoCutBytes(esp);
      const std::vector<Byte> pin = esp.linkPin();
      checkWholeSentences(esp, pin);
      // NMEA on the pin until the switch, with its usual gaps.
      TEST_ASSERT_TRUE(longestGap(pin, 'N', 0, esp.route[1].first) <= 30 * kMs);
      // The link's first byte on the pin is the lone LF; the reply follows
      // kLinkSettleMs later, whole.
      std::string link;
      int64_t firstLink = -1;
      for (const Byte& b : pin) {
        if (b.src != 'L') continue;
        if (firstLink < 0) firstLink = b.start;
        link += static_cast<char>(b.b);
      }
      TEST_ASSERT_EQUAL_CHAR('\n', link[0]);
      TEST_ASSERT_EQUAL_CHAR('\n', link[1]);  // and one more right before the reply
      TEST_ASSERT_EQUAL_STRING(radio.replies[0].c_str(), link.substr(2, link.size() - 3).c_str());
      TEST_ASSERT_EQUAL_UINT(1, esp.newlineAt.size());
      TEST_ASSERT_TRUE(esp.replyAt[0] - esp.newlineAt[0] >= static_cast<int64_t>(kLinkSettleMs) * kMs);
      TEST_ASSERT_TRUE(link.size() - 2 <= kTimeReplyMax);
      // ... within a fraction of the client's 1 s timeout.
      TEST_ASSERT_TRUE(esp.replyAt[0] - (3 * kSec + phase) < 300 * kMs);
      // The reply: the clock at that moment.
      Frame f;
      const std::string& r = radio.replies[0];
      TEST_ASSERT_TRUE(parseLine(r.data(), r.size(), kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
      int32_t utc = 0;
      TEST_ASSERT_TRUE(decodeInt(f.field[0], f.fieldLen[0], 1, INT32_MAX, &utc));
      const int64_t want = (esp.host.utcAtZero * kSec + esp.replyAt[0] + kSec / 2) / kSec;
      TEST_ASSERT_EQUAL_INT64(want, utc);
      // The NMEA pin itself never noticed.
      TEST_ASSERT_TRUE(longestGap(esp.u1.sent, 'N', 0, 5 * kSec) <= 30 * kMs);
      ++cases;
    }
  }
  TEST_ASSERT_TRUE(cases >= 40);
}

// Control: without the lone LF and the settle wait, the first reply often
// arrives glued to NMEA junk or overruns the 32-byte ring. (The guard above
// is what makes the first try work.)
static void test_control_without_newline_the_first_reply_suffers() {
  int lost = 0, runs = 0;
  for (int64_t phase = 0; phase < 100 * kMs; phase += 7 * kMs) {
    for (uint32_t seed : {1u, 2u, 3u}) {
      Esp::Options o;
      o.nmeaJitterMax = 10 * kMs;
      o.seed = seed;
      o.newline = false;
      Esp esp(o);
      LuaRadio radio;
      radio.seed = seed;
      radio.asks = {3 * kSec + phase};
      radio.run(esp, 6 * kSec);
      if (radio.firstTryOk == 0) ++lost;
      ++runs;
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(lost > runs / 4, "the control should lose first replies");
}

// The background script asks every 65 s: the pin stays on the link (no NMEA
// on it in between), every TIME arrives, and 90 s after the last valid
// request the pin goes back to NMEA at a period boundary, with whole
// sentences and the usual timing from then on.
static void test_hold_time_and_return_to_nmea() {
  Esp::Options o;
  o.nmeaJitterMax = 10 * kMs;
  Esp esp(o);
  LuaRadio radio;
  for (int64_t t = 5 * kSec; t <= 5 * kSec + 9 * 65 * kSec; t += 65 * kSec) radio.asks.push_back(t);
  const int64_t end = radio.asks.back() + 200 * kSec;
  radio.run(esp, end);
  TEST_ASSERT_EQUAL_INT(10, radio.ok);
  TEST_ASSERT_EQUAL_INT(10, radio.firstTryOk);
  TEST_ASSERT_EQUAL_INT(0, radio.timeouts);
  TEST_ASSERT_EQUAL_INT(10, esp.requests);
  TEST_ASSERT_EQUAL_UINT(3, esp.route.size());  // power-up NMEA, link, NMEA again
  const int64_t toLink = esp.route[1].first;
  const int64_t back = esp.route[2].first;
  TEST_ASSERT_TRUE(esp.route[2].second == PinMode::Nmea);
  // The last valid request reached the ESP32 at about the last ask; the
  // return comes after the hold time, at the latest one loop delay plus one
  // NMEA period (plus jitter) later.
  const int64_t lastReq = radio.asks.back();
  TEST_ASSERT_TRUE(back >= lastReq + static_cast<int64_t>(kHoldMs) * kMs);
  TEST_ASSERT_TRUE(back <= lastReq + static_cast<int64_t>(kHoldMs) * kMs + kLoopDelay + kPeriod + 20 * kMs);
  checkNoCutBytes(esp);
  const std::vector<Byte> pin = esp.linkPin();
  checkWholeSentences(esp, pin);
  for (const Byte& b : pin) {
    if (b.start >= toLink && b.start < back) TEST_ASSERT_EQUAL_CHAR('L', b.src);
    if (b.start >= back) TEST_ASSERT_EQUAL_CHAR('N', b.src);
  }
  TEST_ASSERT_TRUE(longestGap(pin, 'N', back, end) <= 30 * kMs);
  // Every reply was one line of at most 30 bytes, read without an overflow.
  for (const std::string& r : radio.replies) TEST_ASSERT_TRUE(r.size() + 1 <= kTimeReplyMax);
  // Only the first reply after the switch had a lone LF before it.
  TEST_ASSERT_EQUAL_UINT(1, esp.newlineAt.size());
}

// A request every 65 s keeps the link; one 89 s later too; one 91 s later
// finds the pin back on NMEA and switches it again (with a new LF).
static void test_hold_edges() {
  Esp esp(Esp::Options{});
  LuaRadio radio;
  radio.asks = {2 * kSec, 2 * kSec + 89 * kSec, 2 * kSec + 89 * kSec + 91 * kSec};
  radio.run(esp, 200 * kSec);
  TEST_ASSERT_EQUAL_INT(3, radio.firstTryOk);
  TEST_ASSERT_EQUAL_UINT(4, esp.route.size());  // NMEA, link, NMEA, link
  TEST_ASSERT_EQUAL_UINT(2, esp.newlineAt.size());
  checkNoCutBytes(esp);
  checkWholeSentences(esp, esp.linkPin());
}

// The NMEA task held off for longer than kLinkPinWaitMs right when the first
// request comes (bench, 2026-12-13: the hand-over took more than 300 ms
// during a join, and the reply was dropped): the reply is held, not dropped,
// goes out once the pin is the link's (lone LF, settle, then TIME rebuilt from
// the clock), within the client's 1 s timeout, and nothing more is read
// meanwhile. The control (the old drop) loses the first try.
static void test_late_hand_over_holds_the_reply() {
  int cases = 0;
  for (int64_t stall : {400 * kMs, 550 * kMs, 700 * kMs}) {
    for (int64_t phase = 0; phase < 100 * kMs; phase += 13 * kMs) {
      for (bool control : {false, true}) {
        Esp::Options o;
        o.nmeaJitterMax = 5 * kMs;
        o.seed = static_cast<uint32_t>(phase / kMs) + 1;
        o.stallAt = 3 * kSec + phase - 10 * kMs;  // starts just before the request's LF
        o.stallLen = stall;
        o.dropLate = control;
        Esp esp(o);
        LuaRadio radio;
        radio.seed = o.seed;
        radio.asks = {3 * kSec + phase};
        radio.run(esp, 8 * kSec);
        TEST_ASSERT_EQUAL_INT(1, radio.ok);
        if (control) {
          TEST_ASSERT_EQUAL_INT(1, esp.lateDropped);
          TEST_ASSERT_EQUAL_INT(0, radio.firstTryOk);  // the re-send 1 s later got it
          continue;
        }
        TEST_ASSERT_EQUAL_INT(0, esp.lateDropped);
        TEST_ASSERT_EQUAL_INT(1, esp.heldCount);
        TEST_ASSERT_EQUAL_INT(0, esp.readWhileHeld);
        TEST_ASSERT_EQUAL_INT(1, radio.firstTryOk);
        TEST_ASSERT_EQUAL_INT(1, esp.requests);
        TEST_ASSERT_EQUAL_UINT(1, esp.replyAt.size());
        // After the stall, with the lone LF and the settle wait first.
        TEST_ASSERT_TRUE(esp.replyAt[0] >= o.stallAt + stall);
        TEST_ASSERT_EQUAL_UINT(1, esp.newlineAt.size());
        TEST_ASSERT_TRUE(esp.replyAt[0] - esp.newlineAt[0] >= static_cast<int64_t>(kLinkSettleMs) * kMs);
        TEST_ASSERT_TRUE(esp.replyAt[0] - (3 * kSec + phase) < 1 * kSec);
        // TIME tells the clock as the reply goes out, not when it was asked.
        Frame f;
        const std::string& r = radio.replies[0];
        TEST_ASSERT_TRUE(parseLine(r.data(), r.size(), kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
        int32_t utc = 0;
        TEST_ASSERT_TRUE(decodeInt(f.field[0], f.fieldLen[0], 1, INT32_MAX, &utc));
        const int64_t want = (esp.host.utcAtZero * kSec + esp.replyAt[0] + kSec / 2) / kSec;
        TEST_ASSERT_EQUAL_INT64(want, utc);
        checkNoCutBytes(esp);
        checkWholeSentences(esp, esp.linkPin());
        ++cases;
      }
    }
  }
  TEST_ASSERT_TRUE(cases >= 20);
}

// HeldOutput itself: held until cleared, stale after kLinkHeldMaxMs (wrap-safe).
static void test_held_output() {
  HeldOutput h;
  TEST_ASSERT_FALSE(h.held());
  TEST_ASSERT_FALSE(h.stale(123));
  h.hold(42, 0xFFFFFF00u);
  TEST_ASSERT_TRUE(h.held());
  TEST_ASSERT_EQUAL_UINT(42, h.size());
  TEST_ASSERT_EQUAL_UINT32(0x200, h.heldMs(0x100u));
  TEST_ASSERT_FALSE(h.stale(0xFFFFFF00u + kLinkHeldMaxMs - 1));
  TEST_ASSERT_TRUE(h.stale(0xFFFFFF00u + kLinkHeldMaxMs));
  h.clear();
  TEST_ASSERT_FALSE(h.held());
  TEST_ASSERT_EQUAL_UINT32(0, h.heldMs(5));
  TEST_ASSERT_TRUE(kLinkPinWaitMs >= 300);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_auto_pin_state_machine);
  RUN_TEST(test_wire_decoder);
  RUN_TEST(test_gps_mode_radio_locks_and_never_triggers_the_link);
  RUN_TEST(test_noise_never_takes_the_pin);
  RUN_TEST(test_first_request_switch_at_every_phase);
  RUN_TEST(test_control_without_newline_the_first_reply_suffers);
  RUN_TEST(test_hold_time_and_return_to_nmea);
  RUN_TEST(test_hold_edges);
  RUN_TEST(test_late_hand_over_holds_the_reply);
  RUN_TEST(test_held_output);
  return UNITY_END();
}
