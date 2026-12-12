// The portal's saved-network list (portal_networks.h): SSID and password
// validation, the list's priority order (save/forget/moveUp/moveDown/find),
// CRC-32 and the stored blob format (round trip, and rejection of every kind
// of damaged or hostile blob).
#include <unity.h>

#include <string.h>

#include <memory>
#include <string>
#include <vector>

#include "portal_networks.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

using Blob = std::vector<uint8_t>;

static std::string rep(char c, size_t n) { return std::string(n, c); }

static void appendCrc(Blob& b) {
  const uint32_t c = crc32(b.data(), b.size());
  for (int k = 0; k < 4; ++k) b.push_back(static_cast<uint8_t>(c >> (8 * k)));
}

// A blob from header bytes and (ssid, pass) pairs, with a correct CRC.
static Blob makeBlob(uint8_t version, uint8_t count, const std::vector<std::pair<std::string, std::string>>& nets) {
  Blob b = {'T', 'N', version, count};
  for (const auto& n : nets) {
    b.push_back(static_cast<uint8_t>(n.first.size()));
    b.insert(b.end(), n.first.begin(), n.first.end());
    b.push_back(static_cast<uint8_t>(n.second.size()));
    b.insert(b.end(), n.second.begin(), n.second.end());
  }
  appendCrc(b);
  return b;
}

static Blob serialize(const NetworkList& l) {
  Blob b(kNetBlobMax + 16);
  const size_t n = serializeNetworks(l, b.data(), b.size());
  b.resize(n);
  return b;
}

static void assertSsids(const NetworkList& l, const std::vector<const char*>& want) {
  TEST_ASSERT_EQUAL_UINT32(want.size(), l.size());
  for (size_t i = 0; i < want.size(); ++i) TEST_ASSERT_EQUAL_STRING(want[i], l.at(i).ssid);
}

static void fill5(NetworkList& l) {
  TEST_ASSERT_TRUE(l.save("a", "password-a") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("b", "password-b") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("c", "") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("d", "password-d") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("e", "password-e") == NetworkList::SaveResult::Added);
}

// --- validation ---

static void test_ssid_lengths() {
  TEST_ASSERT_FALSE(validSsid(""));
  TEST_ASSERT_FALSE(validSsid("", 0));
  TEST_ASSERT_TRUE(validSsid("x"));
  TEST_ASSERT_TRUE(validSsid(rep('s', 31).c_str()));
  TEST_ASSERT_FALSE(validSsid(rep('s', 32).c_str()));
  TEST_ASSERT_TRUE(validSsid(rep('s', 31).c_str(), 31));
  TEST_ASSERT_FALSE(validSsid(rep('s', 32).c_str(), 32));
}

static void test_ssid_embedded_nul_and_null() {
  const char s[] = {'a', 'b', 0, 'c'};
  TEST_ASSERT_FALSE(validSsid(s, 4));  // the form field carried a NUL
  TEST_ASSERT_TRUE(validSsid(s, 2));
  TEST_ASSERT_TRUE(validSsid(s));  // as a C string: "ab"
  TEST_ASSERT_FALSE(validSsid(nullptr));
  TEST_ASSERT_FALSE(validSsid(nullptr, 3));
}

static void test_password_lengths() {
  TEST_ASSERT_TRUE(validNetworkPassword(""));
  TEST_ASSERT_TRUE(validNetworkPassword("", 0));
  TEST_ASSERT_TRUE(validNetworkPassword(nullptr));  // open network
  TEST_ASSERT_FALSE(validNetworkPassword(rep('p', 1).c_str()));
  TEST_ASSERT_FALSE(validNetworkPassword(rep('p', 7).c_str()));
  TEST_ASSERT_TRUE(validNetworkPassword(rep('p', 8).c_str()));
  TEST_ASSERT_TRUE(validNetworkPassword(rep('p', 63).c_str()));
  TEST_ASSERT_FALSE(validNetworkPassword(rep('p', 65).c_str()));
  TEST_ASSERT_FALSE(validNetworkPassword(rep('a', 65).c_str()));  // hex, but too long
}

static void test_password_64_hex() {
  TEST_ASSERT_TRUE(validNetworkPassword(rep('a', 64).c_str()));
  TEST_ASSERT_TRUE(validNetworkPassword(rep('F', 64).c_str()));
  std::string mixed;
  for (int i = 0; i < 4; ++i) mixed += "0123456789abcdefABCDEF";
  mixed.resize(64);
  TEST_ASSERT_TRUE(validNetworkPassword(mixed.c_str()));
  std::string bad = rep('a', 64);
  bad[63] = 'g';
  TEST_ASSERT_FALSE(validNetworkPassword(bad.c_str()));
  bad = rep('a', 64);
  bad[0] = ' ';
  TEST_ASSERT_FALSE(validNetworkPassword(bad.c_str()));
  TEST_ASSERT_FALSE(validNetworkPassword(rep('p', 64).c_str()));
}

static void test_password_embedded_nul() {
  char p[10];
  memcpy(p, "abcdefghij", 10);
  p[4] = 0;
  TEST_ASSERT_FALSE(validNetworkPassword(p, 10));
  TEST_ASSERT_FALSE(validNetworkPassword(nullptr, 8));
  // 64 bytes of hex with a NUL in it.
  std::string h = rep('a', 64);
  h[10] = 0;
  TEST_ASSERT_FALSE(validNetworkPassword(h.data(), 64));
}

// --- the list ---

static void test_add_order_and_bottom() {
  NetworkList l;
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
  TEST_ASSERT_TRUE(l.save("home", "homepassword") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("work", "workpassword") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("cafe", nullptr) == NetworkList::SaveResult::Added);
  assertSsids(l, {"home", "work", "cafe"});
  TEST_ASSERT_EQUAL_STRING("homepassword", l.at(0).pass);
  TEST_ASSERT_EQUAL_STRING("", l.at(2).pass);
}

static void test_update_keeps_place() {
  NetworkList l;
  l.save("home", "homepassword");
  l.save("work", "workpassword");
  l.save("cafe", "");
  TEST_ASSERT_TRUE(l.save("work", "newpassword") == NetworkList::SaveResult::Updated);
  assertSsids(l, {"home", "work", "cafe"});
  TEST_ASSERT_EQUAL_STRING("newpassword", l.at(1).pass);
  TEST_ASSERT_TRUE(l.save("work", "") == NetworkList::SaveResult::Updated);
  TEST_ASSERT_EQUAL_STRING("", l.at(1).pass);
  TEST_ASSERT_TRUE(l.save("home", rep('B', 64).c_str()) == NetworkList::SaveResult::Updated);
  TEST_ASSERT_EQUAL_STRING(rep('B', 64).c_str(), l.at(0).pass);
}

static void test_full_list() {
  NetworkList l;
  fill5(l);
  TEST_ASSERT_TRUE(l.full());
  TEST_ASSERT_TRUE(l.save("f", "password-f") == NetworkList::SaveResult::Full);
  assertSsids(l, {"a", "b", "c", "d", "e"});
  TEST_ASSERT_EQUAL(-1, l.find("f"));
  // An update still works when full.
  TEST_ASSERT_TRUE(l.save("e", "changed-e") == NetworkList::SaveResult::Updated);
  TEST_ASSERT_EQUAL_STRING("changed-e", l.at(4).pass);
  assertSsids(l, {"a", "b", "c", "d", "e"});
}

static void test_invalid_changes_nothing() {
  NetworkList l;
  l.save("home", "homepassword");
  TEST_ASSERT_TRUE(l.save("", "password") == NetworkList::SaveResult::Invalid);
  TEST_ASSERT_TRUE(l.save(nullptr, "password") == NetworkList::SaveResult::Invalid);
  TEST_ASSERT_TRUE(l.save(rep('s', 32).c_str(), "password") == NetworkList::SaveResult::Invalid);
  TEST_ASSERT_TRUE(l.save("new", "short") == NetworkList::SaveResult::Invalid);
  TEST_ASSERT_TRUE(l.save("new", rep('p', 65).c_str()) == NetworkList::SaveResult::Invalid);
  // An invalid update of a known SSID keeps the old password.
  TEST_ASSERT_TRUE(l.save("home", "short") == NetworkList::SaveResult::Invalid);
  TEST_ASSERT_TRUE(l.save("home", rep('z', 64).c_str()) == NetworkList::SaveResult::Invalid);
  assertSsids(l, {"home"});
  TEST_ASSERT_EQUAL_STRING("homepassword", l.at(0).pass);
}

static void test_visitor_lands_at_bottom() {
  NetworkList l;
  l.save("home", "homepassword");
  l.save("phone", "phonepassword");
  // Someone else on the portal saves their network: it is tried last.
  TEST_ASSERT_TRUE(l.save("visitor", "visitorpass") == NetworkList::SaveResult::Added);
  assertSsids(l, {"home", "phone", "visitor"});
  // Re-saving one of ours doesn't move it behind the visitor.
  l.save("home", "homepassword2");
  assertSsids(l, {"home", "phone", "visitor"});
}

static void test_forget_first_middle_last() {
  NetworkList l;
  fill5(l);
  TEST_ASSERT_TRUE(l.forget(0));
  assertSsids(l, {"b", "c", "d", "e"});
  TEST_ASSERT_TRUE(l.forget(1));
  assertSsids(l, {"b", "d", "e"});
  TEST_ASSERT_EQUAL_STRING("password-d", l.at(1).pass);
  TEST_ASSERT_TRUE(l.forget(2));
  assertSsids(l, {"b", "d"});
  TEST_ASSERT_EQUAL_STRING("password-b", l.at(0).pass);
  TEST_ASSERT_EQUAL_STRING("password-d", l.at(1).pass);
}

static void test_forget_out_of_range() {
  NetworkList l;
  TEST_ASSERT_FALSE(l.forget(0));
  l.save("a", "password-a");
  TEST_ASSERT_FALSE(l.forget(1));
  TEST_ASSERT_FALSE(l.forget(99));
  TEST_ASSERT_FALSE(l.forget(static_cast<size_t>(-1)));
  assertSsids(l, {"a"});
  TEST_ASSERT_TRUE(l.forget(0));
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
  TEST_ASSERT_FALSE(l.forget(0));
}

static void test_forgotten_slots_dont_leak() {
  NetworkList l;
  fill5(l);
  l.forget(4);
  l.forget(1);
  // The vacated slots are wiped, and new entries don't inherit old data.
  TEST_ASSERT_EQUAL(-1, l.find("e"));
  TEST_ASSERT_EQUAL(-1, l.find("b"));
  TEST_ASSERT_TRUE(l.save("x", "") == NetworkList::SaveResult::Added);
  assertSsids(l, {"a", "c", "d", "x"});
  TEST_ASSERT_EQUAL_STRING("", l.at(3).pass);
  // A serialized list holds only what is listed.
  const Blob b = serialize(l);
  const std::string s(b.begin(), b.end());
  TEST_ASSERT_TRUE(s.find("password-e") == std::string::npos);
  TEST_ASSERT_TRUE(s.find("password-b") == std::string::npos);
  NetworkList r;
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Ok);
  assertSsids(r, {"a", "c", "d", "x"});
}

static void test_move_up_down() {
  NetworkList l;
  l.save("a", "password-a");
  l.save("b", "password-b");
  l.save("c", "password-c");
  TEST_ASSERT_TRUE(l.moveUp(2));
  assertSsids(l, {"a", "c", "b"});
  TEST_ASSERT_EQUAL_STRING("password-c", l.at(1).pass);
  TEST_ASSERT_TRUE(l.moveDown(0));
  assertSsids(l, {"c", "a", "b"});
  TEST_ASSERT_EQUAL_STRING("password-a", l.at(1).pass);
  TEST_ASSERT_TRUE(l.moveDown(1));
  assertSsids(l, {"c", "b", "a"});
}

static void test_move_edges() {
  NetworkList l;
  TEST_ASSERT_FALSE(l.moveUp(0));
  TEST_ASSERT_FALSE(l.moveDown(0));
  l.save("a", "password-a");
  TEST_ASSERT_FALSE(l.moveUp(0));
  TEST_ASSERT_FALSE(l.moveDown(0));
  l.save("b", "password-b");
  TEST_ASSERT_FALSE(l.moveUp(0));
  TEST_ASSERT_FALSE(l.moveDown(1));
  TEST_ASSERT_FALSE(l.moveUp(2));
  TEST_ASSERT_FALSE(l.moveDown(2));
  TEST_ASSERT_FALSE(l.moveUp(static_cast<size_t>(-1)));
  TEST_ASSERT_FALSE(l.moveDown(static_cast<size_t>(-1)));
  assertSsids(l, {"a", "b"});
}

static void test_find() {
  NetworkList l;
  TEST_ASSERT_EQUAL(-1, l.find("a"));
  fill5(l);
  TEST_ASSERT_EQUAL(0, l.find("a"));
  TEST_ASSERT_EQUAL(4, l.find("e"));
  TEST_ASSERT_EQUAL(-1, l.find("A"));  // bytewise
  TEST_ASSERT_EQUAL(-1, l.find("a "));
  TEST_ASSERT_EQUAL(-1, l.find(""));
  TEST_ASSERT_EQUAL(-1, l.find(nullptr));
  l.moveDown(0);
  TEST_ASSERT_EQUAL(1, l.find("a"));
}

// --- CRC and the blob ---

static void test_crc32_known_vector() {
  const char* v = "123456789";
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, crc32(reinterpret_cast<const uint8_t*>(v), 9));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, crc32(nullptr, 0));
}

static void test_roundtrip_empty() {
  NetworkList l, r;
  const Blob b = serialize(l);
  TEST_ASSERT_EQUAL_UINT32(8, b.size());
  TEST_ASSERT_EQUAL_UINT8('T', b[0]);
  TEST_ASSERT_EQUAL_UINT8('N', b[1]);
  TEST_ASSERT_EQUAL_UINT8(1, b[2]);
  TEST_ASSERT_EQUAL_UINT8(0, b[3]);
  r.save("stale", "");
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Ok);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
}

static void test_roundtrip_one() {
  NetworkList l, r;
  l.save("home", "homepassword");
  const Blob b = serialize(l);
  TEST_ASSERT_EQUAL_UINT32(4 + 1 + 4 + 1 + 12 + 4, b.size());
  TEST_ASSERT_TRUE(b == makeBlob(1, 1, {{"home", "homepassword"}}));
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Ok);
  assertSsids(r, {"home"});
  TEST_ASSERT_EQUAL_STRING("homepassword", r.at(0).pass);
}

static void buildMaxList(NetworkList& l) {
  std::string hex;
  while (hex.size() < 64) hex += "0123456789abcdefABCDEF";
  hex.resize(64);
  TEST_ASSERT_TRUE(l.save(rep('A', 31).c_str(), rep('p', 63).c_str()) == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save(rep('B', 31).c_str(), hex.c_str()) == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save(rep('C', 31).c_str(), "") == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save("<'\"&>", rep('q', 8).c_str()) == NetworkList::SaveResult::Added);
  TEST_ASSERT_TRUE(l.save(rep('E', 31).c_str(), rep('F', 64).c_str()) == NetworkList::SaveResult::Added);
}

static void test_roundtrip_five_max() {
  NetworkList l, r;
  buildMaxList(l);
  const Blob b = serialize(l);
  TEST_ASSERT_TRUE(b.size() > 0);
  TEST_ASSERT_TRUE(b.size() <= kNetBlobMax);
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Ok);
  TEST_ASSERT_EQUAL_UINT32(5, r.size());
  for (size_t i = 0; i < 5; ++i) {
    TEST_ASSERT_EQUAL_STRING(l.at(i).ssid, r.at(i).ssid);
    TEST_ASSERT_EQUAL_STRING(l.at(i).pass, r.at(i).pass);
  }
  // And the largest possible list fits kNetBlobMax exactly.
  NetworkList big;
  for (char c = 'A'; c < 'A' + 5; ++c) big.save(rep(c, 31).c_str(), rep('a', 64).c_str());
  TEST_ASSERT_EQUAL_UINT32(kNetBlobMax, serialize(big).size());
  TEST_ASSERT_TRUE(deserializeNetworks(serialize(big).data(), kNetBlobMax, r) == NetBlobStatus::Ok);
  TEST_ASSERT_EQUAL_UINT32(5, r.size());
}

static void test_every_truncation_is_corrupt() {
  NetworkList l;
  buildMaxList(l);
  const Blob b = serialize(l);
  for (size_t n = 0; n < b.size(); ++n) {
    NetworkList r;
    r.save("stale", "");
    // A fresh copy of the prefix, so ASan catches any read past it.
    Blob cut(b.begin(), b.begin() + static_cast<long>(n));
    const uint8_t* p = cut.empty() ? reinterpret_cast<const uint8_t*>("") : cut.data();
    TEST_ASSERT_TRUE_MESSAGE(deserializeNetworks(p, n, r) == NetBlobStatus::Corrupt, std::to_string(n).c_str());
    TEST_ASSERT_EQUAL_UINT32(0, r.size());
  }
}

static void test_every_byte_flip_is_rejected() {
  NetworkList l;
  buildMaxList(l);
  const Blob b = serialize(l);
  for (size_t i = 0; i < b.size(); ++i) {
    for (uint8_t mask : {0x01, 0x80, 0xFF}) {
      Blob x = b;
      x[i] ^= mask;
      NetworkList r;
      r.save("stale", "");
      TEST_ASSERT_FALSE_MESSAGE(deserializeNetworks(x.data(), x.size(), r) == NetBlobStatus::Ok,
                                std::to_string(i).c_str());
      TEST_ASSERT_EQUAL_UINT32(0, r.size());
    }
  }
}

static void test_wrong_magic() {
  for (const char* m : {"XN", "TX", "tn", "NT"}) {
    Blob b = {static_cast<uint8_t>(m[0]), static_cast<uint8_t>(m[1]), 1, 0};
    appendCrc(b);
    NetworkList r;
    TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
  }
}

static void test_unknown_version() {
  const Blob b = makeBlob(2, 1, {{"home", "homepassword"}});
  NetworkList r;
  r.save("stale", "");
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::UnknownVersion);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  const Blob z = makeBlob(0, 0, {});
  TEST_ASSERT_TRUE(deserializeNetworks(z.data(), z.size(), r) == NetBlobStatus::UnknownVersion);
}

static void test_count_six_is_corrupt() {
  const Blob b = makeBlob(1, 6, {{"a", ""}, {"b", ""}, {"c", ""}, {"d", ""}, {"e", ""}, {"f", ""}});
  NetworkList r;
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  const Blob c = makeBlob(1, 255, {});
  TEST_ASSERT_TRUE(deserializeNetworks(c.data(), c.size(), r) == NetBlobStatus::Corrupt);
}

static void test_count_mismatch_is_corrupt() {
  // Count says 2, one entry present; count says 1, two present.
  const Blob a = makeBlob(1, 2, {{"a", ""}});
  const Blob b = makeBlob(1, 1, {{"a", ""}, {"b", ""}});
  NetworkList r;
  TEST_ASSERT_TRUE(deserializeNetworks(a.data(), a.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
}

static void test_duplicate_ssid_is_corrupt() {
  const Blob b = makeBlob(1, 2, {{"home", "homepassword"}, {"home", "otherpassword"}});
  NetworkList r;
  r.save("stale", "");
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
}

static void test_trailing_byte_is_corrupt() {
  // A correct entry plus one byte, CRC over all of it.
  Blob b = {'T', 'N', 1, 1, 1, 'a', 0, 0x00};
  appendCrc(b);
  NetworkList r;
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  // And an empty list with a stray byte.
  Blob e = {'T', 'N', 1, 0, 0x41};
  appendCrc(e);
  TEST_ASSERT_TRUE(deserializeNetworks(e.data(), e.size(), r) == NetBlobStatus::Corrupt);
}

static void test_length_past_end_is_corrupt() {
  // SSID length 20 with only 3 bytes left.
  Blob b = {'T', 'N', 1, 1, 20, 'a', 'b', 'c'};
  appendCrc(b);
  NetworkList r;
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), r) == NetBlobStatus::Corrupt);
  // Password length 30 with 8 bytes left.
  Blob p = {'T', 'N', 1, 1, 1, 'a', 30, '1', '2', '3', '4', '5', '6', '7', '8'};
  appendCrc(p);
  TEST_ASSERT_TRUE(deserializeNetworks(p.data(), p.size(), r) == NetBlobStatus::Corrupt);
  // Missing password length byte.
  Blob q = {'T', 'N', 1, 1, 1, 'a'};
  appendCrc(q);
  TEST_ASSERT_TRUE(deserializeNetworks(q.data(), q.size(), r) == NetBlobStatus::Corrupt);
  // Length 255.
  Blob m = {'T', 'N', 1, 1, 255, 'a'};
  appendCrc(m);
  TEST_ASSERT_TRUE(deserializeNetworks(m.data(), m.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
}

static void test_invalid_fields_inside_are_corrupt() {
  NetworkList r;
  const Blob p5 = makeBlob(1, 1, {{"home", "12345"}});
  TEST_ASSERT_TRUE(deserializeNetworks(p5.data(), p5.size(), r) == NetBlobStatus::Corrupt);
  const Blob s0 = makeBlob(1, 1, {{"", "homepassword"}});
  TEST_ASSERT_TRUE(deserializeNetworks(s0.data(), s0.size(), r) == NetBlobStatus::Corrupt);
  const Blob s32 = makeBlob(1, 1, {{rep('s', 32), ""}});
  TEST_ASSERT_TRUE(deserializeNetworks(s32.data(), s32.size(), r) == NetBlobStatus::Corrupt);
  const Blob nul = makeBlob(1, 1, {{std::string("ab\0c", 4), ""}});
  TEST_ASSERT_TRUE(deserializeNetworks(nul.data(), nul.size(), r) == NetBlobStatus::Corrupt);
  const Blob pnul = makeBlob(1, 1, {{"home", std::string("pass\0word", 9)}});
  TEST_ASSERT_TRUE(deserializeNetworks(pnul.data(), pnul.size(), r) == NetBlobStatus::Corrupt);
  const Blob nonhex = makeBlob(1, 1, {{"home", rep('x', 64)}});
  TEST_ASSERT_TRUE(deserializeNetworks(nonhex.data(), nonhex.size(), r) == NetBlobStatus::Corrupt);
  const Blob p65 = makeBlob(1, 1, {{"home", rep('a', 65)}});
  TEST_ASSERT_TRUE(deserializeNetworks(p65.data(), p65.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  // A good first entry doesn't survive a bad second one.
  const Blob mixed = makeBlob(1, 2, {{"good", "goodpassword"}, {"bad", "1234567"}});
  r.save("stale", "");
  TEST_ASSERT_TRUE(deserializeNetworks(mixed.data(), mixed.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
}

static void test_failure_clears_a_nonempty_list() {
  NetworkList r;
  fill5(r);
  TEST_ASSERT_TRUE(deserializeNetworks(nullptr, 0, r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  fill5(r);
  const Blob big(kNetBlobMax + 1, 0);
  TEST_ASSERT_TRUE(deserializeNetworks(big.data(), big.size(), r) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, r.size());
  // And after the failure it is a usable empty list.
  TEST_ASSERT_TRUE(r.save("a", "") == NetworkList::SaveResult::Added);
  assertSsids(r, {"a"});
}

static void test_serialize_cap_too_small() {
  NetworkList l;
  l.save("home", "homepassword");
  const size_t need = serialize(l).size();
  Blob b(need, 0xAA);
  TEST_ASSERT_EQUAL_UINT32(0, serializeNetworks(l, b.data(), need - 1));
  TEST_ASSERT_EQUAL_UINT32(need, serializeNetworks(l, b.data(), need));
  NetworkList empty;
  TEST_ASSERT_EQUAL_UINT32(0, serializeNetworks(empty, b.data(), 7));
  TEST_ASSERT_EQUAL_UINT32(8, serializeNetworks(empty, b.data(), 8));
  TEST_ASSERT_EQUAL_UINT32(0, serializeNetworks(l, nullptr, 1000));
}

// --- Gaps found by mutation testing ---------------------------------------

// 'G' is not a hex digit (the 64-character form is a raw PSK in hex).
static void test_64_char_password_with_g_is_invalid() {
  std::string p = rep('a', 63) + "G";
  TEST_ASSERT_FALSE(validNetworkPassword(p.c_str(), p.size()));
  p = rep('F', 64);
  TEST_ASSERT_TRUE(validNetworkPassword(p.c_str(), p.size()));
}

// A forgotten entry leaves no password behind in the freed slot.
static void test_forget_wipes_the_freed_slot() {
  NetworkList l;
  fill5(l);
  TEST_ASSERT_TRUE(l.forget(1));
  TEST_ASSERT_EQUAL_UINT32(4, l.size());
  TEST_ASSERT_EQUAL_CHAR(0, l.at(4).pass[0]);  // the old last slot
  TEST_ASSERT_EQUAL_CHAR(0, l.at(4).ssid[0]);
}

// clear() leaves no password behind in any slot.
static void test_clear_wipes_every_slot() {
  NetworkList l;
  fill5(l);
  l.clear();
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
  for (size_t i = 0; i < kPortalMaxNetworks; ++i) {
    TEST_ASSERT_EQUAL_CHAR(0, l.at(i).pass[0]);
    TEST_ASSERT_EQUAL_CHAR(0, l.at(i).ssid[0]);
  }
}

// Parses a copy of `b` in a heap buffer of exactly its size, so that
// AddressSanitizer catches any read past the end.
static NetBlobStatus parseExact(const Blob& b, NetworkList& l) {
  std::unique_ptr<uint8_t[]> buf(new uint8_t[b.size()]);
  memcpy(buf.get(), b.data(), b.size());
  return deserializeNetworks(buf.get(), b.size(), l);
}

// A blob whose CRC's first byte is in [lo, hi]: the parser, missing a bounds
// check, would read that byte as a length and run past the end.
static Blob blobWithCrcByte(uint8_t lo, uint8_t hi, uint8_t count, bool withPass) {
  for (int c = 0; c < 4096; ++c) {
    const std::string ssid = "net" + std::to_string(c);
    Blob b = {'T', 'N', kNetBlobVersion, count};
    b.push_back(static_cast<uint8_t>(ssid.size()));
    b.insert(b.end(), ssid.begin(), ssid.end());
    if (withPass) b.push_back(0);
    appendCrc(b);
    const uint8_t first = b[b.size() - 4];
    if (first >= lo && first <= hi) return b;
  }
  TEST_FAIL_MESSAGE("no suitable CRC found");
  return Blob();
}

// The count claims one entry more than the blob holds.
static void test_count_past_the_entries_is_corrupt_without_overread() {
  NetworkList l;
  const Blob b = blobWithCrcByte(4, 31, 2, true);
  TEST_ASSERT_TRUE(parseExact(b, l) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
}

// The blob ends right after an SSID: no password length byte.
static void test_blob_ending_after_an_ssid_is_corrupt_without_overread() {
  NetworkList l;
  const Blob b = blobWithCrcByte(8, 64, 1, false);
  TEST_ASSERT_TRUE(parseExact(b, l) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
}

// A stored password with a NUL inside is rejected, not truncated.
static void test_stored_password_with_nul_is_corrupt() {
  NetworkList l;
  const Blob b = makeBlob(kNetBlobVersion, 1, {{"home", std::string("abcdefgh\0", 9)}});
  TEST_ASSERT_TRUE(deserializeNetworks(b.data(), b.size(), l) == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT32(0, l.size());
}

// Shorter than header + CRC: Corrupt, without reading past the end.
static void test_tiny_blobs_are_corrupt() {
  for (size_t n = 0; n < kNetBlobHeader + 4; ++n) {
    Blob b = {'T', 'N', kNetBlobVersion, 0, 0, 0, 0, 0};
    b.resize(n);
    NetworkList l;
    if (n == 0) {
      TEST_ASSERT_TRUE(deserializeNetworks(nullptr, 0, l) == NetBlobStatus::Corrupt);
    } else {
      TEST_ASSERT_TRUE(parseExact(b, l) == NetBlobStatus::Corrupt);
    }
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_ssid_lengths);
  RUN_TEST(test_ssid_embedded_nul_and_null);
  RUN_TEST(test_password_lengths);
  RUN_TEST(test_password_64_hex);
  RUN_TEST(test_password_embedded_nul);
  RUN_TEST(test_add_order_and_bottom);
  RUN_TEST(test_update_keeps_place);
  RUN_TEST(test_full_list);
  RUN_TEST(test_invalid_changes_nothing);
  RUN_TEST(test_visitor_lands_at_bottom);
  RUN_TEST(test_forget_first_middle_last);
  RUN_TEST(test_forget_out_of_range);
  RUN_TEST(test_forgotten_slots_dont_leak);
  RUN_TEST(test_move_up_down);
  RUN_TEST(test_move_edges);
  RUN_TEST(test_find);
  RUN_TEST(test_crc32_known_vector);
  RUN_TEST(test_roundtrip_empty);
  RUN_TEST(test_roundtrip_one);
  RUN_TEST(test_roundtrip_five_max);
  RUN_TEST(test_every_truncation_is_corrupt);
  RUN_TEST(test_every_byte_flip_is_rejected);
  RUN_TEST(test_wrong_magic);
  RUN_TEST(test_unknown_version);
  RUN_TEST(test_count_six_is_corrupt);
  RUN_TEST(test_count_mismatch_is_corrupt);
  RUN_TEST(test_duplicate_ssid_is_corrupt);
  RUN_TEST(test_trailing_byte_is_corrupt);
  RUN_TEST(test_length_past_end_is_corrupt);
  RUN_TEST(test_invalid_fields_inside_are_corrupt);
  RUN_TEST(test_failure_clears_a_nonempty_list);
  RUN_TEST(test_clear_wipes_every_slot);
  RUN_TEST(test_serialize_cap_too_small);
  RUN_TEST(test_64_char_password_with_g_is_invalid);
  RUN_TEST(test_forget_wipes_the_freed_slot);
  RUN_TEST(test_count_past_the_entries_is_corrupt_without_overread);
  RUN_TEST(test_blob_ending_after_an_ssid_is_corrupt_without_overread);
  RUN_TEST(test_stored_password_with_nul_is_corrupt);
  RUN_TEST(test_tiny_blobs_are_corrupt);
  return UNITY_END();
}
