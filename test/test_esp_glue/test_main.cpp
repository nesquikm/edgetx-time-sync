// esp_glue.h: the link scan's verdict, the NTP server STATUS names and the
// [ntp] log lines; and a model of esp-lwip's SNTP server walk, which decided
// the server order and the "no rotating restart" of round 5 (src/main.cpp).
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "esp_glue.h"

using tsync::ScanPoll;
using tsync::pollScan;

void setUp() {}
void tearDown() {}

constexpr uint32_t kMax = tsync::kLinkScanMaxMs;

// The limit covers every link scan the bench measured (6.2-7.2 s, round 2)
// with margin, and ends before the clients' 15 s.
static void test_scan_limit_values() {
  TEST_ASSERT_EQUAL_UINT32(12000, kMax);
  TEST_ASSERT_TRUE(pollScan(false, true, 7219, 0, kMax) == ScanPoll::Running);  // the slowest measured
  TEST_ASSERT_TRUE(pollScan(false, true, 11999, 0, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(false, true, 12000, 0, kMax) == ScanPoll::TimedOut);
}

// The bench's case: the done event came after the core's 6 s limit. The old
// test (WiFi.scanComplete()) said failed at 6000 ms; this one waits for it.
static void test_scan_done_after_the_cores_6s_counts() {
  TEST_ASSERT_TRUE(pollScan(false, true, 6001, 0, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(false, true, 7000, 0, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(true, false, 7000, 0, kMax) == ScanPoll::Done);
  TEST_ASSERT_TRUE(pollScan(true, true, 7000, 0, kMax) == ScanPoll::Done);  // between the core's two bit writes
  TEST_ASSERT_TRUE(pollScan(true, false, 100, 0, kMax) == ScanPoll::Done);  // a fast one
}

// The firmware's own limit ends a scan whose done event never comes; a done
// bit seen at the same poll wins (the results are there).
static void test_scan_own_limit() {
  TEST_ASSERT_TRUE(pollScan(false, true, kMax - 1, 0, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(false, true, kMax, 0, kMax) == ScanPoll::TimedOut);
  TEST_ASSERT_TRUE(pollScan(false, true, kMax + 5000, 0, kMax) == ScanPoll::TimedOut);
  TEST_ASSERT_TRUE(pollScan(true, false, kMax + 5000, 0, kMax) == ScanPoll::Done);
}

// Neither bit: nothing runs, nothing finished (dropped): failed at once.
static void test_scan_dropped_fails_at_once() {
  TEST_ASSERT_TRUE(pollScan(false, false, 20, 0, kMax) == ScanPoll::Failed);
  TEST_ASSERT_TRUE(pollScan(false, false, kMax + 1, 0, kMax) == ScanPoll::Failed);
}

// millis() wraps after ~49.7 days: elapsed time stays right across it.
static void test_scan_millis_wrap() {
  const uint32_t start = 0xFFFFF000u;  // 4096 ms before the wrap
  TEST_ASSERT_TRUE(pollScan(false, true, start + 5000, start, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(false, true, start + kMax - 1, start, kMax) == ScanPoll::Running);
  TEST_ASSERT_TRUE(pollScan(false, true, start + kMax, start, kMax) == ScanPoll::TimedOut);
  TEST_ASSERT_TRUE(start + 5000 < start);  // the case really wraps
}

// Bit 0 of a server's reachability = its latest request was answered.
static void test_answered_server() {
  const uint8_t none[3] = {0, 0, 0};
  TEST_ASSERT_EQUAL_UINT8(0, tsync::answeredServer(none, 3));
  const uint8_t second[3] = {0, 1, 0};
  TEST_ASSERT_EQUAL_UINT8(2, tsync::answeredServer(second, 3));
  const uint8_t third[3] = {0, 0, 0x81};
  TEST_ASSERT_EQUAL_UINT8(3, tsync::answeredServer(third, 3));
  // Answered before, not the latest request (shifted left by the next one):
  // not the one that answered last.
  const uint8_t older[3] = {0x02, 0xFE, 0};
  TEST_ASSERT_EQUAL_UINT8(0, tsync::answeredServer(older, 3));
  const uint8_t both[3] = {0, 1, 1};
  TEST_ASSERT_EQUAL_UINT8(2, tsync::answeredServer(both, 3));
  TEST_ASSERT_EQUAL_UINT8(0, tsync::answeredServer(second, 1));  // only server 1 looked at
  TEST_ASSERT_EQUAL_UINT8(0, tsync::answeredServer(nullptr, 0));
}

// The sequence the firmware sees: '-' until the first answer; the answer
// read in lwIP's thread after sntp_recv(); then the stop's own read (the
// same server, or 0 if a later request went unanswered) never erases it.
static void test_server_kept_across_stop_and_failed_attempts() {
  uint8_t s = 0;
  s = tsync::keepNtpServer(s, 0);  // an attempt without an answer
  TEST_ASSERT_EQUAL_UINT8(0, s);
  s = tsync::keepNtpServer(s, 2);  // queued read after the sync
  TEST_ASSERT_EQUAL_UINT8(2, s);
  s = tsync::keepNtpServer(s, 2);  // read before sntp_stop()
  TEST_ASSERT_EQUAL_UINT8(2, s);
  s = tsync::keepNtpServer(s, 0);  // the next window: no answer
  TEST_ASSERT_EQUAL_UINT8(2, s);
  s = tsync::keepNtpServer(s, 1);  // a later sync via server 1
  TEST_ASSERT_EQUAL_UINT8(1, s);
}

// An attempt's servers, as the [ntp] timeout line names them.
static void test_ntp_server_state() {
  using tsync::NtpServerState;
  using tsync::ntpServerState;
  TEST_ASSERT_TRUE(ntpServerState(false, 0) == NtpServerState::NoAddress);
  TEST_ASSERT_TRUE(ntpServerState(true, 0) == NtpServerState::NoAnswer);     // resolved, asked, silent
  TEST_ASSERT_TRUE(ntpServerState(true, 1) == NtpServerState::Answered);
  TEST_ASSERT_TRUE(ntpServerState(false, 1) == NtpServerState::Answered);    // the answer counts, address or not
  TEST_ASSERT_TRUE(ntpServerState(true, 0x02) == NtpServerState::AnsweredBefore);
  TEST_ASSERT_EQUAL_STRING("asked, no answer", tsync::ntpServerStateText(NtpServerState::NoAnswer));
  TEST_ASSERT_EQUAL_STRING("answered", tsync::ntpServerStateText(NtpServerState::Answered));
  TEST_ASSERT_NOT_NULL(strstr(tsync::ntpServerStateText(NtpServerState::NoAddress), "no address"));
  TEST_ASSERT_NOT_NULL(strstr(tsync::ntpServerStateText(NtpServerState::AnsweredBefore), "before"));
}

// ---------------------------------------------------- esp-lwip's SNTP walk --
// esp-lwip as ESP-IDF 4.4.7's precompiled liblwip does it (its disassembly,
// 2026-12-13): sntp_init() sends the first request after esp_random() % 5000
// ms; a request goes to the server at lwIP's index; with no answer in 15 s
// (SNTP_RECV_TIMEOUT) the index moves on (mod 3) and the next server is asked
// at once; sntp_stop() keeps the index (a restart of the ESP32 resets it to
// 0). The firmware stops SNTP at TSYNC_NTP_TIMEOUT_S (30 s). Times in ms.
constexpr uint32_t kNever = 0xFFFFFFFFu;
constexpr uint32_t kRecvTimeout = 15000;
constexpr uint32_t kAttemptLimit = 30000;

struct Server {
  bool answers;
  uint32_t rtt;
};

struct SntpWalk {
  Server servers[3];   // by name: the configured order
  uint8_t index = 0;   // lwIP's static sntp_current_server
  uint8_t rotated = 0; // a rotating restart's offset: slot i holds name (i + rotated) % 3

  const Server& at(uint8_t slot) const { return servers[(slot + rotated) % 3]; }

  // One attempt from sntp_init() (start delay d) until the answer or its
  // limit: the answer's time, or kNever (then the firmware stops SNTP).
  uint32_t attempt(uint32_t d, uint32_t limit = kAttemptLimit) {
    uint32_t t = d;
    while (t < limit) {
      const Server& s = at(index);
      if (s.answers && s.rtt < kRecvTimeout && t + s.rtt < limit) return t + s.rtt;
      if (t + kRecvTimeout >= limit) break;  // stopped before lwIP moves on
      t += kRecvTimeout;
      index = static_cast<uint8_t>((index + 1) % 3);
    }
    return kNever;
  }

  // The rejected option: no answer by `after` ms, stop, rotate the names by
  // one and start again (a new start delay d2).
  uint32_t attemptRotating(uint32_t d, uint32_t after, uint32_t d2) {
    const uint32_t first = attempt(d, after);
    if (first != kNever) return first;
    rotated = static_cast<uint8_t>((rotated + 1) % 3);
    const uint32_t second = attempt(d2, kAttemptLimit - after);
    return second == kNever ? kNever : after + second;
  }
};

// Round 4's evidence, reproduced with the old order (pool.ntp.org first):
// a pool member that doesn't answer costs one 15 s failover plus the start
// delay (19.8 s on the rollback boot); the boot's next attempt starts on
// time.google.com and answers within its start delay (0.42 s) - which only
// a carried-over index explains.
static void test_sntp_walk_round4_old_order() {
  SntpWalk w{{{false, 0}, {true, 20}, {true, 20}}};  // pool.ntp.org silent, time.google.com, time.cloudflare.com
  TEST_ASSERT_EQUAL_UINT32(4780 + kRecvTimeout + 20, w.attempt(4780));
  TEST_ASSERT_EQUAL_UINT8(1, w.index);
  TEST_ASSERT_EQUAL_UINT32(420, w.attempt(400));  // the next attempt, same boot
  TEST_ASSERT_EQUAL_UINT8(1, w.index);
  // Two silent servers: the 30 s timeout (round 4 saw two), and the index moved on.
  SntpWalk two{{{false, 0}, {false, 0}, {true, 20}}};
  TEST_ASSERT_EQUAL_UINT32(kNever, two.attempt(1000));
  TEST_ASSERT_EQUAL_UINT8(1, two.index);
  TEST_ASSERT_EQUAL_UINT32(1000 + kRecvTimeout + 20, two.attempt(1000));  // the retry starts on server 2
  TEST_ASSERT_EQUAL_UINT8(2, two.index);
  TEST_ASSERT_EQUAL_UINT32(1020, two.attempt(1000));  // and the boot's next one on server 3
  // A restart forgets the index: the first attempt pays again.
  SntpWalk boot{{{false, 0}, {true, 20}, {true, 20}}};
  TEST_ASSERT_EQUAL_UINT32(kRecvTimeout + 20, boot.attempt(0));
}

// The order since round 5: the same silent pool member is never asked while
// an anycast service answers, so the first attempt costs the start delay
// and a round trip, on every boot.
static void test_sntp_walk_anycast_first() {
  for (uint32_t d = 0; d < 5000; d += 250) {
    SntpWalk w{{{true, 20}, {true, 20}, {false, 0}}};  // time.cloudflare.com, time.google.com, pool silent
    TEST_ASSERT_EQUAL_UINT32(d + 20, w.attempt(d));
    TEST_ASSERT_EQUAL_UINT8(0, w.index);
  }
  // The first service down: one failover, as before, but to an anycast one.
  SntpWalk down{{{false, 0}, {true, 20}, {true, 20}}};
  TEST_ASSERT_EQUAL_UINT32(3000 + kRecvTimeout + 20, down.attempt(3000));
}

// Why the firmware doesn't rotate the names after ~4 s without an answer:
// with a server that answers, a restart at 4 s hits every start delay above
// 4 s minus the round trip (20% of attempts) and draws a new one, so the mean
// gets worse; it pays only when the first server is down. Means over the
// start delay in 100 ms steps (uniform, as esp_random() % 5000).
static void test_sntp_walk_rotating_restart_tradeoff() {
  uint64_t plain = 0, rot = 0, deadPlain = 0, deadRot = 0;
  uint32_t n = 0, restarted = 0;
  for (uint32_t d = 0; d < 5000; d += 100) {
    for (uint32_t d2 = 0; d2 < 5000; d2 += 100) {
      SntpWalk a{{{true, 20}, {true, 20}, {true, 20}}};
      plain += a.attempt(d);
      SntpWalk b{{{true, 20}, {true, 20}, {true, 20}}};
      const uint32_t r = b.attemptRotating(d, 4000, d2);
      rot += r;
      if (b.rotated != 0) ++restarted;
      SntpWalk c{{{false, 0}, {true, 20}, {true, 20}}};
      deadPlain += c.attempt(d);
      SntpWalk e{{{false, 0}, {true, 20}, {true, 20}}};
      deadRot += e.attemptRotating(d, 6000, d2);
      ++n;
    }
  }
  // A server that answers: 2.47 s on average without, worse with the restart.
  TEST_ASSERT_EQUAL_UINT32(2470, static_cast<uint32_t>(plain / n));
  TEST_ASSERT_EQUAL_UINT32(2870, static_cast<uint32_t>(rot / n));  // +0.4 s
  TEST_ASSERT_EQUAL_UINT32(n / 5, restarted);  // d of 4.0-4.9 s: a fifth of the attempts restarted for nothing
  // The first server down: the restart (at 6 s, past any start delay) saves ~9 s.
  TEST_ASSERT_EQUAL_UINT32(2470 + kRecvTimeout, static_cast<uint32_t>(deadPlain / n));
  TEST_ASSERT_EQUAL_UINT32(6000 + 2470, static_cast<uint32_t>(deadRot / n));
}

// The USB log kick: only after the ring held bytes at two checks in a row,
// only with a host, at most every other check while it stays stuck; counted.
static void test_usb_log_kick() {
  tsync::UsbLogKick k;
  TEST_ASSERT_FALSE(k.check(true, false));
  TEST_ASSERT_FALSE(k.check(true, true));   // the first time: the ISR may be sending it now
  TEST_ASSERT_FALSE(k.check(true, false));  // it was: gone
  TEST_ASSERT_FALSE(k.check(true, true));
  TEST_ASSERT_TRUE(k.check(true, true));    // still there 50 ms later: stuck, kick
  TEST_ASSERT_EQUAL_UINT32(1, k.kicks());
  TEST_ASSERT_FALSE(k.check(true, true));   // the kick needs a moment
  TEST_ASSERT_TRUE(k.check(true, true));    // still stuck: again
  TEST_ASSERT_FALSE(k.check(true, false));
  TEST_ASSERT_EQUAL_UINT32(2, k.kicks());
  // No host (in the radio): never.
  tsync::UsbLogKick n;
  for (int i = 0; i < 10; ++i) TEST_ASSERT_FALSE(n.check(false, true));
  TEST_ASSERT_EQUAL_UINT32(0, n.kicks());
  // Unplugged in between: starts over.
  TEST_ASSERT_FALSE(n.check(true, true));
  TEST_ASSERT_FALSE(n.check(false, true));
  TEST_ASSERT_FALSE(n.check(true, true));
  TEST_ASSERT_TRUE(n.check(true, true));
}

// The ring's fill from its free bytes: the most ever free is its size.
static void test_ring_fill() {
  tsync::RingFill r;
  TEST_ASSERT_TRUE(r.pending(0));     // nothing known yet (or a busy lock)
  TEST_ASSERT_FALSE(r.pending(256));  // empty
  TEST_ASSERT_TRUE(r.pending(200));
  TEST_ASSERT_TRUE(r.pending(0));     // a busy lock reads as pending: one harmless kick at worst
  TEST_ASSERT_FALSE(r.pending(256));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_scan_limit_values);
  RUN_TEST(test_scan_done_after_the_cores_6s_counts);
  RUN_TEST(test_scan_own_limit);
  RUN_TEST(test_scan_dropped_fails_at_once);
  RUN_TEST(test_scan_millis_wrap);
  RUN_TEST(test_answered_server);
  RUN_TEST(test_server_kept_across_stop_and_failed_attempts);
  RUN_TEST(test_ntp_server_state);
  RUN_TEST(test_sntp_walk_round4_old_order);
  RUN_TEST(test_sntp_walk_anycast_first);
  RUN_TEST(test_sntp_walk_rotating_restart_tradeoff);
  RUN_TEST(test_usb_log_kick);
  RUN_TEST(test_ring_fill);
  return UNITY_END();
}
