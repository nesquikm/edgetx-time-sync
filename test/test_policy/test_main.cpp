#include <unity.h>

#include "civil_time.h"
#include "power_cycle_trigger.h"
#include "sync_policy.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static UtcTime at(int y, int h, int mi, int s = 30) {
  UtcTime t{};
  t.year = y;
  t.month = 6;
  t.day = 15;
  t.hour = static_cast<uint8_t>(h);
  t.minute = static_cast<uint8_t>(mi);
  t.second = static_cast<uint8_t>(s);
  return t;
}

static void test_unsynced_is_void() {
  TEST_ASSERT_TRUE(decideStatus(false, at(2026, 12, 0)) == FixStatus::Void);
}

static void test_synced_normal_time_is_active() {
  TEST_ASSERT_TRUE(decideStatus(true, at(2026, 12, 0)) == FixStatus::Active);
}

static void test_skip_minutes_match_edgetx() {
  // rtcAdjust() skips hour 0 minute 0 and hour 23 minute 59 (any second).
  TEST_ASSERT_TRUE(inRadioSkipMinute(at(2026, 0, 0, 0)));
  TEST_ASSERT_TRUE(inRadioSkipMinute(at(2026, 0, 0, 59)));
  TEST_ASSERT_TRUE(inRadioSkipMinute(at(2026, 23, 59, 0)));
  TEST_ASSERT_TRUE(inRadioSkipMinute(at(2026, 23, 59, 59)));
  // Neighbours are fine.
  TEST_ASSERT_FALSE(inRadioSkipMinute(at(2026, 0, 1, 0)));
  TEST_ASSERT_FALSE(inRadioSkipMinute(at(2026, 23, 58, 59)));
  TEST_ASSERT_FALSE(inRadioSkipMinute(at(2026, 12, 0, 0)));
  TEST_ASSERT_FALSE(inRadioSkipMinute(at(2026, 0, 59, 0)));
  TEST_ASSERT_FALSE(inRadioSkipMinute(at(2026, 23, 0, 0)));
  // And the status follows.
  TEST_ASSERT_TRUE(decideStatus(true, at(2026, 0, 0)) == FixStatus::Void);
  TEST_ASSERT_TRUE(decideStatus(true, at(2026, 23, 59)) == FixStatus::Void);
  TEST_ASSERT_TRUE(decideStatus(true, at(2026, 0, 1)) == FixStatus::Active);
  TEST_ASSERT_TRUE(decideStatus(true, at(2026, 23, 58)) == FixStatus::Active);
}

static void test_year_window() {
  TEST_ASSERT_FALSE(yearIsReportable(1970));
  TEST_ASSERT_FALSE(yearIsReportable(2023));
  TEST_ASSERT_TRUE(yearIsReportable(kMinValidYear));
  TEST_ASSERT_TRUE(yearIsReportable(2026));
  TEST_ASSERT_TRUE(yearIsReportable(2099));
  TEST_ASSERT_FALSE(yearIsReportable(2100));  // would wrap to "00" -> 2000
  TEST_ASSERT_TRUE(decideStatus(true, at(1970, 12, 0)) == FixStatus::Void);
  TEST_ASSERT_TRUE(decideStatus(true, at(2100, 12, 0)) == FixStatus::Void);
}

static void test_power_cycle_trigger() {
  PowerCycleTrigger trig(3);
  uint8_t n = trig.onBoot(0);
  TEST_ASSERT_EQUAL_UINT8(1, n);
  TEST_ASSERT_FALSE(trig.shouldOpenPortal(n));
  n = trig.onBoot(n);
  TEST_ASSERT_FALSE(trig.shouldOpenPortal(n));
  n = trig.onBoot(n);
  TEST_ASSERT_EQUAL_UINT8(3, n);
  TEST_ASSERT_TRUE(trig.shouldOpenPortal(n));
  // Garbage / stale counts restart instead of re-triggering forever.
  TEST_ASSERT_EQUAL_UINT8(1, trig.onBoot(3));
  TEST_ASSERT_EQUAL_UINT8(1, trig.onBoot(255));
  // Threshold is never below 2 (a single boot must not open the portal).
  PowerCycleTrigger one(1);
  TEST_ASSERT_EQUAL_UINT8(2, one.threshold());
  TEST_ASSERT_FALSE(one.shouldOpenPortal(one.onBoot(0)));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_unsynced_is_void);
  RUN_TEST(test_synced_normal_time_is_active);
  RUN_TEST(test_skip_minutes_match_edgetx);
  RUN_TEST(test_year_window);
  RUN_TEST(test_power_cycle_trigger);
  return UNITY_END();
}
