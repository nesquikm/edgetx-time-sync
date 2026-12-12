#include <string.h>
#include <unity.h>

#include "civil_time.h"
#include "crsf.h"

using namespace tsync;

void setUp() {}
void tearDown() {}

static void test_crc8_check_value() {
  // CRC-8/DVB-S2 (poly 0xD5, init 0, no reflection, xorout 0) check value.
  const char* s = "123456789";
  TEST_ASSERT_EQUAL_HEX8(0xBC, crsfCrc8(reinterpret_cast<const uint8_t*>(s), 9));
}

static void test_crc8_single_bytes() {
  // First entries of the well-known CRSF CRC table.
  const uint8_t b[] = {0x00, 0x01, 0x02, 0x03, 0xFF};
  TEST_ASSERT_EQUAL_HEX8(0x00, crsfCrc8(&b[0], 1));
  TEST_ASSERT_EQUAL_HEX8(0xD5, crsfCrc8(&b[1], 1));
  TEST_ASSERT_EQUAL_HEX8(0x7F, crsfCrc8(&b[2], 1));
  TEST_ASSERT_EQUAL_HEX8(0xAA, crsfCrc8(&b[3], 1));
  TEST_ASSERT_EQUAL_HEX8(0x00, crsfCrc8(nullptr, 0));
}

static void test_gps_time_frame_layout() {
  UtcTime t{};
  t.year = 2025;
  t.month = 6;
  t.day = 15;
  t.hour = 12;
  t.minute = 34;
  t.second = 56;
  t.millis = 250;
  uint8_t f[kCrsfGpsTimeFrameLen];
  TEST_ASSERT_EQUAL(13u, buildCrsfGpsTime(f, sizeof f, t));
  const uint8_t expected[12] = {0xEA, 0x0B, 0x03, 0x07, 0xE9, 0x06, 0x0F,
                                0x0C, 0x22, 0x38, 0x00, 0xFA};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, f, 12);
  // Length byte counts type + payload + crc; CRC covers type + payload.
  TEST_ASSERT_EQUAL(f[1] + 2, 13);
  TEST_ASSERT_EQUAL_HEX8(crsfCrc8(&f[2], f[1] - 1), f[12]);
}

static void test_gps_time_frame_rejects() {
  UtcTime t = utcFromUnix(1767225600);
  uint8_t f[kCrsfGpsTimeFrameLen];
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, 12, t));
  t.month = 0;
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, sizeof f, t));
}

// A channels frame as EdgeTX v2.12 sends it to an external CRSF module
// (pulses/crossfire.cpp createCrossfireChannelsFrame): EE 19 16, 22 bytes of
// channel data, one extra status byte, CRC: 27 bytes.
static size_t makeChannelsFrame(uint8_t* out) {
  out[0] = 0xEE;
  out[1] = 25;
  out[2] = 0x16;
  for (int i = 0; i < 23; ++i) out[3 + i] = static_cast<uint8_t>(i * 7);
  out[26] = crsfCrc8(&out[2], 24);
  return 27;
}

// What the radio actually sends to a module that never answers its
// DEVICE_INFO query (like ours): a device ping, C8 04 28 00 EA CRC
// (createCrossfirePingFrame), every frame period.
static size_t makePingFrame(uint8_t* out) {
  out[0] = 0xC8;
  out[1] = 4;
  out[2] = 0x28;
  out[3] = 0x00;
  out[4] = 0xEA;
  out[5] = crsfCrc8(&out[2], 3);
  return 6;
}

static void test_scanner_sees_the_ping_frame() {
  CrsfFrameScanner sc;
  uint8_t fr[8];
  const size_t n = makePingFrame(fr);
  CrsfFrameScanner::Result r = CrsfFrameScanner::Result::None;
  for (size_t i = 0; i < n; ++i) {
    r = sc.feed(fr[i]);
    if (i + 1 < n) TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::None);
  }
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameOk);
  TEST_ASSERT_EQUAL_HEX8(0x28, sc.lastType());
}

static void test_baud_hunter() {
  CrsfBaudHunter h(400000, 115200, 1000);
  h.start(5000);
  TEST_ASSERT_EQUAL_UINT32(400000, h.baud());
  TEST_ASSERT_FALSE(h.poll(5999));
  TEST_ASSERT_TRUE(h.poll(6000));  // a second without a frame: try the other rate
  TEST_ASSERT_EQUAL_UINT32(115200, h.baud());
  TEST_ASSERT_FALSE(h.poll(6999));
  TEST_ASSERT_TRUE(h.poll(7000));
  TEST_ASSERT_EQUAL_UINT32(400000, h.baud());
  TEST_ASSERT_TRUE(h.poll(8000));
  // Frames arrive at 115200 every 16 ms: it locks and stays.
  TEST_ASSERT_TRUE(h.onValidFrame(8010));  // first frame: worth a log line
  TEST_ASSERT_TRUE(h.locked());
  for (uint32_t t = 8026; t < 20000; t += 16) {
    TEST_ASSERT_FALSE(h.onValidFrame(t));
    TEST_ASSERT_FALSE(h.poll(t + 1));
  }
  TEST_ASSERT_EQUAL_UINT32(115200, h.baud());
  // Across a millis() wrap.
  CrsfBaudHunter w(400000, 115200, 1000);
  w.start(0xFFFFFF00u);
  TEST_ASSERT_FALSE(w.poll(0x00000100u));  // 512 ms later
  TEST_ASSERT_TRUE(w.poll(0x000002E8u));   // 1000 ms later
  // Alternate 0: never switches.
  CrsfBaudHunter fixed(400000, 0, 1000);
  fixed.start(0);
  TEST_ASSERT_FALSE(fixed.poll(5000));
  TEST_ASSERT_EQUAL_UINT32(400000, fixed.baud());
}

static void test_scanner_finds_frame_end() {
  CrsfFrameScanner sc;
  uint8_t fr[32];
  const size_t n = makeChannelsFrame(fr);
  for (size_t i = 0; i + 1 < n; ++i) {
    TEST_ASSERT_TRUE(sc.feed(fr[i]) == CrsfFrameScanner::Result::None);
  }
  TEST_ASSERT_TRUE(sc.feed(fr[n - 1]) == CrsfFrameScanner::Result::FrameOk);
  TEST_ASSERT_EQUAL_HEX8(0x16, sc.lastType());
}

static void test_scanner_resyncs_after_noise_and_bad_crc() {
  CrsfFrameScanner sc;
  uint8_t fr[32];
  const size_t n = makeChannelsFrame(fr);
  // Noise: a non-address byte, then an address followed by an impossible length.
  const uint8_t noise[] = {0x00, 0x55, 0xC8, 0xFF};
  for (uint8_t b : noise) TEST_ASSERT_TRUE(sc.feed(b) == CrsfFrameScanner::Result::None);
  CrsfFrameScanner::Result r = CrsfFrameScanner::Result::None;
  for (size_t i = 0; i < n; ++i) r = sc.feed(fr[i]);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameOk);
  // Corrupt one payload byte: the frame still ends, but with a bad CRC.
  fr[10] ^= 0x01;
  for (size_t i = 0; i < n; ++i) r = sc.feed(fr[i]);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameBadCrc);
  // Our own GPS-time frame parses back too.
  uint8_t g[kCrsfGpsTimeFrameLen];
  buildCrsfGpsTime(g, sizeof g, utcFromUnix(1767225600));
  for (size_t i = 0; i < sizeof g; ++i) r = sc.feed(g[i]);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameOk);
  TEST_ASSERT_EQUAL_HEX8(kCrsfTypeGpsTime, sc.lastType());
}

// EdgeTX's acceptance rules for a received CRSF chunk (pulses/crossfire.cpp
// _validHdr / _lenIsSane / _checkFrameCRC, TELEMETRY_RX_PACKET_SIZE = 128).
static void test_gps_time_frame_passes_edgetx_checks() {
  uint8_t f[kCrsfGpsTimeFrameLen];
  buildCrsfGpsTime(f, sizeof f, utcFromUnix(1781000000));
  TEST_ASSERT_TRUE(f[0] == 0xEA || f[0] == 0xC8);
  const unsigned pktLen = f[1] + 2u;
  TEST_ASSERT_TRUE(pktLen > 2 && pktLen < 128 - 1);
  TEST_ASSERT_EQUAL(sizeof f, pktLen);
  TEST_ASSERT_EQUAL_HEX8(crsfCrc8(&f[2], f[1] - 1), f[f[1] + 1]);
  // Payload decodes to the same calendar time the radio would use.
  const UtcTime t = utcFromUnix(1781000000);
  TEST_ASSERT_EQUAL(t.year, (f[3] << 8) | f[4]);
  TEST_ASSERT_EQUAL(t.month, f[5]);
  TEST_ASSERT_EQUAL(t.day, f[6]);
  TEST_ASSERT_EQUAL(t.hour, f[7]);
  TEST_ASSERT_EQUAL(t.minute, f[8]);
  TEST_ASSERT_EQUAL(t.second, f[9]);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_crc8_check_value);
  RUN_TEST(test_crc8_single_bytes);
  RUN_TEST(test_gps_time_frame_layout);
  RUN_TEST(test_gps_time_frame_rejects);
  RUN_TEST(test_scanner_finds_frame_end);
  RUN_TEST(test_scanner_resyncs_after_noise_and_bad_crc);
  RUN_TEST(test_gps_time_frame_passes_edgetx_checks);
  RUN_TEST(test_scanner_sees_the_ping_frame);
  RUN_TEST(test_baud_hunter);
  return UNITY_END();
}
