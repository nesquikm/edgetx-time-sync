// The firmware's own NTP client (RFC 5905/4330 client mode), as pure logic:
// the request it sends, the check of a reply, the time it gives, and the
// schedule of one attempt. src/main.cpp does the I/O (lwIP DNS in lwIP's
// thread, a UDP socket polled from loop()) and feeds the results in here.
//
// Why not lwIP's SNTP client (used until 2026-12-14): it asks one server at a
// time, waits 15 s for an answer before it moves on, and starts with a
// random 0-5 s delay that no option changes (compiled into the precompiled
// liblwip). On the bench (2026-12-13) about 1 NTP exchange in 8 with the
// first server, and some DNS lookups, were lost: each loss cost 15 s, two
// losses the whole 30 s attempt. This client asks all three servers, a
// little apart, and keeps asking:
//   - all three names are looked up at once, when the attempt starts; a
//     lookup that fails is asked again 1 s later, one with no result after
//     10 s is asked again too;
//   - server 1 is asked at once (t = 0), server 2 at 1.5 s, server 3 at 3 s
//     (or as soon as its address is known, if later);
//   - each server is asked again every 2 s until one reply checks out;
//   - the first reply that checks out sets the clock, and the attempt is over.
// A lost exchange now costs ~1.5-2 s instead of 15 s. Six requests go out in
// the first 4.5 s; with 1 exchange in 8 lost independently, all six are lost
// about 3 times in a million. The whole attempt still ends after
// TSYNC_NTP_TIMEOUT_S (the sync schedule, wifi_sync.h).
//
// A reply checks out when (checkReply(), onReply()):
//   - it is at least 48 bytes, from the address the request went to, port 123;
//   - mode 4 (server), leap indicator not 3 (unsynchronised);
//   - stratum 1-15 (0 is a kiss-o'-death: that server is not asked again in
//     this attempt; 16+ is unsynchronised);
//   - its originate timestamp is the transmit timestamp of one of the
//     requests sent to that server in this attempt (each request carries 64
//     random bits there, so a stray or forged reply can't match);
//   - its transmit timestamp is not zero;
//   - its round trip (request sent to reply read) is at most kMaxRoundTripMs.
//     The delay correction below assumes the two directions took equally
//     long; a reply that took longer was usually held up on one of them (or
//     read late: loop() can be paused, up to 15 s while a link reply waits
//     for its pin), so its time could be off by up to half the round trip.
//     It is counted as a bad reply and the server is asked again as usual.
// The time is the server's transmit time plus half the round trip less the
// server's own processing time (the usual NTP delay correction), at the
// moment the reply was read; the clock is set to it with microseconds.
// Times here: attempt schedule in ms (millis(), wrap-safe), timestamps for the
// round trip in us (esp_timer, 64-bit).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {
namespace ntp {

constexpr size_t kPacketLen = 48;  // an NTP header, no extension fields
constexpr uint16_t kPort = 123;
constexpr uint8_t kServers = 3;

constexpr uint32_t kStaggerMs = 1500;    // server i (0-based) is first asked at i x 1.5 s
constexpr uint32_t kResendMs = 2000;     // and asked again every 2 s
constexpr uint32_t kDnsRetryMs = 1000;   // a failed lookup is asked again after this
constexpr uint32_t kDnsWaitMs = 10000;   // a lookup with no result by then is asked again
constexpr uint8_t kMaxSends = 16;        // requests remembered per server (30 s / 2 s + 1)
constexpr uint32_t kMaxRoundTripMs = 1000;  // a slower answer is not used: its time is off by up to half of it

// The 48-byte request: LI 0, version 4, mode 3 (client), everything zero but
// the transmit timestamp, which carries `cookie` (the reply's originate).
void buildRequest(uint8_t* out, uint64_t cookie);

enum class Check : uint8_t {
  Ok,
  Short,           // fewer than 48 bytes
  NotServer,       // mode not 4
  Unsynchronised,  // leap indicator 3
  KissOfDeath,     // stratum 0
  BadStratum,      // stratum 16 or more
  NoTransmitTime,  // transmit timestamp zero
  WrongOriginate,  // not an answer to any request sent to that server
  WrongSource,     // not from a server's address and port 123
  SlowRoundTrip,   // an answer, but its round trip is over kMaxRoundTripMs
};
const char* checkText(Check c);

// A reply's fields that matter. Timestamps as on the wire (NTP 32.32 fixed point).
struct Reply {
  uint8_t stratum;
  uint32_t kissCode;  // the reference ID: a kiss code ("RATE", "DENY", ...) when stratum is 0
  uint64_t originate;
  uint64_t receive;   // T2
  uint64_t transmit;  // T3
};

// Parses and checks everything but the originate and the source (onReply()).
Check checkReply(const uint8_t* buf, size_t len, Reply* r);

// An NTP timestamp as Unix microseconds. Seconds of 0x80000000 and above are
// era 0 (1968-2036), below are era 1 (2036-2104), as lwIP's SNTP did.
int64_t ntpToUnixUs(uint64_t ts);

// The Unix time (us) at the local moment t4Us the reply was read, for a
// request sent at t1Us (local us): T3 + (round trip - server's time) / 2. The
// server's time (T3 - T2) is taken as 0 if negative and at most the round trip.
int64_t unixUsAtReceive(const Reply& r, uint64_t t1Us, uint64_t t4Us);

// Unix us as timeval-style seconds and microseconds (0..999999, floor).
void splitUnixUs(int64_t us, int64_t* sec, uint32_t* usec);

// One attempt's servers and schedule. Not thread-safe: one task drives it.
class Session {
 public:
  enum class Dns : uint8_t { Idle, Pending, Resolved, Failed };
  struct Action {
    enum class Kind : uint8_t { None, Resolve, Send } kind;
    uint8_t server;  // 0-based
  };

  // A new attempt at nowMs: forgets the last one (and its answer).
  void start(uint32_t nowMs);
  // Ends the attempt (Wi-Fi off). The state stays readable for the log.
  void stop() { running_ = false; }
  // Asking: started, not stopped, no reply checked out yet.
  bool running() const { return running_ && answeredBy_ == 0; }

  // The next thing to do now; call again until None. Resolve: start a lookup
  // of the server's name (then onDns() with its result). Send: send it a
  // request now (then onSent()). Each is handed out once: a Send that is
  // never reported counts as not sent, and its server is asked again 2 s later.
  Action poll(uint32_t nowMs);

  // A lookup's result. ok false: it failed (asked again in kDnsRetryMs).
  // addr: the IPv4 address as the socket API stores it (network order).
  void onDns(uint8_t server, bool ok, uint32_t addr, uint32_t nowMs);
  // A request went out (ok), or sendto() failed. cookie: its transmit timestamp.
  void onSent(uint8_t server, uint64_t cookie, uint64_t t1Us, bool ok);
  // A datagram from srcAddr:srcPort (network-order address, host-order port),
  // read at t4Us (nowMs: the same moment in ms). Ok: it is the answer; *unixUs = the Unix time at t4Us, and
  // the attempt is over (running() false). Anything else (SlowRoundTrip
  // included) is ignored (and counted for the log), and the attempt goes on.
  Check onReply(uint32_t srcAddr, uint16_t srcPort, const uint8_t* buf, size_t len, uint64_t t4Us, uint32_t nowMs,
                int64_t* unixUs);

  // 1..3: the server whose reply set the clock in this attempt; 0 = none (yet).
  uint8_t answeredBy() const { return answeredBy_; }
  // ms from start() to that reply.
  uint32_t answeredAfterMs() const { return answeredAfterMs_; }
  // Requests sent in this attempt, all servers together.
  uint32_t requestsSent() const;
  bool hasAddress(uint8_t server) const { return server < kServers && s_[server].dns == Dns::Resolved; }
  uint32_t address(uint8_t server) const { return server < kServers ? s_[server].addr : 0; }
  // What the server did in this attempt, for the [ntp] log lines: "answered",
  // "asked, no answer (3 requests)", "no address (DNS failed 2 times)", ...
  // Returns the length written (snprintf-style, truncated to cap).
  size_t describe(uint8_t server, char* out, size_t cap) const;

 private:
  struct Sent {
    uint64_t cookie;
    uint64_t t1Us;
    uint8_t seq;  // 1 = the server's first request in this attempt
  };
  struct Server {
    Dns dns;
    uint32_t addr;
    uint32_t dnsAtMs;      // Pending: when asked; Failed: when it failed
    uint8_t dnsFailures;
    bool asked;            // the first Send was handed out
    uint32_t nextSendMs;   // the next Send is due (once asked, or first due)
    uint8_t sends;         // requests that went out
    uint8_t sendFailures;  // sendto() failed
    Sent sent[kMaxSends];  // the latest kMaxSends, ring
    uint8_t badReplies;    // replies that didn't check out (not counting KoD)
    Check lastBad;
    bool kissed;           // a kiss-o'-death: not asked again
    uint32_t kissCode;
    bool answered;
    uint8_t answeredSeq;   // which of its requests the reply answered
  };
  static bool reached(uint32_t now, uint32_t t) { return static_cast<int32_t>(now - t) >= 0; }

  Server s_[kServers] = {};
  uint32_t startMs_ = 0;
  bool running_ = false;
  uint8_t answeredBy_ = 0;
  uint32_t answeredAfterMs_ = 0;
};

}  // namespace ntp
}  // namespace tsync
