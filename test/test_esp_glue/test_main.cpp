// esp_glue.h: the link scan's verdict and the NTP server STATUS names.
#include <stdint.h>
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
  RUN_TEST(test_usb_log_kick);
  RUN_TEST(test_ring_fill);
  return UNITY_END();
}
