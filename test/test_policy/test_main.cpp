#include <unity.h>

#include <initializer_list>

#include "civil_time.h"
#include "button.h"
#include "portal_guard.h"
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
  TEST_ASSERT_TRUE(yearIsReportable(2024));  // the literal floor, whatever kMinValidYear says
  TEST_ASSERT_TRUE(yearIsReportable(2026));
  TEST_ASSERT_TRUE(yearIsReportable(2099));
  TEST_ASSERT_FALSE(yearIsReportable(2100));  // would wrap to "00" -> 2000
  TEST_ASSERT_TRUE(decideStatus(true, at(1970, 12, 0)) == FixStatus::Void);
  TEST_ASSERT_TRUE(decideStatus(true, at(2100, 12, 0)) == FixStatus::Void);
  // decideStatus itself at the floor, with literals (not kMinValidYear):
  // 2024 is the first year it may report, 2023 is not.
  TEST_ASSERT_TRUE(decideStatus(true, at(2024, 12, 0)) == FixStatus::Active);
  TEST_ASSERT_TRUE(decideStatus(true, at(2023, 12, 0)) == FixStatus::Void);
  TEST_ASSERT_TRUE(decideStatus(true, at(2099, 12, 0)) == FixStatus::Active);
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

// The boot sequence as main.cpp runs it, through the same library calls:
// beginBoot() at reset; if the boot survives the BOOT-button window (i.e. it
// gets as far as Wi-Fi), endQuickWindow() before any RF activity.
struct FakeNvs : BootStore {
  uint8_t boots = 0;
  int writes = 0;
  uint8_t loadCount() override { return boots; }
  void saveCount(uint8_t n) override {
    boots = n;
    ++writes;
  }
};

static bool boot(FakeNvs& nvs, const PowerCycleTrigger& trig, ResetKind why, bool reachesWifi) {
  const BootPlan p = beginBoot(nvs, trig, why);
  if (reachesWifi) endQuickWindow(nvs);
  return p.openPortal;
}

static void test_reset_kind_from_esp_reason() {
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kPowerOn) == ResetKind::PowerOn);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kBrownout) == ResetKind::Brownout);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kSoftware) == ResetKind::Software);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kPanic) == ResetKind::Panic);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kIntWdt) == ResetKind::Watchdog);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kTaskWdt) == ResetKind::Watchdog);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kWdt) == ResetKind::Watchdog);
  // Deep-sleep wake-ups aren't power-ups. Neither is kExternal, which the C3
  // never reports: its EN pin (the RESET button) gives a power-on reset.
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kExternal) == ResetKind::Other);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kDeepSleep) == ResetKind::Other);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kUnknown) == ResetKind::Other);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kSdio) == ResetKind::Other);
  TEST_ASSERT_TRUE(resetKindFromEspReason(99) == ResetKind::Other);
}

static void test_end_quick_window_spares_the_flash() {
  FakeNvs nvs;
  endQuickWindow(nvs);
  TEST_ASSERT_EQUAL(0, nvs.writes);  // already 0: no write
  nvs.boots = 2;
  endQuickWindow(nvs);
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  TEST_ASSERT_EQUAL(1, nvs.writes);
  // A count of 1 must be cleared too, or two later quick boots would open it.
  nvs.boots = 1;
  endQuickWindow(nvs);
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  TEST_ASSERT_EQUAL(2, nvs.writes);
}

static void test_begin_boot_writes_only_changes() {
  const PowerCycleTrigger trig(3);
  FakeNvs nvs;
  beginBoot(nvs, trig, ResetKind::Software);  // 0 stays 0
  TEST_ASSERT_EQUAL(0, nvs.writes);
  beginBoot(nvs, trig, ResetKind::PowerOn);  // 0 -> 1
  TEST_ASSERT_EQUAL_UINT8(1, nvs.boots);
  TEST_ASSERT_EQUAL(1, nvs.writes);
  beginBoot(nvs, trig, ResetKind::Panic);  // 1 -> 0
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  TEST_ASSERT_EQUAL(2, nvs.writes);
  beginBoot(nvs, trig, ResetKind::Watchdog);  // 0 stays 0
  TEST_ASSERT_EQUAL(2, nvs.writes);
}

// The BOOT button: held 100 ms, sampled every 10 ms. A single LOW sample (a
// glitch or contact bounce) must never count, whatever the timestamp parity.
static void test_debounce_ignores_a_glitch_at_any_time() {
  for (uint32_t t0 : {0u, 1u, 1000u, 1001u, 4294967290u, 4294967295u}) {
    ButtonDebouncer d(100);
    TEST_ASSERT_FALSE(d.update(true, t0));
    TEST_ASSERT_FALSE(d.update(false, t0 + 10));
    for (uint32_t k = 2; k < 40; ++k) TEST_ASSERT_FALSE(d.update(false, t0 + 10 * k));
  }
}

static void test_debounce_needs_100_ms_held() {
  for (uint32_t t0 : {0u, 7u, 1000u, 1001u, 4294967200u}) {  // the last one wraps
    ButtonDebouncer d(100);
    uint32_t t = t0;
    for (int k = 0; k < 10; ++k, t += 10) TEST_ASSERT_FALSE(d.update(true, t));  // 0..90 ms
    TEST_ASSERT_TRUE(d.update(true, t));                                        // 100 ms
    // Released and pressed again: the 100 ms start over.
    TEST_ASSERT_FALSE(d.update(false, t + 10));
    TEST_ASSERT_FALSE(d.update(true, t + 20));
    TEST_ASSERT_FALSE(d.update(true, t + 110));
    TEST_ASSERT_TRUE(d.update(true, t + 120));
  }
}

static void test_reset_reason_classification() {
  TEST_ASSERT_TRUE(countsAsPowerUp(ResetKind::PowerOn));
  TEST_ASSERT_TRUE(countsAsPowerUp(ResetKind::Brownout));  // a half-collapsed rail
  TEST_ASSERT_FALSE(countsAsPowerUp(ResetKind::Software));
  TEST_ASSERT_FALSE(countsAsPowerUp(ResetKind::Watchdog));
  TEST_ASSERT_FALSE(countsAsPowerUp(ResetKind::Panic));
  TEST_ASSERT_FALSE(countsAsPowerUp(ResetKind::Other));
}

static void test_three_quick_power_ups_open_the_portal_once() {
  const PowerCycleTrigger trig(3);
  FakeNvs nvs;
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::Brownout, false));  // the rail didn't fully drop
  TEST_ASSERT_TRUE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);  // cleared: the next quick boot starts over
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_EQUAL_UINT8(1, nvs.boots);
}

static void test_a_normal_boot_in_between_restarts_the_count() {
  const PowerCycleTrigger trig(3);
  FakeNvs nvs;
  boot(nvs, trig, ResetKind::PowerOn, false);
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, true));  // stayed on: count cleared
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_TRUE(boot(nvs, trig, ResetKind::PowerOn, false));
}

static void test_crashes_and_brownout_loops_never_open_the_portal() {
  const PowerCycleTrigger trig(3);
  FakeNvs nvs;
  // A crash or watchdog reset restarts the sequence.
  boot(nvs, trig, ResetKind::PowerOn, false);
  boot(nvs, trig, ResetKind::PowerOn, false);
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::Panic, false));
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  for (int i = 0; i < 10; ++i) TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::Watchdog, false));
  // A brownout loop caused by Wi-Fi current: every boot gets as far as Wi-Fi
  // (count cleared) before it browns out.
  for (int i = 0; i < 20; ++i) TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::Brownout, true));
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  // Corrupted storage doesn't open it either.
  nvs.boots = 200;
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_EQUAL_UINT8(1, nvs.boots);
}

// runPortal() ends in esp_restart(). That software reset must not count as a
// quick power-up, whatever the stored count, so the boot after it doesn't
// reopen the portal and goes on to sync.
static void test_the_reboot_after_the_portal_syncs_normally() {
  const PowerCycleTrigger trig(3);
  TEST_ASSERT_TRUE(resetKindFromEspReason(esp_reason::kSoftware) == ResetKind::Software);
  FakeNvs nvs;
  // Portal opened by three quick power-ups; Wi-Fi (the portal) then starts.
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_TRUE(boot(nvs, trig, ResetKind::PowerOn, true));
  for (int i = 0; i < 5; ++i) {  // the reboot, and a few more for good measure
    TEST_ASSERT_FALSE(boot(nvs, trig, resetKindFromEspReason(esp_reason::kSoftware), true));
    TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
  }
  // Even with a stale count one short of the threshold, it neither opens the
  // portal nor advances the count.
  nvs.boots = 2;
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::Software, false));
  TEST_ASSERT_EQUAL_UINT8(0, nvs.boots);
}

// The BOOT-button window runs on every boot but the firmware's own restarts
// (software reset: UAPPLY, a rollback, the portal's end): power-up, RESET
// (power-on on the C3), the USB port's reset (unknown), brownout, crashes.
static void test_boot_button_window_skipped_only_after_a_software_reset() {
  TEST_ASSERT_FALSE(bootButtonWindow(resetKindFromEspReason(esp_reason::kSoftware)));
  for (int why : {esp_reason::kUnknown, esp_reason::kPowerOn, esp_reason::kExternal, esp_reason::kPanic,
                  esp_reason::kIntWdt, esp_reason::kTaskWdt, esp_reason::kWdt, esp_reason::kDeepSleep,
                  esp_reason::kBrownout, esp_reason::kSdio, 99}) {
    TEST_ASSERT_TRUE_MESSAGE(bootButtonWindow(resetKindFromEspReason(why)), "a boot that keeps the window");
  }
  // Skipping it changes no gesture: a software reset never counts as a quick
  // power-up, so three quick power-ups still open the portal around one.
  const PowerCycleTrigger trig(3);
  FakeNvs nvs;
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_FALSE(boot(nvs, trig, ResetKind::PowerOn, false));
  TEST_ASSERT_TRUE(boot(nvs, trig, ResetKind::PowerOn, false));
}

// The portal must never serve WiFiManager's firmware upload, erase, restart
// or info pages (src/main.cpp ties this list to WiFiManager's own route names).
static void test_portal_blocks_upload_erase_restart_info() {
  for (const char* r : {"/update", "/u", "/erase", "/restart", "/info"}) {
    TEST_ASSERT_TRUE_MESSAGE(isBlockedPortalRoute(r), r);
  }
  TEST_ASSERT_EQUAL(5, kBlockedPortalRouteCount);
  static_assert(isBlockedPortalRoute("/update"), "usable at compile time");
}

static void test_portal_keeps_the_pages_it_needs() {
  // Root, Wi-Fi setup, save, exit, captive-portal probes: exact matches only.
  for (const char* r : {"/", "/wifi", "/0wifi", "/wifisave", "/exit", "/close", "/status", "/info/", "/param",
                        "/paramsave", "/generate_204", "/updates", "/update/", "/U", "", "/u/"}) {
    TEST_ASSERT_FALSE_MESSAGE(isBlockedPortalRoute(r), r);
  }
  TEST_ASSERT_TRUE(sameText(kAuditedWifiManagerVersion, "v2.0.17"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_unsynced_is_void);
  RUN_TEST(test_synced_normal_time_is_active);
  RUN_TEST(test_skip_minutes_match_edgetx);
  RUN_TEST(test_year_window);
  RUN_TEST(test_power_cycle_trigger);
  RUN_TEST(test_reset_reason_classification);
  RUN_TEST(test_reset_kind_from_esp_reason);
  RUN_TEST(test_end_quick_window_spares_the_flash);
  RUN_TEST(test_debounce_ignores_a_glitch_at_any_time);
  RUN_TEST(test_debounce_needs_100_ms_held);
  RUN_TEST(test_three_quick_power_ups_open_the_portal_once);
  RUN_TEST(test_a_normal_boot_in_between_restarts_the_count);
  RUN_TEST(test_crashes_and_brownout_loops_never_open_the_portal);
  RUN_TEST(test_the_reboot_after_the_portal_syncs_normally);
  RUN_TEST(test_boot_button_window_skipped_only_after_a_software_reset);
  RUN_TEST(test_begin_boot_writes_only_changes);
  RUN_TEST(test_portal_blocks_upload_erase_restart_info);
  RUN_TEST(test_portal_keeps_the_pages_it_needs);
  return UNITY_END();
}
