// The setup portal's own pages (portal_html.h): htmlEscape against markup and
// XSS payloads, the strict parsing of the network page's POST actions, and
// that every rendered page escapes SSIDs and shows only what it should.
#include <unity.h>

#include <string.h>

#include <memory>
#include <string>
#include <vector>

#include "portal_html.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

static size_t count(const std::string& s, const char* sub) {
  size_t n = 0;
  for (size_t p = s.find(sub); p != std::string::npos; p = s.find(sub, p + 1)) ++n;
  return n;
}

// The network rows: each "<div class='n'>...</div>".
static std::vector<std::string> rows(const std::string& page) {
  std::vector<std::string> r;
  const std::string open = "<div class='n'>";
  for (size_t p = page.find(open); p != std::string::npos; p = page.find(open, p + 1)) {
    const size_t e = page.find("</div>", p);
    TEST_ASSERT_TRUE(e != std::string::npos);
    r.push_back(page.substr(p, e - p));
  }
  return r;
}

static NetAction act(const char* a, const char* i) {
  return parseNetAction(a, a ? strlen(a) : 0, i, i ? strlen(i) : 0);
}

static bool invalid(const NetAction& n) { return n.kind == NetAction::Kind::Invalid; }

// --- the SSID as hex ---

static void test_hex_encode() {
  TEST_ASSERT_EQUAL_STRING("486f6d65", hexEncode("Home", 4).c_str());
  TEST_ASSERT_EQUAL_STRING("00ff7f80", hexEncode("\x00\xff\x7f\x80", 4).c_str());
  TEST_ASSERT_EQUAL_STRING("", hexEncode("", 0).c_str());
  TEST_ASSERT_EQUAL_STRING("", hexEncode(nullptr, 3).c_str());
}

static bool decodes(const char* hex, const char* want) {
  char out[kSsidMaxLen + 1];
  memset(out, 'x', sizeof out);
  const bool ok = decodeSsidHex(hex, strlen(hex), out, sizeof out);
  if (want == nullptr) return !ok && out[0] == 0;
  return ok && strcmp(out, want) == 0;
}

static void test_hex_decode_roundtrip() {
  // Not UTF-8 (a lone Latin-1 byte, a broken sequence): exactly these bytes.
  const char* names[] = {"Home", "caf\xe9", "\xc3(", "\xff\xfe\x01", "'<&>\"", "a"};
  for (const char* n : names) {
    const std::string h = hexEncode(n, strlen(n));
    TEST_ASSERT_TRUE_MESSAGE(decodes(h.c_str(), n), h.c_str());
  }
  const std::string s31(31, '\xa5');
  TEST_ASSERT_TRUE(decodes(hexEncode(s31.c_str(), 31).c_str(), s31.c_str()));
  TEST_ASSERT_TRUE(decodes("486F6D65", "Home"));  // upper case too
  TEST_ASSERT_TRUE(decodes("486f6D65", "Home"));
}

static void test_hex_decode_refuses() {
  TEST_ASSERT_TRUE(decodes("", nullptr));
  TEST_ASSERT_TRUE(decodes("4", nullptr));
  TEST_ASSERT_TRUE(decodes("486", nullptr));
  TEST_ASSERT_TRUE(decodes("48g6", nullptr));
  TEST_ASSERT_TRUE(decodes("g8", nullptr));
  TEST_ASSERT_TRUE(decodes("4 ", nullptr));
  TEST_ASSERT_TRUE(decodes("4800", nullptr));  // a NUL byte
  TEST_ASSERT_TRUE(decodes("0048", nullptr));
  TEST_ASSERT_TRUE(decodes("4810", "H\x10"));
  TEST_ASSERT_TRUE(decodes("0148", "\x01H"));
  const std::string s32 = hexEncode(std::string(32, 'a').c_str(), 32);
  TEST_ASSERT_TRUE(decodes(s32.c_str(), nullptr));
  char small[kSsidMaxLen];
  TEST_ASSERT_FALSE(decodeSsidHex("48", 2, small, sizeof small));
  TEST_ASSERT_FALSE(decodeSsidHex("48", 2, nullptr, 40));
  char out[kSsidMaxLen + 1];
  TEST_ASSERT_FALSE(decodeSsidHex(nullptr, 2, out, sizeof out));
  // The length given counts, not the NUL.
  TEST_ASSERT_TRUE(decodeSsidHex("486f6d65", 4, out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("Ho", out);
}

// --- the Host check ---

static bool hostOk(const char* h, const char* ip = "192.168.4.1", uint16_t port = 80) {
  return portalHostAllowed(h, h ? strlen(h) : 0, ip, port);
}

static void test_host_check_accepts_the_portal() {
  TEST_ASSERT_TRUE(hostOk("192.168.4.1"));
  TEST_ASSERT_TRUE(hostOk("192.168.4.1:80"));
  TEST_ASSERT_TRUE(hostOk("10.0.0.1:8080", "10.0.0.1", 8080));
  TEST_ASSERT_TRUE(hostOk("10.0.0.1:65535", "10.0.0.1", 65535));
}

static void test_host_check_refuses_others() {
  TEST_ASSERT_FALSE(hostOk(nullptr));
  TEST_ASSERT_FALSE(hostOk(""));
  TEST_ASSERT_FALSE(hostOk("evil.example"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1.evil.example"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.10"));
  TEST_ASSERT_FALSE(hostOk("192.168.4."));
  TEST_ASSERT_FALSE(hostOk("x192.168.4.1"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:81"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:080"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:8"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:800"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:8a"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:80 "));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1;80"));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:65616", "192.168.4.1", 80));  // 80 + 65536
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:100000", "192.168.4.1", 34464));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1", "", 80));
  TEST_ASSERT_FALSE(hostOk("192.168.4.1", nullptr, 80));
  // The length given is what counts: a NUL inside never matches.
  TEST_ASSERT_FALSE(portalHostAllowed("192.168.4.1\0x", 13, "192.168.4.1", 80));
  TEST_ASSERT_FALSE(portalHostAllowed("192.168.4.1", 10, "192.168.4.1", 80));
  // A bare ":" is no port, not port 0.
  TEST_ASSERT_FALSE(hostOk("192.168.4.1:", "192.168.4.1", 0));
  TEST_ASSERT_TRUE(hostOk("192.168.4.1:1", "192.168.4.1", 1));
  // Never reads past hostLen (AddressSanitizer: a heap copy of exactly that size).
  std::unique_ptr<char[]> shortHost(new char[10]);
  memcpy(shortHost.get(), "192.168.4.", 10);
  TEST_ASSERT_FALSE(portalHostAllowed(shortHost.get(), 10, "192.168.4.1", 80));
}

// --- result texts ---

static void test_networks_page_locked_list() {
  NetworkList empty;
  const std::string p = renderNetworksBody(empty, nullptr, 0, true, true);
  TEST_ASSERT_TRUE(has(p, "newer firmware"));
  TEST_ASSERT_TRUE(has(p, "value='forgetall'"));
  TEST_ASSERT_FALSE(has(p, "(none saved in the portal)"));
  const std::string q = renderNetworksBody(empty, nullptr, 0, true, false);
  TEST_ASSERT_FALSE(has(q, "newer firmware"));
  TEST_ASSERT_FALSE(has(q, "value='forgetall'"));
  // Open first-setup access point: said, but no button that changes anything.
  const std::string r = renderNetworksBody(empty, nullptr, 0, false, true);
  TEST_ASSERT_TRUE(has(r, "newer firmware"));
  TEST_ASSERT_FALSE(has(r, "POST"));
  TEST_ASSERT_EQUAL_UINT32(1, count(r, "<button"));
  TEST_ASSERT_FALSE(has(renderNetworksBody(empty, nullptr, 0, false, false), "newer firmware"));
}

// First setup with a full list: the page says how to get out of it.
static void test_networks_page_full_first_setup() {
  NetworkList full;
  for (size_t i = 0; i < kPortalMaxNetworks; ++i) full.save(("n" + std::to_string(i)).c_str(), "password1");
  TEST_ASSERT_TRUE(has(renderNetworksBody(full, nullptr, 0, false), "TimeSync tool"));
  TEST_ASSERT_FALSE(has(renderNetworksBody(full, nullptr, 0, true), "TimeSync tool"));
  full.forget(0);
  TEST_ASSERT_FALSE(has(renderNetworksBody(full, nullptr, 0, false), "TimeSync tool"));
}

static void test_result_text_locked_list() {
  TEST_ASSERT_TRUE(has(portalResultText(NetResult::Unavailable, true), "newer firmware"));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::Unavailable), portalResultText(NetResult::Unavailable, false));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::ListFull), portalResultText(NetResult::ListFull, true));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::ListFull), portalResultText(NetResult::ListFull, false, false));
  TEST_ASSERT_TRUE(has(portalResultText(NetResult::ListFull, false, true), "TimeSync tool"));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::Unavailable), portalResultText(NetResult::Unavailable, false, true));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::Ok), portalResultText(NetResult::Ok, true));
}

// --- htmlEscape ---

static void test_escape_each_special() {
  TEST_ASSERT_EQUAL_STRING("&amp;", htmlEscape("&").c_str());
  TEST_ASSERT_EQUAL_STRING("&lt;", htmlEscape("<").c_str());
  TEST_ASSERT_EQUAL_STRING("&gt;", htmlEscape(">").c_str());
  TEST_ASSERT_EQUAL_STRING("&quot;", htmlEscape("\"").c_str());
  TEST_ASSERT_EQUAL_STRING("&#39;", htmlEscape("'").c_str());
  TEST_ASSERT_EQUAL_STRING("plain SSID_1-2.3", htmlEscape("plain SSID_1-2.3").c_str());
  TEST_ASSERT_EQUAL_STRING("", htmlEscape("").c_str());
}

static void test_escape_xss_payloads() {
  TEST_ASSERT_EQUAL_STRING("&lt;script&gt;alert(1)&lt;/script&gt;", htmlEscape("<script>alert(1)</script>").c_str());
  TEST_ASSERT_EQUAL_STRING("&#39;&gt;&lt;img src=x onerror=alert(1)&gt;",
                           htmlEscape("'><img src=x onerror=alert(1)>").c_str());
  TEST_ASSERT_EQUAL_STRING("&quot; onmouseover=&quot;x", htmlEscape("\" onmouseover=\"x").c_str());
}

static void test_escape_double_escapes() {
  // Entities in the input are text, not markup: & is escaped again.
  TEST_ASSERT_EQUAL_STRING("&amp;lt;", htmlEscape("&lt;").c_str());
  TEST_ASSERT_EQUAL_STRING("&amp;amp;", htmlEscape("&amp;").c_str());
  TEST_ASSERT_EQUAL_STRING("&amp;#39;", htmlEscape("&#39;").c_str());
}

static void test_escape_nul_and_null() {
  const char s[] = {'a', 0, '<', 0, 'b'};
  TEST_ASSERT_EQUAL_STRING("a&lt;b", htmlEscape(s, sizeof s).c_str());
  TEST_ASSERT_EQUAL_UINT32(6, htmlEscape(s, sizeof s).size());
  TEST_ASSERT_EQUAL_STRING("", htmlEscape(nullptr).c_str());
  TEST_ASSERT_EQUAL_STRING("", htmlEscape(nullptr, 5).c_str());
  // len limits what is read.
  TEST_ASSERT_EQUAL_STRING("ab", htmlEscape("abc", 2).c_str());
}

static void test_escape_high_bytes_kept() {
  // UTF-8 SSIDs pass through unchanged.
  TEST_ASSERT_EQUAL_STRING("caf\xc3\xa9 &amp; bar", htmlEscape("caf\xc3\xa9 & bar").c_str());
}

// --- parseNetAction ---

static void test_action_words() {
  NetAction a = act("up", "3");
  TEST_ASSERT_TRUE(a.kind == NetAction::Kind::Up);
  TEST_ASSERT_EQUAL_UINT32(3, a.index);
  a = act("down", "0");
  TEST_ASSERT_TRUE(a.kind == NetAction::Kind::Down);
  TEST_ASSERT_EQUAL_UINT32(0, a.index);
  a = act("forget", "4");
  TEST_ASSERT_TRUE(a.kind == NetAction::Kind::Forget);
  TEST_ASSERT_EQUAL_UINT32(4, a.index);
  TEST_ASSERT_TRUE(act("forgetall", nullptr).kind == NetAction::Kind::ForgetAll);
}

static void test_action_words_exact_only() {
  for (const char* w : {"Up", "UP", "DOWN", "Forget", "ForgetAll", "upp", "u", "up ", " up", "do", "downn", "forge",
                        "forgetal", "forgetalll", "forget all", "", "x"}) {
    TEST_ASSERT_TRUE_MESSAGE(invalid(act(w, "1")), w);
  }
  TEST_ASSERT_TRUE(invalid(act(nullptr, "1")));
  TEST_ASSERT_TRUE(invalid(parseNetAction(nullptr, 2, "1", 1)));
}

static void test_action_embedded_nul() {
  TEST_ASSERT_TRUE(invalid(parseNetAction("up\0", 3, "1", 1)));
  TEST_ASSERT_TRUE(invalid(parseNetAction("forget\0all", 10, "1", 1)));
  // alen shorter than the text: "upx" read as 2 bytes is "up".
  TEST_ASSERT_TRUE(parseNetAction("upx", 2, "1", 1).kind == NetAction::Kind::Up);
}

static void test_forgetall_ignores_index() {
  for (const char* i : {"", "0", "1", "99", "100", "-1", "abc", "01"}) {
    TEST_ASSERT_TRUE_MESSAGE(act("forgetall", i).kind == NetAction::Kind::ForgetAll, i);
  }
  TEST_ASSERT_TRUE(act("forgetall", nullptr).kind == NetAction::Kind::ForgetAll);
}

static void test_index_valid_range() {
  for (size_t v = 0; v <= 99; ++v) {
    const std::string s = std::to_string(v);
    const NetAction a = act("forget", s.c_str());
    TEST_ASSERT_TRUE_MESSAGE(a.kind == NetAction::Kind::Forget, s.c_str());
    TEST_ASSERT_EQUAL_UINT32(v, a.index);
  }
}

static void test_index_rejected() {
  for (const char* i : {"00", "01", "09", "100", "999", "-1", "+1", " 1", "1 ", "a", "1a", "", "0x1", "1.0"}) {
    TEST_ASSERT_TRUE_MESSAGE(invalid(act("up", i)), i);
    TEST_ASSERT_TRUE_MESSAGE(invalid(act("down", i)), i);
    TEST_ASSERT_TRUE_MESSAGE(invalid(act("forget", i)), i);
  }
  TEST_ASSERT_TRUE(invalid(act("up", nullptr)));
  TEST_ASSERT_TRUE(invalid(parseNetAction("up", 2, nullptr, 1)));
}

static void test_index_embedded_nul() {
  TEST_ASSERT_TRUE(invalid(parseNetAction("up", 2, "1\0", 2)));
  TEST_ASSERT_TRUE(invalid(parseNetAction("up", 2, "\0" "1", 2)));
  TEST_ASSERT_TRUE(invalid(parseNetAction("up", 2, "\0", 1)));
}

static void test_invalid_index_is_zeroed() {
  const NetAction a = act("forget", "abc");
  TEST_ASSERT_TRUE(invalid(a));
  TEST_ASSERT_EQUAL_UINT32(0, a.index);
}

// --- renderNetworksBody ---

static const char kHostile1[] = "'><script>alert(1)</script>";  // 27 bytes
static const char kHostile2[] = "\" onmouseover=\"x";

static void assertNoHostileRaw(const std::string& p) {
  TEST_ASSERT_FALSE(has(p, "<script"));
  TEST_ASSERT_FALSE(has(p, "</script"));
  TEST_ASSERT_FALSE(has(p, kHostile1));
  TEST_ASSERT_FALSE(has(p, kHostile2));
  TEST_ASSERT_FALSE(has(p, "\" onmouseover"));
  TEST_ASSERT_FALSE(has(p, "<img"));
  TEST_ASSERT_FALSE(has(p, "onerror=alert(1)>"));
}

static void test_networks_body_escapes_hostile_ssids() {
  NetworkList l;
  TEST_ASSERT_TRUE(l.save(kHostile1, "") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save(kHostile2, "password") == NetworkList::SaveResult::Added);
  const NetworkRef b[] = {{"<img src=x onerror=alert(1)>", "password"}, {"a&b", nullptr}};
  const std::string p = renderNetworksBody(l, b, 2, true);
  assertNoHostileRaw(p);
  const char* e1 = "&#39;&gt;&lt;script&gt;alert(1)&lt;/script&gt;";
  const char* e2 = "&quot; onmouseover=&quot;x";
  // In the visible text; the hidden field of each row carries it as hex.
  TEST_ASSERT_EQUAL_UINT32(1, count(p, e1));
  TEST_ASSERT_EQUAL_UINT32(1, count(p, e2));
  TEST_ASSERT_TRUE(has(p, (std::string("name='h' value='") + hexEncode(kHostile1, strlen(kHostile1)) + "'").c_str()));
  TEST_ASSERT_TRUE(has(p, (std::string("name='h' value='") + hexEncode(kHostile2, strlen(kHostile2)) + "'").c_str()));
  TEST_ASSERT_TRUE(has(p, "<li>&lt;img src=x onerror=alert(1)&gt;</li>"));
  TEST_ASSERT_TRUE(has(p, "<li>a&amp;b</li>"));
  // Every ' and " left in the page is our own: the same page with harmless
  // names has exactly as many.
  NetworkList plain;
  plain.save("one", "");
  plain.save("two", "password");
  const NetworkRef pb[] = {{"three", "password"}, {"four", nullptr}};
  const std::string q = renderNetworksBody(plain, pb, 2, true);
  TEST_ASSERT_EQUAL_UINT32(count(q, "\""), count(p, "\""));
  TEST_ASSERT_EQUAL_UINT32(count(q, "'"), count(p, "'"));
  TEST_ASSERT_EQUAL_UINT32(count(q, "<"), count(p, "<"));
  TEST_ASSERT_EQUAL_UINT32(count(q, ">"), count(p, ">"));
}

static void test_networks_body_not_editable() {
  NetworkList l;
  l.save("secret-home", "password");
  l.save(kHostile1, "");
  const NetworkRef b[] = {{"builtin-net", "password"}};
  const std::string p = renderNetworksBody(l, b, 1, false);
  TEST_ASSERT_FALSE(has(p, "secret-home"));
  TEST_ASSERT_FALSE(has(p, "builtin-net"));
  TEST_ASSERT_FALSE(has(p, "script"));
  // Only the way back to the menu: nothing to submit, nothing to change.
  TEST_ASSERT_FALSE(has(p, "POST"));
  TEST_ASSERT_EQUAL_UINT32(1, count(p, "<form"));
  TEST_ASSERT_EQUAL_UINT32(1, count(p, "<button"));
  TEST_ASSERT_FALSE(has(p, "<input"));
  TEST_ASSERT_TRUE(has(p, "2 saved in the portal, 1 built in"));
}

static void test_networks_body_up_down_edges() {
  NetworkList l;
  l.save("first", "");
  l.save("second", "");
  l.save("third", "");
  const std::string p = renderNetworksBody(l, nullptr, 0, true);
  const std::vector<std::string> r = rows(p);
  TEST_ASSERT_EQUAL_UINT32(3, r.size());
  TEST_ASSERT_TRUE(has(r[0], "first"));
  TEST_ASSERT_TRUE(has(r[2], "third"));
  TEST_ASSERT_FALSE(has(r[0], "value='up'"));
  TEST_ASSERT_TRUE(has(r[0], "value='down'"));
  TEST_ASSERT_TRUE(has(r[1], "value='up'"));
  TEST_ASSERT_TRUE(has(r[1], "value='down'"));
  TEST_ASSERT_TRUE(has(r[2], "value='up'"));
  TEST_ASSERT_FALSE(has(r[2], "value='down'"));
  for (size_t i = 0; i < r.size(); ++i) {
    TEST_ASSERT_TRUE(has(r[i], "value='forget'"));
    const std::string idx = "name='i' value='" + std::to_string(i) + "'";
    TEST_ASSERT_TRUE(has(r[i], idx.c_str()));
  }
}

static void test_networks_body_single_row() {
  NetworkList l;
  l.save("only", "");
  const std::vector<std::string> r = rows(renderNetworksBody(l, nullptr, 0, true));
  TEST_ASSERT_EQUAL_UINT32(1, r.size());
  TEST_ASSERT_FALSE(has(r[0], "value='up'"));
  TEST_ASSERT_FALSE(has(r[0], "value='down'"));
  TEST_ASSERT_TRUE(has(r[0], "value='forget'"));
}

static void test_networks_body_forgetall_only_when_nonempty() {
  NetworkList l;
  const std::string empty = renderNetworksBody(l, nullptr, 0, true);
  TEST_ASSERT_FALSE(has(empty, "forgetall"));
  TEST_ASSERT_TRUE(has(empty, "(none saved in the portal)"));
  TEST_ASSERT_TRUE(has(empty, "(none)"));
  TEST_ASSERT_EQUAL_UINT32(0, rows(empty).size());
  l.save("x", "");
  const std::string one = renderNetworksBody(l, nullptr, 0, true);
  TEST_ASSERT_EQUAL_UINT32(1, count(one, "value='forgetall'"));
  TEST_ASSERT_FALSE(has(one, "(none saved in the portal)"));
}

static void test_networks_body_posts_to_our_route() {
  NetworkList l;
  l.save("x", "");
  const std::string p = renderNetworksBody(l, nullptr, 0, true);
  TEST_ASSERT_EQUAL_UINT32(2, count(p, "action='/tsync/networks'"));
  TEST_ASSERT_EQUAL_UINT32(2, count(p, "method='POST'"));
}

static void test_networks_body_builtin_order() {
  NetworkList l;
  const NetworkRef b[] = {{"zeta", nullptr}, {"alpha", nullptr}};
  const std::string p = renderNetworksBody(l, b, 2, true);
  TEST_ASSERT_TRUE(p.find("<li>zeta</li>") < p.find("<li>alpha</li>"));
}

// secrets.h networks are tried first, so they are listed first.
static void test_networks_body_builtin_listed_first() {
  NetworkList l;
  l.save("portal-net", "");
  const NetworkRef b[] = {{"builtin-net", nullptr}};
  const std::string p = renderNetworksBody(l, b, 1, true);
  TEST_ASSERT_TRUE(p.find("builtin-net") < p.find("portal-net"));
  TEST_ASSERT_TRUE(has(p, "tried FIRST"));
  TEST_ASSERT_TRUE(has(p, "after the built-in ones"));
}

// --- a way back from every page ---

// The iOS/iPadOS captive sign-in window has no browser Back button: a page
// without its own way to the menu is a dead end there.
static const char kBackToMenu[] = "<form action='/' method='get'><button>Back</button></form>";

// The last thing on the page, and outside every other form.
static void assertEndsWithBack(const std::string& p) {
  const size_t at = p.rfind(kBackToMenu);
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "no Back to the menu");
  TEST_ASSERT_EQUAL_UINT32(p.size(), at + strlen(kBackToMenu));
  const std::string before = p.substr(0, at);
  TEST_ASSERT_EQUAL_UINT32(count(before, "<form"), count(before, "</form>"));
}

static void test_networks_page_has_back_editable() {
  NetworkList l;
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, true));        // empty
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, true, true));  // locked
  const NetworkRef b[] = {{"builtin-net", nullptr}};
  l.save("x", "");
  l.save("y", "");
  assertEndsWithBack(renderNetworksBody(l, b, 1, true));
  for (size_t i = 2; i < kPortalMaxNetworks; ++i) l.save(("n" + std::to_string(i)).c_str(), "password1");
  TEST_ASSERT_TRUE(l.full());
  assertEndsWithBack(renderNetworksBody(l, b, 1, true));
}

static void test_networks_page_has_back_first_setup() {
  NetworkList l;
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, false));
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, false, true));  // locked
  for (size_t i = 0; i < kPortalMaxNetworks; ++i) l.save(("n" + std::to_string(i)).c_str(), "password1");
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, false));  // full
  assertEndsWithBack(renderNetworksBody(l, nullptr, 0, false, true));
}

static void test_result_page_has_back() {
  assertEndsWithBack(renderResultBody("Done."));
  assertEndsWithBack(renderResultBody(nullptr));
}

// After a failed join the access point comes back and the page is still
// open: Back is how to try again.
static void test_joining_page_has_back() {
  assertEndsWithBack(renderJoiningBody("home"));
  assertEndsWithBack(renderJoiningBody(nullptr));
}

// --- result and joining pages ---

static void test_result_body_escapes() {
  const std::string p = renderResultBody("Saved <script>alert('x')</script> & \"done\"");
  TEST_ASSERT_FALSE(has(p, "<script"));
  TEST_ASSERT_TRUE(has(p, "<p>Saved &lt;script&gt;alert(&#39;x&#39;)&lt;/script&gt; &amp; &quot;done&quot;</p>"));
  TEST_ASSERT_TRUE(has(p, "action='/tsync/networks'"));
  TEST_ASSERT_TRUE(has(renderResultBody(nullptr), "<p></p>"));
}

static void test_joining_body_escapes() {
  const std::string p = renderJoiningBody(kHostile1);
  assertNoHostileRaw(p);
  TEST_ASSERT_TRUE(has(p, "<b>&#39;&gt;&lt;script&gt;alert(1)&lt;/script&gt;</b>"));
  TEST_ASSERT_TRUE(has(renderJoiningBody(kHostile2), "<b>&quot; onmouseover=&quot;x</b>"));
  TEST_ASSERT_TRUE(has(renderJoiningBody(nullptr), "<b></b>"));
}

// ':' follows '9' in ASCII: not a digit.
static void test_index_with_colon_is_invalid() {
  TEST_ASSERT_TRUE(invalid(act("up", ":")));
  TEST_ASSERT_TRUE(invalid(act("up", "1:")));
  TEST_ASSERT_TRUE(invalid(act("up", "/")));
}

// --- the late retry page ---

static RetryForm form(const char* on, const char* min, const char* cap, LateRetry& out) {
  return parseRetryForm(on, on ? strlen(on) : 0, min, min ? strlen(min) : 0, cap, cap ? strlen(cap) : 0, out);
}

static void test_retry_form_valid() {
  LateRetry r;
  TEST_ASSERT_TRUE(form("1", "5", "30", r) == RetryForm::Ok);
  TEST_ASSERT_TRUE(r == LateRetry(true, 5, 30));
  TEST_ASSERT_TRUE(form("0", "240", "150", r) == RetryForm::Ok);
  TEST_ASSERT_TRUE(r == LateRetry(false, 240, 150));
}

static void test_retry_form_refused() {
  LateRetry r(true, 77, 88);
  for (const char* on : {"", "2", "on", "01", "1 ", "-1", static_cast<const char*>(nullptr)}) {
    TEST_ASSERT_TRUE(form(on, "30", "90", r) == RetryForm::BadOn);
  }
  // 261 and 286 would be 5 and 30 in a byte.
  for (const char* v : {"", "4", "241", "261", "-30", "+30", " 30", "30 ", "3O", "30.0", "1e2", "99999", "4294967326",
                        static_cast<const char*>(nullptr)}) {
    TEST_ASSERT_TRUE_MESSAGE(form("1", v, "90", r) == RetryForm::BadMinutes, v ? v : "null");
  }
  for (const char* v : {"", "29", "151", "286", "-90", "90s", "0x5A", "99999", static_cast<const char*>(nullptr)}) {
    TEST_ASSERT_TRUE_MESSAGE(form("0", "30", v, r) == RetryForm::BadCap, v ? v : "null");
  }
  TEST_ASSERT_TRUE(parseRetryForm("1\0", 2, "30", 2, "90", 2, r) == RetryForm::BadOn);
  TEST_ASSERT_TRUE(parseRetryForm("1", 1, "30\0", 3, "90", 2, r) == RetryForm::BadMinutes);
  TEST_ASSERT_TRUE(r == LateRetry(true, 77, 88));  // untouched
  // Each refusal says what is wrong, and that nothing changed.
  TEST_ASSERT_TRUE(has(retryFormText(RetryForm::BadOn), "On or Off"));
  TEST_ASSERT_TRUE(has(retryFormText(RetryForm::BadMinutes), "5 to 240"));
  TEST_ASSERT_TRUE(has(retryFormText(RetryForm::BadCap), "30 to 150"));
  for (RetryForm f : {RetryForm::BadOn, RetryForm::BadMinutes, RetryForm::BadCap}) {
    TEST_ASSERT_TRUE(has(retryFormText(f), "Nothing changed"));
  }
}

static void test_retry_page_editable() {
  const std::string off = renderRetryBody(LateRetry(), true);
  TEST_ASSERT_TRUE(has(off, "<form method='POST' action='/tsync/retry'>"));
  TEST_ASSERT_TRUE(has(off, "<option value='0' selected>Off</option><option value='1'>On</option>"));
  TEST_ASSERT_TRUE(has(off, "name='min' type='number' min='5' max='240' value='30'"));
  TEST_ASSERT_TRUE(has(off, "name='cap' type='number' min='30' max='150' value='90'"));
  TEST_ASSERT_TRUE(has(off, "<form action='/' method='get'><button>Back</button></form>"));
  const std::string on = renderRetryBody(LateRetry(true, 45, 120), true);
  TEST_ASSERT_TRUE(has(on, "<option value='0'>Off</option><option value='1' selected>On</option>"));
  TEST_ASSERT_TRUE(has(on, "value='45'"));
  TEST_ASSERT_TRUE(has(on, "value='120'"));
  for (const std::string& p : {off, on}) {
    TEST_ASSERT_TRUE(has(p, "can switch Wi-Fi on in flight"));
    TEST_ASSERT_TRUE(has(p, "a small telemetry loss is possible"));
    TEST_ASSERT_TRUE(has(p, "Off by default"));
    TEST_ASSERT_EQUAL_UINT(count(p, "<form"), count(p, "</form>"));
  }
}

static void test_retry_page_first_setup_is_read_only() {
  const std::string p = renderRetryBody(LateRetry(true, 45, 120), false);
  TEST_ASSERT_FALSE(has(p, "POST"));
  TEST_ASSERT_FALSE(has(p, "<input"));
  TEST_ASSERT_FALSE(has(p, "<select"));
  TEST_ASSERT_TRUE(has(p, "Now: on, every 45 minutes, at most 120 seconds"));
  TEST_ASSERT_TRUE(has(p, "once this access point has a password"));
  TEST_ASSERT_TRUE(has(p, "can switch Wi-Fi on in flight"));
  TEST_ASSERT_TRUE(has(p, "<form action='/' method='get'><button>Back</button></form>"));
}

static void test_retry_result_page() {
  const std::string p = renderRetryResultBody("<b>&");
  TEST_ASSERT_TRUE(has(p, "&lt;b&gt;&amp;"));
  TEST_ASSERT_TRUE(has(p, "<form action='/tsync/retry' method='get'><button>Late retry</button></form>"));
  TEST_ASSERT_TRUE(has(p, "<form action='/' method='get'><button>Back</button></form>"));
  TEST_ASSERT_TRUE(has(retryResultText(NetResult::Ok), "Saved"));
  TEST_ASSERT_TRUE(has(retryResultText(NetResult::Unchanged), "nothing changed"));
  TEST_ASSERT_FALSE(has(retryResultText(NetResult::Unchanged), "password"));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::StoreFailed), retryResultText(NetResult::StoreFailed));
  TEST_ASSERT_EQUAL_STRING(describe(NetResult::Unavailable), retryResultText(NetResult::Unavailable));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_hex_encode);
  RUN_TEST(test_hex_decode_roundtrip);
  RUN_TEST(test_hex_decode_refuses);
  RUN_TEST(test_host_check_accepts_the_portal);
  RUN_TEST(test_host_check_refuses_others);
  RUN_TEST(test_result_text_locked_list);
  RUN_TEST(test_networks_page_locked_list);
  RUN_TEST(test_networks_page_full_first_setup);
  RUN_TEST(test_escape_each_special);
  RUN_TEST(test_escape_xss_payloads);
  RUN_TEST(test_escape_double_escapes);
  RUN_TEST(test_escape_nul_and_null);
  RUN_TEST(test_escape_high_bytes_kept);
  RUN_TEST(test_action_words);
  RUN_TEST(test_action_words_exact_only);
  RUN_TEST(test_action_embedded_nul);
  RUN_TEST(test_forgetall_ignores_index);
  RUN_TEST(test_index_valid_range);
  RUN_TEST(test_index_rejected);
  RUN_TEST(test_index_embedded_nul);
  RUN_TEST(test_invalid_index_is_zeroed);
  RUN_TEST(test_networks_body_escapes_hostile_ssids);
  RUN_TEST(test_networks_body_not_editable);
  RUN_TEST(test_networks_body_up_down_edges);
  RUN_TEST(test_networks_body_single_row);
  RUN_TEST(test_networks_body_forgetall_only_when_nonempty);
  RUN_TEST(test_networks_body_posts_to_our_route);
  RUN_TEST(test_networks_body_builtin_order);
  RUN_TEST(test_networks_body_builtin_listed_first);
  RUN_TEST(test_result_body_escapes);
  RUN_TEST(test_joining_body_escapes);
  RUN_TEST(test_index_with_colon_is_invalid);
  RUN_TEST(test_networks_page_has_back_editable);
  RUN_TEST(test_networks_page_has_back_first_setup);
  RUN_TEST(test_result_page_has_back);
  RUN_TEST(test_joining_page_has_back);
  RUN_TEST(test_retry_form_valid);
  RUN_TEST(test_retry_form_refused);
  RUN_TEST(test_retry_page_editable);
  RUN_TEST(test_retry_page_first_setup_is_read_only);
  RUN_TEST(test_retry_result_page);
  return UNITY_END();
}
