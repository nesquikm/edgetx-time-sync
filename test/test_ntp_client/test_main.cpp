// ntp_client.h: the request, the reply check, the time it gives, and one
// attempt's schedule (lookups, the staggered and repeated requests, the
// reply that ends it), driven the way src/main.cpp drives it.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "ntp_client.h"

using tsync::ntp::Check;
using tsync::ntp::Reply;
using tsync::ntp::Session;
using Kind = tsync::ntp::Session::Action::Kind;

void setUp() {}
void tearDown() {}

// 2026-12-14 00:00:00 UTC.
constexpr int64_t kUnix = 1797206400;
constexpr uint32_t kNtpSec = 0xEEC9B000u;  // kUnix + 2208988800
constexpr uint64_t kTs = static_cast<uint64_t>(kNtpSec) << 32;

constexpr uint32_t kAddr[3] = {0x01C8A9A2u, 0x0423EFD8u, 0x0A0B0C0Du};  // three addresses (network order)

static void put64(uint8_t* p, uint64_t v) {
  for (int i = 7; i >= 0; --i) {
    p[i] = static_cast<uint8_t>(v & 0xFF);
    v >>= 8;
  }
}

static uint64_t get64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}

// A server's reply to a request with transmit timestamp `cookie`.
static void reply(uint8_t* buf, uint64_t cookie, uint64_t t2 = kTs, uint64_t t3 = kTs, uint8_t stratum = 1,
                  uint8_t li = 0, uint8_t mode = 4) {
  memset(buf, 0, tsync::ntp::kPacketLen);
  buf[0] = static_cast<uint8_t>((li << 6) | (4 << 3) | mode);
  buf[1] = stratum;
  memcpy(buf + 12, stratum == 0 ? "RATE" : "GOOG", 4);
  put64(buf + 24, cookie);
  put64(buf + 32, t2);
  put64(buf + 40, t3);
}

// A driver for one Session, as the firmware's: polls, records every action,
// and reports sends with a cookie made from (server, request number).
struct Driver {
  Session s;
  uint32_t sends[3][32];  // when each request went out (ms)
  uint8_t sendCount[3] = {0, 0, 0};
  uint8_t resolves[3] = {0, 0, 0};
  bool sendOk = true;

  static uint64_t cookie(uint8_t server, uint8_t n) { return 0xC0FFEE0000000000ull | (server << 8) | n; }

  void run(uint32_t now) {
    for (int guard = 0; guard < 16; ++guard) {
      const Session::Action a = s.poll(now);
      if (a.kind == Kind::None) return;
      if (a.kind == Kind::Resolve) {
        ++resolves[a.server];
      } else {
        const uint8_t n = sendCount[a.server];
        if (sendOk && n < 32) sends[a.server][n] = now;
        if (sendOk) ++sendCount[a.server];
        s.onSent(a.server, cookie(a.server, n), static_cast<uint64_t>(now) * 1000, sendOk);
      }
    }
    TEST_FAIL_MESSAGE("poll() never said None");
  }
  void resolveAll(uint32_t now) {
    for (uint8_t i = 0; i < 3; ++i) s.onDns(i, true, kAddr[i], now);
  }
};

// The request: 48 bytes, LI 0, version 4, mode 3, the cookie as transmit time.
static void test_request() {
  uint8_t b[48];
  memset(b, 0xAA, sizeof b);
  tsync::ntp::buildRequest(b, 0x0123456789ABCDEFull);
  TEST_ASSERT_EQUAL_HEX8(0x23, b[0]);
  for (int i = 1; i < 40; ++i) TEST_ASSERT_EQUAL_HEX8(0, b[i]);
  TEST_ASSERT_TRUE(get64(b + 40) == 0x0123456789ABCDEFull);
}

// Every way a reply can fail the check, and one that passes.
static void test_check_reply() {
  uint8_t b[64];
  Reply r;
  reply(b, 42);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::Ok);
  TEST_ASSERT_TRUE(r.originate == 42);
  TEST_ASSERT_TRUE(r.transmit == kTs);
  TEST_ASSERT_EQUAL_UINT8(1, r.stratum);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 64, &r) == Check::Ok);  // longer (extension fields, MAC): fine
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 47, &r) == Check::Short);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 0, &r) == Check::Short);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(nullptr, 48, &r) == Check::Short);
  reply(b, 42, kTs, kTs, 1, 0, 3);  // our own request echoed back (mode 3)
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::NotServer);
  reply(b, 42, kTs, kTs, 1, 0, 5);  // broadcast
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::NotServer);
  reply(b, 42, kTs, kTs, 2, 3);  // LI 3: the server's clock is not synchronised
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::Unsynchronised);
  reply(b, 42, 0, 0, 0, 3);  // a kiss-o'-death (stratum 0, LI 3 as RFC 5905 sends it)
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::KissOfDeath);
  TEST_ASSERT_EQUAL_HEX32(0x52415445, r.kissCode);  // "RATE"
  reply(b, 42, kTs, kTs, 0, 0);  // stratum 0 with LI 0 and timestamps: still a kiss-o'-death, never a time
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::KissOfDeath);
  reply(b, 42, kTs, kTs, 16);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::BadStratum);
  reply(b, 42, kTs, kTs, 255);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::BadStratum);
  reply(b, 42, kTs, kTs, 15);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::Ok);
  reply(b, 42, kTs, 0);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, &r) == Check::NoTransmitTime);
  TEST_ASSERT_TRUE(tsync::ntp::checkReply(b, 48, nullptr) == Check::NoTransmitTime);
  TEST_ASSERT_EQUAL_STRING("not an answer to our request", tsync::ntp::checkText(Check::WrongOriginate));
}

// NTP timestamps as Unix time, both eras, the fraction in microseconds.
static void test_ntp_to_unix() {
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(kTs) == kUnix * 1000000);
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(kTs | 0x80000000u) == kUnix * 1000000 + 500000);
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(kTs | 0xFFFFFFFFu) == kUnix * 1000000 + 999999);
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(0x83AA7E8000000000ull) == 0);  // 1970-01-01
  // Era 1: NTP second 0 is 2036-02-07 06:28:16 UTC.
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(0) == 2085978496LL * 1000000);
  TEST_ASSERT_TRUE(tsync::ntp::ntpToUnixUs(static_cast<uint64_t>(0x7FFFFFFFu) << 32) ==
                   (2085978496LL + 0x7FFFFFFFLL) * 1000000);
}

// The delay correction: T3 + (round trip - server time) / 2.
static void test_time_at_receive() {
  Reply r = Reply();
  r.receive = kTs;
  r.transmit = kTs + (static_cast<uint64_t>(1) << 32) / 50;  // the server took 20 ms (to within 1 us)
  const int64_t t3 = tsync::ntp::ntpToUnixUs(r.transmit);
  TEST_ASSERT_TRUE(t3 - kUnix * 1000000 == 19999);
  // 100 ms round trip, 20 ms of it in the server: 40 ms each way.
  TEST_ASSERT_TRUE(tsync::ntp::unixUsAtReceive(r, 1000000, 1100000) == t3 + 40000 + 0);
  // A server time longer than the round trip (its clock stepped): no correction past 0.
  TEST_ASSERT_TRUE(tsync::ntp::unixUsAtReceive(r, 1000000, 1010000) == t3);
  // T2 after T3 (nonsense): server time 0, half the round trip.
  Reply b = r;
  b.receive = r.transmit + (static_cast<uint64_t>(1) << 32);
  TEST_ASSERT_TRUE(tsync::ntp::unixUsAtReceive(b, 1000000, 1100000) == t3 + 50000);
  // No receive time: the same.
  b.receive = 0;
  TEST_ASSERT_TRUE(tsync::ntp::unixUsAtReceive(b, 1000000, 1100000) == t3 + 50000);
  // A read before the send (can't happen): no correction.
  TEST_ASSERT_TRUE(tsync::ntp::unixUsAtReceive(r, 2000000, 1000000) == t3);
}

static void test_split() {
  int64_t s;
  uint32_t us;
  tsync::ntp::splitUnixUs(kUnix * 1000000 + 123456, &s, &us);
  TEST_ASSERT_TRUE(s == kUnix);
  TEST_ASSERT_EQUAL_UINT32(123456, us);
  tsync::ntp::splitUnixUs(kUnix * 1000000, &s, &us);
  TEST_ASSERT_TRUE(s == kUnix);
  TEST_ASSERT_EQUAL_UINT32(0, us);
  tsync::ntp::splitUnixUs(-1, &s, &us);  // floor, not truncation
  TEST_ASSERT_TRUE(s == -1);
  TEST_ASSERT_EQUAL_UINT32(999999, us);
}

// The schedule with every lookup answered at once and no reply: all three
// names looked up at the start; server 1 asked at 0, server 2 at 1.5 s,
// server 3 at 3 s, each again every 2 s, until the 30 s attempt ends.
static void test_schedule() {
  Driver d;
  d.s.start(0);
  d.run(0);
  for (uint8_t i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_UINT8(1, d.resolves[i]);
  d.resolveAll(0);
  for (uint32_t t = 0; t < 30000; t += 1) d.run(t);
  const uint32_t first[3] = {0, 1333, 2666};
  for (uint8_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_UINT32(first[i], d.sends[i][0]);
    for (uint8_t n = 1; n < d.sendCount[i]; ++n) TEST_ASSERT_EQUAL_UINT32(first[i] + 2000u * n, d.sends[i][n]);
    TEST_ASSERT_EQUAL_UINT8(1, d.resolves[i]);  // no lookup again once resolved
  }
  TEST_ASSERT_EQUAL_UINT8(15, d.sendCount[0]);  // 0, 2, ..., 28 s
  TEST_ASSERT_EQUAL_UINT8(15, d.sendCount[1]);  // 1.333 ... 29.333 s
  TEST_ASSERT_EQUAL_UINT8(14, d.sendCount[2]);  // 2.666 ... 28.666 s
  TEST_ASSERT_EQUAL_UINT32(44, d.s.requestsSent());
  TEST_ASSERT_TRUE(d.s.running());
  TEST_ASSERT_EQUAL_UINT8(0, d.s.answeredBy());
  // The [ntp] timeout line's words for each: the first 8 send times.
  char t[160];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("asked, no answer (15 requests, sent at 0, 2000, 4000, 6000, 8000, 10000, 12000, 14000 ms +7 more)", t);
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("asked, no answer (14 requests, sent at 2666, 4666, 6666, 8666, 10666, 12666, 14666, 16666 ms +6 more)", t);
  // The attempt ends (Wi-Fi off): nothing more to do, nothing accepted.
  d.s.stop();
  TEST_ASSERT_FALSE(d.s.running());
  TEST_ASSERT_TRUE(d.s.poll(30000).kind == Kind::None);
  uint8_t b[48];
  reply(b, Driver::cookie(0, 14));
  int64_t u = 0;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 30000000, 30000, &u) != Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(0, d.s.answeredBy());
}

// After a loop stall frees several addresses at once, the least recently
// asked server goes first, then the next (ntp_client.cpp poll()). Asked
// 0 (s0), 1333 (s1), 2000 (s0), 2666 (s2); nothing polled from 3000 until
// 12500: s1, s0, s2, 0.666 s apart (neither the server order nor the most
// recent first).
static void test_least_recently_asked_first() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  for (uint32_t t = 0; t <= 3000; ++t) d.run(t);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[1]);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[2]);
  for (uint32_t t = 12500; t < 14400; ++t) d.run(t);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[1]);
  TEST_ASSERT_EQUAL_UINT32(12500, d.sends[1][1]);
  TEST_ASSERT_EQUAL_UINT8(3, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT32(12500 + 666, d.sends[0][2]);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[2]);
  TEST_ASSERT_EQUAL_UINT32(12500 + 2 * 666, d.sends[2][1]);
}

// The first reply that checks out ends the attempt; it names the server and
// sets the time corrected for the round trip.
static void test_first_good_reply_wins() {
  Driver d;
  d.s.start(1000);
  d.run(1000);
  d.resolveAll(1020);
  for (uint32_t t = 1020; t <= 2570; t += 1) d.run(t);  // server 1 at 1.02 s, server 2 at 2.333 s
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[1]);
  TEST_ASSERT_EQUAL_UINT32(2333, d.sends[1][0]);
  // Server 2 answers its request (sent at 2333 ms) 76 ms later.
  uint8_t b[48];
  reply(b, Driver::cookie(1, 0));
  int64_t u = 0;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[1], 123, b, 48, 2409000, 2409, &u) == Check::Ok);
  TEST_ASSERT_TRUE(u == kUnix * 1000000 + 38000);
  TEST_ASSERT_EQUAL_UINT8(2, d.s.answeredBy());
  TEST_ASSERT_EQUAL_UINT32(1409, d.s.answeredAfterMs());
  TEST_ASSERT_FALSE(d.s.running());
  TEST_ASSERT_TRUE(d.s.poll(5000).kind == Kind::None);  // no more requests
  // A second answer (server 1 after all) changes nothing.
  reply(b, Driver::cookie(0, 0));
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 2700000, 2700, &u) != Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(2, d.s.answeredBy());
  char t[80];
  d.s.describe(1, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("answered (sent at 1333 ms)", t);  // ms after start(): the "connected" line
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("asked, no answer (1 request, sent at 20 ms)", t);
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("not asked yet", t);
}

// A late answer to an earlier request is matched to that request, and timed
// from it: within kMaxRoundTripMs it counts; later it is a bad reply (its
// time could be off by half its round trip) and the attempt goes on.
static void test_late_answer_to_an_earlier_request() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  for (uint32_t t = 0; t <= 4000; t += 1) d.run(t);  // server 1: 0, 2, 4 s
  TEST_ASSERT_EQUAL_UINT8(3, d.sendCount[0]);
  uint8_t b[48];
  reply(b, Driver::cookie(0, 1));  // the one sent at 2 s, read at 4.1 s: 2.1 s round trip
  int64_t u = 0;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 4100000, 4100, &u) == Check::SlowRoundTrip);
  TEST_ASSERT_EQUAL_INT64(0, u);
  TEST_ASSERT_TRUE(d.s.running());
  TEST_ASSERT_EQUAL_UINT8(0, d.s.answeredBy());
  char t[128];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("asked, no answer (3 requests, sent at 0, 2000, 4000 ms), 1 bad reply (round trip over 1 s)",
                           t);
  // The one sent at 4 s, read 1 s later (the limit itself): it counts.
  reply(b, Driver::cookie(0, 2));
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 5000000, 5000, &u) == Check::Ok);
  TEST_ASSERT_TRUE(u == kUnix * 1000000 + 500000);
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("answered (request 3 of 3; sent at 0, 2000, 4000 ms), 1 bad reply (round trip over 1 s)", t);
}

// A reply with a zero originate answers nothing, even if a request had gone
// out with a zero transmit timestamp (the firmware never sends one).
static void test_zero_originate() {
  Session s;
  s.start(0);
  for (int guard = 0; guard < 8 && s.poll(0).kind != Kind::None; ++guard) {
  }
  s.onDns(0, true, kAddr[0], 0);
  const Session::Action a = s.poll(0);
  TEST_ASSERT_TRUE(a.kind == Kind::Send);
  s.onSent(0, 0, 0, true);
  uint8_t b[48];
  reply(b, 0);
  int64_t u = 0;
  TEST_ASSERT_TRUE(s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::WrongOriginate);
  TEST_ASSERT_TRUE(s.running());
}

// The round-trip limit, to the microsecond: 1 s counts, 1 s + 1 us doesn't;
// a reply read before its request went out (a broken clock) doesn't either.
static void test_round_trip_limit() {
  for (int k = 0; k < 3; ++k) {
    Driver d;
    d.s.start(0);
    d.run(0);
    d.resolveAll(0);
    d.run(0);  // server 1's request, t1 = 0
    uint8_t b[48];
    reply(b, Driver::cookie(0, 0));
    int64_t u = 0;
    if (k == 0) {
      TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 1000000, 1000, &u) == Check::Ok);
      TEST_ASSERT_TRUE(u == kUnix * 1000000 + 500000);
    } else if (k == 1) {
      TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 1000001, 1000, &u) == Check::SlowRoundTrip);
      TEST_ASSERT_TRUE(d.s.running());
    } else {
      // Read 1 us before its request went out.
      for (uint32_t t = 0; t <= 2000; t += 1) d.run(t);  // second request at 2 s, t1 = 2000000
      reply(b, Driver::cookie(0, 1));
      TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 1999999, 2000, &u) == Check::SlowRoundTrip);
      TEST_ASSERT_TRUE(d.s.running());
    }
  }
  TEST_ASSERT_EQUAL_STRING("round trip over 1 s", tsync::ntp::checkText(Check::SlowRoundTrip));
}

// Replies that don't check out are counted and ignored; the attempt goes on.
static void test_bad_replies_are_ignored() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  d.run(0);
  uint8_t b[64];
  int64_t u = 0;
  // Not from a server's address, or not from port 123.
  reply(b, Driver::cookie(0, 0));
  TEST_ASSERT_TRUE(d.s.onReply(0x08080808u, 123, b, 48, 100000, 100, &u) == Check::WrongSource);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 124, b, 48, 100000, 100, &u) == Check::WrongSource);
  // An originate we never sent (a stray, a forged or an old attempt's reply).
  reply(b, 0x1234);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::WrongOriginate);
  reply(b, 0);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::WrongOriginate);
  // The right originate, from the wrong server (server 2 was not asked this).
  reply(b, Driver::cookie(0, 0));
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[1], 123, b, 48, 100000, 100, &u) == Check::WrongOriginate);
  // Short, garbled mode, unsynchronised, stratum 16, no transmit time.
  reply(b, Driver::cookie(0, 0));
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 47, 100000, 100, &u) == Check::Short);
  reply(b, Driver::cookie(0, 0), kTs, kTs, 1, 0, 3);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::NotServer);
  reply(b, Driver::cookie(0, 0), kTs, kTs, 2, 3);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::Unsynchronised);
  reply(b, Driver::cookie(0, 0), kTs, kTs, 16);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::BadStratum);
  reply(b, Driver::cookie(0, 0), kTs, 0);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 100000, 100, &u) == Check::NoTransmitTime);
  TEST_ASSERT_TRUE(d.s.running());
  TEST_ASSERT_EQUAL_UINT8(0, d.s.answeredBy());
  TEST_ASSERT_TRUE(u == 0);
  char t[128];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("asked, no answer (1 request, sent at 0 ms), 7 bad replies (no transmit time)", t);
  d.s.describe(1, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("not asked yet, 1 bad reply (not an answer to our request)", t);
  // Still asking, and a good reply still wins.
  for (uint32_t t2 = 10; t2 <= 2000; t2 += 1) d.run(t2);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[0]);
  reply(b, Driver::cookie(0, 1));
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 2050000, 2050, &u) == Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(1, d.s.answeredBy());
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("answered (request 2 of 2; sent at 0, 2000 ms), 7 bad replies (no transmit time)", t);
}

// A kiss-o'-death (that answers our request): that server is not asked
// again in this attempt; the others are. A forged one changes nothing.
static void test_kiss_of_death() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  d.run(0);
  uint8_t b[48];
  int64_t u = 0;
  reply(b, 0x5555, 0, 0, 0, 3);  // not an answer to our request
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::WrongOriginate);
  reply(b, Driver::cookie(0, 0), 0, 0, 0, 3);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 60000, 60, &u) == Check::KissOfDeath);
  TEST_ASSERT_TRUE(d.s.running());
  for (uint32_t t = 10; t < 30000; t += 1) d.run(t);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(15, d.sendCount[1]);
  char t[128];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING(
      "kiss-o'-death RATE, not asked again (1 request, sent at 0 ms), 1 bad reply (not an answer to our request)", t);
}

// Lookups: a failed one is asked again 1 s later, one without a result
// again after 10 s; a server whose turn passed while it had no address is
// asked as soon as it has one.
static void test_dns_failures() {
  Driver d;
  d.s.start(0);
  d.run(0);
  char t[80];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("no address (no DNS answer yet)", t);
  d.s.onDns(0, false, 0, 100);  // server 1: no answer from DNS
  d.s.onDns(1, true, kAddr[1], 100);
  d.s.onDns(2, true, 0, 100);   // an "answer" without an address is a failure too
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("no address (DNS failed 1 time)", t);
  for (uint32_t now = 100; now < 1100; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, d.resolves[0]);
  TEST_ASSERT_EQUAL_UINT8(0, d.sendCount[0]);
  d.run(1100);
  TEST_ASSERT_EQUAL_UINT8(2, d.resolves[0]);  // asked again 1 s after it failed
  TEST_ASSERT_EQUAL_UINT8(2, d.resolves[2]);
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("no address (DNS failed 1 time, asked again)", t);
  for (uint32_t now = 1110; now < 2200; now += 1) d.run(now);
  d.s.onDns(0, true, kAddr[0], 2200);
  for (uint32_t now = 2200; now <= 2333; now += 1) d.run(now);
  // Its turn (0 s) has passed: as soon as the spacing allows, 1 s (two addresses) after server 2's.
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT32(2333, d.sends[0][0]);
  TEST_ASSERT_EQUAL_UINT32(1333, d.sends[1][0]);  // server 2 on time
  // Server 3's second lookup never comes back: asked again 10 s later.
  for (uint32_t now = 2334; now < 11100; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(2, d.resolves[2]);
  d.run(11100);
  TEST_ASSERT_EQUAL_UINT8(3, d.resolves[2]);
  // A late result of a lookup is taken; a second one is ignored.
  d.s.onDns(2, true, kAddr[2], 11200);
  d.s.onDns(2, false, 0, 11210);
  TEST_ASSERT_TRUE(d.s.hasAddress(2));
  TEST_ASSERT_EQUAL_HEX32(kAddr[2], d.s.address(2));
  d.run(11210);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[2]);
  TEST_ASSERT_EQUAL_UINT32(11210, d.sends[2][0]);
  // No DNS at all: the attempt times out with every server described.
  Driver n;
  n.s.start(0);
  for (uint32_t now = 0; now < 30000; now += 10) n.run(now);  // no lookup ever comes back
  TEST_ASSERT_EQUAL_UINT8(3, n.resolves[1]);                       // 0, 10, 20 s
  TEST_ASSERT_EQUAL_UINT32(0, n.s.requestsSent());
  n.s.describe(1, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("no address (no DNS answer yet)", t);
}

// lwIP's DNS failing after ~7 s, every time: asked again 1 s later each time.
static void test_dns_fails_repeatedly() {
  Driver d;
  d.s.start(0);
  uint32_t failAt[3] = {0, 0, 0};
  for (uint32_t now = 0; now < 30000; now += 10) {
    const uint8_t before[3] = {d.resolves[0], d.resolves[1], d.resolves[2]};
    d.run(now);
    for (uint8_t i = 0; i < 3; ++i) {
      if (d.resolves[i] != before[i]) failAt[i] = now + 7000;
      if (failAt[i] == now) d.s.onDns(i, false, 0, now);
    }
  }
  // Lookups at 0, 8, 16, 24 s (fails at 7, 15, 23 s), the fourth still out at 30 s.
  TEST_ASSERT_EQUAL_UINT8(4, d.resolves[0]);
  char t[80];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("no address (DNS failed 3 times, asked again)", t);
  TEST_ASSERT_EQUAL_UINT32(0, d.s.requestsSent());
}

// sendto() failed: not counted as asked; asked again 2 s later.
static void test_send_failure() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  d.sendOk = false;
  d.run(0);
  char t[80];
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("not asked (sending failed)", t);
  d.sendOk = true;
  for (uint32_t now = 10; now <= 2000; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT32(2000, d.sends[0][0]);
}

// Two names at one address (the same anycast service twice): the reply is
// matched to the name whose request it answers.
static void test_shared_address() {
  Driver d;
  d.s.start(0);
  d.run(0);
  for (uint8_t i = 0; i < 3; ++i) d.s.onDns(i, true, kAddr[0], 0);
  for (uint32_t now = 0; now <= 2000; now += 1) d.run(now);
  // One address: asked at 0 (server 1) and 2 s (server 2, never asked before), not at 1.333 s.
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[1]);
  TEST_ASSERT_EQUAL_UINT32(2000, d.sends[1][0]);
  uint8_t b[48];
  reply(b, Driver::cookie(1, 0));
  int64_t u = 0;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 2100000, 2100, &u) == Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(2, d.s.answeredBy());
}

// Bug from the bench (2026-12-13): a reply to server 3's request, from the
// address it shares with server 1, was counted as a bad reply ("not an
// answer to our request") against server 1. It is matched across the names
// first; one that answers none of them counts once.
static void test_shared_address_reply_not_blamed_on_the_other_name() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.s.onDns(0, true, kAddr[0], 0);
  d.s.onDns(1, true, kAddr[1], 0);
  d.s.onDns(2, true, kAddr[0], 0);  // pool.ntp.org gave cloudflare's address
  for (uint32_t now = 0; now <= 4400; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[2]);  // server 3 asked once, at 4.333 s (its address's turn)
  TEST_ASSERT_EQUAL_UINT32(4333, d.sends[2][0]);
  uint8_t b[48];
  int64_t u = 0;
  // A stray first: counted once, on server 1 (the first name at that address), not on server 3.
  reply(b, 0x5151);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 4340000, 4340, &u) == Check::WrongOriginate);
  char t[128];
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_NULL(strstr(t, "bad"));
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_NOT_NULL(strstr(t, "1 bad reply (not an answer to our request)"));
  // Server 3's answer: no bad reply for server 1 because of it.
  reply(b, Driver::cookie(2, 0));
  const uint32_t at = d.sends[2][0] + 50;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, at * 1000ull, at, &u) == Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(3, d.s.answeredBy());
  d.s.describe(0, t, sizeof t);
  TEST_ASSERT_NOT_NULL(strstr(t, "1 bad reply"));  // still only the stray
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_NULL(strstr(t, "bad"));
}

// A kiss-o'-death stops the address, under every name that has it.
static void test_kiss_of_death_shared_address() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.s.onDns(0, true, kAddr[0], 0);
  d.s.onDns(1, true, kAddr[1], 0);
  d.s.onDns(2, true, kAddr[0], 0);
  d.run(0);
  uint8_t b[48];
  int64_t u = 0;
  reply(b, Driver::cookie(0, 0), 0, 0, 0, 3);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::KissOfDeath);
  for (uint32_t now = 1; now < 30000; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(0, d.sendCount[2]);
  TEST_ASSERT_EQUAL_UINT8(14, d.sendCount[1]);  // the other address alone: every 2 s (2 ... 28 s)
  TEST_ASSERT_EQUAL_UINT32(2000, d.sends[1][0]);  // 2 s after the last request, server 1's
  char t[128];
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("kiss-o'-death RATE, not asked again (0 requests)", t);
}

// The same, when the other name's lookup comes back only after the kiss: the
// address stays stopped (it was asked again before this was checked).
static void test_kiss_of_death_late_lookup() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.s.onDns(0, true, kAddr[0], 0);
  d.s.onDns(1, true, kAddr[1], 0);
  d.run(0);
  uint8_t b[48];
  int64_t u = 0;
  reply(b, Driver::cookie(0, 0), 0, 0, 0, 3);
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::KissOfDeath);
  for (uint32_t now = 1; now < 5000; now += 1) d.run(now);
  d.s.onDns(2, true, kAddr[0], 5000);  // pool.ntp.org, late, at the kissed address
  for (uint32_t now = 5000; now < 30000; now += 1) d.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT8(0, d.sendCount[2]);
  char t[128];
  d.s.describe(2, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("kiss-o'-death RATE, not asked again (0 requests)", t);
  // A late lookup at another address is not stopped by it.
  Driver e;
  e.s.start(0);
  e.run(0);
  e.s.onDns(0, true, kAddr[0], 0);
  e.run(0);
  reply(b, Driver::cookie(0, 0), 0, 0, 0, 3);
  TEST_ASSERT_TRUE(e.s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::KissOfDeath);
  e.s.onDns(2, true, kAddr[2], 100);
  for (uint32_t now = 100; now < 3000; now += 1) e.run(now);
  TEST_ASSERT_EQUAL_UINT8(1, e.sendCount[2]);
}

// Every request, in time order, as (ms, server).
struct SendLog {
  uint32_t at[128];
  uint8_t server[128];
  uint32_t n = 0;
  void collect(const Driver& d) {
    n = 0;
    uint8_t k[3] = {0, 0, 0};
    for (;;) {
      int best = -1;
      for (uint8_t i = 0; i < 3; ++i) {
        if (k[i] < d.sendCount[i] && (best < 0 || d.sends[i][k[i]] < d.sends[best][k[best]])) best = i;
      }
      if (best < 0 || n >= 128) return;
      at[n] = d.sends[best][k[best]];
      server[n++] = static_cast<uint8_t>(best);
      ++k[best];
    }
  }
};

// Server load: no address is asked more often than every 2 s (ntpd's default
// rate-limit guard time), whichever names share it, and the attempt's
// requests stay bounded (44 in 30 s at most, as before), for random lookup
// delays, failures and address sharing.
static void test_rate_limits_hold() {
  uint32_t seed = 777;
  auto rnd = [&seed](uint32_t m) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) % m;
  };
  for (int k = 0; k < 300; ++k) {
    Driver d;
    d.s.start(0);
    uint32_t addr[3], dnsAt[3];
    bool fails[3];
    for (uint8_t i = 0; i < 3; ++i) {
      addr[i] = kAddr[rnd(3)];
      dnsAt[i] = rnd(4) == 0 ? rnd(12000) : rnd(300);
      fails[i] = rnd(6) == 0;
    }
    for (uint32_t now = 0; now < 30000; now += 2) {
      for (uint8_t i = 0; i < 3; ++i) {
        if (now == (dnsAt[i] & ~1u)) d.s.onDns(i, !fails[i], addr[i], now);
      }
      d.run(now);
    }
    SendLog l;
    l.collect(d);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(44, l.n);
    for (uint32_t x = 0; x < l.n; ++x) {
      for (uint32_t y = x + 1; y < l.n; ++y) {
        if (addr[l.server[x]] == addr[l.server[y]]) TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2000, l.at[y] - l.at[x]);
      }
    }
  }
}

// The bench (2026-12-13) saw losses in bursts right after joining: every
// request in the first 0-4 s lost, the first one after answered. Here every
// request sent before T is lost and every later one answered after 76 ms,
// for T = 0..10 s: the answer comes from the first request at or after T,
// which goes out at most 1.333 s after T in the first 1.333 s and at most
// 0.667 s after T from then on (the previous schedule: 1.5 s, then 1 s).
// Also with two names at one address (two addresses: at most 1 s after 1.333 s).
static void test_burst_loss() {
  for (int shared = 0; shared < 2; ++shared) {
    for (uint32_t T = 0; T <= 10000; T += 50) {
      Driver d;
      d.s.start(0);
      d.run(0);
      d.s.onDns(0, true, kAddr[0], 0);
      d.s.onDns(1, true, kAddr[1], 0);
      d.s.onDns(2, true, shared ? kAddr[0] : kAddr[2], 0);
      uint32_t answered = 0;
      for (uint32_t now = 0; now < 30000 && answered == 0; now += 2) {
        d.run(now);
        for (uint8_t i = 0; i < 3 && answered == 0; ++i) {
          for (uint8_t n = 0; n < d.sendCount[i] && answered == 0; ++n) {
            if (d.sends[i][n] < T || d.sends[i][n] + 76 != now) continue;
            uint8_t b[48];
            reply(b, Driver::cookie(i, n));
            int64_t u;
            const uint32_t at = shared && i == 2 ? kAddr[0] : kAddr[i];
            if (d.s.onReply(at, 123, b, 48, now * 1000ull, now, &u) == Check::Ok) answered = now;
          }
        }
      }
      TEST_ASSERT_NOT_EQUAL(0, answered);
      uint32_t bound;
      if (!shared) {
        bound = T <= 1334 ? 1334 : 668;
      } else {
        bound = T <= 1334 ? 1334 : 1000;
      }
      char msg[48];
      snprintf(msg, sizeof msg, "T=%lu shared=%d", static_cast<unsigned long>(T), shared);
      TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(T + bound + 76, answered, msg);
    }
  }
}

// Only the latest 16 requests per server are remembered.
static void test_request_ring() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  for (uint32_t now = 0; now <= 34000; now += 1) d.run(now);  // past 30 s: the firmware stops at 30 s
  TEST_ASSERT_EQUAL_UINT8(18, d.sendCount[0]);
  uint8_t b[48];
  int64_t u = 0;
  reply(b, Driver::cookie(0, 1));  // overwritten
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 34100000, 34100, &u) == Check::WrongOriginate);
  reply(b, Driver::cookie(0, 2));  // the oldest still held: matched (and too late)
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 34100000, 34100, &u) == Check::SlowRoundTrip);
  reply(b, Driver::cookie(0, 17));  // the latest, sent at 34 s
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 34100000, 34100, &u) == Check::Ok);
  TEST_ASSERT_TRUE(u == kUnix * 1000000 + 50000);
}

// A new attempt forgets the last one.
static void test_restart() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  d.run(0);
  uint8_t b[48];
  reply(b, Driver::cookie(0, 0));
  int64_t u = 0;
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 50000, 50, &u) == Check::Ok);
  TEST_ASSERT_EQUAL_UINT8(1, d.s.answeredBy());
  d.s.start(60000);
  TEST_ASSERT_TRUE(d.s.running());
  TEST_ASSERT_EQUAL_UINT8(0, d.s.answeredBy());
  TEST_ASSERT_EQUAL_UINT32(0, d.s.requestsSent());
  TEST_ASSERT_FALSE(d.s.hasAddress(0));
  // The old attempt's request is not ours any more (no address yet: unknown source).
  TEST_ASSERT_TRUE(d.s.onReply(kAddr[0], 123, b, 48, 60100000, 60100, &u) == Check::WrongSource);
  const Session::Action a = d.s.poll(60000);
  TEST_ASSERT_TRUE(a.kind == Kind::Resolve);
}

// millis() wraps after ~49.7 days: the schedule stays right across it.
static void test_millis_wrap() {
  Driver d;
  const uint32_t t0 = 0xFFFFFC00u;  // 1024 ms before the wrap
  d.s.start(t0);
  d.run(t0);
  d.resolveAll(t0);
  for (uint32_t k = 0; k <= 5000; k += 1) d.run(t0 + k);
  TEST_ASSERT_EQUAL_UINT8(3, d.sendCount[0]);
  TEST_ASSERT_EQUAL_UINT32(t0 + 2000, d.sends[0][1]);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[1]);
  TEST_ASSERT_EQUAL_UINT32(t0 + 1333, d.sends[1][0]);
  TEST_ASSERT_EQUAL_UINT32(t0 + 3333, d.sends[1][1]);
  TEST_ASSERT_EQUAL_UINT8(2, d.sendCount[2]);
  TEST_ASSERT_EQUAL_UINT32(t0 + 2666, d.sends[2][0]);
}

// The point of it all: with 1 exchange in 8 lost on every server (more than
// the bench's worst, 2026-12-13) and a 76 ms round trip, every one of 20000
// simulated attempts gets its answer in under 6 s, most at once. lwIP's SNTP
// needed 15 s (plus its 0-5 s start delay) for each loss.
static void test_lossy_network() {
  uint32_t seed = 12345;
  auto lost = [&seed]() {
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 16) & 7) == 0;
  };
  uint32_t worst = 0, atOnce = 0;
  const uint32_t n = 20000;
  for (uint32_t k = 0; k < n; ++k) {
    Driver d;
    d.s.start(0);
    d.run(0);
    d.resolveAll(10);
    // In-flight answers: (server, request, arrival).
    struct Flight {
      uint8_t server, req;
      uint32_t at;
    } f[64];
    uint8_t flights = 0;
    uint8_t seen[3] = {0, 0, 0};
    uint32_t answered = 0;
    for (uint32_t now = 10; now < 30000 && answered == 0; now += 2) {
      d.run(now);
      for (uint8_t i = 0; i < 3; ++i) {
        while (seen[i] < d.sendCount[i]) {
          if (!lost() && flights < 64) f[flights++] = {i, seen[i], d.sends[i][seen[i]] + 76};
          ++seen[i];
        }
      }
      for (uint8_t j = 0; j < flights && answered == 0; ++j) {
        if (f[j].at != now) continue;
        uint8_t b[48];
        reply(b, Driver::cookie(f[j].server, f[j].req));
        int64_t u;
        if (d.s.onReply(kAddr[f[j].server], 123, b, 48, now * 1000ull, now, &u) == Check::Ok) answered = now;
      }
    }
    TEST_ASSERT_NOT_EQUAL(0, answered);
    if (answered > worst) worst = answered;
    if (answered <= 90) ++atOnce;
  }
  TEST_ASSERT_LESS_THAN_UINT32(6000, worst);
  TEST_ASSERT_GREATER_THAN_UINT32(n * 8 / 10, atOnce);  // ~7/8 on the first request
}

// The log text fits a small buffer without overflowing it.
static void test_describe_truncates() {
  Driver d;
  d.s.start(0);
  d.run(0);
  d.resolveAll(0);
  for (uint32_t now = 0; now <= 4000; now += 1) d.run(now);
  char t[12];
  memset(t, 'x', sizeof t);
  const size_t w = d.s.describe(0, t, 8);
  TEST_ASSERT_EQUAL_UINT32(7, w);
  TEST_ASSERT_EQUAL_STRING("asked, ", t);
  TEST_ASSERT_EQUAL_CHAR('x', t[8]);
  TEST_ASSERT_EQUAL_UINT32(0, d.s.describe(0, t, 0));
  TEST_ASSERT_EQUAL_UINT32(0, d.s.describe(3, t, sizeof t));
  TEST_ASSERT_EQUAL_STRING("", t);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_request);
  RUN_TEST(test_check_reply);
  RUN_TEST(test_ntp_to_unix);
  RUN_TEST(test_time_at_receive);
  RUN_TEST(test_split);
  RUN_TEST(test_schedule);
  RUN_TEST(test_least_recently_asked_first);
  RUN_TEST(test_first_good_reply_wins);
  RUN_TEST(test_late_answer_to_an_earlier_request);
  RUN_TEST(test_round_trip_limit);
  RUN_TEST(test_zero_originate);
  RUN_TEST(test_bad_replies_are_ignored);
  RUN_TEST(test_kiss_of_death);
  RUN_TEST(test_dns_failures);
  RUN_TEST(test_dns_fails_repeatedly);
  RUN_TEST(test_send_failure);
  RUN_TEST(test_shared_address);
  RUN_TEST(test_shared_address_reply_not_blamed_on_the_other_name);
  RUN_TEST(test_kiss_of_death_shared_address);
  RUN_TEST(test_kiss_of_death_late_lookup);
  RUN_TEST(test_rate_limits_hold);
  RUN_TEST(test_burst_loss);
  RUN_TEST(test_request_ring);
  RUN_TEST(test_restart);
  RUN_TEST(test_millis_wrap);
  RUN_TEST(test_lossy_network);
  RUN_TEST(test_describe_truncates);
  return UNITY_END();
}
