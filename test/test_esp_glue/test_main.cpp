// esp_glue.h: the link scan's verdict and the NTP server STATUS names.
#include <stdint.h>
#include <unity.h>

#include "esp_glue.h"

using tsync::ScanPoll;
using tsync::pollScan;

void setUp() {}
void tearDown() {}

constexpr uint32_t kMax = 10000;  // src/main.cpp kLinkScanMaxMs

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

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_scan_done_after_the_cores_6s_counts);
  RUN_TEST(test_scan_own_limit);
  RUN_TEST(test_scan_dropped_fails_at_once);
  RUN_TEST(test_scan_millis_wrap);
  RUN_TEST(test_answered_server);
  RUN_TEST(test_server_kept_across_stop_and_failed_attempts);
  return UNITY_END();
}
