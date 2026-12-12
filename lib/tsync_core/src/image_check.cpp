#include "image_check.h"

#include <string.h>

namespace tsync {
namespace image {

namespace {

constexpr size_t kSegmentCountAt = 1;
constexpr size_t kChipAt = 12;
constexpr size_t kHashFlagAt = 23;
constexpr size_t kSegLoadAt = 24;
constexpr size_t kSegLenAt = 28;
constexpr uint8_t kMaxSegments = 16;
constexpr uint32_t kDromLow = 0x3C000000;   // flash-mapped data (DROM) on the ESP32-C3
constexpr uint32_t kDromHigh = 0x3C7FFFFF;
// The first segment holds the app descriptor and ours: at least up to the
// end of ours (kHeadLen - the 32 bytes before the segment's data).
constexpr uint32_t kMinFirstSegment = kHeadLen - kAppDescOffset;  // 320

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

// Copies the next word of d (up to a space or the end) into out (cap bytes
// with its NUL); advances *pos past it. False if empty or too long.
bool word(const uint8_t* d, size_t end, size_t* pos, char* out, size_t cap) {
  size_t n = 0;
  while (*pos + n < end && d[*pos + n] != ' ') ++n;
  if (n == 0 || n >= cap) return false;
  memcpy(out, d + *pos, n);
  out[n] = 0;
  *pos += n;
  return true;
}

bool oneOf(const char* s, const char* const* list, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (strcmp(s, list[i]) == 0) return true;
  }
  return false;
}

const char* const kBoards[] = {"XIAO", "SUPERMINI", "OTHER"};
// NOLINK: an NMEA build without the Lua link. Its descriptor parses, but no
// firmware that runs the link has that variant, so checkHead() refuses it
// (it could never be confirmed over the link nor update itself back).
const char* const kVariants[] = {"NMEA", "CRSF", "NOLINK"};

bool sameText(const char* a, const char* b) { return a != nullptr && b != nullptr && strcmp(a, b) == 0; }

}  // namespace

const char* checkWord(Check c) {
  switch (c) {
    case Check::Ok:
      return "OK";
    case Check::Magic:
      return "MAGIC";
    case Check::Chip:
      return "CHIP";
    case Check::NoHash:
      return "NOHASH";
    case Check::Segment:
      return "SEGMENT";
    case Check::AppDesc:
      return "APPDESC";
    case Check::Desc:
      return "DESC";
    case Check::Board:
      return "BOARD";
    case Check::Variant:
      return "VARIANT";
  }
  return "DESC";
}

bool parseDesc(const uint8_t* d, size_t len, Desc& out) {
  memset(&out, 0, sizeof out);
  const size_t prefix = sizeof kDescPrefix - 1;
  if (d == nullptr || len != kDescLen || memcmp(d, kDescPrefix, prefix) != 0) return false;
  // The text ends at the first NUL; every byte after it is NUL too.
  size_t end = prefix;
  while (end < kDescLen && d[end] != 0) ++end;
  if (end == kDescLen) return false;  // no NUL at all
  for (size_t i = end; i < kDescLen; ++i) {
    if (d[i] != 0) return false;
  }
  Desc r;
  memset(&r, 0, sizeof r);
  size_t pos = prefix;
  if (!word(d, end, &pos, r.board, sizeof r.board) || !oneOf(r.board, kBoards, 3)) return false;
  if (pos >= end || d[pos] != ' ') return false;
  ++pos;
  if (!word(d, end, &pos, r.variant, sizeof r.variant) || !oneOf(r.variant, kVariants, 3)) return false;
  if (pos >= end || d[pos] != ' ') return false;
  ++pos;
  if (!word(d, end, &pos, r.version, sizeof r.version) || pos != end) return false;
  for (const char* p = r.version; *p != 0; ++p) {
    const unsigned char c = static_cast<unsigned char>(*p);
    if (c < 0x21 || c > 0x7E || c == '*') return false;
  }
  out = r;
  return true;
}

Check checkHead(const uint8_t* head, size_t len, const char* board, const char* variant, Desc* desc) {
  if (desc != nullptr) memset(desc, 0, sizeof *desc);
  if (head == nullptr || len == 0 || head[0] != kMagic) return Check::Magic;
  if (len < kHeadLen) return Check::Desc;
  const uint8_t segments = head[kSegmentCountAt];
  if (segments < 1 || segments > kMaxSegments || le16(head + kChipAt) != kChipEsp32C3) return Check::Chip;
  if (head[kHashFlagAt] != 1) return Check::NoHash;
  const uint32_t load = le32(head + kSegLoadAt);
  if (load < kDromLow || load > kDromHigh || le32(head + kSegLenAt) < kMinFirstSegment) return Check::Segment;
  if (le32(head + kAppDescOffset) != kAppDescMagic) return Check::AppDesc;
  Desc d;
  if (!parseDesc(head + kDescOffset, kDescLen, d)) return Check::Desc;
  if (desc != nullptr) *desc = d;
  if (!sameText(d.board, board)) return Check::Board;
  if (!sameText(d.variant, variant)) return Check::Variant;
  return Check::Ok;
}

}  // namespace image
}  // namespace tsync
