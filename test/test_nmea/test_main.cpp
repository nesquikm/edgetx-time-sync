#include <string.h>
#include <unity.h>

#include "../edgetx_model.h"
#include "civil_time.h"
#include "nmea.h"
#include "nmea_gap.h"
#include "sync_policy.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static UtcTime T(int y, int mo, int d, int h, int mi, int s, int ms = 0) {
  UtcTime t{};
  t.year = y;
  t.month = static_cast<uint8_t>(mo);
  t.day = static_cast<uint8_t>(d);
  t.hour = static_cast<uint8_t>(h);
  t.minute = static_cast<uint8_t>(mi);
  t.second = static_cast<uint8_t>(s);
  t.millis = static_cast<uint16_t>(ms);
  return t;
}

// Classic reference sentence (NMEA docs): checksum must come out as 0x47.
static void test_checksum_reference_sentence() {
  const char* body = "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,";
  TEST_ASSERT_EQUAL_HEX8(0x47, nmeaChecksum(body, strlen(body)));
}

static void test_checksum_empty_is_zero() { TEST_ASSERT_EQUAL_HEX8(0, nmeaChecksum("", 0)); }

static void test_finish_uses_uppercase_hex_and_crlf() {
  char buf[32] = "$GPTXT,Z";  // checksum: G^P^T^X^T^,^Z
  const size_t n = nmeaFinish(buf, sizeof buf);
  TEST_ASSERT_EQUAL(strlen(buf), n);
  TEST_ASSERT_EQUAL_CHAR('*', buf[n - 5]);
  TEST_ASSERT_EQUAL_CHAR('\r', buf[n - 2]);
  TEST_ASSERT_EQUAL_CHAR('\n', buf[n - 1]);
  for (size_t i = n - 4; i < n - 2; ++i) {
    TEST_ASSERT_TRUE((buf[i] >= '0' && buf[i] <= '9') || (buf[i] >= 'A' && buf[i] <= 'F'));
  }
  TEST_ASSERT_TRUE(parseLikeEdgeTx(buf).ok);
}

static void test_finish_rejects_small_buffer_and_missing_dollar() {
  char small[10] = "$GPABC";  // needs 6 + 5 + 1 = 12
  TEST_ASSERT_EQUAL(0, nmeaFinish(small, sizeof small));
  char nodollar[32] = "GPABC";
  TEST_ASSERT_EQUAL(0, nmeaFinish(nodollar, sizeof nodollar));
}

static void test_gga_exact_text() {
  char buf[kNmeaMaxSentence];
  const size_t n = buildGga(buf, sizeof buf, T(2025, 6, 15, 12, 34, 56, 250));
  TEST_ASSERT_TRUE(n > 0);
  // Body checked character by character; checksum verified by the model.
  TEST_ASSERT_EQUAL_STRING_LEN("$GPGGA,123456.25,,,,,0,00,,,M,,M,,*", buf, 35);
  TEST_ASSERT_EQUAL_STRING("$GPGGA,123456.25,,,,,0,00,,,M,,M,,*48\r\n", buf);  // XOR computed offline
  ParsedNmea p = parseLikeEdgeTx(buf);
  TEST_ASSERT_TRUE(p.ok);
  TEST_ASSERT_EQUAL_STRING("GGA", p.type);
  TEST_ASSERT_EQUAL(15u, p.fields.size());       // id + 14 standard GGA fields
  TEST_ASSERT_EQUAL_STRING("0", p.fields[6].c_str());  // fix quality 0: no position
  TEST_ASSERT_TRUE(p.fields[2].empty());
  TEST_ASSERT_TRUE(p.fields[4].empty());
}

static void test_rmc_active_exact_and_radio_reads_it() {
  char buf[kNmeaMaxSentence];
  const size_t n = buildRmc(buf, sizeof buf, T(2026, 3, 4, 17, 8, 9, 990), FixStatus::Active);
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_STRING_LEN("$GPRMC,170809.99,A,,,,,,,040326,,,A*", buf, 36);
  ParsedNmea p = parseLikeEdgeTx(buf);
  TEST_ASSERT_TRUE(p.ok);
  TEST_ASSERT_EQUAL_STRING("RMC", p.type);
  TEST_ASSERT_EQUAL(13u, p.fields.size());  // id + 12 fields (NMEA 2.3)
  RadioAdjust r = radioAdjustFromRmc(p);
  TEST_ASSERT_TRUE(r.called);
  TEST_ASSERT_TRUE(r.accepted);
  TEST_ASSERT_EQUAL(2026, r.year);
  TEST_ASSERT_EQUAL(3, r.mon);
  TEST_ASSERT_EQUAL(4, r.day);
  TEST_ASSERT_EQUAL(17, r.hour);
  TEST_ASSERT_EQUAL(8, r.min);
  TEST_ASSERT_EQUAL(9, r.sec);  // fraction is dropped, never rounded up
}

static void test_rmc_void_is_ignored_by_radio() {
  char buf[kNmeaMaxSentence];
  TEST_ASSERT_TRUE(buildRmc(buf, sizeof buf, T(2026, 3, 4, 17, 8, 9), FixStatus::Void) > 0);
  ParsedNmea p = parseLikeEdgeTx(buf);
  TEST_ASSERT_TRUE(p.ok);
  TEST_ASSERT_EQUAL_STRING("V", p.fields[2].c_str());
  TEST_ASSERT_EQUAL_STRING("N", p.fields[12].c_str());
  TEST_ASSERT_FALSE(radioAdjustFromRmc(p).called);
}

static void test_two_digit_year() {
  char buf[kNmeaMaxSentence];
  buildRmc(buf, sizeof buf, T(2000, 1, 2, 3, 4, 5), FixStatus::Active);
  TEST_ASSERT_EQUAL_STRING("020100", parseLikeEdgeTx(buf).fields[9].c_str());
  buildRmc(buf, sizeof buf, T(2009, 10, 31, 3, 4, 5), FixStatus::Active);
  TEST_ASSERT_EQUAL_STRING("311009", parseLikeEdgeTx(buf).fields[9].c_str());
  buildRmc(buf, sizeof buf, T(2099, 12, 31, 3, 4, 5), FixStatus::Active);
  TEST_ASSERT_EQUAL_STRING("311299", parseLikeEdgeTx(buf).fields[9].c_str());
  // The ends of the range the date code handles; both go out as V anyway.
  buildRmc(buf, sizeof buf, T(1970, 1, 1, 0, 0, 5), FixStatus::Void);
  TEST_ASSERT_EQUAL_STRING("010170", parseLikeEdgeTx(buf).fields[9].c_str());
  buildRmc(buf, sizeof buf, T(2100, 1, 1, 3, 4, 5), FixStatus::Void);
  TEST_ASSERT_EQUAL_STRING("010100", parseLikeEdgeTx(buf).fields[9].c_str());
}

// The 2070 trap: an unsynced ESP32 clock reads 1970. If that were sent with
// status A, EdgeTX would compute 2000 + 70 = 2070. The policy must say Void.
static void test_unsynced_1970_never_goes_out_active() {
  const UtcTime epoch = utcFromUnix(5);  // 1970-01-01 00:00:05, a few s after boot
  TEST_ASSERT_EQUAL(1970, epoch.year);
  const FixStatus st = decideStatus(false, epoch);
  TEST_ASSERT_TRUE(st == FixStatus::Void);
  // Even if a bug set "synced", the year guard still holds.
  TEST_ASSERT_TRUE(decideStatus(true, utcFromUnix(3600 * 12)) == FixStatus::Void);
  char buf[kNmeaMaxSentence];
  buildRmc(buf, sizeof buf, epoch, st);
  const ParsedNmea p = parseLikeEdgeTx(buf);
  TEST_ASSERT_TRUE(p.ok);  // ignored for its status, not for a parse error
  TEST_ASSERT_FALSE(radioAdjustFromRmc(p).called);
}

static void test_every_sentence_fits_nmea_limit_and_edgetx_buffers() {
  char buf[kNmeaMaxSentence];
  int calls = 0;
  // Walk a few days in 37 s steps, both statuses.
  for (int64_t s = 1767225600; s < 1767225600 + 3 * 86400; s += 37) {
    const UtcTime t = utcFromUnix(s, static_cast<uint16_t>(s % 1000));
    size_t n = buildGga(buf, sizeof buf, t);
    TEST_ASSERT_TRUE(n > 0 && n <= 82);
    TEST_ASSERT_TRUE(parseLikeEdgeTx(buf).ok);
    n = buildRmc(buf, sizeof buf, t, decideStatus(true, t));
    TEST_ASSERT_TRUE(n > 0 && n <= 82);
    ParsedNmea p = parseLikeEdgeTx(buf);
    TEST_ASSERT_TRUE(p.ok);
    RadioAdjust r = radioAdjustFromRmc(p);
    calls += r.called;
    if (r.called) {
      // Whatever we mark Active, the radio must accept and decode exactly.
      TEST_ASSERT_TRUE(r.accepted);
      TEST_ASSERT_EQUAL(t.year, r.year);
      TEST_ASSERT_EQUAL(t.month, r.mon);
      TEST_ASSERT_EQUAL(t.day, r.day);
      TEST_ASSERT_EQUAL(t.hour, r.hour);
      TEST_ASSERT_EQUAL(t.minute, r.min);
      TEST_ASSERT_EQUAL(t.second, r.sec);
    }
  }
  TEST_ASSERT_TRUE(calls > 1000);  // the loop above really checked Active sentences
}

static void test_builders_reject_bad_input_kill_list() {
  char buf[kNmeaMaxSentence];
  // A negative year still yields two digits (the policy marks it V anyway).
  TEST_ASSERT_TRUE(buildRmc(buf, sizeof buf, T(-1, 1, 1, 1, 2, 3), FixStatus::Void) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buf, ",010199,"));
  // nmeaFinish needs room for "*HH\r\n" AND the NUL: 6 + 5 + 1 = 12.
  char b11[11] = "$GPABC";
  TEST_ASSERT_EQUAL(0, nmeaFinish(b11, sizeof b11));
  char b12[12] = "$GPABC";
  TEST_ASSERT_EQUAL(11, nmeaFinish(b12, sizeof b12));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 1, 32, 1, 0, 0), FixStatus::Active));
}

// Zero month or day (a zeroed UtcTime): no date like ",000026," goes out.
static void test_rmc_rejects_zero_month_and_day() {
  char buf[kNmeaMaxSentence];
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 0, 1, 1, 0, 0), FixStatus::Active));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 0, 1, 1, 0, 0), FixStatus::Void));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 1, 0, 1, 0, 0), FixStatus::Void));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 0, 0, 1, 0, 0), FixStatus::Active));
  TEST_ASSERT_TRUE(buildRmc(buf, sizeof buf, T(2026, 1, 1, 1, 0, 0), FixStatus::Active) > 0);
}

static void test_builders_reject_bad_input() {
  char buf[kNmeaMaxSentence];
  TEST_ASSERT_EQUAL(0, buildGga(buf, 20, T(2026, 1, 1, 1, 1, 1)));  // too small
  TEST_ASSERT_EQUAL(0, buildRmc(buf, 30, T(2026, 1, 1, 1, 1, 1), FixStatus::Active));
  TEST_ASSERT_EQUAL(0, buildGga(buf, sizeof buf, T(2026, 1, 1, 24, 0, 0)));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 13, 1, 1, 0, 0), FixStatus::Active));
  TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, T(2026, 1, 0, 1, 0, 0), FixStatus::Active));
  TEST_ASSERT_EQUAL(0, buildGga(nullptr, 10, T(2026, 1, 1, 1, 1, 1)));
}

// Each time field on its own, just past and just at its limit, in both builders.
static void test_builders_reject_each_time_field() {
  char buf[kNmeaMaxSentence];
  const UtcTime bad[] = {T(2026, 1, 1, 24, 0, 0), T(2026, 1, 1, 0, 60, 0), T(2026, 1, 1, 0, 0, 60),
                         T(2026, 1, 1, 0, 0, 0, 1000)};
  for (const UtcTime& t : bad) {
    TEST_ASSERT_EQUAL(0, buildGga(buf, sizeof buf, t));
    TEST_ASSERT_EQUAL(0, buildRmc(buf, sizeof buf, t, FixStatus::Active));
  }
  const UtcTime edge = T(2026, 12, 31, 23, 59, 59, 999);
  TEST_ASSERT_TRUE(buildGga(buf, sizeof buf, edge) > 0);
  TEST_ASSERT_TRUE(buildRmc(buf, sizeof buf, edge, FixStatus::Active) > 0);
  TEST_ASSERT_EQUAL(0, buildRmc(buf, 0, edge, FixStatus::Active));
  TEST_ASSERT_EQUAL(0, buildGga(buf, 0, edge));
}

static void test_centiseconds_truncate() {
  char buf[kNmeaMaxSentence];
  buildGga(buf, sizeof buf, T(2026, 1, 1, 23, 58, 59, 999));
  TEST_ASSERT_EQUAL_STRING("235859.99", parseLikeEdgeTx(buf).fields[1].c_str());
  buildGga(buf, sizeof buf, T(2026, 1, 1, 0, 0, 0, 5));
  TEST_ASSERT_EQUAL_STRING("000000.00", parseLikeEdgeTx(buf).fields[1].c_str());
}

// Stream test: feed many GGA+RMC pairs, byte by byte, into the EdgeTX model.
static void test_stream_through_edgetx_model() {
  EdgeTxNmeaStream radio;
  char buf[kNmeaPairMax];
  const int64_t t0 = 1781000000;  // 2026-06-09, mid-day UTC
  // First 20 pairs before NTP sync (V), then 50 synced pairs (A), 10 Hz, as
  // the firmware's nmeaTask builds them.
  for (int i = 0; i < 70; ++i) {
    const bool synced = i >= 20;
    TEST_ASSERT_TRUE(buildNmeaPair(buf, sizeof buf, t0 + i / 10, static_cast<uint32_t>((i % 10) * 100000), synced) > 0);
    radio.feed(buf);
    TEST_ASSERT_EQUAL(0, radio.radioFix);  // never a (fake) GPS fix on screen
  }
  TEST_ASSERT_EQUAL(0, radio.checksumErrors);
  TEST_ASSERT_EQUAL(70, radio.validGgaFrames);  // every GGA counts toward the baud lock
  TEST_ASSERT_EQUAL(50, radio.rtcAdjustCalls);  // only the synced RMCs reach rtcAdjust
  const UtcTime last = utcFromUnix(t0 + 69 / 10);
  TEST_ASSERT_EQUAL(last.year, radio.lastYear);
  TEST_ASSERT_EQUAL(last.month, radio.lastMon);
  TEST_ASSERT_EQUAL(last.day, radio.lastDay);
  TEST_ASSERT_EQUAL(last.hour, radio.lastHour);
  TEST_ASSERT_EQUAL(last.minute, radio.lastMin);
  TEST_ASSERT_EQUAL(last.second, radio.lastSec);
}

// Garbage on the line (e.g. the ESP32 ROM boot log at another baud rate)
// must not stop the next sentences from being understood.
static void test_stream_recovers_after_noise() {
  EdgeTxNmeaStream radio;
  radio.feed("\x13\xF0garbage*ZZ\r\nESP-ROM:esp32c3\r\n$GPG*1\n");
  char buf[kNmeaMaxSentence];
  const UtcTime t = utcFromUnix(1781000000);
  buildGga(buf, sizeof buf, t);
  radio.feed(buf);
  buildRmc(buf, sizeof buf, t, FixStatus::Active);
  radio.feed(buf);
  TEST_ASSERT_EQUAL(1, radio.validGgaFrames);
  TEST_ASSERT_EQUAL(1, radio.rtcAdjustCalls);
}

// Timing budget at 9600 8N1 (10 bits per byte): the longest GGA+RMC pair must
// fit in the 100 ms period with room to spare, so the line is never silent for
// 200 ms (EdgeTX's baud-hop timeout) and is not saturated either.
static void test_pair_fits_10hz_at_9600() {
  char buf[kNmeaMaxSentence];
  const UtcTime t = T(2099, 12, 28, 23, 58, 59, 990);
  const size_t pair = buildGga(buf, sizeof buf, t) + buildRmc(buf, sizeof buf, t, FixStatus::Active);
  TEST_ASSERT_EQUAL(79u, pair);
  const double ms = pair * 10.0 * 1000.0 / 9600.0;
  TEST_ASSERT_TRUE(ms < 90.0);
}

static void test_nmea_pair_is_gga_then_rmc() {
  char pair[kNmeaPairMax];
  char g[kNmeaMaxSentence], r[kNmeaMaxSentence];
  const int64_t s = 1781000000;
  // 459999 us: a millisecond more or less would change the centiseconds.
  const UtcTime t = utcFromUnix(s, 459);
  const size_t n = buildNmeaPair(pair, sizeof pair, s, 459999, true);
  const size_t ng = buildGga(g, sizeof g, t);
  const size_t nr = buildRmc(r, sizeof r, t, FixStatus::Active);
  TEST_ASSERT_EQUAL(ng + nr, n);
  TEST_ASSERT_EQUAL(0, strncmp(pair, g, ng));
  TEST_ASSERT_EQUAL_STRING(r, pair + ng);
  // 460000 us: a millisecond less would change them the other way.
  char g460[kNmeaMaxSentence];
  buildNmeaPair(pair, sizeof pair, s, 460000, true);
  TEST_ASSERT_EQUAL(ng, buildGga(g460, sizeof g460, utcFromUnix(s, 460)));
  TEST_ASSERT_EQUAL(0, strncmp(pair, g460, ng));
  // Unsynced: status V; 1970 never goes out as A even if "synced".
  buildNmeaPair(pair, sizeof pair, s, 0, false);
  TEST_ASSERT_NOT_NULL(strstr(pair, ",V,"));
  buildNmeaPair(pair, sizeof pair, 12345, 0, true);
  TEST_ASSERT_NULL(strstr(pair, ",A,"));
  // Errors: no room, bad microseconds.
  TEST_ASSERT_EQUAL(0, buildNmeaPair(pair, 60, s, 0, true));
  TEST_ASSERT_EQUAL(0, buildNmeaPair(pair, sizeof pair, s, 1000000, true));
  TEST_ASSERT_EQUAL(0, buildNmeaPair(nullptr, sizeof pair, s, 0, true));
  // Tiny buffers: nothing, room for GGA only, one byte short of the pair
  // (the NUL needs a byte too), then just enough.
  char small[kNmeaPairMax];
  TEST_ASSERT_EQUAL(0, buildNmeaPair(small, 0, s, 459999, true));
  TEST_ASSERT_EQUAL(0, buildNmeaPair(small, 1, s, 459999, true));
  TEST_ASSERT_EQUAL(0, buildNmeaPair(small, ng + 1, s, 459999, true));
  TEST_ASSERT_EQUAL(0, buildNmeaPair(small, ng + nr, s, 459999, true));
  TEST_ASSERT_EQUAL(ng + nr, buildNmeaPair(small, ng + nr + 1, s, 459999, true));
  TEST_ASSERT_EQUAL(0, strncmp(small, g, ng));
  TEST_ASSERT_EQUAL_STRING(r, small + ng);
}


// The NMEA task's pause meter (nmea_gap.h): the longest gap since restart(),
// the gap that ends after restart() included; gaps over kNmeaQuietGapMs
// counted; wrap-safe.
static void test_gap_meter() {
  tsync::NmeaGapMeter g;
  TEST_ASSERT_EQUAL_UINT32(0, g.longest());
  uint32_t t = 0xFFFFF000u;
  for (int i = 0; i < 50; ++i, t += 100) g.pair(t);  // across the wrap
  TEST_ASSERT_EQUAL_UINT32(100, g.longest());
  TEST_ASSERT_EQUAL_UINT32(0, g.quietCount());
  g.restart();
  TEST_ASSERT_EQUAL_UINT32(0, g.longest());  // until the task's next pair
  t += 250;                                  // held off: under the limit
  g.pair(t);
  TEST_ASSERT_EQUAL_UINT32(350, g.longest());
  TEST_ASSERT_EQUAL_UINT32(1, g.quietCount());  // 350 > 280: the line idled ~270 ms
  TEST_ASSERT_EQUAL_UINT32(350, g.quietLast());
  t += 100;
  g.pair(t);
  t += tsync::kNmeaQuietGapMs;  // exactly the limit: not quiet
  g.pair(t);
  TEST_ASSERT_EQUAL_UINT32(1, g.quietCount());
  TEST_ASSERT_EQUAL_UINT32(350, g.longest());
  g.restart();
  t += 100;
  g.pair(t);
  TEST_ASSERT_EQUAL_UINT32(100, g.longest());
  TEST_ASSERT_TRUE(g.pairs() == 54);
  // The limit is ~200 ms of idle line after a pair's airtime.
  TEST_ASSERT_TRUE(tsync::kNmeaQuietGapMs >= 200 + tsync::kNmeaPairAirMs - 5);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_checksum_reference_sentence);
  RUN_TEST(test_checksum_empty_is_zero);
  RUN_TEST(test_finish_uses_uppercase_hex_and_crlf);
  RUN_TEST(test_finish_rejects_small_buffer_and_missing_dollar);
  RUN_TEST(test_gga_exact_text);
  RUN_TEST(test_rmc_active_exact_and_radio_reads_it);
  RUN_TEST(test_rmc_void_is_ignored_by_radio);
  RUN_TEST(test_two_digit_year);
  RUN_TEST(test_unsynced_1970_never_goes_out_active);
  RUN_TEST(test_every_sentence_fits_nmea_limit_and_edgetx_buffers);
  RUN_TEST(test_builders_reject_bad_input);
  RUN_TEST(test_builders_reject_bad_input_kill_list);
  RUN_TEST(test_rmc_rejects_zero_month_and_day);
  RUN_TEST(test_nmea_pair_is_gga_then_rmc);
  RUN_TEST(test_builders_reject_each_time_field);
  RUN_TEST(test_centiseconds_truncate);
  RUN_TEST(test_stream_through_edgetx_model);
  RUN_TEST(test_stream_recovers_after_noise);
  RUN_TEST(test_pair_fits_10hz_at_9600);
  RUN_TEST(test_gap_meter);
  return UNITY_END();
}
