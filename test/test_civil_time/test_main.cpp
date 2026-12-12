#include <unity.h>

#include "civil_time.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static void assertUtc(int64_t unixSecs, int y, int mo, int d, int h, int mi, int s) {
  const UtcTime t = utcFromUnix(unixSecs);
  TEST_ASSERT_EQUAL_INT32(y, t.year);
  TEST_ASSERT_EQUAL_UINT8(mo, t.month);
  TEST_ASSERT_EQUAL_UINT8(d, t.day);
  TEST_ASSERT_EQUAL_UINT8(h, t.hour);
  TEST_ASSERT_EQUAL_UINT8(mi, t.minute);
  TEST_ASSERT_EQUAL_UINT8(s, t.second);
  TEST_ASSERT_EQUAL_INT64(unixSecs, unixFromUtc(t));
}

static void test_epoch() { assertUtc(0, 1970, 1, 1, 0, 0, 0); }

static void test_known_instants() {
  assertUtc(951782400, 2000, 2, 29, 0, 0, 0);      // leap day of a /400 year
  assertUtc(1709251199, 2024, 2, 29, 23, 59, 59);  // last second of a leap day
  assertUtc(1709251200, 2024, 3, 1, 0, 0, 0);
  assertUtc(1767225599, 2025, 12, 31, 23, 59, 59); // year rollover
  assertUtc(1767225600, 2026, 1, 1, 0, 0, 0);
  assertUtc(2147483647, 2038, 1, 19, 3, 14, 7);    // 32-bit time_t limit
  assertUtc(2147483648LL, 2038, 1, 19, 3, 14, 8);  // and past it
  assertUtc(4102444799LL, 2099, 12, 31, 23, 59, 59);
  assertUtc(4102444800LL, 2100, 1, 1, 0, 0, 0);
  assertUtc(4107542400LL, 2100, 3, 1, 0, 0, 0);    // 2100 is not a leap year
}

static void test_negative_times() {
  assertUtc(-1, 1969, 12, 31, 23, 59, 59);
  assertUtc(-86400, 1969, 12, 31, 0, 0, 0);
}

static void test_leap_rules() {
  TEST_ASSERT_TRUE(isLeapYear(2000));
  TEST_ASSERT_TRUE(isLeapYear(2024));
  TEST_ASSERT_TRUE(isLeapYear(2028));
  TEST_ASSERT_FALSE(isLeapYear(1900));
  TEST_ASSERT_FALSE(isLeapYear(2026));
  TEST_ASSERT_FALSE(isLeapYear(2100));
  TEST_ASSERT_FALSE(isLeapYear(2200));
  TEST_ASSERT_TRUE(isLeapYear(2400));
  TEST_ASSERT_EQUAL_UINT8(29, daysInMonth(2024, 2));
  TEST_ASSERT_EQUAL_UINT8(28, daysInMonth(2026, 2));
  TEST_ASSERT_EQUAL_UINT8(28, daysInMonth(2100, 2));
  TEST_ASSERT_EQUAL_UINT8(31, daysInMonth(2026, 12));
  TEST_ASSERT_EQUAL_UINT8(30, daysInMonth(2026, 11));
  TEST_ASSERT_EQUAL_UINT8(0, daysInMonth(2026, 13));
  TEST_ASSERT_EQUAL_UINT8(0, daysInMonth(2026, 0));
}

// Walk every day from 1970 to 2100 at a midday second and at the last second
// of the day: fields stay in range, days advance by exactly one, and the round
// trip is exact.
static void test_exhaustive_days() {
  UtcTime prev = utcFromUnix(-86400 + 43200);
  for (int64_t day = 0; day < 47482; ++day) {  // 1970-01-01 .. 2099-12-31
    const UtcTime t = utcFromUnix(day * 86400 + 43200);
    TEST_ASSERT_TRUE(t.month >= 1 && t.month <= 12);
    TEST_ASSERT_TRUE(t.day >= 1 && t.day <= daysInMonth(t.year, t.month));
    TEST_ASSERT_EQUAL_UINT8(12, t.hour);
    if (t.day == 1) {
      TEST_ASSERT_EQUAL_UINT8(daysInMonth(prev.year, prev.month), prev.day);
    } else {
      TEST_ASSERT_EQUAL_UINT8(prev.day + 1, t.day);
    }
    TEST_ASSERT_EQUAL_INT64(day * 86400 + 43200, unixFromUtc(t));
    const UtcTime last = utcFromUnix(day * 86400 + 86399);
    TEST_ASSERT_EQUAL_UINT8(23, last.hour);
    TEST_ASSERT_EQUAL_UINT8(59, last.minute);
    TEST_ASSERT_EQUAL_UINT8(59, last.second);
    TEST_ASSERT_EQUAL_UINT8(t.day, last.day);
    prev = t;
  }
  TEST_ASSERT_EQUAL_INT32(2099, prev.year);
  TEST_ASSERT_EQUAL_UINT8(12, prev.month);
  TEST_ASSERT_EQUAL_UINT8(31, prev.day);
}

static void test_millis_clamped() {
  TEST_ASSERT_EQUAL_UINT16(999, utcFromUnix(0, 1500).millis);
  TEST_ASSERT_EQUAL_UINT16(123, utcFromUnix(0, 123).millis);
  TEST_ASSERT_EQUAL_UINT16(999, utcFromUnix(0, 999).millis);
  TEST_ASSERT_EQUAL_UINT16(999, utcFromUnix(0, 1000).millis);
  TEST_ASSERT_EQUAL_UINT16(999, utcFromUnix(0, 65535).millis);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_epoch);
  RUN_TEST(test_known_instants);
  RUN_TEST(test_negative_times);
  RUN_TEST(test_leap_rules);
  RUN_TEST(test_exhaustive_days);
  RUN_TEST(test_millis_clamped);
  return UNITY_END();
}
