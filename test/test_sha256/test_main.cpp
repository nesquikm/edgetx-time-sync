// SHA-256 (lib/tsync_core/src/sha256.h): the FIPS 180-4 / NIST example
// messages, lengths around the padding boundaries, and every way of
// splitting a message into two update() calls.
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "sha256.h"

using tsync::Sha256;

void setUp() {}
void tearDown() {}

static std::string hexOf(const uint8_t* d, size_t n) {
  std::string s;
  char b[3];
  for (size_t i = 0; i < n; ++i) {
    snprintf(b, sizeof b, "%02x", d[i]);
    s += b;
  }
  return s;
}

static std::string digest(const uint8_t* m, size_t n) {
  Sha256 h;
  h.update(m, n);
  uint8_t out[Sha256::kDigestLen];
  h.finish(out);
  return hexOf(out, sizeof out);
}

static std::string digest(const std::string& m) {
  return digest(reinterpret_cast<const uint8_t*>(m.data()), m.size());
}

// Bytes (7i + 3) mod 256.
static std::vector<uint8_t> pattern(size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(i * 7 + 3);
  return v;
}

static void test_nist_vectors() {
  TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", digest("").c_str());
  TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", digest("abc").c_str());
  TEST_ASSERT_EQUAL_STRING("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                           digest("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").c_str());
  TEST_ASSERT_EQUAL_STRING("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
                           digest("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmno"
                                  "pqrlmnopqrsmnopqrstnopqrstu")
                               .c_str());
}

// A million 'a's, fed in uneven pieces.
static void test_million_a() {
  Sha256 h;
  const std::string a(2000, 'a');  // pieces of up to 1009 bytes
  size_t left = 1000000;
  size_t step = 1;
  while (left > 0) {
    const size_t n = step < left ? step : left;
    h.update(reinterpret_cast<const uint8_t*>(a.data()), n);
    left -= n;
    step = step % 997 + 13;
  }
  uint8_t out[Sha256::kDigestLen];
  h.finish(out);
  TEST_ASSERT_EQUAL_STRING("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
                           hexOf(out, sizeof out).c_str());
}

// Lengths next to the 55/56/64-byte padding boundaries (reference: Python's hashlib).
static void test_padding_boundaries() {
  const struct {
    size_t len;
    const char* hex;
  } kCases[] = {
      {55, "e7313d333c272e639f790978283f9eb392e843d0f29b7016828bb1daa4aac70b"},
      {56, "4324d65f3c103567f5589c710bc08f8523f929a9272e3af36fc968e52abc6c27"},
      {57, "35df609437dcfea3279283ab79fd554e2bf78f8f7ae2de532d8ee300b09e8f73"},
      {63, "81c80242132f230c3bd41b3e63bbcff16107339549214a99614ff26664625055"},
      {64, "39e3d7b6b5d075d37d053ad89b24b41bef4f3c29760c84447cab3f3be1882241"},
      {65, "aacca6ff74fdbb296d165a45cecfa04e5127bc008770fbbdd48006f2d2fae95e"},
      {119, "9ce7368e4daf32341631b492e80359dc9f594b48453cd0dd5bf0b19279cc177e"},
      {120, "7836b787757e95e58b3ca5aec90b1b004e8deba1e50e9675af9cabf1a13a04b5"},
      {128, "d2742f1f4ac6bb7ca2b239ee18402ba8b3f9f8e652d2a72973c2b9ba11c08cf6"},
      {130, "4d5e47a2e8510a314576c238f6ff19d389d3ef3aaaca8b2e530263a5d15741da"},
  };
  for (const auto& c : kCases) {
    const std::vector<uint8_t> m = pattern(c.len);
    TEST_ASSERT_EQUAL_STRING(c.hex, digest(m.data(), m.size()).c_str());
  }
}

// Every message of 0..130 bytes, split at every point (and in three pieces),
// gives the one-shot digest.
static void test_splits() {
  for (size_t len = 0; len <= 130; ++len) {
    const std::vector<uint8_t> m = pattern(len);
    const std::string want = digest(m.data(), len);
    for (size_t cut = 0; cut <= len; ++cut) {
      Sha256 h;
      h.update(m.data(), cut);
      h.update(m.data() + cut, len - cut);
      uint8_t out[Sha256::kDigestLen];
      h.finish(out);
      TEST_ASSERT_EQUAL_STRING(want.c_str(), hexOf(out, sizeof out).c_str());
      const size_t cut2 = cut + (len - cut) / 2;
      h.update(m.data(), cut);
      h.update(m.data() + cut, cut2 - cut);
      h.update(m.data() + cut2, len - cut2);
      h.finish(out);
      TEST_ASSERT_EQUAL_STRING(want.c_str(), hexOf(out, sizeof out).c_str());
    }
  }
}

// finish() resets: the object hashes the next message from scratch; reset()
// drops what was fed.
static void test_finish_and_reset() {
  Sha256 h;
  uint8_t out[Sha256::kDigestLen];
  h.update(reinterpret_cast<const uint8_t*>("xyz"), 3);
  h.finish(out);
  h.update(reinterpret_cast<const uint8_t*>("abc"), 3);
  h.finish(out);
  TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                           hexOf(out, sizeof out).c_str());
  const std::vector<uint8_t> junk = pattern(100);
  h.update(junk.data(), junk.size());
  h.reset();
  h.finish(out);
  TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                           hexOf(out, sizeof out).c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nist_vectors);
  RUN_TEST(test_million_a);
  RUN_TEST(test_padding_boundaries);
  RUN_TEST(test_splits);
  RUN_TEST(test_finish_and_reset);
  return UNITY_END();
}
