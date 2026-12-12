// The BOOT button gesture after power-up (boot_gesture.h), with the firmware's
// parameters (3 s window, 100 ms press, 50 ms release debounce, 10 s wipe):
// NoPress / Portal / Wipe at their exact edges, contact bounce, latching,
// held(), and all of it again with millis() wrapping around 0xFFFFFFFF.
#include <unity.h>

#include <stdio.h>

#include "boot_gesture.h"

using namespace tsync;
using R = BootGesture::Result;

void setUp() {}
void tearDown() {}

static const uint32_t kWindow = 3000, kPress = 100, kRelease = 50, kWipe = 10000;
static const uint32_t kStarts[] = {0u, 1000u, 0xFFFFFFFFu - 1500u, 0xFFFFFFFFu - 9000u, 0xFFFFFFFFu - 5u, 0xFFFFFFFFu};

// Where a failing assertion was: the start and the offset from it.
static uint32_t g_start = 0, g_off = 0;
static char g_msg[64];
static const char* ctx() {
  snprintf(g_msg, sizeof g_msg, "start=0x%08X off=%u", static_cast<unsigned>(g_start), static_cast<unsigned>(g_off));
  return g_msg;
}

static BootGesture make(uint32_t start) {
  g_start = start;
  return BootGesture(start, kWindow, kPress, kRelease, kWipe);
}

// One sample at start + off.
static R at(BootGesture& g, uint32_t off, bool pressed) {
  g_off = off;
  return g.update(pressed, g_start + off);
}

static void expect(BootGesture& g, uint32_t off, bool pressed, R want) {
  const R r = at(g, off, pressed);
  TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(want), static_cast<int>(r), ctx());
}

// Samples every 10 ms in [from, to), all expected to be Waiting.
static void waitFor(BootGesture& g, uint32_t from, uint32_t to, bool pressed) {
  for (uint32_t t = from; t < to; t += 10) expect(g, t, pressed, R::Waiting);
}

static void heldIs(const BootGesture& g, bool want) { TEST_ASSERT_EQUAL_MESSAGE(want, g.held(), ctx()); }

// --- scenarios, each run from every start ---

static void noPressAtWindowEnd(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, kWindow, false);
  expect(g, 2999, false, R::Waiting);
  expect(g, 3000, false, R::NoPress);
}

static void noPressWithSparseSamples(uint32_t s) {
  BootGesture g = make(s);
  expect(g, 0, false, R::Waiting);
  expect(g, 2999, false, R::Waiting);
  expect(g, 4500, false, R::NoPress);
}

static void shortPressThenPortal(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 500, false);
  expect(g, 500, true, R::Waiting);
  heldIs(g, false);
  waitFor(g, 510, 600, true);
  heldIs(g, false);  // 90 ms: not registered yet
  expect(g, 600, true, R::Waiting);
  heldIs(g, true);  // 100 ms: registered
  expect(g, 610, false, R::Waiting);
  heldIs(g, false);
  waitFor(g, 620, 660, false);
  expect(g, 659, false, R::Waiting);
  expect(g, 660, false, R::Portal);  // 50 ms after the release
}

static void pressTooShortNotRegistered(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 500, false);
  waitFor(g, 500, 600, true);  // 500..590: 90 ms
  waitFor(g, 600, kWindow, false);
  heldIs(g, false);
  expect(g, 3000, false, R::NoPress);
}

static void bounceBeforeRegistrationRestarts(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 500, 560, true);  // 500..550
  expect(g, 560, false, R::Waiting);
  waitFor(g, 570, 670, true);  // a new press from 570
  heldIs(g, false);
  expect(g, 670, true, R::Waiting);
  heldIs(g, true);
}

static void pressRegisteredJustBeforeWindowEnd(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 2850, false);
  waitFor(g, 2850, 2950, true);
  expect(g, 2950, true, R::Waiting);  // registered at 2950 < 3000
  heldIs(g, true);
  expect(g, 3000, true, R::Waiting);  // not NoPress
  waitFor(g, 3010, 5000, true);
  heldIs(g, true);
  expect(g, 5000, false, R::Waiting);
  expect(g, 5050, false, R::Portal);
}

static void pressRegisteredAtWindowEnd(uint32_t s) {
  // Registration on the very sample that ends the window still counts (the
  // press check runs first).
  BootGesture g = make(s);
  waitFor(g, 2900, 3000, true);
  expect(g, 3000, true, R::Waiting);
  heldIs(g, true);
  // One sample too late: NoPress.
  BootGesture h = make(s);
  waitFor(h, 2910, 3000, true);
  expect(h, 3000, true, R::NoPress);
}

static void heldTenSecondsWipes(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 500, false);
  waitFor(g, 500, 10500, true);
  heldIs(g, true);
  expect(g, 10499, true, R::Waiting);
  expect(g, 10500, true, R::Wipe);  // exactly 10 s from the press start
  heldIs(g, false);
}

static void wipeWithSparseSamples(uint32_t s) {
  BootGesture g = make(s);
  expect(g, 500, true, R::Waiting);
  expect(g, 600, true, R::Waiting);
  expect(g, 9000, true, R::Waiting);
  expect(g, 12000, true, R::Wipe);
}

static void releaseBounceDoesntCancelWipe(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 500, 5000, true);
  waitFor(g, 5000, 5040, false);  // 40 ms open: bounce
  heldIs(g, false);
  waitFor(g, 5040, 10500, true);
  heldIs(g, true);
  expect(g, 10500, true, R::Wipe);
}

static void bounceAcrossTheWipeMoment(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 500, 10490, true);
  expect(g, 10490, false, R::Waiting);
  expect(g, 10500, false, R::Waiting);  // released at 9.99 s, debounce running
  expect(g, 10510, true, R::Wipe);      // it was a bounce: still the wipe
}

static void releaseAt999IsPortal(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 500, 10490, true);
  waitFor(g, 10490, 10540, false);  // released at 9.99 s, through the 10 s mark
  expect(g, 10540, false, R::Portal);
}

static void releasedLongerThanDebounceIsPortal(uint32_t s) {
  // Released for releaseMs in the middle of the hold: Portal, and pressing
  // again afterwards changes nothing.
  BootGesture g = make(s);
  waitFor(g, 500, 5000, true);
  waitFor(g, 5000, 5050, false);
  expect(g, 5050, false, R::Portal);
  expect(g, 5060, true, R::Portal);
}

static void resultsLatch(uint32_t s) {
  BootGesture a = make(s);
  waitFor(a, 0, 3000, false);
  expect(a, 3000, false, R::NoPress);
  for (uint32_t t = 3010; t < 15000; t += 10) expect(a, t, true, R::NoPress);
  heldIs(a, false);

  BootGesture b = make(s);
  waitFor(b, 500, 700, true);
  waitFor(b, 700, 750, false);
  expect(b, 750, false, R::Portal);
  for (uint32_t t = 760; t < 15000; t += 10) expect(b, t, true, R::Portal);
  heldIs(b, false);

  BootGesture c = make(s);
  waitFor(c, 500, 10500, true);
  expect(c, 10500, true, R::Wipe);
  for (uint32_t t = 10510; t < 12000; t += 10) expect(c, t, (t / 10) % 2 == 0, R::Wipe);
  heldIs(c, false);
}

static void heldLifecycle(uint32_t s) {
  BootGesture g = make(s);
  heldIs(g, false);
  expect(g, 0, false, R::Waiting);
  heldIs(g, false);
  waitFor(g, 100, 200, true);
  heldIs(g, false);  // down, not registered
  expect(g, 200, true, R::Waiting);
  heldIs(g, true);
  expect(g, 210, false, R::Waiting);
  heldIs(g, false);  // releasing
  expect(g, 220, true, R::Waiting);
  heldIs(g, true);  // the bounce is over
  waitFor(g, 230, 10100, true);
  heldIs(g, true);
  expect(g, 10100, true, R::Wipe);
  heldIs(g, false);
}

static void lateRegisteredPressWipesTenSecondsAfterItsStart(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 2900, false);
  waitFor(g, 2900, 12900, true);  // well past the window: still Waiting
  expect(g, 12899, true, R::Waiting);
  expect(g, 12900, true, R::Wipe);
}

static void pressFromTheFirstSample(uint32_t s) {
  BootGesture g = make(s);
  waitFor(g, 0, 100, true);
  expect(g, 100, true, R::Waiting);
  heldIs(g, true);
  waitFor(g, 110, 10000, true);
  expect(g, 10000, true, R::Wipe);
}

static void releaseJustAfterWipeMomentIsWipe(uint32_t s) {
  // The 10 s sample was missed; the first one after it shows a release that
  // began after the 10 s mark: Wipe.
  BootGesture g = make(s);
  waitFor(g, 500, 10000, true);
  expect(g, 10495, true, R::Waiting);
  expect(g, 10505, false, R::Wipe);  // held at least until 10500: no debounce wait needed
}

static void forEachStart(void (*f)(uint32_t)) {
  for (uint32_t s : kStarts) f(s);
}

static void test_no_press_exactly_at_window_end() { forEachStart(noPressAtWindowEnd); }
static void test_no_press_with_sparse_samples() { forEachStart(noPressWithSparseSamples); }
static void test_short_press_then_portal() { forEachStart(shortPressThenPortal); }
static void test_press_too_short_not_registered() { forEachStart(pressTooShortNotRegistered); }
static void test_bounce_before_registration_restarts() { forEachStart(bounceBeforeRegistrationRestarts); }
static void test_press_registered_just_before_window_end() { forEachStart(pressRegisteredJustBeforeWindowEnd); }
static void test_press_registered_at_window_end() { forEachStart(pressRegisteredAtWindowEnd); }
static void test_held_ten_seconds_wipes() { forEachStart(heldTenSecondsWipes); }
static void test_wipe_with_sparse_samples() { forEachStart(wipeWithSparseSamples); }
static void test_release_bounce_doesnt_cancel_wipe() { forEachStart(releaseBounceDoesntCancelWipe); }
static void test_bounce_across_the_wipe_moment() { forEachStart(bounceAcrossTheWipeMoment); }
static void test_release_at_9_99_s_is_portal() { forEachStart(releaseAt999IsPortal); }
static void test_release_longer_than_debounce_is_portal() { forEachStart(releasedLongerThanDebounceIsPortal); }
static void test_results_latch() { forEachStart(resultsLatch); }
static void test_held_lifecycle() { forEachStart(heldLifecycle); }
static void test_late_press_wipes_ten_seconds_after_its_start() {
  forEachStart(lateRegisteredPressWipesTenSecondsAfterItsStart);
}
static void test_press_from_the_first_sample() { forEachStart(pressFromTheFirstSample); }
static void test_release_after_the_wipe_moment_is_wipe() { forEachStart(releaseJustAfterWipeMomentIsWipe); }

// The first released sample lands exactly wipeMs after the press began: the
// button was held the whole 10 s, so it is a Wipe.
static void test_release_seen_exactly_at_the_wipe_time_is_wipe() {
  for (uint32_t s : kStarts) {
    BootGesture g = make(s);
    expect(g, 0, true, R::Waiting);
    expect(g, 100, true, R::Waiting);  // registered
    expect(g, kWipe, false, R::Wipe);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_no_press_exactly_at_window_end);
  RUN_TEST(test_no_press_with_sparse_samples);
  RUN_TEST(test_short_press_then_portal);
  RUN_TEST(test_press_too_short_not_registered);
  RUN_TEST(test_bounce_before_registration_restarts);
  RUN_TEST(test_press_registered_just_before_window_end);
  RUN_TEST(test_press_registered_at_window_end);
  RUN_TEST(test_held_ten_seconds_wipes);
  RUN_TEST(test_wipe_with_sparse_samples);
  RUN_TEST(test_release_bounce_doesnt_cancel_wipe);
  RUN_TEST(test_bounce_across_the_wipe_moment);
  RUN_TEST(test_release_at_9_99_s_is_portal);
  RUN_TEST(test_release_longer_than_debounce_is_portal);
  RUN_TEST(test_results_latch);
  RUN_TEST(test_held_lifecycle);
  RUN_TEST(test_late_press_wipes_ten_seconds_after_its_start);
  RUN_TEST(test_press_from_the_first_sample);
  RUN_TEST(test_release_after_the_wipe_moment_is_wipe);
  RUN_TEST(test_release_seen_exactly_at_the_wipe_time_is_wipe);
  return UNITY_END();
}
