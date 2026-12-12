// The app image head check before a firmware update (lib/tsync_core/src/
// image_check.h, docs/lua-link.md §7.1): every rule and its boundaries, the
// descriptor grammar, and a fuzz run. Every input lives in a heap block of
// exactly its own size, so a read past its end is caught by AddressSanitizer.
#include <unity.h>

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "image_check.h"

using namespace tsync::image;
using Bytes = std::vector<uint8_t>;

void setUp() {}
void tearDown() {}

static void put32(Bytes& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

static Bytes descBytes(const std::string& text) {
  Bytes d(kDescLen, 0);
  memcpy(d.data(), text.data(), text.size() < kDescLen ? text.size() : kDescLen);
  return d;
}

// A head with the layout of a real build: magic, 5 segments, chip 5 at 12,
// the hash flag at 23, the first segment (DROM at 0x3C0B0020, 0x2C3A8 bytes)
// at 24, the IDF app descriptor magic at 32, ours at 288.
static Bytes realHead(const std::string& desc = "TSYNC-IMAGE 1 XIAO NMEA 1.1.0+1a2b3c4") {
  Bytes h(kHeadLen, 0);
  h[0] = 0xE9;
  h[1] = 5;
  h[2] = 0x02;  // SPI mode, size/freq: not checked
  h[3] = 0x2F;
  put32(h, 4, 0x42000000 + 0x1A4);  // entry point
  h[12] = 0x05;
  h[13] = 0x00;
  h[23] = 1;
  put32(h, 24, 0x3C0B0020);
  put32(h, 28, 0x2C3A8);
  put32(h, 32, 0xABCD5432);
  const char* proj = "arduino-lib-builder";
  memcpy(&h[32 + 48], proj, strlen(proj));
  const Bytes d = descBytes(desc);
  memcpy(&h[kDescOffset], d.data(), kDescLen);
  return h;
}

static Check check(const Bytes& b, const char* board = "XIAO", const char* variant = "NMEA", Desc* desc = nullptr) {
  uint8_t* p = static_cast<uint8_t*>(malloc(b.empty() ? 1 : b.size()));
  if (!b.empty()) memcpy(p, b.data(), b.size());
  const Check c = checkHead(b.empty() ? nullptr : p, b.size(), board, variant, desc);
  free(p);
  return c;
}

static bool parse(const Bytes& d, Desc& out) {
  uint8_t* p = static_cast<uint8_t*>(malloc(d.empty() ? 1 : d.size()));
  if (!d.empty()) memcpy(p, d.data(), d.size());
  const bool ok = parseDesc(p, d.size(), out);
  free(p);
  return ok;
}

static void test_real_layout_passes() {
  Desc d;
  TEST_ASSERT_TRUE(check(realHead(), "XIAO", "NMEA", &d) == Check::Ok);
  TEST_ASSERT_EQUAL_STRING("XIAO", d.board);
  TEST_ASSERT_EQUAL_STRING("NMEA", d.variant);
  TEST_ASSERT_EQUAL_STRING("1.1.0+1a2b3c4", d.version);
  // Longer input (the whole first chunks) is fine: only the head counts.
  Bytes more = realHead();
  more.resize(1000, 0x55);
  TEST_ASSERT_TRUE(check(more) == Check::Ok);
  // No desc pointer: fine too.
  TEST_ASSERT_TRUE(check(realHead(), "XIAO", "NMEA", nullptr) == Check::Ok);
}

static void test_magic_and_length() {
  Bytes h = realHead();
  h[0] = 0xE8;
  TEST_ASSERT_TRUE(check(h) == Check::Magic);
  TEST_ASSERT_TRUE(check(Bytes()) == Check::Magic);
  TEST_ASSERT_TRUE(checkHead(nullptr, 400, "XIAO", "NMEA", nullptr) == Check::Magic);
  // Zero bytes of a valid head: nothing read, Magic.
  const Bytes v = realHead();
  TEST_ASSERT_TRUE(checkHead(v.data(), 0, "XIAO", "NMEA", nullptr) == Check::Magic);
  // Short: Magic if even byte 0 is wrong, else Desc.
  Bytes s = realHead();
  s.resize(kHeadLen - 1);
  TEST_ASSERT_TRUE(check(s) == Check::Desc);
  s.resize(1);
  TEST_ASSERT_TRUE(check(s) == Check::Desc);
  s[0] = 0;
  TEST_ASSERT_TRUE(check(s) == Check::Magic);
}

static void test_segment_count_and_chip() {
  for (int n = 0; n < 256; ++n) {
    Bytes h = realHead();
    h[1] = static_cast<uint8_t>(n);
    TEST_ASSERT_TRUE(check(h) == (n >= 1 && n <= 16 ? Check::Ok : Check::Chip));
  }
  const uint16_t chips[] = {0x0000, 0x0002, 0x0004, 0x0009, 0x000C, 0x0500, 0x0105, 0xFFFF};
  for (uint16_t c : chips) {
    Bytes h = realHead();
    h[12] = static_cast<uint8_t>(c);
    h[13] = static_cast<uint8_t>(c >> 8);
    TEST_ASSERT_TRUE(check(h) == Check::Chip);
  }
}

static void test_hash_flag() {
  for (int v = 0; v < 256; ++v) {
    Bytes h = realHead();
    h[23] = static_cast<uint8_t>(v);
    TEST_ASSERT_TRUE(check(h) == (v == 1 ? Check::Ok : Check::NoHash));
  }
}

static void test_first_segment() {
  const struct {
    uint32_t load;
    uint32_t len;
    bool ok;
  } kCases[] = {
      {0x3C000000, 320, true},   {0x3C7FFFFF, 320, true},   {0x3BFFFFFF, 320, false}, {0x3C800000, 320, false},
      {0x3C0B0020, 319, false},  {0x3C0B0020, 0, false},    {0x42000020, 0x2C3A8, false},
      {0x3FC80000, 0x2C3A8, false}, {0xBC000000, 320, false}, {0x3C000000, 0xFFFFFFFF, true},
      {0x003C0000, 320, false},
  };
  for (const auto& c : kCases) {
    Bytes h = realHead();
    put32(h, 24, c.load);
    put32(h, 28, c.len);
    TEST_ASSERT_TRUE(check(h) == (c.ok ? Check::Ok : Check::Segment));
  }
}

static void test_app_desc_magic() {
  const uint32_t bad[] = {0, 0x3254CDAB, 0xABCD5433, 0xBBCD5432, 0xABCD5431};
  for (uint32_t m : bad) {
    Bytes h = realHead();
    put32(h, 32, m);
    TEST_ASSERT_TRUE(check(h) == Check::AppDesc);
  }
}

static void test_board_and_variant() {
  Desc d;
  TEST_ASSERT_TRUE(check(realHead(), "SUPERMINI", "NMEA", &d) == Check::Board);
  TEST_ASSERT_EQUAL_STRING("XIAO", d.board);  // filled for the message
  TEST_ASSERT_EQUAL_STRING("1.1.0+1a2b3c4", d.version);
  TEST_ASSERT_TRUE(check(realHead(), "XIAO", "CRSF", &d) == Check::Variant);
  TEST_ASSERT_EQUAL_STRING("NMEA", d.variant);
  TEST_ASSERT_TRUE(check(realHead(), nullptr, "NMEA") == Check::Board);
  TEST_ASSERT_TRUE(check(realHead(), "XIAO", nullptr) == Check::Variant);
  TEST_ASSERT_TRUE(check(realHead(), "xiao", "NMEA") == Check::Board);
  TEST_ASSERT_TRUE(check(realHead(), "XIAO ", "NMEA") == Check::Board);
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 SUPERMINI CRSF 2"), "SUPERMINI", "CRSF", &d) == Check::Ok);
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 OTHER NMEA 2"), "OTHER", "NMEA") == Check::Ok);
  // A build without the link (NOLINK) parses, and is refused by every
  // firmware that runs the link (NMEA): it could never be confirmed.
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 XIAO NOLINK 2"), "XIAO", "NMEA", &d) == Check::Variant);
  TEST_ASSERT_EQUAL_STRING("NOLINK", d.variant);
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 XIAO NOLINK 2"), "XIAO", "CRSF") == Check::Variant);
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 XIAO NOLINK 2"), "XIAO", "NOLINK") == Check::Ok);  // pure function
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 XIAO NMEA 2"), "XIAO", "NOLINK") == Check::Variant);
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 OTHER NMEA 2"), "XIAO", "NMEA") == Check::Board);
  // A bad descriptor is Desc, whatever the board: nothing to compare.
  TEST_ASSERT_TRUE(check(realHead("TSYNC-IMAGE 1 PICO NMEA 2"), "XIAO", "NMEA", &d) == Check::Desc);
  TEST_ASSERT_EQUAL_STRING("", d.board);
  // Order: the first failing rule wins.
  Bytes h = realHead("garbage");
  h[23] = 0;
  TEST_ASSERT_TRUE(check(h) == Check::NoHash);
}

static void test_check_words() {
  TEST_ASSERT_EQUAL_STRING("OK", checkWord(Check::Ok));
  TEST_ASSERT_EQUAL_STRING("MAGIC", checkWord(Check::Magic));
  TEST_ASSERT_EQUAL_STRING("CHIP", checkWord(Check::Chip));
  TEST_ASSERT_EQUAL_STRING("NOHASH", checkWord(Check::NoHash));
  TEST_ASSERT_EQUAL_STRING("SEGMENT", checkWord(Check::Segment));
  TEST_ASSERT_EQUAL_STRING("APPDESC", checkWord(Check::AppDesc));
  TEST_ASSERT_EQUAL_STRING("DESC", checkWord(Check::Desc));
  TEST_ASSERT_EQUAL_STRING("BOARD", checkWord(Check::Board));
  TEST_ASSERT_EQUAL_STRING("VARIANT", checkWord(Check::Variant));
}

static void test_desc_grammar() {
  const char* good[] = {
      "TSYNC-IMAGE 1 XIAO NMEA 1",
      "TSYNC-IMAGE 1 SUPERMINI CRSF 1.1.0",
      "TSYNC-IMAGE 1 OTHER NMEA !~",
      "TSYNC-IMAGE 1 SUPERMINI NMEA 12345678901234567890123456789012",  // 32: the longest version
      "TSYNC-IMAGE 1 XIAO NOLINK 1.1.0",
      "TSYNC-IMAGE 1 SUPERMINI NOLINK 12345678901234567890123456789012",  // 63 bytes: the longest text
  };
  for (const char* g : good) {
    Desc d;
    TEST_ASSERT_TRUE_MESSAGE(parse(descBytes(g), d), g);
    TEST_ASSERT_EQUAL_STRING(strrchr(g, ' ') + 1, d.version);
  }
  const char* bad[] = {
      "",
      "TSYNC-IMAGE 1 ",
      "TSYNC-IMAGE 2 XIAO NMEA 1",
      "TSYNC-IMAGE 1 XIAO NMEA",
      "TSYNC-IMAGE 1 XIAO NMEA ",
      "TSYNC-IMAGE 1 XIAO  NMEA 1",
      "TSYNC-IMAGE 1  XIAO NMEA 1",
      "TSYNC-IMAGE 1 XIAO NMEA  1",
      "TSYNC-IMAGE 1 XIAO NMEA 1 ",
      "TSYNC-IMAGE 1 XIAO NMEA 1 2",
      "TSYNC-IMAGE 1 XIAO",
      "TSYNC-IMAGE 1 XIAO ",
      "TSYNC-IMAGE 1 XIAO NMEA*",
      "TSYNC-IMAGE 1 xiao NMEA 1",
      "TSYNC-IMAGE 1 XIAO nmea 1",
      "TSYNC-IMAGE 1 XIA NMEA 1",
      "TSYNC-IMAGE 1 XIAOX NMEA 1",
      "TSYNC-IMAGE 1 SUPERMINIX NMEA 1",
      "TSYNC-IMAGE 1 SUPERMINIXYZW NMEA 1",
      "TSYNC-IMAGE 1 XIAO NMEAX 1",
      "TSYNC-IMAGE 1 XIAO CRSFNMEA 1",
      "TSYNC-IMAGE 1 XIAO NOLINKX 1",
      "TSYNC-IMAGE 1 XIAO NOLIN 1",
      "TSYNC-IMAGE 1 XIAO nolink 1",
      "TSYNC-IMAGE 1 XIAO NMEA 1*2",
      "TSYNC-IMAGE 1 XIAO NMEA 1\x7F",
      "TSYNC-IMAGE 1 XIAO NMEA 1\x80",
      "TSYNC-IMAGE 1 XIAO NMEA 1\x1F",
      "TSYNC-IMAGE 1 XIAO NMEA \t",
      "TSYNC-IMAGE 1 SUPERMINI NMEA 123456789012345678901234567890123",  // 33
      "tsync-image 1 XIAO NMEA 1",
      "TSYNC-IMAGE 1XIAO NMEA 1",
      " TSYNC-IMAGE 1 XIAO NMEA 1",
  };
  for (const char* b : bad) {
    Desc d;
    memset(&d, 0x55, sizeof d);
    TEST_ASSERT_FALSE_MESSAGE(parse(descBytes(b), d), b);
    TEST_ASSERT_EQUAL_STRING("", d.board);  // cleared
    TEST_ASSERT_EQUAL_STRING("", d.version);
  }
  // Exactly kDescLen bytes; NULs to the end.
  Desc d;
  Bytes x = descBytes("TSYNC-IMAGE 1 XIAO NMEA 1");
  x.push_back(0);
  TEST_ASSERT_FALSE(parse(x, d));
  x.resize(kDescLen - 1);
  TEST_ASSERT_FALSE(parse(x, d));
  TEST_ASSERT_FALSE(parse(Bytes(), d));
  TEST_ASSERT_FALSE(parseDesc(nullptr, kDescLen, d));
  for (size_t at = 26; at < kDescLen; ++at) {
    Bytes y = descBytes("TSYNC-IMAGE 1 XIAO NMEA 1");
    y[at] = 'x';
    TEST_ASSERT_FALSE(parse(y, d));
  }
  // No NUL at all: 64 text bytes.
  std::string full = "TSYNC-IMAGE 1 XIAO NMEA ";
  full += std::string(kDescLen - full.size(), '1');
  TEST_ASSERT_FALSE(parse(descBytes(full), d));
  // The longest valid text, with exactly one NUL after it, still has room.
  TEST_ASSERT_TRUE(parse(descBytes("TSYNC-IMAGE 1 SUPERMINI CRSF 12345678901234567890123456789012"), d));
}

// Random heads (mutations of a valid one, random bytes, every length 0..400):
// never a crash or an out-of-bounds read, Ok only for a head that is valid
// by the rules checked independently here.
static void test_fuzz() {
  uint32_t seed = 4242;
  auto rnd = [&]() {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7FFF;
  };
  for (size_t len = 0; len <= 400; ++len) {
    Bytes h = realHead();
    h.resize(len, 0xAA);
    const Check c = check(h);
    TEST_ASSERT_TRUE(c == (len == 0 ? Check::Magic : len < kHeadLen ? Check::Desc : Check::Ok));
    Bytes r(len);
    for (auto& b : r) b = static_cast<uint8_t>(rnd());
    check(r);
  }
  int oks = 0;
  for (int iter = 0; iter < 50000; ++iter) {
    Bytes h = realHead();
    const int muts = 1 + rnd() % 4;
    for (int m = 0; m < muts; ++m) {
      const size_t at = rnd() % h.size();
      // Mostly in the checked bytes and the descriptor.
      const size_t pos = rnd() % 2 ? at : (rnd() % 2 ? rnd() % 36 : kDescOffset + rnd() % kDescLen);
      h[pos] = static_cast<uint8_t>(rnd() % 4 == 0 ? rnd() : h[pos] ^ (1u << (rnd() % 8)));
    }
    Desc d;
    const Check c = check(h, "XIAO", "NMEA", &d);
    if (c == Check::Ok) {
      ++oks;
      TEST_ASSERT_EQUAL_HEX8(0xE9, h[0]);
      TEST_ASSERT_TRUE(h[1] >= 1 && h[1] <= 16);
      TEST_ASSERT_TRUE(h[12] == 5 && h[13] == 0 && h[23] == 1);
      TEST_ASSERT_EQUAL_HEX8(0x3C, h[27]);
      TEST_ASSERT_TRUE(h[26] <= 0x7F);
      TEST_ASSERT_TRUE(h[32] == 0x32 && h[33] == 0x54 && h[34] == 0xCD && h[35] == 0xAB);
      TEST_ASSERT_EQUAL_MEMORY("TSYNC-IMAGE 1 XIAO NMEA ", &h[kDescOffset], 24);
      TEST_ASSERT_EQUAL_UINT8(0, h[kDescLen + kDescOffset - 1]);
    }
    if (c == Check::Ok || c == Check::Board || c == Check::Variant) {
      TEST_ASSERT_TRUE(strlen(d.version) >= 1 && strlen(d.version) <= kMaxVersion);
    } else {
      TEST_ASSERT_EQUAL_STRING("", d.board);
    }
  }
  TEST_ASSERT_TRUE(oks > 100);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_real_layout_passes);
  RUN_TEST(test_magic_and_length);
  RUN_TEST(test_segment_count_and_chip);
  RUN_TEST(test_hash_flag);
  RUN_TEST(test_first_segment);
  RUN_TEST(test_app_desc_magic);
  RUN_TEST(test_board_and_variant);
  RUN_TEST(test_check_words);
  RUN_TEST(test_desc_grammar);
  RUN_TEST(test_fuzz);
  return UNITY_END();
}
