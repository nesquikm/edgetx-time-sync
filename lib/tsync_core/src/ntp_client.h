// The firmware's own NTP client (RFC 5905/4330 client mode), as pure logic:
// the request it sends, the check of a reply, the time it gives, and the
// schedule of one attempt. src/main.cpp does the I/O (lwIP DNS in lwIP's
// thread, a UDP socket polled from loop()) and feeds the results in here.
//
// Why not lwIP's SNTP client (used before 0.2.0): it asks one server at a
// time, waits 15 s for an answer before it moves on, and starts with a
// random 0-5 s delay that no option changes (compiled into the precompiled
// liblwip). On the bench (2026-12-13) about 1 NTP exchange in 8 with the
// first server, and some DNS lookups, were lost: each loss cost 15 s, two
// losses the whole 30 s attempt. This client asks all three servers, a
// little apart, and keeps asking:
//   - all three names are looked up at once, when the attempt starts; a
//     lookup that fails is asked again 1 s later, one with no result after
//     10 s is asked again too;
//   - server 1 may be asked at once (t = 0), server 2 from 1.333 s, server 3
//     from 2.667 s (or as soon as its address is known, if later);
//   - an address is asked at most once every 2 s (kResendMs), whichever
//     server names it: two names that share an address (pool.ntp.org often
//     gives one of time.cloudflare.com's) are one server to it;
//   - requests to different addresses go out at least 2 s / (number of
//     addresses) apart, so with three addresses one goes out every 0.667 s
//     (0, 1.333, 2, 2.667, 3.333, 4, ... s), with two every 1 s;
//   - the server asked least recently goes first (one never asked before all);
//   - the first reply that checks out sets the clock, and the attempt is over.
// Why 2 s per address and no faster: ntpd's rate limiting ("restrict ...
// limited"), on a server that enables it, refuses requests (or answers
// them with a kiss-o'-death) that come less than its guard time apart, 2 s
// by default ("discard minimum", ntp.org 4.2.8 accopt docs, checked
// 2026-12-14). Asking one server faster could turn a lost packet into a
// refused one, and would be rude to servers run by volunteers.
// Why the spacing: the bench (2026-12-13) saw losses come in bursts right
// after joining (every request in the first 0-4 s lost, then the first
// later one answered). Whenever such a burst ends, the next request goes
// out at most 1.333 s later in the first 1.333 s and at most 0.667 s later
// after that (1.5 s and 1 s with the schedule this replaced), for the
// same number of requests: 44 in 30 s with no answer, as before.
// A lost exchange costs ~0.7-1.3 s. The whole attempt still ends after
// TSYNC_NTP_TIMEOUT_S (the sync schedule, wifi_sync.h).
//
// A reply checks out when (checkReply(), onReply()):
//   - it is at least 48 bytes, from the address the request went to, port 123;
//   - mode 4 (server), leap indicator not 3 (unsynchronised);
//   - stratum 1-15 (0 is a kiss-o'-death: that address, under every name, is
//     not asked again in this attempt; 16+ is unsynchronised);
//   - its originate timestamp is the transmit timestamp of one of the
//     requests sent to that address in this attempt (each request carries 64
//     random bits there, so a stray or forged reply can't match); it is
//     credited to the server whose request it answers, whichever of the
//     names at that address that is;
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

constexpr uint32_t kStaggerMs = 1333;    // server i (0-based) is asked from i x 1.333 s on
constexpr uint32_t kResendMs = 2000;     // an address is asked at most once per 2 s (ntpd's guard time)
constexpr uint32_t kDnsRetryMs = 1000;   // a failed lookup is asked again after this
constexpr uint32_t kDnsWaitMs = 10000;   // a lookup with no result by then is asked again
constexpr uint8_t kMaxSends = 16;        // requests remembered per server (30 s / 2 s + 1)
constexpr uint8_t kLoggedSends = 8;      // send times kept per server for the log (the first 8)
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
  // never reported, or reported failed, counts as not sent, but its address
  // still waits 2 s before it is asked again.
  Action poll(uint32_t nowMs);

  // A lookup's result. ok false: it failed (asked again in kDnsRetryMs).
  // addr: the IPv4 address as the socket API stores it (network order).
  void onDns(uint8_t server, bool ok, uint32_t addr, uint32_t nowMs);
  // A request went out (ok), or sendto() failed. cookie: its transmit timestamp.
  void onSent(uint8_t server, uint64_t cookie, uint64_t t1Us, bool ok);
  // A datagram from srcAddr:srcPort (network-order address, host-order port),
  // read at t4Us (nowMs: the same moment in ms). Ok: it is the answer; *unixUs = the Unix time at t4Us, and
  // the attempt is over (running() false). Anything else (SlowRoundTrip
  // included) is ignored (and counted for the log, once, against the server
  // it answers, or the first server at that address if it answers none), and
  // the attempt goes on.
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
  // What the server did in this attempt, for the [ntp] log lines, with when
  // each request went out (ms after start(), the "connected" line; the first
  // kLoggedSends): "answered (sent at 1333 ms)", "asked, no answer (3
  // requests, sent at 0, 2000, 4000 ms)", "no address (DNS failed 2 times)", ...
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
    bool asked;            // a Send was handed out
    uint32_t firstMs;      // not asked before this
    uint32_t lastSendMs;   // the latest Send was handed out (once asked)
    uint8_t sends;         // requests that went out
    uint8_t sendFailures;  // sendto() failed
    Sent sent[kMaxSends];  // the latest kMaxSends, ring
    uint32_t sentAtMs[kLoggedSends];  // the first kLoggedSends, ms after start()
    uint8_t badReplies;    // replies that didn't check out (not counting KoD)
    Check lastBad;
    bool kissed;           // a kiss-o'-death: not asked again
    uint32_t kissCode;
    bool answered;
    uint8_t answeredSeq;   // which of its requests the reply answered
  };
  static bool reached(uint32_t now, uint32_t t) { return static_cast<int32_t>(now - t) >= 0; }
  bool usable(uint8_t i) const { return s_[i].dns == Dns::Resolved && !s_[i].kissed; }
  // No server at addr was asked in the last kResendMs.
  bool addressFree(uint32_t addr, uint32_t nowMs) const;
  // Different addresses among the usable servers.
  uint8_t addresses() const;

  Server s_[kServers] = {};
  uint32_t startMs_ = 0;
  bool sentAny_ = false;   // a Send was handed out in this attempt
  uint32_t lastSendMs_ = 0;  // the latest one, any server
  bool running_ = false;
  uint8_t answeredBy_ = 0;
  uint32_t answeredAfterMs_ = 0;
};

}  // namespace ntp
}  // namespace tsync
