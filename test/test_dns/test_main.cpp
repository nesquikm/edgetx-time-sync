// The captive-portal DNS responder (lib/tsync_core/src/captive_dns.h).
// Every query lives in a heap block of exactly its own size, so a read past
// its end is caught by AddressSanitizer (the native env builds with it).
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include <vector>

#include "captive_dns.h"

using tsync::buildCaptiveDnsReply;
using tsync::CaptiveDnsConfig;
using tsync::kDnsMaxReplyLen;

namespace {

const CaptiveDnsConfig kCfg = {{192, 168, 4, 1}, 60, tsync::kDnsRcodeNoError};

using Bytes = std::vector<uint8_t>;

Bytes header(uint16_t qd = 1, uint16_t an = 0, uint16_t ns = 0, uint16_t ar = 0, uint8_t flags1 = 0x01) {
  return {0xAB, 0xCD, flags1, 0x00, uint8_t(qd >> 8), uint8_t(qd), uint8_t(an >> 8), uint8_t(an),
          uint8_t(ns >> 8), uint8_t(ns), uint8_t(ar >> 8), uint8_t(ar)};
}

void addLabel(Bytes& b, size_t len, char fill = 'a') {
  b.push_back(uint8_t(len));
  b.insert(b.end(), len, uint8_t(fill));
}

void addTail(Bytes& b, uint16_t qtype = 1, uint16_t qclass = 1) {
  b.push_back(0);
  b.insert(b.end(), {uint8_t(qtype >> 8), uint8_t(qtype), uint8_t(qclass >> 8), uint8_t(qclass)});
}

// "example.com", type/class given.
Bytes query(uint16_t qtype = 1, uint16_t qclass = 1) {
  Bytes b = header();
  b.push_back(7);
  for (char c : {'e', 'x', 'a', 'm', 'p', 'l', 'e'}) b.push_back(uint8_t(c));
  b.push_back(3);
  for (char c : {'c', 'o', 'm'}) b.push_back(uint8_t(c));
  addTail(b, qtype, qclass);
  return b;
}

// Runs the responder on an exact-size heap copy of q, into an exact-size
// heap reply buffer of outCap bytes.
size_t run(const Bytes& q, Bytes* reply = nullptr, size_t outCap = kDnsMaxReplyLen,
           const CaptiveDnsConfig& cfg = kCfg) {
  uint8_t* in = static_cast<uint8_t*>(malloc(q.empty() ? 1 : q.size()));
  if (!q.empty()) memcpy(in, q.data(), q.size());
  uint8_t* out = static_cast<uint8_t*>(malloc(outCap ? outCap : 1));
  const size_t n = buildCaptiveDnsReply(in, q.size(), cfg, out, outCap);
  TEST_ASSERT_TRUE(n <= outCap);
  if (reply) reply->assign(out, out + n);
  free(in);
  free(out);
  return n;
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_a_query_gets_the_ap_address() {
  const Bytes q = query();
  Bytes r;
  TEST_ASSERT_EQUAL(q.size() + 16, run(q, &r));
  const uint8_t head[] = {0xAB, 0xCD, 0x85, 0x00, 0, 1, 0, 1, 0, 0, 0, 0};  // QR AA RD, NOERROR, QD 1, AN 1
  TEST_ASSERT_EQUAL_HEX8_ARRAY(head, r.data(), 12);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(q.data() + 12, r.data() + 12, q.size() - 12);  // the question, echoed
  const uint8_t answer[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(answer, r.data() + q.size(), 16);
}

void test_ttl_ip_and_rd_come_through() {
  Bytes q = query();
  q[2] = 0x00;  // RD clear
  const CaptiveDnsConfig cfg = {{10, 1, 2, 254}, 0x01020304, tsync::kDnsRcodeNoError};
  Bytes r;
  TEST_ASSERT_EQUAL(q.size() + 16, run(q, &r, kDnsMaxReplyLen, cfg));
  TEST_ASSERT_EQUAL_HEX8(0x84, r[2]);
  const uint8_t tail[] = {0x01, 0x02, 0x03, 0x04, 0, 4, 10, 1, 2, 254};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(tail, r.data() + r.size() - 10, 10);
}

void test_any_is_answered_like_a() {
  Bytes r;
  TEST_ASSERT_EQUAL(query(255).size() + 16, run(query(255), &r));
  TEST_ASSERT_EQUAL(1, r[7]);
}

void test_other_types_get_the_error_code_and_no_answer() {
  for (uint16_t type : {28 /* AAAA */, 16 /* TXT */, 65 /* HTTPS */}) {
    const Bytes q = query(type);
    for (uint8_t rcode : {tsync::kDnsRcodeNoError, tsync::kDnsRcodeNxDomain}) {
      const CaptiveDnsConfig cfg = {{192, 168, 4, 1}, 60, rcode};
      Bytes r;
      TEST_ASSERT_EQUAL(q.size(), run(q, &r, kDnsMaxReplyLen, cfg));
      TEST_ASSERT_EQUAL_HEX8(rcode, r[3]);
      TEST_ASSERT_EQUAL(0, r[6] | r[7]);  // ANCOUNT 0
    }
  }
  // A in another class (CHAOS) isn't answered either.
  Bytes r;
  TEST_ASSERT_EQUAL(query(1, 3).size(), run(query(1, 3), &r));
  TEST_ASSERT_EQUAL(0, r[7]);
}

// Only the low 4 bits of the configured error code go into the RCODE field:
// the high ones would land on RA, Z, AD and CD (RFC 1035 4.1.1, RFC 4035 3.2).
void test_the_error_code_is_masked_to_four_bits() {
  const Bytes q = query(28 /* AAAA */);
  const CaptiveDnsConfig cfg = {{192, 168, 4, 1}, 60, 0xF3};
  Bytes r;
  TEST_ASSERT_EQUAL(q.size(), run(q, &r, kDnsMaxReplyLen, cfg));
  TEST_ASSERT_EQUAL_HEX8(0x03, r[3]);
  TEST_ASSERT_EQUAL_HEX8(0x85, r[2]);  // QR, AA and the copied RD: the code doesn't spill here
}

// The datagram that overflows the framework DNSServer's QName[256] by ~800
// bytes: 16 labels of 63 bytes.
void test_the_framework_overflow_packet_is_dropped() {
  Bytes q = header();
  for (int i = 0; i < 16; ++i) addLabel(q, 63);
  addTail(q);
  TEST_ASSERT_EQUAL(0, run(q));
}

void test_short_headers_are_dropped() {
  const Bytes q = query();
  for (size_t len = 0; len < 12; ++len) TEST_ASSERT_EQUAL(0, run(Bytes(q.begin(), q.begin() + len)));
  TEST_ASSERT_EQUAL(0, run(header()));  // a header with no question at all
}

void test_every_truncation_is_dropped() {
  const Bytes q = query();
  for (size_t len = 12; len < q.size(); ++len) TEST_ASSERT_EQUAL(0, run(Bytes(q.begin(), q.begin() + len)));
}

void test_label_length_limit() {
  Bytes ok = header();
  addLabel(ok, 63);
  addTail(ok);
  TEST_ASSERT_NOT_EQUAL(0, run(ok));
  Bytes bad = header();
  addLabel(bad, 64);
  addTail(bad);
  TEST_ASSERT_EQUAL(0, run(bad));
}

void test_name_length_limit() {
  // 3 x (1 + 63) + (1 + 61) + the final 0 = 255 bytes: the longest legal name.
  Bytes ok = header();
  for (int i = 0; i < 3; ++i) addLabel(ok, 63);
  addLabel(ok, 61);
  addTail(ok);
  Bytes r;
  TEST_ASSERT_EQUAL(12 + 255 + 4 + 16, run(ok, &r));
  TEST_ASSERT_EQUAL(kDnsMaxReplyLen, r.size());
  // One byte more: 256.
  Bytes bad = header();
  for (int i = 0; i < 3; ++i) addLabel(bad, 63);
  addLabel(bad, 62);
  addTail(bad);
  TEST_ASSERT_EQUAL(0, run(bad));
}

void test_the_root_name_is_fine() {
  Bytes q = header();
  addTail(q);
  TEST_ASSERT_EQUAL(12 + 1 + 4 + 16, run(q));
}

void test_compression_and_reserved_labels_are_dropped() {
  for (uint8_t first : {0xC0, 0x80, 0x40, 0xFF}) {
    Bytes q = header();
    q.insert(q.end(), {first, 0x0C});
    q.insert(q.end(), {0, 1, 0, 1});
    TEST_ASSERT_EQUAL(0, run(q));
  }
  // A pointer after a normal label.
  Bytes q = header();
  addLabel(q, 3);
  q.insert(q.end(), {0xC0, 0x0C, 0, 1, 0, 1});
  TEST_ASSERT_EQUAL(0, run(q));
}

void test_label_running_past_the_end_is_dropped() {
  Bytes q = header();
  q.push_back(40);
  q.insert(q.end(), 10, uint8_t('a'));
  TEST_ASSERT_EQUAL(0, run(q));
}

void test_question_counts() {
  for (uint16_t qd : {0, 2, 0xFFFF}) {
    Bytes q = query();
    q[4] = uint8_t(qd >> 8);
    q[5] = uint8_t(qd);
    TEST_ASSERT_EQUAL(0, run(q));
  }
  Bytes an = query();
  an[7] = 1;
  TEST_ASSERT_EQUAL(0, run(an));
  Bytes ns = query();
  ns[9] = 1;
  TEST_ASSERT_EQUAL(0, run(ns));
}

// An EDNS OPT record (ARCOUNT 1) is ignored, not echoed.
void test_edns_query_is_answered() {
  Bytes q = query();
  q[11] = 1;
  const size_t questionEnd = q.size();
  q.insert(q.end(), {0, 0, 41, 0x10, 0, 0, 0, 0, 0, 0, 0});
  Bytes r;
  TEST_ASSERT_EQUAL(questionEnd + 16, run(q, &r));
  TEST_ASSERT_EQUAL(0, r[11]);  // ARCOUNT 0 in the reply
}

void test_responses_and_other_opcodes_are_dropped() {
  Bytes resp = query();
  resp[2] |= 0x80;
  TEST_ASSERT_EQUAL(0, run(resp));
  for (uint8_t op = 1; op < 16; ++op) {
    Bytes q = query();
    q[2] = uint8_t((q[2] & 0x87) | (op << 3));
    TEST_ASSERT_EQUAL(0, run(q));
  }
}

void test_a_small_reply_buffer_is_refused() {
  const Bytes q = query();
  for (size_t cap = 0; cap < q.size() + 16; ++cap) TEST_ASSERT_EQUAL(0, run(q, nullptr, cap));
  TEST_ASSERT_EQUAL(q.size() + 16, run(q, nullptr, q.size() + 16));
}

void test_null_buffers_are_refused() {
  const Bytes q = query();
  uint8_t out[kDnsMaxReplyLen];
  TEST_ASSERT_EQUAL(0, buildCaptiveDnsReply(nullptr, q.size(), kCfg, out, sizeof out));
  TEST_ASSERT_EQUAL(0, buildCaptiveDnsReply(q.data(), q.size(), kCfg, nullptr, sizeof out));
}

// ------------------------------------------------------------------ fuzz --
namespace {

uint32_t g_rng = 0x2545F491u;
uint32_t rnd() {  // xorshift32: deterministic, so a failure reproduces
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 17;
  g_rng ^= g_rng << 5;
  return g_rng;
}

// An independent reference: is q one well-formed question we should answer?
// Returns the question's end, or 0.
size_t referenceQuestionEnd(const Bytes& q) {
  if (q.size() < 12 || (q[2] & 0x80) || ((q[2] >> 3) & 0x0F)) return 0;
  if (q[4] != 0 || q[5] != 1 || q[6] || q[7] || q[8] || q[9]) return 0;
  size_t pos = 12;
  while (true) {
    if (pos >= q.size()) return 0;
    const size_t l = q[pos];
    if (l == 0) break;
    if (l > 63) return 0;
    pos += 1 + l;
    if (pos - 12 + 1 > 255) return 0;
  }
  pos += 1;
  return pos + 4 <= q.size() ? pos + 4 : 0;
}

void checkOne(const Bytes& q) {
  Bytes r;
  const size_t n = run(q, &r);
  const size_t end = referenceQuestionEnd(q);
  if (end == 0) {
    TEST_ASSERT_EQUAL(0, n);
    return;
  }
  TEST_ASSERT_TRUE(n == end || n == end + 16);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(q.data() + 12, r.data() + 12, end - 12);
  TEST_ASSERT_EQUAL(q[0], r[0]);
  TEST_ASSERT_EQUAL(q[1], r[1]);
}

}  // namespace

void test_fuzz_random_packets() {
  for (int i = 0; i < 100000; ++i) {
    Bytes q(rnd() % 600);
    for (auto& b : q) b = uint8_t(rnd());
    if (q.size() >= 12 && (rnd() & 1)) {  // often make the header plausible
      q[2] &= 0x07;
      q[4] = 0;
      q[5] = 1;
      q[6] = q[7] = q[8] = q[9] = 0;
    }
    checkOne(q);
  }
}

void test_fuzz_mutated_queries() {
  Bytes longest = header();
  for (int i = 0; i < 3; ++i) addLabel(longest, 63);
  addLabel(longest, 61);
  addTail(longest);
  const Bytes seeds[] = {query(), query(28), longest};
  for (int i = 0; i < 200000; ++i) {
    Bytes q = seeds[rnd() % 3];
    const int edits = 1 + rnd() % 4;
    for (int e = 0; e < edits; ++e) {
      switch (rnd() % 5) {
        case 0:  // flip a bit
          q[rnd() % q.size()] ^= uint8_t(1u << (rnd() % 8));
          break;
        case 1:  // new random byte
          q[rnd() % q.size()] = uint8_t(rnd());
          break;
        case 2:  // a length byte near the edges
          q[12 + rnd() % (q.size() - 12)] = uint8_t(rnd() % 2 ? 62 + rnd() % 4 : 0xC0 | (rnd() % 64));
          break;
        case 3:  // truncate
          q.resize(rnd() % (q.size() + 1));
          break;
        default:  // append junk
          for (uint32_t k = rnd() % 300; k > 0; --k) q.push_back(uint8_t(rnd()));
          break;
      }
      if (q.size() < 13) break;
    }
    checkOne(q);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_query_gets_the_ap_address);
  RUN_TEST(test_ttl_ip_and_rd_come_through);
  RUN_TEST(test_any_is_answered_like_a);
  RUN_TEST(test_other_types_get_the_error_code_and_no_answer);
  RUN_TEST(test_the_error_code_is_masked_to_four_bits);
  RUN_TEST(test_the_framework_overflow_packet_is_dropped);
  RUN_TEST(test_short_headers_are_dropped);
  RUN_TEST(test_every_truncation_is_dropped);
  RUN_TEST(test_label_length_limit);
  RUN_TEST(test_name_length_limit);
  RUN_TEST(test_the_root_name_is_fine);
  RUN_TEST(test_compression_and_reserved_labels_are_dropped);
  RUN_TEST(test_label_running_past_the_end_is_dropped);
  RUN_TEST(test_question_counts);
  RUN_TEST(test_edns_query_is_answered);
  RUN_TEST(test_responses_and_other_opcodes_are_dropped);
  RUN_TEST(test_a_small_reply_buffer_is_refused);
  RUN_TEST(test_null_buffers_are_refused);
  RUN_TEST(test_fuzz_random_packets);
  RUN_TEST(test_fuzz_mutated_queries);
  return UNITY_END();
}
