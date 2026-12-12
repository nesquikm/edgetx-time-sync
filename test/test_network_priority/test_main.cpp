// Which networks to try and in which order (network_priority.h): the priority
// list (portal networks first, then built-in ones, deduplicated, invalid
// built-ins dropped) and the scan candidates (priority order kept regardless
// of signal, the strongest access point per SSID, hidden networks ignored).
#include <unity.h>

#include <string>

#include "network_priority.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static const size_t kCap = 16;

static size_t build(const NetworkList& portal, const NetworkRef* b, size_t bn, PriorityNetwork* out,
                    size_t cap = kCap) {
  return buildPriorityList(portal, b, bn, out, cap);
}

// --- buildPriorityList ---

static void test_portal_then_builtin_order() {
  NetworkList portal;
  portal.save("p1", "portalpass1");
  portal.save("p2", "");
  const NetworkRef b[] = {{"b1", "builtinpass1"}, {"b2", "builtinpass2"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(4, build(portal, b, 2, out));
  TEST_ASSERT_EQUAL_STRING("p1", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("p2", out[1].ssid);
  TEST_ASSERT_EQUAL_STRING("b1", out[2].ssid);
  TEST_ASSERT_EQUAL_STRING("b2", out[3].ssid);
  TEST_ASSERT_TRUE(out[0].fromPortal);
  TEST_ASSERT_TRUE(out[1].fromPortal);
  TEST_ASSERT_FALSE(out[2].fromPortal);
  TEST_ASSERT_FALSE(out[3].fromPortal);
  TEST_ASSERT_EQUAL_STRING("portalpass1", out[0].pass);
  TEST_ASSERT_EQUAL_STRING("builtinpass2", out[3].pass);
}

static void test_portal_order_follows_moves() {
  NetworkList portal;
  portal.save("a", "");
  portal.save("b", "");
  portal.save("c", "");
  portal.moveUp(2);
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(3, build(portal, nullptr, 0, out));
  TEST_ASSERT_EQUAL_STRING("a", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("c", out[1].ssid);
  TEST_ASSERT_EQUAL_STRING("b", out[2].ssid);
}

static void test_same_ssid_in_portal_and_builtin() {
  NetworkList portal;
  portal.save("visitor", "visitorpass");
  portal.save("home", "portal-home-pass");
  const NetworkRef b[] = {{"home", "builtin-home-pass"}, {"work", "workpassword"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(3, build(portal, b, 2, out));
  TEST_ASSERT_EQUAL_STRING("visitor", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("home", out[1].ssid);
  TEST_ASSERT_EQUAL_STRING("portal-home-pass", out[1].pass);
  TEST_ASSERT_TRUE(out[1].fromPortal);
  TEST_ASSERT_EQUAL_STRING("work", out[2].ssid);
}

static void test_portal_open_overrides_builtin_password() {
  NetworkList portal;
  portal.save("home", "");
  const NetworkRef b[] = {{"home", "builtin-home-pass"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(1, build(portal, b, 1, out));
  TEST_ASSERT_NULL(out[0].pass);
  TEST_ASSERT_TRUE(out[0].fromPortal);
}

static void test_builtin_duplicate_dropped() {
  NetworkList portal;
  const NetworkRef b[] = {{"home", "firstpassword"}, {"work", "workpassword"}, {"home", "secondpassword"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(2, build(portal, b, 3, out));
  TEST_ASSERT_EQUAL_STRING("home", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("firstpassword", out[0].pass);
  TEST_ASSERT_EQUAL_STRING("work", out[1].ssid);
}

static void test_ssid_match_is_bytewise() {
  NetworkList portal;
  portal.save("Home", "portalpassword");
  const NetworkRef b[] = {{"home", "builtinpassword"}, {"Home ", "builtinpassword"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(3, build(portal, b, 2, out));
}

static void test_empty_and_null_builtins_skipped() {
  NetworkList portal;
  const NetworkRef b[] = {{"", "placeholder"}, {nullptr, nullptr}, {"real", "realpassword"}, {"", ""}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(1, build(portal, b, 4, out));
  TEST_ASSERT_EQUAL_STRING("real", out[0].ssid);
  TEST_ASSERT_FALSE(invalidBuiltIn(b[0]));
  TEST_ASSERT_FALSE(invalidBuiltIn(b[1]));
  TEST_ASSERT_FALSE(invalidBuiltIn(b[3]));
}

static void test_invalid_builtins_dropped_and_flagged() {
  const std::string ssid32(32, 's');
  const std::string nonhex64(64, 'z');
  NetworkList portal;
  const NetworkRef b[] = {{ssid32.c_str(), "goodpassword"},
                          {"short", "1234567"},
                          {"nonhex", nonhex64.c_str()},
                          {"good", "goodpassword"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(1, build(portal, b, 4, out));
  TEST_ASSERT_EQUAL_STRING("good", out[0].ssid);
  TEST_ASSERT_TRUE(invalidBuiltIn(b[0]));
  TEST_ASSERT_TRUE(invalidBuiltIn(b[1]));
  TEST_ASSERT_TRUE(invalidBuiltIn(b[2]));
  TEST_ASSERT_FALSE(invalidBuiltIn(b[3]));
}

static void test_invalid_builtin_does_not_block_later_duplicate() {
  // A dropped entry must not take the SSID's place.
  NetworkList portal;
  const NetworkRef b[] = {{"home", "short"}, {"home", "goodpassword"}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(1, build(portal, b, 2, out));
  TEST_ASSERT_EQUAL_STRING("goodpassword", out[0].pass);
}

static void test_open_builtins_pass_nullptr() {
  NetworkList portal;
  const NetworkRef b[] = {{"open1", nullptr}, {"open2", ""}};
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(2, build(portal, b, 2, out));
  TEST_ASSERT_NULL(out[0].pass);
  TEST_ASSERT_NULL(out[1].pass);
  TEST_ASSERT_FALSE(invalidBuiltIn(b[0]));
  TEST_ASSERT_FALSE(invalidBuiltIn(b[1]));
}

static void test_build_cap_honoured() {
  NetworkList portal;
  portal.save("p1", "");
  portal.save("p2", "");
  const NetworkRef b[] = {{"b1", ""}, {"b2", ""}};
  PriorityNetwork out[4];
  // Canaries past the cap must stay untouched.
  out[1].ssid = "canary";
  out[3].ssid = "canary";
  TEST_ASSERT_EQUAL_UINT32(1, build(portal, b, 2, out, 1));
  TEST_ASSERT_EQUAL_STRING("p1", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("canary", out[1].ssid);
  TEST_ASSERT_EQUAL_UINT32(3, build(portal, b, 2, out, 3));
  TEST_ASSERT_EQUAL_STRING("b1", out[2].ssid);
  TEST_ASSERT_EQUAL_STRING("canary", out[3].ssid);
  TEST_ASSERT_EQUAL_UINT32(0, build(portal, b, 2, out, 0));
}

static void test_build_empty_inputs() {
  NetworkList portal;
  PriorityNetwork out[kCap];
  TEST_ASSERT_EQUAL_UINT32(0, build(portal, nullptr, 0, out));
  TEST_ASSERT_EQUAL_UINT32(0, build(portal, nullptr, 5, out));  // null array, nonzero count
  const NetworkRef b[] = {{"x", ""}};
  TEST_ASSERT_EQUAL_UINT32(0, build(portal, b, 0, out));
}

// --- selectCandidates ---

static PriorityNetwork pn(const char* s) { return PriorityNetwork{s, nullptr, false}; }

static void test_not_in_scan_skipped() {
  const PriorityNetwork prio[] = {pn("home"), pn("work"), pn("phone")};
  const ScanEntry scan[] = {{"phone", -60}, {"neighbour", -40}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(1, selectCandidates(prio, 3, scan, 2, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(2, out[0].network);
  TEST_ASSERT_EQUAL_UINT8(0, out[0].scan);
}

static void test_min_rssi_boundary() {
  const PriorityNetwork prio[] = {pn("weak"), pn("edge"), pn("ok")};
  const ScanEntry scan[] = {{"weak", -81}, {"edge", -80}, {"ok", -50}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(2, selectCandidates(prio, 3, scan, 3, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(1, out[0].network);  // equal to minRssi: kept
  TEST_ASSERT_EQUAL_UINT8(1, out[0].scan);
  TEST_ASSERT_EQUAL_UINT8(2, out[1].network);
}

static void test_priority_order_beats_signal() {
  // The phone hotspot is right next to the receiver, home is far away: home
  // is still tried first.
  const PriorityNetwork prio[] = {pn("home"), pn("hotspot")};
  const ScanEntry scan[] = {{"hotspot", -20}, {"home", -78}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(2, selectCandidates(prio, 2, scan, 2, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(0, out[0].network);
  TEST_ASSERT_EQUAL_UINT8(1, out[0].scan);
  TEST_ASSERT_EQUAL_UINT8(1, out[1].network);
  TEST_ASSERT_EQUAL_UINT8(0, out[1].scan);
}

static void test_strongest_bssid_per_ssid() {
  const PriorityNetwork prio[] = {pn("mesh")};
  const ScanEntry scan[] = {{"mesh", -70}, {"other", -10}, {"mesh", -45}, {"mesh", -60}, {"mesh", -90}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(1, selectCandidates(prio, 1, scan, 5, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(0, out[0].network);
  TEST_ASSERT_EQUAL_UINT8(2, out[0].scan);
}

static void test_strongest_ignores_below_min() {
  // Only the AP at or above the floor counts, even if listed first.
  const PriorityNetwork prio[] = {pn("mesh")};
  const ScanEntry scan[] = {{"mesh", -95}, {"mesh", -79}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(1, selectCandidates(prio, 1, scan, 2, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(1, out[0].scan);
}

static void test_equal_rssi_picks_first() {
  const PriorityNetwork prio[] = {pn("mesh")};
  const ScanEntry scan[] = {{"mesh", -50}, {"mesh", -50}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(1, selectCandidates(prio, 1, scan, 2, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(0, out[0].scan);
}

static void test_hidden_never_matches() {
  // A priority entry can't be empty (validation), but a hidden AP must never
  // match anything, and a null SSID in the scan must not crash.
  const PriorityNetwork prio[] = {pn(""), pn("home")};
  const ScanEntry scan[] = {{"", -10}, {nullptr, -10}, {"home", -60}};
  Candidate out[8];
  TEST_ASSERT_EQUAL_UINT32(1, selectCandidates(prio, 2, scan, 3, -80, out, 8));
  TEST_ASSERT_EQUAL_UINT8(1, out[0].network);
  TEST_ASSERT_EQUAL_UINT8(2, out[0].scan);
}

static void test_candidate_cap_honoured() {
  const PriorityNetwork prio[] = {pn("a"), pn("b"), pn("c")};
  const ScanEntry scan[] = {{"c", -30}, {"b", -30}, {"a", -30}};
  Candidate out[3];
  out[2].network = 0xEE;
  TEST_ASSERT_EQUAL_UINT32(2, selectCandidates(prio, 3, scan, 3, -80, out, 2));
  TEST_ASSERT_EQUAL_UINT8(0, out[0].network);
  TEST_ASSERT_EQUAL_UINT8(2, out[0].scan);
  TEST_ASSERT_EQUAL_UINT8(1, out[1].network);
  TEST_ASSERT_EQUAL_UINT8(0xEE, out[2].network);
  TEST_ASSERT_EQUAL_UINT32(0, selectCandidates(prio, 3, scan, 3, -80, out, 0));
}

static void test_candidates_empty_inputs() {
  const PriorityNetwork prio[] = {pn("a")};
  const ScanEntry scan[] = {{"a", -30}};
  Candidate out[2];
  TEST_ASSERT_EQUAL_UINT32(0, selectCandidates(prio, 0, scan, 1, -80, out, 2));
  TEST_ASSERT_EQUAL_UINT32(0, selectCandidates(prio, 1, scan, 0, -80, out, 2));
  TEST_ASSERT_EQUAL_UINT32(0, selectCandidates(nullptr, 0, nullptr, 0, -80, out, 2));
}

static void test_end_to_end() {
  NetworkList portal;
  portal.save("home", "portal-home-pass");
  portal.save("visitor", "visitorpass");
  const NetworkRef b[] = {{"hotspot", "hotspotpass"}, {"home", "old-home-pass"}};
  PriorityNetwork prio[kCap];
  const size_t n = build(portal, b, 2, prio);
  TEST_ASSERT_EQUAL_UINT32(3, n);
  const ScanEntry scan[] = {{"hotspot", -25}, {"visitor", -85}, {"home", -70}, {"home", -65}};
  Candidate c[kCap];
  TEST_ASSERT_EQUAL_UINT32(2, selectCandidates(prio, n, scan, 4, -80, c, kCap));
  TEST_ASSERT_EQUAL_STRING("home", prio[c[0].network].ssid);
  TEST_ASSERT_EQUAL_STRING("portal-home-pass", prio[c[0].network].pass);
  TEST_ASSERT_EQUAL_UINT8(3, c[0].scan);
  TEST_ASSERT_EQUAL_STRING("hotspot", prio[c[1].network].ssid);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_portal_then_builtin_order);
  RUN_TEST(test_portal_order_follows_moves);
  RUN_TEST(test_same_ssid_in_portal_and_builtin);
  RUN_TEST(test_portal_open_overrides_builtin_password);
  RUN_TEST(test_builtin_duplicate_dropped);
  RUN_TEST(test_ssid_match_is_bytewise);
  RUN_TEST(test_empty_and_null_builtins_skipped);
  RUN_TEST(test_invalid_builtins_dropped_and_flagged);
  RUN_TEST(test_invalid_builtin_does_not_block_later_duplicate);
  RUN_TEST(test_open_builtins_pass_nullptr);
  RUN_TEST(test_build_cap_honoured);
  RUN_TEST(test_build_empty_inputs);
  RUN_TEST(test_not_in_scan_skipped);
  RUN_TEST(test_min_rssi_boundary);
  RUN_TEST(test_priority_order_beats_signal);
  RUN_TEST(test_strongest_bssid_per_ssid);
  RUN_TEST(test_strongest_ignores_below_min);
  RUN_TEST(test_equal_rssi_picks_first);
  RUN_TEST(test_hidden_never_matches);
  RUN_TEST(test_candidate_cap_honoured);
  RUN_TEST(test_candidates_empty_inputs);
  RUN_TEST(test_end_to_end);
  return UNITY_END();
}
