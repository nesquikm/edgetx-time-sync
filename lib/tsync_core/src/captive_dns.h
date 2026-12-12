// A captive-portal DNS responder: every A query gets the access point's own
// address. Pure and hardware-free, so it is unit-tested and fuzzed natively;
// lib/DNSServer wraps it in a UDP socket for WiFiManager.
//
// Written from RFC 1035 for this project (MIT), not derived from the
// arduino-esp32 DNSServer, whose question parser copies labels into a
// fixed 256-byte buffer without any bounds check.
//
// Every read is checked against the received length. Dropped (no reply):
//   - fewer than 12 bytes, or a response (QR = 1), or an opcode other than
//     QUERY;
//   - QDCOUNT other than 1, or ANCOUNT/NSCOUNT other than 0 (ARCOUNT may be
//     non-zero, e.g. an EDNS OPT record; those records are ignored);
//   - a name with a compression pointer or a reserved label type, a label
//     longer than 63 bytes, a name longer than 255 bytes on the wire, or a
//     name, type or class that runs past the end of the packet.
// Answered: QTYPE A or ANY in class IN gets one A record (the AP address);
// any other type gets an empty answer with the configured error code.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {

constexpr size_t kDnsHeaderLen = 12;
constexpr size_t kDnsMaxNameLen = 255;   // on the wire, including the final 0
constexpr size_t kDnsMaxLabelLen = 63;
constexpr size_t kDnsMaxQueryLen = 512;  // plain DNS over UDP (no EDNS)
// Header + the longest question + one A record (16 bytes, name compressed).
constexpr size_t kDnsMaxReplyLen = kDnsHeaderLen + kDnsMaxNameLen + 4 + 16;

constexpr uint8_t kDnsRcodeNoError = 0;
constexpr uint8_t kDnsRcodeNxDomain = 3;

struct CaptiveDnsConfig {
  uint8_t ip[4];       // the address every A query resolves to
  uint32_t ttl;        // seconds
  uint8_t errorRcode;  // for queries other than A/ANY (low 4 bits used)
};

// Builds the reply to `query` (`len` bytes) into `out` (`outCap` bytes).
// Returns the reply length, or 0 to drop the packet (malformed, not a plain
// query, or outCap too small). Never reads or writes outside the buffers.
size_t buildCaptiveDnsReply(const uint8_t* query, size_t len, const CaptiveDnsConfig& cfg, uint8_t* out,
                            size_t outCap);

}  // namespace tsync
