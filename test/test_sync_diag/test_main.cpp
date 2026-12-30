// The sync schedule's diagnosis for the Lua link's DIAG (sync_diag.h,
// docs/lua-link.md §4), fed exactly the way the firmware feeds it: every
// SyncEvent with the machine's windows(), the scan's count, the join's
// snapshot and the failed join's driver reason, from a fake platform that
// runs the real SyncMachine (wifi_sync.h) against a fake clock.
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "sync_diag.h"
#include "wifi_sync.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

// maxAttempts, retryMs, connectTimeoutMs, ntpTimeoutMs, windowMs, resyncMs, joinTimeoutMs
static const SyncConfig kCfg = {3, 30000, 30000, 30000, 150000, 0, 10000};

struct Net {
  uint8_t prio;  // 1-based
  int32_t rssi;
  std::string ssid;
  int32_t connectMs;  // connected this long after its join (-1 = never)
  int32_t failMs;     // failed by a counted disconnect this long after its join (-1 = never)
  uint16_t reason;    // that disconnect's driver reason
};

struct Hal : SyncHal {
  uint32_t now = 5000;
  SyncMachine* m = nullptr;
  SyncDiag diag;
  std::vector<Net> nets;  // what each scan returns
  uint32_t scanMs = 2000;
  int radioOnFailures = 0;
  int ntpStartFailures = 0;
  int32_t ntpAfterMs = -1;
  uint32_t syncs = 0;
  bool radio = false;
  int current = -1;
  uint32_t since = 0, ntpAt = 0;
  bool ntpAsked = false;

  uint32_t nowMs() override { return now; }
  bool radioOn() override {
    radio = true;
    if (radioOnFailures > 0) {
      --radioOnFailures;
      return false;
    }
    return true;
  }
  uint8_t scan() override {
    now += scanMs;
    const uint8_t n = static_cast<uint8_t>(nets.size());
    diag.scanned(n);
    return n;
  }
  void join(uint8_t i) override {
    current = i;
    since = now;
    const Net& n = nets[i];
    diag.joining(static_cast<uint8_t>(i + 1), n.prio, n.rssi, n.ssid.c_str());
  }
  bool connected() override {
    return current >= 0 && nets[current].connectMs >= 0 && now - since >= static_cast<uint32_t>(nets[current].connectMs);
  }
  bool joinFailed() override {
    return current >= 0 && nets[current].failMs >= 0 && now - since >= static_cast<uint32_t>(nets[current].failMs);
  }
  // As JoinWatch::failReason(): only for a join failed by a counted disconnect.
  uint16_t failReason() { return joinFailed() ? nets[current].reason : 0; }
  bool startNtp() override {
    if (ntpStartFailures > 0) {
      --ntpStartFailures;
      return false;
    }
    ntpAsked = true;
    ntpAt = now;
    return true;
  }
  uint32_t ntpSyncCount() override {
    if (ntpAsked && ntpAfterMs >= 0 && now - ntpAt >= static_cast<uint32_t>(ntpAfterMs)) {
      ntpAsked = false;
      ++syncs;
    }
    return syncs;
  }
  void radioOff() override {
    radio = false;
    current = -1;
    ntpAsked = false;
  }
  // The firmware's EspSyncHal::onEvent.
  void onEvent(SyncEvent e) override {
    const bool join = e == SyncEvent::JoinFailed || e == SyncEvent::NotJoined;
    diag.onEvent(e, m->windows(), join ? failReason() : 0);
  }

  DiagReport report() {
    DiagReport r;
    memset(&r, 0x5A, sizeof r);  // every field must be written
    diag.report(r, m->windows(), m->windowOpen(), m->maxAttempts());
    return r;
  }
  void run(uint32_t ms) {
    const uint32_t end = now + ms;
    while (static_cast<int32_t>(now - end) < 0) {
      m->step();
      now += 20;
    }
  }
};

struct Rig {
  Hal h;
  SyncMachine m;
  explicit Rig(const SyncConfig& cfg = kCfg) : m(h, cfg) {
    h.m = &m;
  }
};

static const Net kHome = {1, -61, "home", -1, -1, 0};
static const Net kWork = {3, -70, "work", -1, -1, 0};

static void expect(const DiagReport& r, uint32_t win, DiagResult res, uint8_t att, uint8_t cand, uint8_t ncand,
                   uint8_t prio, int32_t rssi, const char* ssid, DiagFail fail, DiagWhy why, uint16_t code,
                   int line) {
  char msg[32];
  snprintf(msg, sizeof msg, "line %d", line);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(win, r.windows, msg);
  TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(res), static_cast<int>(r.res), msg);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(att, r.att, msg);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(cand, r.cand, msg);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(ncand, r.ncand, msg);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(prio, r.prio, msg);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(rssi, r.rssi, msg);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(ssid, r.ssid, msg);
  TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(fail), static_cast<int>(r.fail), msg);
  TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(why), static_cast<int>(r.why), msg);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(code, r.code, msg);
}
#define EXPECT(r, ...) expect(r, __VA_ARGS__, __LINE__)

// ---------------------------------------------------------- classification

static void test_classify_reasons() {
  struct {
    uint16_t reason;
    DiagWhy why;
  } const kTable[] = {
      {0, DiagWhy::Timeout}, {1, DiagWhy::Other},   {2, DiagWhy::Other},   {13, DiagWhy::Other},
      {14, DiagWhy::Pass},   {15, DiagWhy::Pass},   {16, DiagWhy::Other},  {22, DiagWhy::Other},
      {23, DiagWhy::Pass},   {24, DiagWhy::Other},  {199, DiagWhy::Other}, {200, DiagWhy::NoAp},
      {201, DiagWhy::NoAp},  {202, DiagWhy::Pass},  {203, DiagWhy::Other}, {204, DiagWhy::Pass},
      {205, DiagWhy::Other}, {255, DiagWhy::Other}, {256 + 15, DiagWhy::Other}, {65535, DiagWhy::Other},
  };
  for (const auto& t : kTable) {
    char msg[16];
    snprintf(msg, sizeof msg, "reason %u", t.reason);
    TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(t.why), static_cast<int>(classifyJoinFailure(t.reason)), msg);
  }
}

// The log's words: a handshake timeout (15, 204) is not called a wrong
// password; the DIAG class stays PASS for both (old clients).
static void test_join_failure_text() {
  struct {
    uint16_t reason;
    bool timedOut;
    const char* text;
  } const kTable[] = {
      {0, false, "timed out"},
      {2, false, "other"},
      {14, false, "handshake refused: wrong password?"},
      {15, true, "handshake timed out (weak signal, or a wrong password)"},
      {23, false, "handshake refused: wrong password?"},
      {39, false, "other"},
      {200, false, "access point not found"},
      {201, false, "access point not found"},
      {202, false, "handshake refused: wrong password?"},
      {204, true, "handshake timed out (weak signal, or a wrong password)"},
      {256 + 15, false, "other"},
  };
  for (const auto& t : kTable) {
    char msg[16];
    snprintf(msg, sizeof msg, "reason %u", t.reason);
    TEST_ASSERT_EQUAL_MESSAGE(t.timedOut, handshakeTimedOut(t.reason), msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(t.text, joinFailureText(t.reason), msg);
    if (t.timedOut) {
      TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(DiagWhy::Pass), static_cast<int>(classifyJoinFailure(t.reason)),
                                    msg);
      TEST_ASSERT_NULL_MESSAGE(strstr(t.text, "password?"), msg);
    }
  }
  // the ESP-IDF 4.4 numbers (esp_wifi_types.h)
  TEST_ASSERT_EQUAL_UINT16(14, wifi_reason::kMicFailure);
  TEST_ASSERT_EQUAL_UINT16(15, wifi_reason::k4WayHandshakeTimeout);
  TEST_ASSERT_EQUAL_UINT16(23, wifi_reason::k8021xAuthFailed);
  TEST_ASSERT_EQUAL_UINT16(200, wifi_reason::kBeaconTimeout);
  TEST_ASSERT_EQUAL_UINT16(201, wifi_reason::kNoApFound);
  TEST_ASSERT_EQUAL_UINT16(202, wifi_reason::kAuthFail);
  TEST_ASSERT_EQUAL_UINT16(204, wifi_reason::kHandshakeTimeout);
}

// ------------------------------------------------------------ the windows

static void test_machine_counts_windows() {
  {
    Rig r;
    TEST_ASSERT_EQUAL_UINT32(0, r.m.windows());
    r.m.begin(false);  // parked: no window
    TEST_ASSERT_EQUAL_UINT32(0, r.m.windows());
    TEST_ASSERT_TRUE(r.m.requestSync(false) == SyncRequest::NoNetworks);
    TEST_ASSERT_EQUAL_UINT32(0, r.m.windows());
    r.m.networksChanged(true);  // the first network: a window
    TEST_ASSERT_EQUAL_UINT32(1, r.m.windows());
    r.m.networksChanged(true);  // nothing changes
    TEST_ASSERT_EQUAL_UINT32(1, r.m.windows());
    TEST_ASSERT_TRUE(r.m.requestSync(true) == SyncRequest::Started);  // Idle, not running: a fresh one
    TEST_ASSERT_EQUAL_UINT32(2, r.m.windows());
  }
  {
    SyncConfig cfg = kCfg;
    cfg.resyncMs = 3600000;
    Rig r(cfg);
    r.h.nets = {kHome};
    r.h.nets[0].connectMs = 1000;
    r.h.ntpAfterMs = 500;
    r.m.begin(true);
    TEST_ASSERT_EQUAL_UINT32(1, r.m.windows());
    r.h.scanMs = 0;
    r.m.step();  // attempt 1 starts and joins
    TEST_ASSERT_TRUE(r.m.radioActive());
    TEST_ASSERT_TRUE(r.m.requestSync(true) == SyncRequest::AlreadyRunning);
    TEST_ASSERT_EQUAL_UINT32(1, r.m.windows());
    r.h.run(5000);
    TEST_ASSERT_TRUE(r.m.state() == SyncState::Done);
    TEST_ASSERT_EQUAL_UINT32(1, r.m.windows());
    r.h.run(3600000);  // the periodic re-sync
    TEST_ASSERT_EQUAL_UINT32(2, r.m.windows());
  }
}

static void test_nothing_before_the_first_window() {
  Rig r;
  r.m.begin(false);
  EXPECT(r.h.report(), 0, DiagResult::None, 0, 0, 0, 0, 0, "", DiagFail::None, DiagWhy::None, 0);
  TEST_ASSERT_EQUAL_UINT8(3, r.h.report().max);
}

// The vectors' fixture: window 2, attempt 2 of 3 joining candidate 1 of 2;
// attempt 1 failed to join both, the last one with reason 15.
static void test_fixture_scenario() {
  Rig r;
  r.m.begin(true);
  r.m.step();  // window 1, attempt 1: nothing in range
  TEST_ASSERT_TRUE(r.m.state() == SyncState::Idle);
  TEST_ASSERT_TRUE(r.m.requestSync(true) == SyncRequest::Started);  // between attempts: a fresh window
  r.h.nets = {kHome, kWork};
  r.h.nets[0].failMs = 1000;
  r.h.nets[0].reason = 2;  // the first join's reason is not the one reported
  r.h.nets[1].failMs = 1000;
  r.h.nets[1].reason = 15;
  r.h.run(4500);  // attempt 1: the scan, home fails, work fails
  EXPECT(r.h.report(), 2, DiagResult::Run, 1, 2, 2, 3, -70, "work", DiagFail::Join, DiagWhy::Pass, 15);
  r.h.nets[0].failMs = -1;  // attempt 2 waits on home
  r.h.run(30000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::Connecting);
  TEST_ASSERT_EQUAL_UINT8(2, r.m.attempts());
  EXPECT(r.h.report(), 2, DiagResult::Run, 2, 1, 2, 1, -61, "home", DiagFail::Join, DiagWhy::Pass, 15);
}

// ------------------------------------------------------- every fail path

static void test_fail_radio_on() {
  Rig r;
  r.h.nets = {kHome};
  r.h.radioOnFailures = 1;
  r.m.begin(true);
  r.m.step();
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 0, 0, 0, 0, "", DiagFail::Radio, DiagWhy::None, 0);
}

static void test_fail_radio_at_ntp_start() {
  Rig r;
  r.h.nets = {kHome};
  r.h.nets[0].connectMs = 500;
  r.h.ntpStartFailures = 1;
  r.m.begin(true);
  r.h.run(3000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::Idle);
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 1, 1, 1, -61, "home", DiagFail::Radio, DiagWhy::None, 0);
}

static void test_fail_none_in_range() {
  Rig r;
  r.m.begin(true);  // the scan hears nothing
  r.m.step();
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
}

static void test_fail_join_timeout() {
  Rig r;
  r.h.nets = {kHome};  // never connects, never fails: the 10 s join limit
  r.m.begin(true);
  r.h.run(15000);
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 1, 1, 1, -61, "home", DiagFail::Join, DiagWhy::Timeout, 0);
}

static void test_fail_join_no_ap_and_other() {
  Rig r;
  r.h.nets = {kWork};
  r.h.nets[0].failMs = 100;
  r.h.nets[0].reason = 201;
  r.m.begin(true);
  r.h.run(3000);
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 1, 1, 3, -70, "work", DiagFail::Join, DiagWhy::NoAp, 201);
  r.h.nets[0].reason = 203;
  r.h.run(35000);
  EXPECT(r.h.report(), 1, DiagResult::Run, 2, 1, 1, 3, -70, "work", DiagFail::Join, DiagWhy::Other, 203);
}

static void test_fail_ntp_timeout() {
  Rig r;
  r.h.nets = {kHome};
  r.h.nets[0].connectMs = 500;
  r.m.begin(true);
  r.h.run(35000);
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 1, 1, 1, -61, "home", DiagFail::Ntp, DiagWhy::None, 0);
}

static void test_fail_window_while_connecting() {
  SyncConfig cfg = kCfg;
  cfg.windowMs = 8000;  // ends inside the 10 s join
  Rig r(cfg);
  r.h.nets = {kHome};
  r.m.begin(true);
  r.h.run(10000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::GaveUp);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 1, 1, 1, 1, -61, "home", DiagFail::Window, DiagWhy::None, 0);
}

static void test_fail_window_while_waiting_for_ntp() {
  SyncConfig cfg = kCfg;
  cfg.windowMs = 8000;
  Rig r(cfg);
  r.h.nets = {kHome};
  r.h.nets[0].connectMs = 500;
  r.m.begin(true);
  r.h.run(10000);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 1, 1, 1, 1, -61, "home", DiagFail::Window, DiagWhy::None, 0);
}

static void test_fail_window_during_the_scan() {
  SyncConfig cfg = kCfg;
  cfg.windowMs = 1000;
  Rig r(cfg);
  r.h.nets = {kHome};
  r.h.scanMs = 2000;  // the blocking scan ends past the window
  r.m.begin(true);
  r.m.step();
  EXPECT(r.h.report(), 1, DiagResult::Fail, 1, 0, 1, 0, 0, "", DiagFail::Window, DiagWhy::None, 0);
}

// A window that ends between attempts (Idle): the earlier failure stays.
static void test_window_over_between_attempts_keeps_the_failure() {
  SyncConfig cfg = kCfg;
  cfg.windowMs = 20000;  // attempt 1 fails at once; the retry would be at 30 s
  Rig r(cfg);
  r.m.begin(true);
  r.h.run(25000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::GaveUp);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 1, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
}

static void test_gave_up_is_fail() {
  Rig r;
  r.m.begin(true);
  r.h.run(100000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::GaveUp);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 3, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
}

// ------------------------------------------------------ RUN / OK / FAIL

// A window that synced: OK, and the attempt that did it (the machine's own
// count is back to 0).
static void test_synced_keeps_its_attempt() {
  Rig r;
  r.h.nets = {kHome};
  r.h.nets[0].connectMs = 500;
  r.h.ntpAfterMs = 1000;
  r.h.ntpStartFailures = 1;  // attempt 1 fails (RADIO)
  r.m.begin(true);
  r.h.run(40000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::Done);
  TEST_ASSERT_EQUAL_UINT8(0, r.m.attempts());
  // The failure of attempt 1 is still the window's latest failed attempt.
  EXPECT(r.h.report(), 1, DiagResult::Ok, 2, 1, 1, 1, -61, "home", DiagFail::Radio, DiagWhy::None, 0);
}

// A periodic re-sync is a new window: it can fail after an earlier sync.
static void test_resync_failed_after_a_sync() {
  SyncConfig cfg = kCfg;
  cfg.resyncMs = 3600000;
  Rig r(cfg);
  r.h.nets = {kHome};
  r.h.nets[0].connectMs = 500;
  r.h.ntpAfterMs = 1000;
  r.m.begin(true);
  r.h.run(5000);
  EXPECT(r.h.report(), 1, DiagResult::Ok, 1, 1, 1, 1, -61, "home", DiagFail::None, DiagWhy::None, 0);
  r.h.nets.clear();  // nothing in range any more
  r.h.run(3600000);
  TEST_ASSERT_EQUAL_UINT32(2, r.m.windows());
  EXPECT(r.h.report(), 2, DiagResult::Run, 1, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
  r.h.run(100000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::Done);  // ResyncFailed: the old time kept
  TEST_ASSERT_TRUE(r.m.everSynced());
  EXPECT(r.h.report(), 2, DiagResult::Fail, 3, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
}

// The last network forgotten while the window is open: parked, FAIL.
static void test_no_networks_park_is_fail() {
  Rig r;
  r.m.begin(true);
  r.m.step();  // attempt 1: none in range
  EXPECT(r.h.report(), 1, DiagResult::Run, 1, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
  r.m.networksChanged(false);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::NoNetworks);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 1, 0, 0, 0, 0, "", DiagFail::NoneInRange, DiagWhy::None, 0);
  r.m.networksChanged(true);  // a network again: a fresh window, nothing of the old one
  EXPECT(r.h.report(), 2, DiagResult::Run, 0, 0, 0, 0, 0, "", DiagFail::None, DiagWhy::None, 0);
}

// A new window drops everything of the old one, even before its first event.
static void test_new_window_resets() {
  Rig r;
  r.h.nets = {kWork};
  r.h.nets[0].failMs = 100;
  r.h.nets[0].reason = 15;
  r.h.ntpAfterMs = 1000;
  r.m.begin(true);
  r.h.run(100000);
  TEST_ASSERT_TRUE(r.m.state() == SyncState::GaveUp);
  EXPECT(r.h.report(), 1, DiagResult::Fail, 3, 1, 1, 3, -70, "work", DiagFail::Join, DiagWhy::Pass, 15);
  TEST_ASSERT_TRUE(r.m.requestSync(true) == SyncRequest::Started);
  EXPECT(r.h.report(), 2, DiagResult::Run, 0, 0, 0, 0, 0, "", DiagFail::None, DiagWhy::None, 0);
  // Its first attempt synced: no failure in this window.
  r.h.nets[0].failMs = -1;
  r.h.nets[0].connectMs = 100;
  r.h.run(5000);
  EXPECT(r.h.report(), 2, DiagResult::Ok, 1, 1, 1, 3, -70, "work", DiagFail::None, DiagWhy::None, 0);
}

// ---------------------------------------------------- the module directly

// AttemptStarted drops the attempt's data but keeps the window's failure.
static void test_attempt_start_keeps_the_failure() {
  SyncDiag d;
  d.onEvent(SyncEvent::AttemptStarted, 1);
  d.scanned(2);
  d.joining(2, 4, -80, "lab");
  d.onEvent(SyncEvent::JoinFailed, 1, 202);  // an earlier candidate: not the attempt's result
  DiagReport r;
  d.report(r, 1, true, 2);
  EXPECT(r, 1, DiagResult::Run, 1, 2, 2, 4, -80, "lab", DiagFail::None, DiagWhy::None, 0);
  d.onEvent(SyncEvent::NotJoined, 1, 200);
  d.onEvent(SyncEvent::RetryScheduled, 1);
  d.report(r, 1, true, 2);
  EXPECT(r, 1, DiagResult::Run, 1, 2, 2, 4, -80, "lab", DiagFail::Join, DiagWhy::NoAp, 200);
  d.onEvent(SyncEvent::AttemptStarted, 1);
  d.report(r, 1, true, 2);
  EXPECT(r, 1, DiagResult::Run, 2, 0, 0, 0, 0, "", DiagFail::Join, DiagWhy::NoAp, 200);
  d.onEvent(SyncEvent::Connected, 1);
  d.onEvent(SyncEvent::NtpTimeout, 1);  // a later failure replaces it, why and code too
  d.report(r, 1, true, 2);
  EXPECT(r, 1, DiagResult::Run, 2, 0, 0, 0, 0, "", DiagFail::Ntp, DiagWhy::None, 0);
  // A reason given with an event other than JoinFailed/NotJoined is ignored.
  d.onEvent(SyncEvent::AttemptStarted, 1, 15);
  d.onEvent(SyncEvent::RadioFailed, 1, 15);
  d.report(r, 1, true, 2);
  EXPECT(r, 1, DiagResult::Run, 3, 0, 0, 0, 0, "", DiagFail::Radio, DiagWhy::None, 0);
  // GaveUp, ResyncFailed: the failure stays; the window has closed.
  d.onEvent(SyncEvent::GaveUp, 1);
  d.onEvent(SyncEvent::ResyncFailed, 1);
  d.report(r, 1, false, 2);
  EXPECT(r, 1, DiagResult::Fail, 3, 0, 0, 0, 0, "", DiagFail::Radio, DiagWhy::None, 0);
}

// WINDOW only for a window that ends while an attempt runs.
static void test_window_only_while_an_attempt_runs() {
  SyncDiag d;
  DiagReport r;
  d.onEvent(SyncEvent::WindowOver, 1);  // nothing ran in this window
  d.report(r, 1, false, 2);
  EXPECT(r, 1, DiagResult::Fail, 0, 0, 0, 0, 0, "", DiagFail::None, DiagWhy::None, 0);
  for (SyncEvent end : {SyncEvent::RadioFailed, SyncEvent::NoneInRange, SyncEvent::NotJoined, SyncEvent::NtpTimeout,
                        SyncEvent::NtpSynced}) {
    SyncDiag e;
    e.onEvent(SyncEvent::AttemptStarted, 1);
    e.onEvent(end, 1, 15);
    const DiagReport before = (e.report(r, 1, false, 2), r);
    e.onEvent(SyncEvent::WindowOver, 1);  // the attempt had ended: nothing changes
    e.report(r, 1, false, 2);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(before.fail), static_cast<int>(r.fail));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(before.why), static_cast<int>(r.why));
    TEST_ASSERT_EQUAL_UINT16(before.code, r.code);
  }
  SyncDiag e;
  e.onEvent(SyncEvent::AttemptStarted, 1);
  e.onEvent(SyncEvent::JoinFailed, 1, 15);  // the attempt goes on with the next candidate
  e.onEvent(SyncEvent::Connected, 1);
  e.onEvent(SyncEvent::WindowOver, 1);
  e.report(r, 1, false, 2);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DiagFail::Window), static_cast<int>(r.fail));
}

static void test_res_precedence() {
  SyncDiag d;
  DiagReport r;
  d.report(r, 0, true, 2);  // no window counted yet: '-', whatever windowOpen says
  TEST_ASSERT_TRUE(r.res == DiagResult::None);
  d.report(r, 1, true, 2);
  TEST_ASSERT_TRUE(r.res == DiagResult::Run);
  d.report(r, 1, false, 2);
  TEST_ASSERT_TRUE(r.res == DiagResult::Fail);
  d.onEvent(SyncEvent::AttemptStarted, 1);
  d.onEvent(SyncEvent::NtpSynced, 1);
  d.report(r, 1, false, 2);
  TEST_ASSERT_TRUE(r.res == DiagResult::Ok);
  d.report(r, 1, true, 2);  // OK wins (the machine is never open after a sync anyway)
  TEST_ASSERT_TRUE(r.res == DiagResult::Ok);
  d.report(r, 2, true, 2);  // the next window: not synced
  TEST_ASSERT_TRUE(r.res == DiagResult::Run);
  TEST_ASSERT_EQUAL_UINT8(0, r.att);
}

static void test_snapshot_copies_the_ssid() {
  SyncDiag d;
  DiagReport r;
  d.onEvent(SyncEvent::AttemptStarted, 1);
  char buf[64];
  strcpy(buf, "home");
  d.joining(1, 1, -61, buf);
  strcpy(buf, "rebuilt");  // the firmware's lists change after the attempt
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_STRING("home", r.ssid);
  // 32 bytes (Wi-Fi's limit) kept whole; longer cut there; nullptr is "".
  const std::string s32(32, 'x');
  d.joining(1, 1, -61, s32.c_str());
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_STRING(s32.c_str(), r.ssid);
  const std::string s40(40, 'y');
  d.joining(1, 1, -61, s40.c_str());
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_STRING(std::string(32, 'y').c_str(), r.ssid);
  d.joining(1, 1, -61, nullptr);
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_STRING("", r.ssid);
  // An SSID with bytes past a NUL: up to the NUL.
  d.joining(1, 1, -61, "ab\0cd");
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_STRING("ab", r.ssid);
}

static void test_attempts_saturate() {
  SyncDiag d;
  for (int i = 0; i < 300; ++i) d.onEvent(SyncEvent::AttemptStarted, 1);
  DiagReport r;
  d.report(r, 1, true, 2);
  TEST_ASSERT_EQUAL_UINT8(255, r.att);
}

// A late retry's window makes one attempt, and DIAG says so (max 1), also
// after it ended; the next ordinary window says the configured maximum again.
static void test_late_retry_reports_one_attempt() {
  Rig r;
  r.h.nets = {kHome};
  r.m.setLateRetry(true, 300000, 30000);
  r.m.begin(true);
  while (r.m.state() != SyncState::GaveUp) r.h.run(20);
  TEST_ASSERT_EQUAL_UINT8(3, r.h.report().max);
  TEST_ASSERT_EQUAL_UINT8(3, r.h.report().att);
  TEST_ASSERT_TRUE(r.h.report().res == DiagResult::Fail);
  while (!r.m.radioActive()) r.h.run(20);
  DiagReport d = r.h.report();
  TEST_ASSERT_EQUAL_UINT32(2, d.windows);
  TEST_ASSERT_TRUE(d.res == DiagResult::Run);
  TEST_ASSERT_EQUAL_UINT8(1, d.att);
  TEST_ASSERT_EQUAL_UINT8(1, d.max);
  while (r.m.state() != SyncState::GaveUp) r.h.run(20);
  d = r.h.report();
  TEST_ASSERT_TRUE(d.res == DiagResult::Fail);
  TEST_ASSERT_TRUE(d.fail == DiagFail::Join);
  TEST_ASSERT_EQUAL_UINT8(1, d.att);
  TEST_ASSERT_EQUAL_UINT8(1, d.max);
  TEST_ASSERT_TRUE(r.m.requestSync(true) == SyncRequest::Started);
  TEST_ASSERT_EQUAL_UINT8(3, r.h.report().max);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_classify_reasons);
  RUN_TEST(test_join_failure_text);
  RUN_TEST(test_machine_counts_windows);
  RUN_TEST(test_nothing_before_the_first_window);
  RUN_TEST(test_fixture_scenario);
  RUN_TEST(test_fail_radio_on);
  RUN_TEST(test_fail_radio_at_ntp_start);
  RUN_TEST(test_fail_none_in_range);
  RUN_TEST(test_fail_join_timeout);
  RUN_TEST(test_fail_join_no_ap_and_other);
  RUN_TEST(test_fail_ntp_timeout);
  RUN_TEST(test_fail_window_while_connecting);
  RUN_TEST(test_fail_window_while_waiting_for_ntp);
  RUN_TEST(test_fail_window_during_the_scan);
  RUN_TEST(test_window_over_between_attempts_keeps_the_failure);
  RUN_TEST(test_gave_up_is_fail);
  RUN_TEST(test_synced_keeps_its_attempt);
  RUN_TEST(test_resync_failed_after_a_sync);
  RUN_TEST(test_no_networks_park_is_fail);
  RUN_TEST(test_new_window_resets);
  RUN_TEST(test_attempt_start_keeps_the_failure);
  RUN_TEST(test_window_only_while_an_attempt_runs);
  RUN_TEST(test_res_precedence);
  RUN_TEST(test_snapshot_copies_the_ssid);
  RUN_TEST(test_attempts_saturate);
  RUN_TEST(test_late_retry_reports_one_attempt);
  return UNITY_END();
}
