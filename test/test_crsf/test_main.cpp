#include <string.h>
#include <unity.h>

#include <initializer_list>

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
  t = utcFromUnix(1767225600);
  t.millis = 1000;
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, sizeof f, t));
  t.millis = 999;
  TEST_ASSERT_EQUAL(13u, buildCrsfGpsTime(f, sizeof f, t));
  // EdgeTX stores year - 2000 in a uint8_t, and its RTC year - 1900 in
  // another: only 2000..2155 survive.
  t.year = 1999;
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, sizeof f, t));
  t.year = 2156;
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, sizeof f, t));
  t.year = 2000;
  TEST_ASSERT_EQUAL(13u, buildCrsfGpsTime(f, sizeof f, t));
  t.year = 2155;
  TEST_ASSERT_EQUAL(13u, buildCrsfGpsTime(f, sizeof f, t));
  // Every other field, just past its limit; and no buffer.
  TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(nullptr, sizeof f, t));
  const UtcTime good = utcFromUnix(1767225600);
  for (int field = 0; field < 7; ++field) {
    UtcTime b = good;
    switch (field) {
      case 0: b.month = 13; break;
      case 1: b.day = 0; break;
      case 2: b.day = 32; break;
      case 3: b.hour = 24; break;
      case 4: b.minute = 60; break;
      case 5: b.second = 60; break;
      default: b.millis = 1000; break;
    }
    TEST_ASSERT_EQUAL(0u, buildCrsfGpsTime(f, sizeof f, b));
  }
  UtcTime edge = good;
  edge.month = 12;
  edge.day = 31;
  edge.hour = 23;
  edge.minute = 59;
  edge.second = 59;
  TEST_ASSERT_EQUAL(13u, buildCrsfGpsTime(f, sizeof f, edge));
}

// Length byte limits: 2..62 (the whole frame must fit 64 bytes).
static void test_scanner_length_limits() {
  CrsfFrameScanner sc;
  sc.feed(0xC8);
  sc.feed(0x01);  // impossible length 1
  TEST_ASSERT_TRUE(sc.feed(0x00) == CrsfFrameScanner::Result::None);
  // Length 2: type + CRC, no payload. A legal frame, CRC over the type only.
  CrsfFrameScanner empty;
  const uint8_t type = 0x28;
  TEST_ASSERT_TRUE(empty.feed(0xC8) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(0x02) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(type) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(crsfCrc8(&type, 1)) == CrsfFrameScanner::Result::FrameOk);
  TEST_ASSERT_EQUAL_HEX8(0x28, empty.lastType());
  // And the byte after it starts a new frame search.
  TEST_ASSERT_TRUE(empty.feed(0xC8) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(0x02) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(type) == CrsfFrameScanner::Result::None);
  TEST_ASSERT_TRUE(empty.feed(static_cast<uint8_t>(crsfCrc8(&type, 1) ^ 1)) ==
                   CrsfFrameScanner::Result::FrameBadCrc);
  // Length 63 (a 65-byte frame) is refused even with a good CRC.
  CrsfFrameScanner big;
  uint8_t f[65] = {0xC8, 63};
  for (int i = 2; i < 64; ++i) f[i] = 0x10;
  f[64] = crsfCrc8(&f[2], 62);
  CrsfFrameScanner::Result r = CrsfFrameScanner::Result::None;
  for (uint8_t x : f) r = big.feed(x);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::None);
  // Length 62 (a 64-byte frame) is accepted.
  CrsfFrameScanner max;
  f[1] = 62;
  f[63] = crsfCrc8(&f[2], 61);
  for (int i = 0; i < 64; ++i) r = max.feed(f[i]);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameOk);
  // An impossible length byte may itself be the next frame's address.
  CrsfFrameScanner sc2;
  uint8_t g[kCrsfGpsTimeFrameLen];
  buildCrsfGpsTime(g, sizeof g, utcFromUnix(1767225600));  // starts EA 0B
  sc2.feed(0xC8);  // then 0xEA as "length" (234): really the next address
  for (uint8_t x : g) r = sc2.feed(x);
  TEST_ASSERT_TRUE(r == CrsfFrameScanner::Result::FrameOk);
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
  // Same rate twice: never switches.
  CrsfBaudHunter same(400000, 400000, 1000);
  same.start(0);
  TEST_ASSERT_FALSE(same.poll(5000));
  // Silence after a lock unlocks; the next frame is "first" again.
  CrsfBaudHunter un(400000, 115200, 1000);
  un.start(0);
  un.onValidFrame(10);
  TEST_ASSERT_TRUE(un.poll(2000));
  TEST_ASSERT_FALSE(un.locked());
  TEST_ASSERT_TRUE(un.onValidFrame(2010));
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

// The bay-side reply logic main.cpp's crsfTask runs (CrsfResponder).
static void feedFrame(CrsfResponder& r, const uint8_t* f, size_t n, uint32_t now) {
  for (size_t i = 0; i < n; ++i) r.onByte(f[i], now);
}

static void test_responder_answers_right_after_a_frame() {
  CrsfResponder r(400000, 115200, 1000, 250);
  r.start(0);
  uint8_t ping[8];
  const size_t n = makePingFrame(ping);
  // Nothing received: nothing to answer.
  TEST_ASSERT_TRUE(r.poll(1, true, true) == CrsfResponder::Action::None);
  feedFrame(r, ping, n, 4);
  TEST_ASSERT_TRUE(r.poll(4, true, true) == CrsfResponder::Action::Send);
  r.onSent(4);
  // The next pings within 250 ms: no answer.
  for (uint32_t t = 8; t < 254; t += 4) {
    feedFrame(r, ping, n, t);
    TEST_ASSERT_TRUE(r.poll(t, true, true) == CrsfResponder::Action::None);
  }
  feedFrame(r, ping, n, 256);
  TEST_ASSERT_TRUE(r.poll(256, true, true) == CrsfResponder::Action::Send);
}

static void test_responder_holds_back() {
  CrsfResponder r(400000, 115200, 1000, 250);
  r.start(0);
  uint8_t ping[8], ch[32];
  const size_t n = makePingFrame(ping);
  const size_t m = makeChannelsFrame(ch);
  // More bytes waiting in the receive buffer: the radio is still talking.
  feedFrame(r, ping, n, 4);
  TEST_ASSERT_TRUE(r.poll(4, false, true) == CrsfResponder::Action::None);
  // Wi-Fi busy or portal up: no reply.
  feedFrame(r, ping, n, 8);
  TEST_ASSERT_TRUE(r.poll(8, true, false) == CrsfResponder::Action::None);
  // The last byte read did not end a frame (a frame ended earlier in the drain).
  feedFrame(r, ping, n, 12);
  feedFrame(r, ch, 5, 12);
  TEST_ASSERT_TRUE(r.poll(12, true, true) == CrsfResponder::Action::None);
  // The rest of that frame arrives: now the last byte ends a frame.
  feedFrame(r, ch + 5, m - 5, 16);
  TEST_ASSERT_TRUE(r.poll(16, true, true) == CrsfResponder::Action::Send);
  r.onSent(16);
  // A frame with a bad CRC never triggers a reply.
  ch[10] ^= 1;
  feedFrame(r, ch, m, 300);
  TEST_ASSERT_TRUE(r.poll(300, true, true) == CrsfResponder::Action::None);
  // poll() consumes the "frame ended" flag: a second poll doesn't send again.
  feedFrame(r, ping, n, 304);
  TEST_ASSERT_TRUE(r.poll(304, true, false) == CrsfResponder::Action::None);
  TEST_ASSERT_TRUE(r.poll(305, true, true) == CrsfResponder::Action::None);
}

static void test_responder_hunts_and_reports_lock() {
  CrsfResponder r(400000, 115200, 1000, 250);
  r.start(0);
  TEST_ASSERT_TRUE(r.poll(999, true, true) == CrsfResponder::Action::None);
  TEST_ASSERT_TRUE(r.poll(1000, true, true) == CrsfResponder::Action::SwitchBaud);
  TEST_ASSERT_EQUAL_UINT32(115200, r.baud());
  // Half a frame, then the switch: the scanner restarts, so a fresh frame works.
  uint8_t ping[8];
  const size_t n = makePingFrame(ping);
  feedFrame(r, ping, 3, 1500);
  TEST_ASSERT_TRUE(r.poll(2000, true, true) == CrsfResponder::Action::SwitchBaud);
  TEST_ASSERT_EQUAL_UINT32(400000, r.baud());
  bool lockReported = false;
  for (size_t i = 0; i < n; ++i) lockReported |= r.onByte(ping[i], 2004);
  TEST_ASSERT_TRUE(lockReported);
  TEST_ASSERT_TRUE(r.poll(2004, true, true) == CrsfResponder::Action::Send);
  // Later frames don't report the lock again.
  r.onSent(2004);
  lockReported = false;
  for (size_t i = 0; i < n; ++i) lockReported |= r.onByte(ping[i], 2008);
  TEST_ASSERT_FALSE(lockReported);
}

// The period is wrap-safe and inclusive: exactly periodMs after the last send
// is allowed, also across the millis() overflow (every ~49.7 days).
static void test_responder_period_is_exact_and_wrap_safe() {
  for (uint32_t t0 : {1000u, 4294967295u - 100u, 4294967295u - 250u, 4294967295u}) {
    CrsfResponder r(400000, 115200, 1000, 250);
    r.start(t0);
    uint8_t ping[8];
    const size_t n = makePingFrame(ping);
    feedFrame(r, ping, n, t0);
    TEST_ASSERT_TRUE(r.poll(t0, true, true) == CrsfResponder::Action::Send);
    r.onSent(t0);
    for (uint32_t d : {1u, 50u, 100u, 249u}) {  // before and after the wrap
      feedFrame(r, ping, n, t0 + d);
      TEST_ASSERT_TRUE(r.poll(t0 + d, true, true) == CrsfResponder::Action::None);
    }
    feedFrame(r, ping, n, t0 + 250);
    TEST_ASSERT_TRUE(r.poll(t0 + 250, true, true) == CrsfResponder::Action::Send);
    r.onSent(t0 + 250);
    // And it keeps going, not stalled by the wrap.
    feedFrame(r, ping, n, t0 + 500);
    TEST_ASSERT_TRUE(r.poll(t0 + 500, true, true) == CrsfResponder::Action::Send);
  }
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
  RUN_TEST(test_scanner_length_limits);
  RUN_TEST(test_responder_answers_right_after_a_frame);
  RUN_TEST(test_responder_holds_back);
  RUN_TEST(test_responder_hunts_and_reports_lock);
  RUN_TEST(test_responder_period_is_exact_and_wrap_safe);
  return UNITY_END();
}
