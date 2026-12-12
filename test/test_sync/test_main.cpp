// The Wi-Fi / NTP schedule (wifi_sync.h) against a fake clock and a fake
// network: attempts, retry interval, the hard window limit, millis() wrap,
// one join per attempt (no rescans), and the periodic re-sync.
#include <unity.h>

#include <initializer_list>
#include <vector>

#include "wifi_sync.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

// The firmware defaults (config.h).
static const SyncConfig kDefaults = {2, 30000, 25000, 30000, 150000, 0};

// A fake platform. Time only moves when the test (or a "blocking" call) moves it.
struct FakeHal : SyncHal {
  uint32_t now = 1000;
  bool radio = false;
  bool isConnected = false;
  uint32_t syncCount = 0;
  int joins = 0, ntpStarts = 0, radioOffs = 0;
  std::vector<uint32_t> joinTimes, joinBudgets;
  std::vector<SyncEvent> events;
  uint32_t radioOnSince = 0, radioOnTotal = 0, lastRadioOff = 0;

  // Scenario knobs
  uint32_t joinBlocksMs = 0;      // how long joinBest() blocks
  int32_t connectAfterMs = -1;    // connected this long after a join starts (-1 = never)
  int32_t ntpAfterMs = -1;        // NTP answers this long after startNtp (-1 = never)
  int radioOnFailures = 0;        // the next N radioOn() calls fail (the radio is on anyway)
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
  void joinBest(uint32_t budgetMs) override {
    TEST_ASSERT_TRUE_MESSAGE(radio, "joinBest() with the radio off");
    ++joins;
    joinTimes.push_back(now);
    joinBudgets.push_back(budgetMs);
    joinStart = now;
    now += joinBlocksMs < budgetMs ? joinBlocksMs : budgetMs;
  }
  bool connected() override {
    return radio && connectAfterMs >= 0 && now - joinStart >= static_cast<uint32_t>(connectAfterMs);
  }
  void startNtp() override {
    ++ntpStarts;
    ntpStart = now;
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
  h.joinBlocksMs = 4000;  // scan, "SSID not found", run() returns early
  SyncMachine m(h, kDefaults);
  m.begin(true);
  run(m, h, 400000);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  TEST_ASSERT_FALSE(h.radio);
  // M2: exactly ONE scan-and-join per attempt, however early run() returned.
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL(2, h.count(SyncEvent::NotJoined));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::RetryScheduled));
  TEST_ASSERT_EQUAL(1, h.count(SyncEvent::GaveUp));
  // Each attempt waits out its 25 s connect budget, then 30 s pause.
  TEST_ASSERT_EQUAL_UINT32(25000, h.joinBudgets[0]);
  const uint32_t gap = h.joinTimes[1] - h.joinTimes[0];
  TEST_ASSERT_TRUE(gap >= 25000 + 30000 && gap <= 25000 + 30000 + 60);
  TEST_ASSERT_TRUE(h.radioOnTotal <= 2 * 25000 + 2 * 20);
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
  const SyncConfig cfg = {3, 30000, 25000, 30000, 70000, 0};
  FakeHal h;
  h.joinBlocksMs = 1000;
  SyncMachine m(h, cfg);
  const uint32_t t0 = h.now;
  m.begin(true);
  const uint32_t deadline = m.windowEndMs();
  TEST_ASSERT_EQUAL_UINT32(t0 + 70000, deadline);
  run(m, h, 69900 - (h.now - t0));
  TEST_ASSERT_TRUE(h.radio);  // the second attempt is still running
  TEST_ASSERT_EQUAL(2, h.joins);
  TEST_ASSERT_EQUAL_UINT32(deadline - h.joinTimes[1], h.joinBudgets[1]);
  run(m, h, 200);
  TEST_ASSERT_FALSE(h.radio);
  TEST_ASSERT_TRUE(h.lastRadioOff - deadline <= 20);
  TEST_ASSERT_TRUE(m.state() == SyncState::GaveUp);
  // A third attempt would start after the window: it never does.
  run(m, h, 100000);
  TEST_ASSERT_EQUAL(2, h.joins);
}

static void test_window_ends_while_waiting_for_ntp() {
  const SyncConfig cfg = {2, 30000, 25000, 30000, 10000, 0};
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
  TEST_ASSERT_EQUAL_UINT32(55000, h.joinTimes[1] - h.joinTimes[0]);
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
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000};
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
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000};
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
  const SyncConfig cfg = {2, 30000, 25000, 30000, 150000, 3600000};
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
  const SyncConfig cfg = {1, 30000, 25000, 30000, 10000, 0};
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
  const SyncConfig cfg = {3, 30000, 25000, 30000, 150000, 0};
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
  RUN_TEST(test_radio_failing_every_time_gives_up);
  return UNITY_END();
}
