#include "ntp_client.h"

#include <stdio.h>
#include <string.h>

namespace tsync {
namespace ntp {

namespace {

constexpr int64_t kUnixToNtpEra0 = 2208988800LL;  // 1900-01-01 to 1970-01-01, in seconds
constexpr int64_t kEraSeconds = 4294967296LL;     // 2^32

uint32_t be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t be64(const uint8_t* p) { return (static_cast<uint64_t>(be32(p)) << 32) | be32(p + 4); }

void putBe64(uint8_t* p, uint64_t v) {
  for (int i = 7; i >= 0; --i) {
    p[i] = static_cast<uint8_t>(v & 0xFF);
    v >>= 8;
  }
}

// A kiss code as text: four printable ASCII characters, else "?".
void kissText(uint32_t code, char* out) {
  for (int i = 0; i < 4; ++i) {
    const char c = static_cast<char>((code >> (24 - 8 * i)) & 0xFF);
    out[i] = (c >= 0x21 && c <= 0x7E) ? c : '?';
  }
  out[4] = 0;
}

// snprintf's return as "bytes written", never past cap - 1.
size_t clampWritten(int w, size_t cap) {
  if (w < 0 || cap == 0) return 0;
  return static_cast<size_t>(w) < cap ? static_cast<size_t>(w) : cap - 1;
}

}  // namespace

void buildRequest(uint8_t* out, uint64_t cookie) {
  memset(out, 0, kPacketLen);
  out[0] = (0 << 6) | (4 << 3) | 3;  // LI 0, version 4, mode 3 (client)
  putBe64(out + 40, cookie);
}

const char* checkText(Check c) {
  switch (c) {
    case Check::Ok:
      return "ok";
    case Check::Short:
      return "too short";
    case Check::NotServer:
      return "not a server reply";
    case Check::Unsynchronised:
      return "server unsynchronised";
    case Check::KissOfDeath:
      return "kiss-o'-death";
    case Check::BadStratum:
      return "bad stratum";
    case Check::NoTransmitTime:
      return "no transmit time";
    case Check::WrongOriginate:
      return "not an answer to our request";
    case Check::SlowRoundTrip:
      return "round trip over 1 s";
    case Check::WrongSource:
      break;
  }
  return "from an unknown address";
}

Check checkReply(const uint8_t* buf, size_t len, Reply* r) {
  if (buf == nullptr || len < kPacketLen) return Check::Short;
  const uint8_t li = buf[0] >> 6;
  const uint8_t mode = buf[0] & 7;
  if (mode != 4) return Check::NotServer;
  Reply x;
  x.stratum = buf[1];
  x.kissCode = be32(buf + 12);
  x.originate = be64(buf + 24);
  x.receive = be64(buf + 32);
  x.transmit = be64(buf + 40);
  if (r != nullptr) *r = x;
  // A kiss-o'-death first: its leap indicator is 3 too (RFC 5905 7.4), and
  // it must be told apart (that server is not asked again).
  if (x.stratum == 0) return Check::KissOfDeath;
  if (li == 3) return Check::Unsynchronised;
  if (x.stratum >= 16) return Check::BadStratum;
  if (x.transmit == 0) return Check::NoTransmitTime;
  return Check::Ok;
}

int64_t ntpToUnixUs(uint64_t ts) {
  const uint32_t sec = static_cast<uint32_t>(ts >> 32);
  const uint32_t frac = static_cast<uint32_t>(ts & 0xFFFFFFFFu);
  int64_t s = static_cast<int64_t>(sec) - kUnixToNtpEra0;
  if ((sec & 0x80000000u) == 0) s += kEraSeconds;  // era 1: from 2036-02-07
  const int64_t us = static_cast<int64_t>((static_cast<uint64_t>(frac) * 1000000u) >> 32);
  return s * 1000000 + us;
}

int64_t unixUsAtReceive(const Reply& r, uint64_t t1Us, uint64_t t4Us) {
  const int64_t t3 = ntpToUnixUs(r.transmit);
  const int64_t rtt = t4Us > t1Us ? static_cast<int64_t>(t4Us - t1Us) : 0;
  int64_t server = r.receive != 0 ? t3 - ntpToUnixUs(r.receive) : 0;
  if (server < 0) server = 0;
  if (server > rtt) server = rtt;
  return t3 + (rtt - server) / 2;
}

void splitUnixUs(int64_t us, int64_t* sec, uint32_t* usec) {
  int64_t s = us / 1000000;
  int64_t rem = us % 1000000;
  if (rem < 0) {
    rem += 1000000;
    --s;
  }
  *sec = s;
  *usec = static_cast<uint32_t>(rem);
}

void Session::start(uint32_t nowMs) {
  for (uint8_t i = 0; i < kServers; ++i) {
    s_[i] = Server();
    s_[i].dns = Dns::Idle;
    s_[i].nextSendMs = nowMs + kStaggerMs * i;
  }
  startMs_ = nowMs;
  running_ = true;
  answeredBy_ = 0;
  answeredAfterMs_ = 0;
}

Session::Action Session::poll(uint32_t nowMs) {
  Action a;
  a.kind = Action::Kind::None;
  a.server = 0;
  if (!running()) return a;
  // Lookups first: all three at once at the start, a failed one again after
  // kDnsRetryMs, one with no result after kDnsWaitMs.
  for (uint8_t i = 0; i < kServers; ++i) {
    Server& s = s_[i];
    const bool due = s.dns == Dns::Idle || (s.dns == Dns::Failed && reached(nowMs, s.dnsAtMs + kDnsRetryMs)) ||
                     (s.dns == Dns::Pending && reached(nowMs, s.dnsAtMs + kDnsWaitMs));
    if (due && !s.kissed) {
      s.dns = Dns::Pending;
      s.dnsAtMs = nowMs;
      a.kind = Action::Kind::Resolve;
      a.server = i;
      return a;
    }
  }
  for (uint8_t i = 0; i < kServers; ++i) {
    Server& s = s_[i];
    if (s.dns != Dns::Resolved || s.kissed || !reached(nowMs, s.nextSendMs)) continue;
    s.asked = true;
    s.nextSendMs = nowMs + kResendMs;
    a.kind = Action::Kind::Send;
    a.server = i;
    return a;
  }
  return a;
}

void Session::onDns(uint8_t server, bool ok, uint32_t addr, uint32_t nowMs) {
  if (!running() || server >= kServers) return;
  Server& s = s_[server];
  if (s.dns == Dns::Resolved) return;  // a late result of an earlier lookup
  if (ok && addr != 0) {
    s.dns = Dns::Resolved;
    s.addr = addr;
    // Due now if its first turn has passed (nextSendMs is in the past): poll() sends at once.
  } else {
    s.dns = Dns::Failed;
    s.dnsAtMs = nowMs;
    if (s.dnsFailures < 255) ++s.dnsFailures;
  }
}

void Session::onSent(uint8_t server, uint64_t cookie, uint64_t t1Us, bool ok) {
  if (server >= kServers) return;
  Server& s = s_[server];
  if (!ok) {
    if (s.sendFailures < 255) ++s.sendFailures;
    return;
  }
  Sent& slot = s.sent[s.sends % kMaxSends];
  slot.cookie = cookie;
  slot.t1Us = t1Us;
  if (s.sends < 255) ++s.sends;
  slot.seq = s.sends;
}

Check Session::onReply(uint32_t srcAddr, uint16_t srcPort, const uint8_t* buf, size_t len, uint64_t t4Us,
                       uint32_t nowMs, int64_t* unixUs) {
  if (!running()) return Check::WrongOriginate;
  // The server(s) at that address (two names may share one).
  bool known = false;
  for (uint8_t i = 0; i < kServers; ++i) {
    if (s_[i].dns == Dns::Resolved && s_[i].addr == srcAddr && srcPort == kPort) known = true;
  }
  if (!known) return Check::WrongSource;
  Reply r = Reply();
  const Check c = checkReply(buf, len, &r);
  for (uint8_t i = 0; i < kServers; ++i) {
    Server& s = s_[i];
    if (s.dns != Dns::Resolved || s.addr != srcAddr) continue;
    if (c == Check::Short || c == Check::NotServer) {
      // Nothing to match it with: counted for every server at that address.
      if (s.badReplies < 255) ++s.badReplies;
      s.lastBad = c;
      continue;
    }
    const uint8_t n = s.sends < kMaxSends ? s.sends : kMaxSends;
    const Sent* match = nullptr;
    for (uint8_t k = 0; k < n && r.originate != 0; ++k) {
      if (s.sent[k].cookie == r.originate) match = &s.sent[k];
    }
    if (match == nullptr) {
      if (s.badReplies < 255) ++s.badReplies;
      s.lastBad = Check::WrongOriginate;
      continue;
    }
    if (c == Check::KissOfDeath) {
      s.kissed = true;
      s.kissCode = r.kissCode;
      return c;
    }
    if (c != Check::Ok) {
      if (s.badReplies < 255) ++s.badReplies;
      s.lastBad = c;
      return c;
    }
    // Read too long after it was asked for: its time can't be trusted.
    // (Unsigned: one read before its request went out is far over too.)
    if (t4Us - match->t1Us > static_cast<uint64_t>(kMaxRoundTripMs) * 1000u) {
      if (s.badReplies < 255) ++s.badReplies;
      s.lastBad = Check::SlowRoundTrip;
      return Check::SlowRoundTrip;
    }
    s.answered = true;
    s.answeredSeq = match->seq;
    answeredBy_ = static_cast<uint8_t>(i + 1);
    answeredAfterMs_ = nowMs - startMs_;
    if (unixUs != nullptr) *unixUs = unixUsAtReceive(r, match->t1Us, t4Us);
    return Check::Ok;
  }
  return (c == Check::Short || c == Check::NotServer) ? c : Check::WrongOriginate;
}

uint32_t Session::requestsSent() const {
  uint32_t n = 0;
  for (uint8_t i = 0; i < kServers; ++i) n += s_[i].sends;
  return n;
}

size_t Session::describe(uint8_t server, char* out, size_t cap) const {
  if (out == nullptr || cap == 0) return 0;
  out[0] = 0;
  if (server >= kServers) return 0;
  const Server& s = s_[server];
  int w;
  char extra[48];
  extra[0] = 0;
  if (s.badReplies != 0) {
    snprintf(extra, sizeof extra, ", %u bad %s (%s)", static_cast<unsigned>(s.badReplies),
             s.badReplies == 1 ? "reply" : "replies", checkText(s.lastBad));
  }
  if (s.answered && s.sends == 1 && extra[0] == 0) {
    w = snprintf(out, cap, "answered");
  } else if (s.answered) {
    w = snprintf(out, cap, "answered (request %u of %u)%s", static_cast<unsigned>(s.answeredSeq),
                 static_cast<unsigned>(s.sends), extra);
  } else if (s.kissed) {
    char k[5];
    kissText(s.kissCode, k);
    w = snprintf(out, cap, "kiss-o'-death %s, not asked again (%u %s)%s", k, static_cast<unsigned>(s.sends),
                 s.sends == 1 ? "request" : "requests", extra);
  } else if (s.sends != 0) {
    w = snprintf(out, cap, "asked, no answer (%u %s)%s", static_cast<unsigned>(s.sends),
                 s.sends == 1 ? "request" : "requests", extra);
  } else if (s.dns == Dns::Resolved) {
    w = snprintf(out, cap, "%s%s", s.sendFailures != 0 ? "not asked (sending failed)" : "not asked yet", extra);
  } else if (s.dnsFailures != 0) {
    w = snprintf(out, cap, "no address (DNS failed %u %s%s)", static_cast<unsigned>(s.dnsFailures),
                 s.dnsFailures == 1 ? "time" : "times", s.dns == Dns::Pending ? ", asked again" : "");
  } else if (s.dns == Dns::Pending) {
    w = snprintf(out, cap, "no address (no DNS answer yet)");
  } else {
    w = snprintf(out, cap, "no address (not looked up)");
  }
  return clampWritten(w, cap);
}

}  // namespace ntp
}  // namespace tsync
