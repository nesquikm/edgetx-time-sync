#include "captive_dns.h"

#include <string.h>

namespace tsync {

namespace {

constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeAny = 255;
constexpr uint16_t kClassIn = 1;

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

void put32(uint8_t* p, uint32_t v) {
  put16(p, static_cast<uint16_t>(v >> 16));
  put16(p + 2, static_cast<uint16_t>(v));
}

// Returns the wire length of the name starting at `pos` (labels plus the
// final 0), or 0 if it is malformed or does not fit in the packet.
size_t nameLength(const uint8_t* q, size_t len, size_t pos) {
  size_t n = 0;
  for (;;) {
    if (pos + n >= len) return 0;  // the length byte itself is missing
    const uint8_t label = q[pos + n];
    if (label == 0) return n + 1;
    if (label > kDnsMaxLabelLen) return 0;  // 0xC0 pointers and reserved 0x40/0x80 types too
    n += 1 + label;
    if (n + 1 > kDnsMaxNameLen) return 0;  // room for the final 0 at least
  }
}

}  // namespace

size_t buildCaptiveDnsReply(const uint8_t* q, size_t len, const CaptiveDnsConfig& cfg, uint8_t* out,
                            size_t outCap) {
  if (q == nullptr || out == nullptr || len < kDnsHeaderLen) return 0;
  const uint8_t flags1 = q[2];
  const bool isResponse = (flags1 & 0x80) != 0;
  const uint8_t opcode = (flags1 >> 3) & 0x0F;
  if (isResponse || opcode != 0) return 0;
  if (get16(q + 4) != 1 || get16(q + 6) != 0 || get16(q + 8) != 0) return 0;

  const size_t nameLen = nameLength(q, len, kDnsHeaderLen);
  if (nameLen == 0) return 0;
  const size_t questionEnd = kDnsHeaderLen + nameLen + 4;  // + QTYPE + QCLASS
  if (questionEnd > len) return 0;
  const uint16_t qtype = get16(q + kDnsHeaderLen + nameLen);
  const uint16_t qclass = get16(q + kDnsHeaderLen + nameLen + 2);
  const bool answer = qclass == kClassIn && (qtype == kTypeA || qtype == kTypeAny);

  const size_t replyLen = questionEnd + (answer ? 16 : 0);
  if (replyLen > outCap) return 0;

  // Header: same ID; QR = 1, AA = 1, RD copied; RA = 0; then QD = 1, AN = 0/1.
  out[0] = q[0];
  out[1] = q[1];
  out[2] = static_cast<uint8_t>(0x80 | 0x04 | (flags1 & 0x01));
  out[3] = answer ? kDnsRcodeNoError : static_cast<uint8_t>(cfg.errorRcode & 0x0F);
  put16(out + 4, 1);
  put16(out + 6, answer ? 1 : 0);
  put16(out + 8, 0);
  put16(out + 10, 0);
  // The question, as received (it was fully bounds-checked above).
  memcpy(out + kDnsHeaderLen, q + kDnsHeaderLen, nameLen + 4);
  if (answer) {
    uint8_t* a = out + questionEnd;
    put16(a, 0xC000 | kDnsHeaderLen);  // the name: a pointer to the question's
    put16(a + 2, kTypeA);
    put16(a + 4, kClassIn);
    put32(a + 6, cfg.ttl);
    put16(a + 10, 4);
    memcpy(a + 12, cfg.ip, 4);
  }
  return replyLen;
}

}  // namespace tsync
