// The Wi-Fi / NTP schedule (wifi_sync.h) against a fake clock and a fake
// network: attempts, retry interval, the hard window limit, millis() wrap,
// one scan per attempt (no rescans), the candidates tried in order, and the
// periodic re-sync; and which station disconnects end a join (join_watch.h).
#include <unity.h>

#include <initializer_list>
#include <vector>

#include "join_watch.h"
#include "trial_hold.h"
#include "wifi_sync.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

// The firmware's former defaults, without a per-network join limit (a single
// candidate gets the whole connect budget).
static const SyncConfig kDefaults = {2, 30000, 25000, 30000, 150000, 0, 0};
// The firmware defaults (config.h).
static const SyncConfig kFirmware = {2, 30000, 30000, 30000, 150000, 0, 10000};

// A fake platform. Time only moves when the test (or a "blocking" call) moves it.
struct FakeHal : SyncHal {
  uint32_t now = 1000;
  bool radio = false;
  bool isConnected = false;
  uint32_t syncCount = 0;
  int joins = 0, ntpStarts = 0, radioOffs = 0;  // joins: scans, one per attempt
  int candidateJoins = 0;
  std::vector<uint32_t> joinTimes, joinBudgets;  // per scan: when, and the connect budget after it
  std::vector<int> joined;                        // candidate indices, in join() order
  std::vector<uint32_t> joinedAt;
  std::vector<SyncEvent> events;
  uint32_t radioOnSince = 0, radioOnTotal = 0, lastRadioOff = 0;

  // Scenario knobs
  uint32_t joinBlocksMs = 0;      // how long scan() blocks
  int32_t connectAfterMs = -1;    // candidate 0 connected this long after the scan started (-1 = never)
  uint8_t candidateCount = 1;     // what scan() returns
  // Per candidate (overrides connectAfterMs when not empty): connected / failed
  // this long after its join() (-1 = never).
  std::vector<int32_t> candConnectMs, candFailMs;
  SyncMachine* machine = nullptr;  // to read the connect budget
  int current = -1;
  uint32_t currentSince = 0;
  int32_t ntpAfterMs = -1;        // NTP answers this long after startNtp (-1 = never)
  int radioOnFailures = 0;        // the next N radioOn() calls fail (the radio is on anyway)
  int ntpStartFailures = 0;       // the next N startNtp() calls fail (TX power above the cap)
  uint32_t joinStart = 0, ntpStart = 0;

  uint32_t nowMs() override { return now; }
  bool radioOn() override {
    if (!radio) radioOnSince = now;
    radio = true;
    if (radioOnFailures > 0) {
      --radioOnFailures;
      return false;
    }
    return true;
  }
  uint8_t scan() override {
    TEST_ASSERT_TRUE_MESSAGE(radio, "scan() with the radio off");
    TEST_ASSERT_EQUAL_MESSAGE(-1, current, "scan() during a join");
    ++joins;
    joinTimes.push_back(now);
    joinStart = now;
    now += joinBlocksMs;
    return candidateCount;
  }
  void join(uint8_t i) override {
    TEST_ASSERT_TRUE_MESSAGE(radio, "join() with the radio off");
    TEST_ASSERT_TRUE_MESSAGE(i < candidateCount, "join() past the candidates");
    TEST_ASSERT_EQUAL_MESSAGE(current + 1, i, "candidates out of order");
    if (i == 0 && machine) joinBudgets.push_back(machine->connectEndMs() - now);
    ++candidateJoins;
    joined.push_back(i);
    joinedAt.push_back(now);
    current = i;
    currentSince = now;
  }
  bool connected() override {
    if (!radio || current < 0) return false;
    if (candConnectMs.empty()) {
      return current == 0 && connectAfterMs >= 0 && now - joinStart >= static_cast<uint32_t>(connectAfterMs);
    }
    const int32_t c = candConnectMs[current];
    return c >= 0 && now - currentSince >= static_cast<uint32_t>(c);
  }
  bool joinFailed() override {
    if (!radio || current < 0 || candFailMs.empty()) return false;
    const int32_t f = candFailMs[current];
    return f >= 0 && now - currentSince >= static_cast<uint32_t>(f);
  }
  bool startNtp() override {
    if (ntpStartFailures > 0) {
      --ntpStartFailures;
      return false;
    }
    ++ntpStarts;
    ntpStart = now;
    return true;
  }
  uint32_t ntpSyncCount() override {
    if (radio && ntpStarts > 0 && ntpAfterMs >= 0 && now - ntpStart >= static_cast<uint32_t>(ntpAfterMs) &&
        syncCount < static_cast<uint32_t>(ntpStarts)) {
      syncCount = static_cast<uint32_t>(ntpStarts);
    }
    return syncCount;
  }
  void radioOff() override {
    ++radioOffs;
    current = -1;
    if (radio) radioOnTotal += now - radioOnSince;
    radio = false;
    lastRadioOff = now;
  }
  void onEvent(SyncEvent e) override { events.push_back(e); }

  int count(SyncEvent e) const {
    int n = 0;
    for (SyncEvent x : events) n += x == e;
    return n;
  }
};

// Runs the loop the way main.cpp does: step(), then 20 ms.
static void run(SyncMachine& m, FakeHal& h, uint32_t ms) {
  const uint32_t end = h.now + ms;
  while (static_cast<int32_t>(h.now - end) < 0) {
    m.step();
    h.now += 20;
  }
}

static void test_happy_path() {
  FakeHal h;
  h.joinBlocksMs = 3000;
  h.connectAfterMs = 3000;
  h.ntpAfterMs = 2000;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 20000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_TRUE(m.everSynced());
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL(1, h.joins);
  TEST_ASSERT_EQUAL(1, h.ntpStarts);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpSynced));
  TEST_ASSERT_TRUE(h.radioOnTotal < 5200);  // join 3 s + NTP 2 s + polling
  // No re-sync with TSYNC_RESYNC_HOURS = 0: the radio stays off.
  run(m, h, 3600000);
  TEST_ASSERT_EQUAL(1, h.joins);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
}

static void test_no_network_two_attempts_then_gives_up() {
  FakeHal h;
  h.joinBlocksMs = 4000;  // the scan; the network is seen but never joins
  SyncMachine m(h, kDefaults);
  h.machine = &m;
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_FALSE(h.radio);
  // Exactly ONE scan per attempt.
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NotJoined));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RetryScheduled));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::GaveUp));
  // Each attempt: the scan, then its 25 s connect budget, then a 30 s pause.
  TEST_ASSERT_EQUAL_UINT32(25000, h.joinBudgets[0]);
  const uint32_t gap = h.joinTimes[1] - h.joinTimes[0];
  TEST_ASSERT_TRUE(gap >= 4000 + 25000 + 30000 && gap <= 4000 + 25000 + 30000 + 60);
  TEST_ASSERT_TRUE(h.radioOnTotal <= 2 * (4000 + 25000) + 2 * 20);
}

static void test_join_finishing_in_background_is_not_rescanned() {
  // run() returns after 2 s, the core's auto-reconnect connects at 9 s.
  FakeHal h;
  h.joinBlocksMs = 2000;
  h.connectAfterMs = 9000;
  h.ntpAfterMs = 1000;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 30000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.joins);
}

static void test_window_is_a_hard_limit() {
  // A window shorter than two attempts: the second attempt's connect budget
  // is clipped to the window, and the radio is off at the deadline.
  const SyncConfig cfg = {3, 30000, 25000, 30000, 70000, 0, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, cfg);
  h.machine = &m;
  const uint32_t t0 = h.now;
  m.begin(true);
  const uint32_t deadline = m.windowEndMs();
  TEST_ASSERT_EQUAL_UINT32(t0 + 70000, deadline);
  run(m, h, 69900 - (h.now - t0));
  TEST_ASSERT_TRUE(h.radio);  // the second attempt is still running
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT32(deadline - (h.joinTimes[1] + 1000), h.joinBudgets[1]);  // after the 1 s scan
  run(m, h, 200);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(h.lastRadioOff - deadline <= 20);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  // A third attempt would start after the window: it never does.
  run(m, h, 100000);
  TEST_ASSERT_EQUAL(2, h.joins);
}

static void test_window_ends_while_waiting_for_ntp() {
  const SyncConfig cfg = {2, 30000, 25000, 30000, 10000, 0, 0};
  FakeHal h;
  h.joinBlocksMs = 500;
  h.connectAfterMs = 500;  // connected, but NTP never answers
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 10100);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::WindowOver));
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
}

static void test_ntp_timeout_then_retry_succeeds() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 1000;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 32000);  // 1 s join + 30 s NTP timeout
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpTimeout));
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_FALSE(h.radio);
  h.ntpAfterMs = 1500;
  run(m, h, 40000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(2, h.joins);
}

// A sync clears the attempt count: a re-sync window starts again from 1.
static void test_sync_clears_the_attempt_count() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 1000;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 32000);  // attempt 1 times out waiting for NTP
  TEST_ASSERT_EQUAL(1, m.attempts());
  h.ntpAfterMs = 1500;
  run(m, h, 40000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpSynced));
  TEST_ASSERT_EQUAL(0, m.attempts());
}

static void test_millis_wrap() {
  // Same as the no-network case, but millis() overflows in the middle.
  FakeHal h;
  const uint32_t start = 0xFFFFFFFFu - 40000u;
  h.now = start;
  h.joinBlocksMs = 4000;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT32(start, h.joinTimes[0]);
  TEST_ASSERT_EQUAL_UINT32(4000 + 25000 + 30000, h.joinTimes[1] - h.joinTimes[0]);
  // And a success across the wrap.
  FakeHal g;
  g.now = 0xFFFFFFFFu - 1000u;
  g.joinBlocksMs = 1500;
  g.connectAfterMs = 1500;
  g.ntpAfterMs = 1000;
  SyncMachine n(g, kDefaults);
  n.begin(true);
  run(n, g, 10000);
  TEST_ASSERT_TRUE(n.state() == SyncState::Done);
}

static void test_resync_success_and_failure() {
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 1000;
  h.ntpAfterMs = 1000;
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  // The network disappears before the next re-sync.
  h.connectAfterMs = -1;
  run(m, h, 3600000 + 200000);
  TEST_ASSERT_EQUAL(3, h.joins);  // first sync + two failed re-sync attempts
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::ResyncFailed));
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::GaveUp));
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);  // old time kept, next period scheduled
  TEST_ASSERT_FALSE(h.radio);
  // Still offline next period: a fresh window, so again two attempts.
  run(m, h, 3600000);
  TEST_ASSERT_EQUAL(5, h.joins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::ResyncFailed));
  // Next period: back online, it syncs again.
  h.connectAfterMs = 1000;
  run(m, h, 3600000);
  TEST_ASSERT_EQUAL(6, h.joins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NtpSynced));
}

// A re-sync needs a NEW NTP answer: the count from the previous sync must not
// pass for one.
static void test_resync_waits_for_a_fresh_ntp_answer() {
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 1000;
  h.ntpAfterMs = 1000;
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 10000);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpSynced));
  h.ntpAfterMs = -1;  // connected, but NTP stays silent
  run(m, h, 3600000 + 200000);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpSynced));
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NtpTimeout));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::ResyncFailed));
}

static void test_never_synced_with_resync_still_gives_up() {
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 8000000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.joins);
}

static void test_no_networks_never_touches_the_radio() {
  FakeHal h;
  SyncMachine m(h, kDefaults);
  m.begin(false);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_EQUAL(0, h.joins);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_FALSE(m.radioActive());
}

// A join that blocks right up to the window end and "connects" exactly then:
// the window wins, no NTP request.
static void test_window_beats_a_late_connect() {
  const SyncConfig cfg = {1, 30000, 25000, 30000, 10000, 0, 0};
  FakeHal h;
  h.joinBlocksMs = 10000;
  h.connectAfterMs = 10000;
  SyncMachine m(h, cfg);
  m.begin(true);
  m.step();
  m.step();
  TEST_ASSERT_EQUAL(0, h.ntpStarts);
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::Connected));
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_FALSE(h.radio);
}

// loop() stalls past both the retry time and the window end: no new attempt.
static void test_no_attempt_after_a_stall_past_the_window() {
  const SyncConfig cfg = {3, 30000, 25000, 30000, 150000, 0, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, cfg);
  m.begin(true);
  m.step();
  h.now += 25000;
  m.step();
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  h.now += 200000;
  m.step();
  TEST_ASSERT_EQUAL(1, h.joins);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
}

// Connected late in the connect budget: the NTP timeout counts from the
// connect, not from the attempt start, and fires exactly at ntpTimeoutMs.
static void test_ntp_timeout_counts_from_the_connect() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 24000;  // of a 25 s budget
  SyncMachine m(h, kDefaults);
  const uint32_t t0 = h.now;
  m.begin(true);
  m.step();
  TEST_ASSERT_TRUE(m.state() == SyncState::Connecting);
  h.now = t0 + 24000;
  m.step();
  TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  TEST_ASSERT_TRUE(m.radioActive());
  const uint32_t connectedAt = h.now;
  h.now = connectedAt + 30000 - 1;
  m.step();
  TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::NtpTimeout));
  h.now = connectedAt + 30000;
  m.step();
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpTimeout));
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_FALSE(m.radioActive());
}

// The same exact boundary with millis() wrapping while waiting for NTP.
static void test_ntp_timeout_across_the_wrap() {
  FakeHal h;
  h.now = 0xFFFFFFFFu - 20000u;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 5000;
  SyncMachine m(h, kDefaults);
  const uint32_t t0 = h.now;
  m.begin(true);
  m.step();
  h.now = t0 + 5000;
  m.step();
  TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  const uint32_t connectedAt = h.now;
  for (uint32_t dt : {20u, 15000u, 29999u}) {  // before, around and after the wrap
    h.now = connectedAt + dt;
    m.step();
    TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  }
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::NtpTimeout));
  h.now = connectedAt + 30000;
  m.step();
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NtpTimeout));
}

// radioOn() fails (on the ESP32: the TX power cap didn't take): no scan or
// join at all, the radio goes off again, and it counts as a failed attempt.
static void test_radio_failure_skips_the_join() {
  FakeHal h;
  h.radioOnFailures = 1;
  h.connectAfterMs = 2000;
  h.ntpAfterMs = 100;
  SyncMachine m(h, kDefaults);
  const uint32_t t0 = h.now;
  m.begin(true);
  m.step();
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RadioFailed));
  TEST_ASSERT_EQUAL(0, h.joins);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL(1, h.radioOffs);
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_FALSE(m.radioActive());
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RetryScheduled));
  // The second attempt, a retry interval later, works.
  run(m, h, 60000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.joins);
  TEST_ASSERT_EQUAL_UINT32(t0 + 30000, h.joinTimes[0]);
}

// startNtp() fails (the TX power read back above the cap after the join):
// the attempt ends at once, radio off, a retry as usual.
static void test_ntp_start_failure_ends_the_attempt() {
  FakeHal h;
  h.ntpStartFailures = 1;
  h.connectAfterMs = 2000;
  h.ntpAfterMs = 100;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 2100);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::Connected));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RadioFailed));
  TEST_ASSERT_EQUAL(0, h.ntpStarts);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL(1, h.radioOffs);
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RetryScheduled));
  run(m, h, 60000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.ntpStarts);
}

static void test_radio_failing_every_time_gives_up() {
  FakeHal h;
  h.radioOnFailures = 100;
  h.connectAfterMs = 0;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::RadioFailed));
  TEST_ASSERT_EQUAL(0, h.joins);
  TEST_ASSERT_EQUAL(0, h.ntpStarts);
  TEST_ASSERT_FALSE(h.radio);
}

// --- Several candidates, tried in priority order -------------------------

// The first candidate (e.g. home) doesn't join within its 10 s; the second
// (the hotspot) does. Each gets its own join, in order, after one scan.
static void test_falls_through_to_the_next_candidate() {
  FakeHal h;
  h.joinBlocksMs = 3000;
  h.candidateCount = 2;
  h.candConnectMs = {-1, 2000};
  h.ntpAfterMs = 1000;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 30000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.joins);  // one scan
  TEST_ASSERT_EQUAL(2, h.candidateJoins);
  TEST_ASSERT_EQUAL(0, h.joined[0]);
  TEST_ASSERT_EQUAL(1, h.joined[1]);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::JoinFailed));
  // The second join starts when the first one's 10 s are up.
  const uint32_t dt = h.joinedAt[1] - h.joinedAt[0];
  TEST_ASSERT_TRUE(dt >= 10000 && dt <= 10020);
}

// A definite failure (wrong password) moves on at once, without waiting
// for the join timeout.
static void test_definite_failure_moves_on_at_once() {
  FakeHal h;
  h.candidateCount = 3;
  h.candConnectMs = {-1, -1, 1000};
  h.candFailMs = {1500, 2500, -1};
  h.ntpAfterMs = 500;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 20000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(3, h.candidateJoins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::JoinFailed));
  TEST_ASSERT_TRUE(h.joinedAt[1] - h.joinedAt[0] <= 1520);
  TEST_ASSERT_TRUE(h.joinedAt[2] - h.joinedAt[1] <= 2520);
}

// The first candidate connects: the others are never tried.
static void test_first_candidate_wins() {
  FakeHal h;
  h.candidateCount = 3;
  h.candConnectMs = {1000, 0, 0};
  h.ntpAfterMs = 500;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.candidateJoins);
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::JoinFailed));
}

// None of the known networks in range: the attempt ends right after the
// scan (no waiting), and the usual retry / give-up applies.
static void test_none_in_range_ends_the_attempt() {
  FakeHal h;
  h.joinBlocksMs = 3000;
  h.candidateCount = 0;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL(0, h.candidateJoins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NoneInRange));
  TEST_ASSERT_EQUAL(0, h.count(SyncEvent::NotJoined));
  TEST_ASSERT_TRUE(h.radioOnTotal <= 2 * 3000 + 40);
}

// Many candidates that never join: the connect budget (30 s) stops the walk
// after three 10 s joins, whatever the count.
static void test_connect_budget_bounds_the_walk() {
  FakeHal h;
  h.joinBlocksMs = 4000;
  h.candidateCount = 10;
  h.candConnectMs.assign(10, -1);
  SyncMachine m(h, kFirmware);
  h.machine = &m;
  m.begin(true);
  const uint32_t t0 = h.now;
  run(m, h, 4000 + 30000 + 100);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NotJoined));
  TEST_ASSERT_EQUAL(3, h.candidateJoins);
  TEST_ASSERT_EQUAL_UINT32(30000, h.joinBudgets[0]);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(h.lastRadioOff - t0 <= 4000 + 30000 + 20);
}

// The last join is cut short by the budget: never past it.
static void test_last_join_is_clipped_to_the_budget() {
  const SyncConfig cfg = {1, 30000, 25000, 30000, 150000, 0, 10000};
  FakeHal h;
  h.candidateCount = 5;
  h.candConnectMs.assign(5, -1);
  SyncMachine m(h, cfg);
  m.begin(true);
  const uint32_t t0 = h.now;
  run(m, h, 40000);
  TEST_ASSERT_EQUAL(3, h.candidateJoins);  // 10 + 10 + 5 s
  TEST_ASSERT_TRUE(h.lastRadioOff - t0 >= 25000 && h.lastRadioOff - t0 <= 25020);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
}

// The window is the hard limit for the whole walk, across attempts:
// whatever the candidates do, the radio is off at the window end.
static void test_window_bounds_every_walk() {
  for (uint8_t n : {1, 2, 5, 15}) {
    for (uint32_t scanMs : {0u, 2500u, 9000u}) {
      FakeHal h;
      h.joinBlocksMs = scanMs;
      h.candidateCount = n;
      h.candConnectMs.assign(n, -1);
      SyncMachine m(h, kFirmware);
      const uint32_t t0 = h.now;
      m.begin(true);
      const uint32_t end = m.windowEndMs();
      bool overrun = false;
      while (h.now - t0 < 400000) {
        m.step();
        if (h.radio && static_cast<int32_t>(h.now - end) > 20) overrun = true;
        h.now += 20;
      }
      TEST_ASSERT_FALSE(overrun);
      TEST_ASSERT_FALSE(h.radio);
      TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
      // Worst case per attempt: scan + 30 s of joins, then (connected) 30 s of NTP.
      TEST_ASSERT_TRUE(h.radioOnTotal <= 2 * (scanMs + 30000) + 100);
    }
  }
}

// A scan that blocks past the window end: no join at all.
static void test_scan_past_the_window_joins_nothing() {
  const SyncConfig cfg = {1, 30000, 30000, 30000, 5000, 0, 10000};
  FakeHal h;
  h.joinBlocksMs = 6000;
  h.candidateCount = 2;
  h.candConnectMs = {0, 0};
  SyncMachine m(h, cfg);
  m.begin(true);
  m.step();
  TEST_ASSERT_EQUAL(0, h.candidateJoins);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::WindowOver));
  TEST_ASSERT_FALSE(h.radio);
}

// The walk across a millis() wrap.
static void test_walk_across_the_wrap() {
  FakeHal h;
  h.now = 0xFFFFFFFFu - 12000u;
  h.candidateCount = 2;
  h.candConnectMs = {-1, 1000};
  h.ntpAfterMs = 100;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 30000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(2, h.candidateJoins);
  const uint32_t dt = h.joinedAt[1] - h.joinedAt[0];
  TEST_ASSERT_TRUE(dt >= 10000 && dt <= 10020);
}

// A later attempt starts again from the first candidate.
static void test_each_attempt_restarts_at_the_top() {
  FakeHal h;
  h.candidateCount = 2;
  h.candConnectMs = {-1, -1};
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_EQUAL(4, h.candidateJoins);
  TEST_ASSERT_EQUAL(0, h.joined[2]);
  TEST_ASSERT_EQUAL(1, h.joined[3]);
}


// ---------------------------------------------------------------- sync now

// From NoNetworks (none at boot, one added later): a full window, as at boot.
static void test_request_sync_from_no_networks() {
  FakeHal h;
  h.joinBlocksMs = 2000;
  h.connectAfterMs = 1000;
  h.ntpAfterMs = 1000;
  SyncMachine m(h, kFirmware);
  m.begin(false);
  run(m, h, 5000);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_TRUE(m.requestSync(false) == SyncRequest::NoNetworks);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_EQUAL(0, h.joins);
  const uint32_t t = h.now;
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_TRUE(m.windowOpen());
  TEST_ASSERT_FALSE(m.radioActive());
  TEST_ASSERT_EQUAL_UINT32(t + kFirmware.windowMs, m.windowEndMs());
  TEST_ASSERT_EQUAL(0, h.joins);  // the attempt starts at the next step()
  m.step();
  TEST_ASSERT_EQUAL(1, h.joins);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_TRUE(m.everSynced());
  TEST_ASSERT_FALSE(m.windowOpen());
}

// After giving up: attempts counted from zero again, both of them.
static void test_request_sync_after_gave_up() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_FALSE(m.windowOpen());
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  run(m, h, 400000);
  TEST_ASSERT_EQUAL(4, h.joins);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::GaveUp));
  TEST_ASSERT_FALSE(h.radio);
}

// After a success: a new sync, and the machine settles in Done again.
static void test_request_sync_after_done() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 500;
  h.ntpAfterMs = 500;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NtpSynced));
}

// While an attempt runs, connecting or waiting for NTP: nothing changes.
static void test_request_sync_while_running_changes_nothing() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 3000;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 100);
  TEST_ASSERT_TRUE(m.state() == SyncState::Connecting);
  const uint32_t end = m.windowEndMs();
  const uint8_t att = m.attempts();
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::AlreadyRunning);
  TEST_ASSERT_TRUE(m.requestSync(false) == SyncRequest::AlreadyRunning);
  TEST_ASSERT_TRUE(m.state() == SyncState::Connecting);
  TEST_ASSERT_EQUAL_UINT32(end, m.windowEndMs());
  TEST_ASSERT_EQUAL_UINT8(att, m.attempts());
  run(m, h, 4000);
  TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::AlreadyRunning);
  TEST_ASSERT_TRUE(m.state() == SyncState::WaitNtp);
  TEST_ASSERT_EQUAL_UINT32(end, m.windowEndMs());
  TEST_ASSERT_EQUAL(1, h.joins);
}

// Between attempts (Idle, a retry due): a fresh window, attempts from zero,
// the attempt now instead of after the retry pause.
static void test_request_sync_between_attempts() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 40000);  // attempt 1 fails after its 30 s budget; the retry waits 30 s
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_EQUAL_UINT8(1, m.attempts());
  TEST_ASSERT_TRUE(m.windowOpen());
  const uint32_t t = h.now;
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  TEST_ASSERT_EQUAL_UINT8(0, m.attempts());
  TEST_ASSERT_EQUAL_UINT32(t + kFirmware.windowMs, m.windowEndMs());
  m.step();
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT8(1, m.attempts());
}

// The window opened by a request is a hard limit too, and a scheduled
// re-sync is rescheduled from the new result.
static void test_request_sync_window_hard_limit_and_resync() {
  const SyncConfig cfg = {2, 30000, 30000, 30000, 50000, 3600000, 10000};
  FakeHal h;
  h.joinBlocksMs = 1000;
  h.connectAfterMs = 500;
  h.ntpAfterMs = 500;
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 5000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  h.connectAfterMs = -1;  // from now on nothing joins
  const uint32_t t = h.now;
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  run(m, h, 60000);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(h.lastRadioOff - t <= 50000 + 20);
  // Synced before and re-syncs are on: back to Done, the next re-sync an hour on.
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::ResyncFailed));
  const int scans = h.joins;
  run(m, h, 3500000);
  TEST_ASSERT_EQUAL(scans, h.joins);
  run(m, h, 120000);
  TEST_ASSERT_EQUAL(scans + 1, h.joins);  // the re-sync's first attempt (its retry comes 30 s after it fails)
}

// ---------------------------------------------------------------- networksChanged

// The last network removed after a sync: parked, and the periodic re-sync
// no longer switches the radio on (to scan for nothing).
static void test_emptied_list_parks_the_machine() {
  FakeHal h;
  h.connectAfterMs = 1000;
  h.ntpAfterMs = 100;
  SyncConfig cfg = kDefaults;
  cfg.resyncMs = 3600000;
  SyncMachine m(h, cfg);
  m.begin(true);
  run(m, h, 5000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  const int offs = h.radioOffs, scans = h.joins;
  m.networksChanged(false);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_FALSE(m.windowOpen());
  run(m, h, 3 * 3600000);
  TEST_ASSERT_EQUAL(scans, h.joins);
  TEST_ASSERT_EQUAL(offs, h.radioOffs);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(m.everSynced());
  // Networks again: a sync at once.
  m.networksChanged(true);
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  m.step();
  TEST_ASSERT_EQUAL(scans + 1, h.joins);
}

static void test_networks_changed_other_cases() {
  // While an attempt runs: nothing (the caller waits for it to end).
  FakeHal h;
  h.connectAfterMs = -1;
  SyncMachine m(h, kDefaults);
  m.begin(true);
  m.step();
  TEST_ASSERT_TRUE(m.radioActive());
  m.networksChanged(false);
  TEST_ASSERT_TRUE(m.radioActive());
  // Networks still there: nothing, the schedule stays.
  FakeHal h2;
  h2.connectAfterMs = -1;
  SyncMachine m2(h2, kDefaults);
  m2.begin(true);
  m2.step();
  run(m2, h2, 26000);
  TEST_ASSERT_TRUE(m2.state() == SyncState::Idle);
  const uint32_t end = m2.windowEndMs();
  m2.networksChanged(true);
  TEST_ASSERT_TRUE(m2.state() == SyncState::Idle);
  TEST_ASSERT_EQUAL_UINT32(end, m2.windowEndMs());
  TEST_ASSERT_EQUAL(1, m2.attempts());
  // Gave up, then emptied: parked; still none: stays parked.
  FakeHal h3;
  SyncMachine m3(h3, kDefaults);
  m3.begin(false);
  m3.networksChanged(false);
  TEST_ASSERT_TRUE(m3.state() == SyncState::NoNetworks);
  m3.networksChanged(true);
  TEST_ASSERT_TRUE(m3.state() == SyncState::Idle);
  TEST_ASSERT_TRUE(m3.windowOpen());
}

// Gave up (no sync in the window), then the list changes: the window gave up
// on another list, so a fresh one opens at once (bench, 2026-12-13, owner decision
// 2026-12-13: a network change ends "gave up", like SYNC and a restart).
static void test_list_change_after_gave_up_opens_a_window() {
  FakeHal h;  // never connects
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 200000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_FALSE(m.windowOpen());
  const int scans = h.joins;
  const uint32_t windows = m.windows();
  m.networksChanged(true);
  TEST_ASSERT_TRUE(m.state() == SyncState::Idle);
  TEST_ASSERT_TRUE(m.windowOpen());
  TEST_ASSERT_EQUAL_UINT32(windows + 1, m.windows());
  TEST_ASSERT_EQUAL(0, m.attempts());
  m.step();
  TEST_ASSERT_EQUAL(scans + 1, h.joins);
  // Gave up again, then the last network goes: parked, no window.
  run(m, h, 200000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  m.networksChanged(false);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_FALSE(m.windowOpen());
}

// ---------------------------------------------------------------- JoinWatch

static const uint8_t kApA[6] = {1, 2, 3, 4, 5, 6};
static const uint8_t kApB[6] = {1, 2, 3, 4, 5, 7};

// A watch past the core's one-off retry (the first disconnect of the boot).
static void pastCoreRetry(JoinWatch& w) {
  w.begin(kApA);
  w.onDisconnect(false, kApA);
  TEST_ASSERT_FALSE(w.failed());
}

static void test_watch_core_retry_and_own_leave_ignored() {
  JoinWatch w;
  w.begin(kApA);
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(true, kApA);  // ours
  TEST_ASSERT_FALSE(w.failed());
  TEST_ASSERT_EQUAL_UINT32(1, w.leaves());
  w.onDisconnect(false, kApA);  // the core retries this one
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(true, kApA);
  TEST_ASSERT_FALSE(w.failed());
  TEST_ASSERT_EQUAL_UINT32(2, w.leaves());
  w.onDisconnect(false, kApA);  // the retry failed too
  TEST_ASSERT_TRUE(w.failed());
}

static void test_watch_only_the_joined_access_point() {
  JoinWatch w;
  pastCoreRetry(w);
  w.begin(kApB);
  w.onDisconnect(false, kApA);
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(false, nullptr);
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(false, kApB);
  TEST_ASSERT_TRUE(w.failed());
}

// Not pinned to an access point (the scan had no BSSID): any counts.
static void test_watch_unpinned_counts_any() {
  JoinWatch w;
  pastCoreRetry(w);
  w.begin(nullptr);
  w.onDisconnect(false, kApB);
  TEST_ASSERT_TRUE(w.failed());
  w.begin(nullptr);
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(false, nullptr);
  TEST_ASSERT_TRUE(w.failed());
  // Pinned again: only that one.
  w.begin(kApA);
  w.onDisconnect(false, kApB);
  TEST_ASSERT_FALSE(w.failed());
}

// A failure handled for one join never carries over to the next, even on
// the same access point (same SSID, the next password).
static void test_watch_new_join_starts_clean() {
  JoinWatch w;
  pastCoreRetry(w);
  w.onDisconnect(false, kApA);
  TEST_ASSERT_TRUE(w.failed());
  w.begin(kApA);
  TEST_ASSERT_FALSE(w.failed());
  w.onDisconnect(false, kApA);
  TEST_ASSERT_TRUE(w.failed());
  // Before any join: nothing to fail.
  JoinWatch fresh;
  TEST_ASSERT_FALSE(fresh.failed());
  TEST_ASSERT_EQUAL_UINT32(0, fresh.leaves());
}

// The driver's reason of the disconnect that failed the current join: kept
// only for one that counts, only for that join.
static void test_watch_keeps_the_failing_reason() {
  JoinWatch w;
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.begin(kApA);
  w.onDisconnect(false, kApA, 15);  // the core retries this one: not counted
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(true, kApA, 8);  // ours (ASSOC_LEAVE)
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(false, kApB, 201);  // another access point: not counted
  TEST_ASSERT_FALSE(w.failed());
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(false, nullptr, 200);
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(false, kApA, 202);  // counts
  TEST_ASSERT_TRUE(w.failed());
  TEST_ASSERT_EQUAL_UINT16(202, w.failReason());
  w.onDisconnect(false, kApB, 201);  // not counted: the reason stays
  TEST_ASSERT_EQUAL_UINT16(202, w.failReason());
  w.onDisconnect(true, kApA, 8);
  TEST_ASSERT_EQUAL_UINT16(202, w.failReason());
  w.onDisconnect(false, kApA, 204);  // the same join, counted again: the latest
  TEST_ASSERT_EQUAL_UINT16(204, w.failReason());
  // A new join (the next generation): nothing until it fails itself.
  w.begin(kApA);
  TEST_ASSERT_FALSE(w.failed());
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(false, kApA, 15);
  TEST_ASSERT_EQUAL_UINT16(15, w.failReason());
  // Unpinned: any counts, with its reason.
  w.begin(nullptr);
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
  w.onDisconnect(false, kApB, 2);
  TEST_ASSERT_EQUAL_UINT16(2, w.failReason());
  // The 2-argument form (no reason known) counts as before, reason 0.
  w.begin(kApA);
  w.onDisconnect(false, kApA);
  TEST_ASSERT_TRUE(w.failed());
  TEST_ASSERT_EQUAL_UINT16(0, w.failReason());
}


// ---------------------------------------------------------- trial boot hold --
// loop() on a trial boot (src/main.cpp syncHeld(), trial_hold.h): every 20 ms
// it reads the link (a request that has arrived: requestSeen(), the first one
// confirms the image, an otadata write, here a record of whether the radio was
// on), then steps the schedule unless the hold says wait. The scan blocks
// 7.4 s (the bench's worst boot scan). requestAt: the first request (-1: none);
// more: later requests (the tool's follow-up). Returns {confirmed at, radio on
// at the confirm, attempt started at, the follow-up requests that came while
// the radio was on}.
struct TrialRun {
  uint32_t confirmAt = 0, attemptAt = 0;
  bool radioOnAtConfirm = false;
  int followUpsDuringScan = 0;
};
static TrialRun trialBoot(bool trial, bool useHold, int32_t requestAt, std::initializer_list<int32_t> more = {}) {
  FakeHal hal;
  hal.now = 200;  // loop() starts ~0.2 s after the restart (millis() 0)
  hal.joinBlocksMs = 7400;
  hal.connectAfterMs = 9000;
  SyncMachine m(hal, kFirmware);
  TrialSyncHold hold;
  hold.begin(trial, hal.now);
  m.begin(true);
  TrialRun r;
  bool onTrial = trial;
  bool first = true;
  auto nextMore = more.begin();
  for (int pass = 0; pass < 2000 && hal.now < 30000; ++pass) {
    if (first && requestAt >= 0 && hal.now >= static_cast<uint32_t>(requestAt)) {
      first = false;
      hold.request(hal.now);
      if (onTrial) {
        onTrial = false;  // requestSeen() -> confirmImage()
        r.confirmAt = hal.now;
        r.radioOnAtConfirm = hal.radio;
        hold.confirmed(hal.now);
      }
    }
    while (!first && nextMore != more.end() && hal.now >= static_cast<uint32_t>(*nextMore)) {
      hold.request(hal.now);  // read late if the loop was blocked: count it as that
      if (hal.radio) ++r.followUpsDuringScan;
      ++nextMore;
    }
    const bool held = useHold && hold.holding(hal.now);
    if (!held) {
      const int before = hal.joins;
      const uint32_t t = hal.now;
      m.step();
      if (hal.joins > before && r.attemptAt == 0) r.attemptAt = t;
    }
    hal.now += 20;
  }
  return r;
}

static void test_trial_hold_confirms_before_the_scan() {
  // update.lua's second HELLO (~1.2 s after UAPPLY's OK): confirmed with Wi-Fi off; with no other request
  // the attempt starts kTrialFollowUpMs later.
  for (int32_t at : {250, 600, 1100, 1300, 1900}) {
    const TrialRun r = trialBoot(true, true, at);
    TEST_ASSERT_TRUE(r.confirmAt >= static_cast<uint32_t>(at) && r.confirmAt < static_cast<uint32_t>(at) + 20);
    TEST_ASSERT_FALSE(r.radioOnAtConfirm);
    TEST_ASSERT_TRUE(r.attemptAt >= r.confirmAt + kTrialFollowUpMs && r.attemptAt <= r.confirmAt + kTrialFollowUpMs + 20);
  }
  // The tool's follow-up (UINFO 50 ms after HELLO's reply, then a HELLO/UINFO check 0.5 s later) is answered
  // before the attempt: it starts 1 s after the last of them.
  const TrialRun f = trialBoot(true, true, 1200, {1260, 1760, 1810});
  TEST_ASSERT_EQUAL(0, f.followUpsDuringScan);
  TEST_ASSERT_TRUE(f.attemptAt >= 1810 + kTrialFollowUpMs && f.attemptAt <= 1810 + kTrialFollowUpMs + 40);
  // A tool that never pauses (a request every 500 ms): the attempt starts kTrialFollowUpMaxMs after the
  // confirmation anyway.
  const TrialRun chatty =
      trialBoot(true, true, 1200, {1700, 2200, 2700, 3200, 3700, 4200, 4700, 5200, 5700, 6200});
  TEST_ASSERT_TRUE(chatty.attemptAt >= chatty.confirmAt + kTrialFollowUpMaxMs &&
                   chatty.attemptAt <= chatty.confirmAt + kTrialFollowUpMaxMs + 20);
  // No request: the attempt starts kTrialSyncHoldMs after the boot, and the late request confirms during
  // the attempt (as before the hold).
  const TrialRun late = trialBoot(true, true, 2300);
  TEST_ASSERT_TRUE(late.attemptAt >= 200 + kTrialSyncHoldMs && late.attemptAt <= 200 + kTrialSyncHoldMs + 20);
  TEST_ASSERT_TRUE(late.confirmAt >= late.attemptAt + 7400);
  TEST_ASSERT_TRUE(late.radioOnAtConfirm);
  const TrialRun never = trialBoot(true, true, -1);
  TEST_ASSERT_TRUE(never.attemptAt >= 200 + kTrialSyncHoldMs && never.attemptAt <= 200 + kTrialSyncHoldMs + 20);
  // Not a trial boot: nothing waits, requests or not.
  const TrialRun normal = trialBoot(false, true, 1200, {1300});
  TEST_ASSERT_EQUAL_UINT32(200, normal.attemptAt);
  // Control, the bench's firmware (no hold): the HELLO at 1.2 s waits out the scan and confirms during the join,
  // and so does its follow-up.
  const TrialRun r3 = trialBoot(true, false, 1200, {1260});
  TEST_ASSERT_EQUAL_UINT32(200, r3.attemptAt);
  TEST_ASSERT_TRUE(r3.confirmAt >= 200 + 7400);
  TEST_ASSERT_TRUE(r3.radioOnAtConfirm);
  TEST_ASSERT_EQUAL(1, r3.followUpsDuringScan);
}

static void test_trial_hold_edges() {
  TrialSyncHold h;
  TEST_ASSERT_FALSE(h.holding(0));  // never begun: no hold
  h.begin(false, 100);
  h.confirmed(150);  // not a trial: nothing to follow up
  TEST_ASSERT_FALSE(h.holding(160));
  h.begin(true, 0xFFFFFF00u);  // wrap-safe
  TEST_ASSERT_TRUE(h.holding(0xFFFFFF00u));
  TEST_ASSERT_TRUE(h.holding(0xFFFFFF00u + kTrialSyncHoldMs - 1));
  TEST_ASSERT_FALSE(h.holding(0xFFFFFF00u + kTrialSyncHoldMs));
  TEST_ASSERT_TRUE(h.expired());
  h.confirmed(0xFFFFFF00u + kTrialSyncHoldMs + 5);  // too late: the hold stays ended
  TEST_ASSERT_FALSE(h.holding(0xFFFFFF00u + kTrialSyncHoldMs + 6));
  h.begin(true, 0);
  TEST_ASSERT_FALSE(h.expired());
  h.release();
  TEST_ASSERT_FALSE(h.holding(1));
  TEST_ASSERT_FALSE(h.expired());
  // The follow-up across the wrap: quiet for kTrialFollowUpMs ends it, requests extend it up to the cap.
  h.begin(true, 0xFFFFFC00u);
  h.request(0xFFFFFE00u);
  h.confirmed(0xFFFFFE00u);
  h.confirmed(0xFFFFFF00u);  // a second confirmation changes nothing
  TEST_ASSERT_TRUE(h.holding(0xFFFFFE00u + kTrialFollowUpMs - 1));
  h.request(0xFFFFFE00u + 900);
  TEST_ASSERT_TRUE(h.holding(0xFFFFFE00u + 900 + kTrialFollowUpMs - 1));
  TEST_ASSERT_FALSE(h.holding(0xFFFFFE00u + 900 + kTrialFollowUpMs));
  TEST_ASSERT_FALSE(h.expired());
  TEST_ASSERT_EQUAL_UINT32(900 + kTrialFollowUpMs, h.sinceConfirm(0xFFFFFE00u + 900 + kTrialFollowUpMs));
  h.begin(true, 0);
  h.confirmed(500);
  for (uint32_t t = 500; t < 500 + kTrialFollowUpMaxMs; t += 400) {
    h.request(t);
    TEST_ASSERT_TRUE(h.holding(t));
  }
  TEST_ASSERT_FALSE(h.holding(500 + kTrialFollowUpMaxMs));
}

// ------------------------------------------------------------- late retry --

constexpr uint32_t kMin = 60000;

// The network is seen but never joins; the power-up window gives up.
static void giveUp(SyncMachine& m, FakeHal& h) {
  h.joinBlocksMs = 1000;
  m.begin(true);
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
}

// Runs until the next scan; returns the time from `from` to it (UINT32_MAX: none within `max`).
static uint32_t untilScan(SyncMachine& m, FakeHal& h, uint32_t from, uint32_t max) {
  const int before = h.joins;
  while (h.now - from <= max) {
    run(m, h, 20);
    if (h.joins > before) return h.joinTimes.back() - from;
  }
  return 0xFFFFFFFFu;
}

static void test_late_retry_off_by_default() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  giveUp(m, h);
  TEST_ASSERT_FALSE(m.lateRetryDue());
  TEST_ASSERT_FALSE(m.stillTrying());
  run(m, h, 6 * 60 * kMin);
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT32(1, m.windows());
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
}

static void test_late_retry_interval_and_one_attempt() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 30 * kMin, 90000);
  giveUp(m, h);
  // The power-up window is the usual one.
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT8(2, m.maxAttempts());
  TEST_ASSERT_FALSE(m.lateWindow());
  TEST_ASSERT_TRUE(m.lateRetryDue());
  TEST_ASSERT_TRUE(m.stillTrying());
  TEST_ASSERT_FALSE(m.windowOpen());
  TEST_ASSERT_FALSE(m.radioActive());
  for (int i = 1; i <= 3; ++i) {
    const uint32_t gaveUp = h.lastRadioOff;
    const uint32_t gap = untilScan(m, h, gaveUp, 60 * kMin);
    TEST_ASSERT_TRUE(gap >= 30 * kMin && gap <= 30 * kMin + 40);
    TEST_ASSERT_TRUE(m.lateWindow());
    TEST_ASSERT_EQUAL_UINT8(1, m.maxAttempts());
    TEST_ASSERT_EQUAL_UINT8(1, m.attempts());
    TEST_ASSERT_TRUE(m.stillTrying());
    while (m.state() != SyncState::GaveUp) run(m, h, 20);
    TEST_ASSERT_FALSE(h.radio);
    TEST_ASSERT_EQUAL(2 + i, h.joins);  // exactly one attempt each
    TEST_ASSERT_EQUAL_UINT32(1u + i, m.windows());
    TEST_ASSERT_EQUAL(1 + i, h.count(SyncEvent::GaveUp));
    TEST_ASSERT_EQUAL_UINT8(1, m.maxAttempts());  // the newest window's, for DIAG
    TEST_ASSERT_TRUE(m.lateRetryDue());
  }
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RetryScheduled));  // only inside the power-up window
}

static void test_late_retry_cap() {
  // Joined at once, NTP never answers for longer than the cap allows.
  const SyncConfig cfg = {2, 30000, 30000, 120000, 150000, 0, 10000};
  FakeHal h;
  SyncMachine m(h, cfg);
  m.setLateRetry(true, 5 * kMin, 30000);
  giveUp(m, h);
  h.connectAfterMs = 2000;
  untilScan(m, h, h.lastRadioOff, 10 * kMin);
  const uint32_t start = h.joinTimes.back();
  TEST_ASSERT_EQUAL_UINT32(start + 30000, m.windowEndMs());
  run(m, h, start + 29900 - h.now);
  TEST_ASSERT_TRUE(h.radio);
  run(m, h, 200);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(h.lastRadioOff - (start + 30000) <= 20);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::WindowOver));
  // A scan that blocks past the cap joins nothing: off as soon as it returns.
  const int joined = h.candidateJoins;
  h.joinBlocksMs = 35000;
  untilScan(m, h, h.lastRadioOff, 10 * kMin);
  TEST_ASSERT_EQUAL(joined, h.candidateJoins);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL_UINT32(h.joinTimes.back() + 35000, h.lastRadioOff);
  TEST_ASSERT_TRUE(m.lateRetryDue());
}

static void test_late_retry_stops_after_success() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 5 * kMin, 90000);
  giveUp(m, h);
  h.connectAfterMs = 2000;
  h.ntpAfterMs = 500;
  run(m, h, 6 * kMin);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL(3, h.joins);
  TEST_ASSERT_FALSE(m.lateRetryDue());
  run(m, h, 600 * kMin);
  TEST_ASSERT_EQUAL(3, h.joins);
  // Even if a later SYNC fails and the machine gives up again: it has the time.
  h.connectAfterMs = -1;
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  run(m, h, 5 * kMin);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_EQUAL(5, h.joins);
  TEST_ASSERT_FALSE(m.lateRetryDue());
  m.setLateRetry(true, 6 * kMin, 90000);
  run(m, h, 60 * kMin);
  TEST_ASSERT_EQUAL(5, h.joins);
}

// A success in a late window starts the periodic re-sync as any other, with
// its full window.
static void test_late_retry_then_resync() {
  const SyncConfig cfg = {2, 30000, 30000, 30000, 150000, 3600000, 10000};
  FakeHal h;
  SyncMachine m(h, cfg);
  m.setLateRetry(true, 5 * kMin, 30000);
  giveUp(m, h);
  h.connectAfterMs = 2000;
  h.ntpAfterMs = 500;
  run(m, h, 6 * kMin);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  h.connectAfterMs = -1;
  run(m, h, 66 * kMin);
  TEST_ASSERT_EQUAL(5, h.joins);  // 2 + 1 late + a re-sync of two attempts
  TEST_ASSERT_FALSE(m.lateWindow());
  TEST_ASSERT_EQUAL_UINT8(2, m.maxAttempts());
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::ResyncFailed));
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
  TEST_ASSERT_FALSE(m.lateRetryDue());
}

static void test_late_retry_changed_while_waiting() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 30 * kMin, 90000);
  giveUp(m, h);
  run(m, h, 29 * kMin);
  m.setLateRetry(false, 30 * kMin, 90000);  // off: cancelled
  TEST_ASSERT_FALSE(m.lateRetryDue());
  TEST_ASSERT_FALSE(m.stillTrying());
  run(m, h, 100 * kMin);
  TEST_ASSERT_EQUAL(2, h.joins);
  // On again: the interval counts from the change, not from giving up.
  uint32_t t = h.now;
  m.setLateRetry(true, 30 * kMin, 90000);
  run(m, h, 10 * kMin);
  m.setLateRetry(true, 30 * kMin, 90000);  // the same again: no change, no restart of the count
  uint32_t gap = untilScan(m, h, t, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 30 * kMin && gap <= 30 * kMin + 40);
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  // Another interval: from the change too.
  run(m, h, 20 * kMin);
  t = h.now;
  m.setLateRetry(true, 5 * kMin, 90000);
  gap = untilScan(m, h, t, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 5 * kMin && gap <= 5 * kMin + 40);
}

// Switched on before or during the power-up window: it counts from giving up.
static void test_late_retry_switched_on_during_the_window() {
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, kFirmware);
  m.begin(true);
  run(m, h, 5000);
  TEST_ASSERT_TRUE(m.radioActive());
  const uint32_t end = m.windowEndMs();
  m.setLateRetry(true, 5 * kMin, 30000);
  TEST_ASSERT_EQUAL_UINT32(end, m.windowEndMs());
  TEST_ASSERT_EQUAL_UINT8(2, m.maxAttempts());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  TEST_ASSERT_EQUAL(2, h.joins);
  const uint32_t gap = untilScan(m, h, h.lastRadioOff, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 5 * kMin && gap <= 5 * kMin + 40);
}

static void test_late_retry_change_during_its_attempt() {
  for (int off = 0; off < 2; ++off) {
    FakeHal h;
    SyncMachine m(h, kFirmware);
    m.setLateRetry(true, 5 * kMin, 90000);
    giveUp(m, h);
    untilScan(m, h, h.lastRadioOff, 10 * kMin);
    TEST_ASSERT_TRUE(m.radioActive());
    const uint32_t end = m.windowEndMs();
    m.setLateRetry(off == 0, 10 * kMin, 30000);
    TEST_ASSERT_TRUE(m.radioActive());
    TEST_ASSERT_TRUE(h.radio);
    TEST_ASSERT_EQUAL_UINT32(end, m.windowEndMs());
    TEST_ASSERT_EQUAL_UINT8(1, m.maxAttempts());
    while (m.state() != SyncState::GaveUp) run(m, h, 20);
    TEST_ASSERT_EQUAL(3, h.joins);
    const uint32_t gap = untilScan(m, h, h.lastRadioOff, 30 * kMin);
    if (off) {
      TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, gap);  // switched off: that was the last one
    } else {
      TEST_ASSERT_TRUE(gap >= 10 * kMin && gap <= 10 * kMin + 40);
      TEST_ASSERT_EQUAL_UINT32(h.joinTimes.back() + 30000, m.windowEndMs());
    }
  }
  // Switched off during an attempt that then succeeds: the time is taken.
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 5 * kMin, 90000);
  giveUp(m, h);
  h.connectAfterMs = 3000;
  h.ntpAfterMs = 500;
  untilScan(m, h, h.lastRadioOff, 10 * kMin);
  m.setLateRetry(false, 5 * kMin, 90000);
  run(m, h, 10000);
  TEST_ASSERT_TRUE(m.state() == SyncState::Done);
}

static void test_late_retry_and_sync_requests() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 10 * kMin, 30000);
  giveUp(m, h);
  run(m, h, 9 * kMin);
  // SYNC during the wait: a full window at once, the count starts anew after it.
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  TEST_ASSERT_EQUAL_UINT32(h.now + 150000, m.windowEndMs());
  TEST_ASSERT_FALSE(m.lateRetryDue());
  TEST_ASSERT_FALSE(m.lateWindow());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  TEST_ASSERT_EQUAL(4, h.joins);
  uint32_t gap = untilScan(m, h, h.lastRadioOff, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 10 * kMin && gap <= 10 * kMin + 40);
  // SYNC during a late attempt changes nothing.
  const uint32_t end = m.windowEndMs();
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::AlreadyRunning);
  TEST_ASSERT_EQUAL_UINT32(end, m.windowEndMs());
  TEST_ASSERT_EQUAL_UINT8(1, m.maxAttempts());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  TEST_ASSERT_EQUAL(5, h.joins);
  // SYNC right after a late window: full again.
  TEST_ASSERT_TRUE(m.requestSync(true) == SyncRequest::Started);
  TEST_ASSERT_EQUAL_UINT8(2, m.maxAttempts());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  TEST_ASSERT_EQUAL(7, h.joins);
}

static void test_late_retry_networks_removed_and_changed() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 5 * kMin, 30000);
  giveUp(m, h);
  m.networksChanged(false);
  TEST_ASSERT_TRUE(m.state() == SyncState::NoNetworks);
  TEST_ASSERT_FALSE(m.lateRetryDue());
  TEST_ASSERT_FALSE(m.stillTrying());
  run(m, h, 60 * kMin);
  m.setLateRetry(true, 6 * kMin, 30000);  // doesn't wake it either
  run(m, h, 60 * kMin);
  TEST_ASSERT_EQUAL(2, h.joins);
  // Networks again: a full window, then late retries.
  m.networksChanged(true);
  TEST_ASSERT_EQUAL_UINT32(h.now + 150000, m.windowEndMs());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  TEST_ASSERT_EQUAL(4, h.joins);
  TEST_ASSERT_TRUE(m.lateRetryDue());
  // A change while it waits for a late retry: a full window now.
  run(m, h, kMin);
  m.networksChanged(true);
  TEST_ASSERT_EQUAL_UINT8(2, m.maxAttempts());
  TEST_ASSERT_EQUAL_UINT32(h.now + 150000, m.windowEndMs());
  // Never any network: never a late retry.
  FakeHal g;
  SyncMachine n(g, kFirmware);
  n.setLateRetry(true, 5 * kMin, 30000);
  n.begin(false);
  run(n, g, 60 * kMin);
  TEST_ASSERT_EQUAL(0, g.joins);
  TEST_ASSERT_EQUAL(0, g.radioOffs);
}

static void test_late_retry_across_the_wrap() {
  // millis() overflows at each point of the cycle: during the wait, and during the attempt.
  for (uint32_t before : {200000u, 10 * kMin, 32 * kMin, 32 * kMin + 40000u}) {
    FakeHal h;
    h.now = 0u - before;
    SyncMachine m(h, kFirmware);
    m.setLateRetry(true, 30 * kMin, 30000);
    giveUp(m, h);
    for (int i = 0; i < 2; ++i) {
      const uint32_t gap = untilScan(m, h, h.lastRadioOff, 60 * kMin);
      TEST_ASSERT_TRUE(gap >= 30 * kMin && gap <= 30 * kMin + 40);
      while (m.state() != SyncState::GaveUp) run(m, h, 20);
      TEST_ASSERT_TRUE(h.lastRadioOff - h.joinTimes.back() <= 30020);
    }
    TEST_ASSERT_EQUAL(4, h.joins);
  }
}

// The firmware doesn't call step() during a link scan, an update session or
// the portal: one that came due meanwhile runs once, right after.
static void test_late_retry_waits_while_step_is_held() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 5 * kMin, 30000);
  giveUp(m, h);
  h.now += 17 * kMin;  // three intervals without a step()
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_FALSE(m.windowOpen());  // so a scan, an update or the portal may start
  TEST_ASSERT_TRUE(m.lateRetryDue());
  m.step();
  TEST_ASSERT_EQUAL(3, h.joins);
  TEST_ASSERT_EQUAL_UINT32(2, m.windows());
  while (m.state() != SyncState::GaveUp) run(m, h, 20);
  const uint32_t gap = untilScan(m, h, h.lastRadioOff, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 5 * kMin && gap <= 5 * kMin + 40);
}

// The attempt can end inside the step() that starts it (the TX power cap
// failed, nothing in range): the next one is scheduled all the same.
static void test_late_retry_immediate_failures() {
  FakeHal h;
  SyncMachine m(h, kFirmware);
  m.setLateRetry(true, 5 * kMin, 30000);
  giveUp(m, h);
  h.radioOnFailures = 1;
  run(m, h, 5 * kMin + 100);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RadioFailed));
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_EQUAL(2, h.joins);
  h.candidateCount = 0;
  const uint32_t gap = untilScan(m, h, h.lastRadioOff, 60 * kMin);
  TEST_ASSERT_TRUE(gap >= 5 * kMin && gap <= 5 * kMin + 40);
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::NoneInRange));
  TEST_ASSERT_TRUE(m.lateRetryDue());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_happy_path);
  RUN_TEST(test_no_network_two_attempts_then_gives_up);
  RUN_TEST(test_join_finishing_in_background_is_not_rescanned);
  RUN_TEST(test_window_is_a_hard_limit);
  RUN_TEST(test_window_ends_while_waiting_for_ntp);
  RUN_TEST(test_ntp_timeout_then_retry_succeeds);
  RUN_TEST(test_sync_clears_the_attempt_count);
  RUN_TEST(test_millis_wrap);
  RUN_TEST(test_resync_success_and_failure);
  RUN_TEST(test_resync_waits_for_a_fresh_ntp_answer);
  RUN_TEST(test_never_synced_with_resync_still_gives_up);
  RUN_TEST(test_no_networks_never_touches_the_radio);
  RUN_TEST(test_window_beats_a_late_connect);
  RUN_TEST(test_no_attempt_after_a_stall_past_the_window);
  RUN_TEST(test_ntp_timeout_counts_from_the_connect);
  RUN_TEST(test_ntp_timeout_across_the_wrap);
  RUN_TEST(test_radio_failure_skips_the_join);
  RUN_TEST(test_ntp_start_failure_ends_the_attempt);
  RUN_TEST(test_radio_failing_every_time_gives_up);
  RUN_TEST(test_falls_through_to_the_next_candidate);
  RUN_TEST(test_definite_failure_moves_on_at_once);
  RUN_TEST(test_first_candidate_wins);
  RUN_TEST(test_none_in_range_ends_the_attempt);
  RUN_TEST(test_connect_budget_bounds_the_walk);
  RUN_TEST(test_last_join_is_clipped_to_the_budget);
  RUN_TEST(test_window_bounds_every_walk);
  RUN_TEST(test_scan_past_the_window_joins_nothing);
  RUN_TEST(test_walk_across_the_wrap);
  RUN_TEST(test_each_attempt_restarts_at_the_top);
  RUN_TEST(test_request_sync_from_no_networks);
  RUN_TEST(test_request_sync_after_gave_up);
  RUN_TEST(test_request_sync_after_done);
  RUN_TEST(test_request_sync_while_running_changes_nothing);
  RUN_TEST(test_request_sync_between_attempts);
  RUN_TEST(test_request_sync_window_hard_limit_and_resync);
  RUN_TEST(test_emptied_list_parks_the_machine);
  RUN_TEST(test_networks_changed_other_cases);
  RUN_TEST(test_list_change_after_gave_up_opens_a_window);
  RUN_TEST(test_watch_core_retry_and_own_leave_ignored);
  RUN_TEST(test_watch_only_the_joined_access_point);
  RUN_TEST(test_watch_unpinned_counts_any);
  RUN_TEST(test_watch_new_join_starts_clean);
  RUN_TEST(test_watch_keeps_the_failing_reason);
  RUN_TEST(test_trial_hold_confirms_before_the_scan);
  RUN_TEST(test_trial_hold_edges);
  RUN_TEST(test_late_retry_off_by_default);
  RUN_TEST(test_late_retry_interval_and_one_attempt);
  RUN_TEST(test_late_retry_cap);
  RUN_TEST(test_late_retry_stops_after_success);
  RUN_TEST(test_late_retry_then_resync);
  RUN_TEST(test_late_retry_changed_while_waiting);
  RUN_TEST(test_late_retry_switched_on_during_the_window);
  RUN_TEST(test_late_retry_change_during_its_attempt);
  RUN_TEST(test_late_retry_and_sync_requests);
  RUN_TEST(test_late_retry_networks_removed_and_changed);
  RUN_TEST(test_late_retry_across_the_wrap);
  RUN_TEST(test_late_retry_waits_while_step_is_held);
  RUN_TEST(test_late_retry_immediate_failures);
  return UNITY_END();
}
