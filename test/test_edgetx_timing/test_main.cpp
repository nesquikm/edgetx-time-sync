// Timed simulation: the firmware's real NMEA output (buildGga/buildRmc, one
// pair every period as nmeaTask does) goes over a 9600 8N1 line into a
// behavioural model of the EdgeTX v2.12.6 GPS port (radio_model.h): auto-baud
// lock and hops, and the rtcAdjust() correction of the radio clock.
//
// Line model: 10 bits per byte at 9600 baud, bytes are sent back to back and
// become readable when their stop bit is done. The radio's UART buffers up to
// 512 bytes between polls. While the radio listens at a wrong baud rate, every
// byte we send turns into one random junk byte (never the UBX sync byte 0xB5),
// or, in the "silent" variant, into nothing (as if framing errors drop it).
// The silent variant is a stress case rather than the expected one: a USART
// at the wrong rate still receives most bytes (often with framing errors),
// and whether the radio's driver keeps those is not modelled.
// The radio polls every pollMin..pollMax ms (deterministic pseudo-random) and
// now and then stalls for an extra 150 ms (UI work).
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include <deque>
#include <vector>

#include "civil_time.h"
#include "nmea.h"
#include "radio_model.h"
#include "sync_policy.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

namespace {

constexpr int64_t kNsPerMs = 1000000;
constexpr int64_t kByteNs = 10LL * 1000000000LL / 9600;  // 1.0417 ms

struct Scenario {
  int64_t utcAtBootMs = 0;      // true UTC at radio boot (sim time 0)
  int64_t espStartMs = 300;     // nmeaTask starts sending
  int64_t espSyncMs = 5000;     // ESP32 clock synced (status may become A)
  int64_t periodMs = 100;       // TSYNC_NMEA_PERIOD_MS
  int64_t radioPollStartMs = 3000;  // radio has booted and opened the port
  int pollMinMs = 10;
  int pollMaxMs = 50;
  int stallOneIn = 25;          // one poll in N is followed by a stall
  int stallMs = 150;
  bool wrongBaudSilent = false;
  bool forceActiveWhenSynced = false;  // control: ignore the skip-minute rule
  uint32_t seed = 1;
  int tzHours = 0, tzQuarters = 0;
  int64_t radioErrorS = 0;      // radio clock error at boot (radio - truth)
  int64_t durationMs = 60000;
  int64_t pauseAtMs = -1;       // the ESP32 skips its sends in [pauseAt, pauseAt + pauseMs)
  int64_t pauseMs = 0;
};

struct Result {
  int64_t lockMs = -1;          // sim time of the first switch to NMEA
  int hopsBeforeLock = 0;
  int hopsAfterLock = 0;
  int hopsLast30s = 0;
  int leftNmeaAfterLock = 0;    // drops back to AUTO
  bool nmeaAtEnd = false;
  int64_t relockMs = -1;        // first return to NMEA after a drop
  size_t maxBacklog = 0;
  int overflowBytes = 0;
  int validGga = 0;
  radio::RadioRtc rtc;
  int64_t errorAfterFirstCorrectionMs = 0;  // radio local - true local, then
  int64_t errorAtEndMs = 0;
};

struct Lcg {
  uint32_t s;
  uint32_t next() {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
  }
};

// The ESP32 side: the UTC the firmware's clock shows at sim time `ms`.
UtcTime espClock(const Scenario& sc, int64_t ms, bool& synced) {
  synced = ms >= sc.espSyncMs;
  if (synced) {
    const int64_t u = sc.utcAtBootMs + ms;
    return utcFromUnix(u / 1000, static_cast<uint16_t>(u % 1000));
  }
  const int64_t upMs = ms - sc.espStartMs;  // unsynced: 1970 + uptime
  return utcFromUnix(upMs / 1000, static_cast<uint16_t>(upMs % 1000));
}

Result run(const Scenario& sc) {
  Result r;
  r.rtc.tzHours = sc.tzHours;
  r.rtc.tzQuarters = sc.tzQuarters;
  const int64_t tzMs = (static_cast<int64_t>(sc.tzHours) * 3600 + sc.tzQuarters * 900) * 1000;
  r.rtc.localBaseMs = sc.utcAtBootMs + tzMs + sc.radioErrorS * 1000;

  radio::GpsPort port;
  int64_t nowMs = 0;
  port.onRmcActive = [&](uint32_t tick, const EdgeTxNmeaStream& p) {
    r.rtc.adjust(tick, nowMs, p.lastYear, p.lastMon, p.lastDay, p.lastHour, p.lastMin, p.lastSec);
    if (r.rtc.corrections == 1 && r.rtc.firstCorrectionSimMs == nowMs) {
      r.errorAfterFirstCorrectionMs = (r.rtc.localBaseMs + nowMs) - (sc.utcAtBootMs + nowMs + tzMs);
    }
  };

  // ESP32 transmitter: bytes with the time their stop bit ends.
  std::deque<std::pair<int64_t, uint8_t>> line;
  int64_t nextSendMs = sc.espStartMs;
  int64_t lineFreeNs = 0;
  char buf[kNmeaPairMax];
  auto produceUntil = [&](int64_t ms) {
    for (; nextSendMs <= ms; nextSendMs += sc.periodMs) {
      if (sc.pauseAtMs >= 0 && nextSendMs >= sc.pauseAtMs && nextSendMs < sc.pauseAtMs + sc.pauseMs) continue;
      bool synced = false;
      const UtcTime t = espClock(sc, nextSendMs, synced);
      int64_t at = nextSendMs * kNsPerMs;
      if (lineFreeNs > at) at = lineFreeNs;
      size_t n = 0;
      if (sc.forceActiveWhenSynced && synced) {
        // Control only: what a firmware WITHOUT the skip-minute rule would send.
        n = buildGga(buf, sizeof buf, t);
        n += buildRmc(buf + n, sizeof buf - n, t, FixStatus::Active);
      } else {
        // Exactly what nmeaTask sends: the firmware's own buildNmeaPair().
        const int64_t unixMs = synced ? sc.utcAtBootMs + nextSendMs : nextSendMs - sc.espStartMs;
        n = buildNmeaPair(buf, sizeof buf, unixMs / 1000, static_cast<uint32_t>(unixMs % 1000) * 1000, synced);
      }
      for (size_t i = 0; i < n; ++i) {
        at += kByteNs;
        line.emplace_back(at, static_cast<uint8_t>(buf[i]));
      }
      lineFreeNs = at;
    }
  };

  Lcg rng{sc.seed};
  Lcg junk{sc.seed ^ 0x5A5A5A5Au};
  std::vector<uint8_t> rx;
  bool locked = false;
  const int64_t last30 = sc.durationMs - 30000;
  nowMs = sc.radioPollStartMs;
  // Bytes that ended before the radio opened its port are lost.
  produceUntil(nowMs);
  while (!line.empty() && line.front().first <= nowMs * kNsPerMs) line.pop_front();

  int64_t prevMs = nowMs;
  while (nowMs < sc.durationMs) {
    produceUntil(nowMs);
    const bool rightBaud = port.baud() == 9600;  // the baud these bytes met
    rx.clear();
    while (!line.empty() && line.front().first <= nowMs * kNsPerMs) {
      const uint8_t c = line.front().second;
      line.pop_front();
      if (!rightBaud && sc.wrongBaudSilent) continue;
      uint8_t b = c;
      if (!rightBaud) {
        b = static_cast<uint8_t>(junk.next());
        if (b == 0xB5) b = 0xB4;
      }
      // On overflow this drops the NEWEST bytes. The MK3's AUX ports read
      // through RX DMA (v2.12.6 targets/tx16smk3/hal.h lines 563, 577) in
      // LL_DMA_MODE_CIRCULAR (stm32_usart_driver.cpp line 347), which
      // overwrites the OLDEST unread ones instead. Harmless here: no scenario
      // comes near a full buffer (asserted at the end of run()).
      if (rx.size() < radio::kRxBufferBytes) rx.push_back(b);
      else ++r.overflowBytes;
    }
    if (rx.size() > r.maxBacklog) r.maxBacklog = rx.size();

    const int hopsBefore = port.hops();
    const radio::GpsPort::Mode modeBefore = port.mode();
    port.wakeup(static_cast<uint32_t>(nowMs / radio::kTickMs), rx.data(), rx.size());
    const int newHops = port.hops() - hopsBefore;
    if (locked) r.hopsAfterLock += newHops;
    else r.hopsBeforeLock += newHops;
    if (nowMs >= last30) r.hopsLast30s += newHops;
    if (port.mode() == radio::GpsPort::Mode::Nmea && !locked) {
      locked = true;
      r.lockMs = nowMs;
    }
    if (modeBefore == radio::GpsPort::Mode::Nmea && port.mode() == radio::GpsPort::Mode::Auto)
      ++r.leftNmeaAfterLock;
    if (r.leftNmeaAfterLock > 0 && r.relockMs < 0 && port.mode() == radio::GpsPort::Mode::Nmea)
      r.relockMs = nowMs;

    prevMs = nowMs;
    nowMs += sc.pollMinMs + static_cast<int>(rng.next() % static_cast<uint32_t>(sc.pollMaxMs - sc.pollMinMs + 1));
    if (rng.next() % static_cast<uint32_t>(sc.stallOneIn) == 0) nowMs += sc.stallMs;
  }
  TEST_ASSERT_EQUAL_MESSAGE(0, r.overflowBytes, "RX buffer overflow: drop policy differs from the radio");
  r.nmeaAtEnd = port.mode() == radio::GpsPort::Mode::Nmea;
  r.validGga = port.validGga();
  r.errorAtEndMs = (r.rtc.localBaseMs + prevMs) - (sc.utcAtBootMs + prevMs + tzMs);
  return r;
}

// 2025-06-15 12:00:00 UTC
constexpr int64_t kNoonMs = 1749988800LL * 1000;

// ------------------------------------------------------------ auto-baud --

// Our stream is already running when the radio opens its port at 9600: lock
// comes just over 2 s after the first valid GGA, and then nothing moves for a minute
// despite jittery polling and UI stalls.
static void test_lock_in_about_two_seconds_then_no_hops() {
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    Scenario sc;
    sc.utcAtBootMs = kNoonMs;
    sc.espStartMs = 300;
    sc.radioPollStartMs = 2000 + seed * 7;  // opens the port mid-stream, any phase
    sc.seed = seed;
    sc.pollMinMs = (seed % 2) ? 10 : 45;  // fast polls, or ~50 ms like the menus task
    sc.pollMaxMs = (seed % 2) ? 50 : 60;
    sc.wrongBaudSilent = seed % 3 == 0;
    const Result r = run(sc);
    const int64_t latency = r.lockMs - sc.radioPollStartMs;
    TEST_ASSERT_TRUE_MESSAGE(r.lockMs > 0, "never locked");
    TEST_ASSERT_TRUE_MESSAGE(latency > 2000 && latency <= 2500, "lock not within 2.0-2.5 s");
    TEST_ASSERT_EQUAL(0, r.hopsBeforeLock);
    TEST_ASSERT_EQUAL(0, r.hopsAfterLock);
    TEST_ASSERT_EQUAL(0, r.leftNmeaAfterLock);
    TEST_ASSERT_TRUE(r.nmeaAtEnd);
    TEST_ASSERT_EQUAL(0, r.overflowBytes);
    TEST_ASSERT_TRUE(r.maxBacklog < radio::kRxBufferBytes / 2);
  }
}

// The radio opens the port 1.7 s before our first byte, so it has already
// hopped away from 9600 on the silent line and has to come round again.
static void test_late_stream_still_locks_and_then_holds() {
  for (uint32_t seed = 1; seed <= 20; ++seed) {
    Scenario sc;
    sc.utcAtBootMs = kNoonMs;
    sc.radioPollStartMs = 1000;
    sc.espStartMs = 2700 + seed * 13;
    sc.seed = seed;
    sc.wrongBaudSilent = seed % 2 == 0;
    const Result r = run(sc);
    TEST_ASSERT_TRUE_MESSAGE(r.lockMs > 0, "never locked");
    TEST_ASSERT_TRUE(r.hopsBeforeLock > 0);  // it really was off 9600
    // At worst four more hops (0.5 s each with junk, 0.2 s silent), then 2 s.
    TEST_ASSERT_TRUE_MESSAGE(r.lockMs - sc.espStartMs <= 5000, "lock took more than 5 s");
    TEST_ASSERT_EQUAL(0, r.hopsAfterLock);
    TEST_ASSERT_EQUAL(0, r.leftNmeaAfterLock);
    TEST_ASSERT_TRUE(r.nmeaAtEnd);
  }
}

// Negative control: one pair per second leaves ~920 ms of silence after each
// burst. That is more than the 200 ms silence hop, and the first byte after
// the gap also trips the 500 ms "no valid GGA" rule (its window started right
// after the last GGA, a second ago), which hops again and clears the 2 s
// reference. So the radio never locks and never stops hopping, whether the
// bytes it hears at a wrong rate come out as junk or not at all.
static void test_one_second_period_keeps_hopping() {
  for (uint32_t seed = 1; seed <= 10; ++seed) {
    Scenario sc;
    sc.utcAtBootMs = kNoonMs;
    sc.periodMs = 1000;
    sc.seed = seed;
    sc.wrongBaudSilent = seed % 2 == 0;
    const Result r = run(sc);
    TEST_ASSERT_EQUAL(-1, r.lockMs);
    TEST_ASSERT_TRUE(r.hopsLast30s >= 30);  // at least one hop per second
    TEST_ASSERT_TRUE(r.validGga > 0);       // it does hear a GGA now and then
  }
}

// The 200 ms silence hop is also live AFTER the lock. One 500 ms hiccup in
// our output (e.g. the task starved) moves the radio off 9600; it then hears
// junk, needs 5 s without a valid GGA to fall back to AUTO, and has to come
// round the baud cycle and lock again: ~9 s without time data. Pauses of
// 200-400 ms may or may not trip it, depending on when the radio polls.
static void test_pause_after_lock_costs_a_relock() {
  for (uint32_t seed = 1; seed <= 10; ++seed) {
    Scenario sc;
    sc.utcAtBootMs = kNoonMs;
    sc.seed = seed;
    sc.pauseAtMs = 20000;
    sc.pauseMs = 500;
    const Result r = run(sc);
    TEST_ASSERT_TRUE(r.lockMs > 0 && r.lockMs < sc.pauseAtMs);
    TEST_ASSERT_TRUE(r.hopsAfterLock > 0);
    TEST_ASSERT_EQUAL(1, r.leftNmeaAfterLock);
    TEST_ASSERT_TRUE(r.relockMs > sc.pauseAtMs + 7000);  // 5 s + at least 2 s
    TEST_ASSERT_TRUE(r.relockMs < sc.pauseAtMs + 12000);
    TEST_ASSERT_TRUE(r.nmeaAtEnd);
  }
}

// A skipped pair (~120 ms of silence, under the 200 ms timeout) is harmless.
static void test_short_pause_after_lock_is_harmless() {
  for (uint32_t seed = 1; seed <= 10; ++seed) {
    Scenario sc;
    sc.utcAtBootMs = kNoonMs;
    sc.seed = seed;
    sc.pauseAtMs = 20000;
    sc.pauseMs = 100;  // one pair skipped: ~120 ms of silence
    const Result r = run(sc);
    TEST_ASSERT_TRUE(r.lockMs > 0);
    TEST_ASSERT_EQUAL(0, r.hopsAfterLock);
    TEST_ASSERT_EQUAL(0, r.leftNmeaAfterLock);
  }
}

// -------------------------------------------------------------- rtcAdjust --

static Scenario rtcScenario(int64_t errorS, int tzHours, int tzQuarters, uint32_t seed) {
  Scenario sc;
  sc.utcAtBootMs = kNoonMs + 1234;  // not on a second boundary
  sc.espStartMs = 0;                // powered together with the radio
  sc.espSyncMs = 5000;              // V for 5 s, then A
  sc.radioPollStartMs = 3000;
  sc.radioErrorS = errorS;
  sc.tzHours = tzHours;
  sc.tzQuarters = tzQuarters;
  sc.seed = seed;
  sc.durationMs = 300000;
  return sc;
}

static void assertCorrectedOnce(const Result& r) {
  TEST_ASSERT_EQUAL(1, r.rtc.corrections);
  // Not before the 60 s hold-off after boot, and in the first window.
  TEST_ASSERT_TRUE(r.rtc.firstCorrectionSimMs > 60000);
  TEST_ASSERT_TRUE(r.rtc.firstCorrectionSimMs <= 120000);
  // Set to UTC + time zone, whole seconds from a truncated hhmmss.ss and
  // read up to a couple of polls late: never ahead, at most ~1.5 s behind.
  TEST_ASSERT_TRUE(r.errorAfterFirstCorrectionMs <= 0);
  TEST_ASSERT_TRUE(r.errorAfterFirstCorrectionMs > -1500);
  TEST_ASSERT_TRUE(r.errorAtEndMs <= 0 && r.errorAtEndMs > -1500);
  // The windows kept coming (once per minute) but found nothing to fix.
  TEST_ASSERT_TRUE(r.rtc.windowsTaken >= 4);
}

static void test_rtc_60s_fast_fixed_after_holdoff_with_negative_zone() {
  for (uint32_t seed = 1; seed <= 5; ++seed) {
    const Result r = run(rtcScenario(+60, -3, -2, seed));  // UTC-03:30
    assertCorrectedOnce(r);
  }
}

static void test_rtc_one_hour_slow_fixed_with_positive_zone() {
  for (uint32_t seed = 1; seed <= 5; ++seed) {
    const Result r = run(rtcScenario(-3600, 5, 3, seed));  // UTC+05:45
    assertCorrectedOnce(r);
  }
}

// If the time zone were ignored (or applied the wrong way), a radio whose
// clock is right in local time would be "corrected" by hours. It must not be.
static void test_rtc_right_local_time_is_left_alone() {
  const Result r = run(rtcScenario(0, 9, 2, 7));  // UTC+09:30
  TEST_ASSERT_EQUAL(0, r.rtc.corrections);
  TEST_ASSERT_TRUE(r.rtc.windowsTaken >= 4);
}

// 15 s off is under the 20 s threshold: never corrected, however long.
static void test_rtc_15s_error_never_corrected() {
  for (int64_t err : {15, -15}) {
    Scenario sc = rtcScenario(err, 1, 0, 3);
    sc.durationMs = 600000;
    const Result r = run(sc);
    TEST_ASSERT_TRUE(r.rtc.calls > 1000);  // it kept getting RMC with A
    TEST_ASSERT_TRUE(r.rtc.windowsTaken >= 9);
    TEST_ASSERT_EQUAL(0, r.rtc.corrections);
    TEST_ASSERT_EQUAL(err * 1000, r.errorAtEndMs);
  }
}

// Boot at 23:58:40 UTC. The firmware sends V during the radio's skip minutes
// (23:59 and 00:00 UTC), so rtcAdjust is not even called then and its 60 s
// window is not used up: the correction lands at the first A at 00:01:00.
// Control: a GPS that sends A through those minutes makes the radio burn a
// window on each skipped call and correct only at ~00:01:40.
static void test_rtc_skip_minutes_around_midnight() {
  const int64_t bootUtcMs = (1749988800LL + 12 * 3600 - 80) * 1000;  // 2025-06-15 23:58:40
  Scenario sc = rtcScenario(+60, 2, 0, 11);
  sc.utcAtBootMs = bootUtcMs;
  const Result fw = run(sc);
  TEST_ASSERT_EQUAL(1, fw.rtc.corrections);
  TEST_ASSERT_TRUE(fw.rtc.firstCorrectionSimMs >= 140000);  // 00:01:00 UTC
  TEST_ASSERT_TRUE(fw.rtc.firstCorrectionSimMs < 140500);
  TEST_ASSERT_TRUE(fw.errorAfterFirstCorrectionMs <= 0 && fw.errorAfterFirstCorrectionMs > -1500);

  sc.forceActiveWhenSynced = true;
  const Result naive = run(sc);
  TEST_ASSERT_EQUAL(1, naive.rtc.corrections);
  TEST_ASSERT_TRUE(naive.rtc.firstCorrectionSimMs > 180000);  // 00:01:40 or later
  TEST_ASSERT_TRUE(naive.rtc.firstCorrectionSimMs < 181000);
  TEST_ASSERT_TRUE(naive.errorAfterFirstCorrectionMs <= 0 && naive.errorAfterFirstCorrectionMs > -1500);
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_lock_in_about_two_seconds_then_no_hops);
  RUN_TEST(test_late_stream_still_locks_and_then_holds);
  RUN_TEST(test_one_second_period_keeps_hopping);
  RUN_TEST(test_pause_after_lock_costs_a_relock);
  RUN_TEST(test_short_pause_after_lock_is_harmless);
  RUN_TEST(test_rtc_60s_fast_fixed_after_holdoff_with_negative_zone);
  RUN_TEST(test_rtc_one_hour_slow_fixed_with_positive_zone);
  RUN_TEST(test_rtc_right_local_time_is_left_alone);
  RUN_TEST(test_rtc_15s_error_never_corrected);
  RUN_TEST(test_rtc_skip_minutes_around_midnight);
  return UNITY_END();
}
