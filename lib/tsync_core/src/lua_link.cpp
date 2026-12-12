#include "lua_link.h"

#include <string.h>

namespace tsync {
namespace link {

namespace {

const char kHex[] = "0123456789ABCDEF";

// Uppercase hex digit value, or -1.
int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool hex4(const char* s, uint16_t* v) {
  uint16_t r = 0;
  for (int i = 0; i < 4; ++i) {
    const int d = hexValue(s[i]);
    if (d < 0) return false;
    r = static_cast<uint16_t>((r << 4) | static_cast<uint16_t>(d));
  }
  *v = r;
  return true;
}

bool fieldByte(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return u >= 0x21 && u <= 0x7E && c != '*';
}

}  // namespace

uint16_t crc16(const uint8_t* data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; ++i) {
    crc = static_cast<uint16_t>(crc ^ (static_cast<uint16_t>(data[i]) << 8));
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

size_t encodeText(const uint8_t* text, size_t len, char* out, size_t cap) {
  if (len == 0) {
    if (cap < 2) return 0;
    out[0] = '-';
    out[1] = 0;
    return 1;
  }
  if (cap < 2 * len + 1) return 0;
  for (size_t i = 0; i < len; ++i) {
    out[2 * i] = kHex[text[i] >> 4];
    out[2 * i + 1] = kHex[text[i] & 0x0F];
  }
  out[2 * len] = 0;
  return 2 * len;
}

bool decodeText(const char* field, size_t flen, uint8_t* out, size_t cap, size_t* len) {
  *len = 0;
  if (flen == 1 && field[0] == '-') return true;
  if (flen == 0 || flen % 2 != 0 || flen / 2 > cap) return false;
  for (size_t i = 0; i < flen / 2; ++i) {
    const int hi = hexValue(field[2 * i]);
    const int lo = hexValue(field[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  *len = flen / 2;
  return true;
}

bool decodeInt(const char* field, size_t flen, int32_t min, int32_t max, int32_t* value) {
  size_t i = 0;
  const bool neg = flen > 0 && field[0] == '-';
  if (neg) i = 1;
  if (i >= flen || flen - i > 10) return false;
  if (field[i] == '0' && (flen - i > 1 || neg)) return false;  // leading zero, or "-0"
  int64_t v = 0;
  for (; i < flen; ++i) {
    if (field[i] < '0' || field[i] > '9') return false;
    v = v * 10 + (field[i] - '0');
  }
  if (neg) v = -v;
  if (v < min || v > max) return false;
  *value = static_cast<int32_t>(v);
  return true;
}

namespace {

// Base64 digit value, or -1 (also for '=').
int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

}  // namespace

bool decodeBase64(const char* field, size_t flen, uint8_t* out, size_t cap, size_t* len) {
  *len = 0;
  if (flen % 4 != 0) return false;
  size_t pad = 0;
  if (flen > 0 && field[flen - 1] == '=') pad = field[flen - 2] == '=' ? 2 : 1;
  const size_t n = flen / 4 * 3 - pad;
  if (n > cap) return false;
  size_t o = 0;
  for (size_t i = 0; i < flen; i += 4) {
    const bool lastGroup = i + 4 == flen;
    const size_t digits = lastGroup ? 4 - pad : 4;
    uint32_t v = 0;
    for (size_t k = 0; k < 4; ++k) {
      int d = 0;
      if (k < digits) {
        d = b64Value(field[i + k]);
        if (d < 0) return false;
      }
      v = (v << 6) | static_cast<uint32_t>(d);
    }
    // Unused bits of a padded group must be zero: 4 bits for "xx==", 2 for "xxx=".
    if (lastGroup && pad > 0 && (v & (pad == 2 ? 0xFFFFu : 0xFFu)) != 0) return false;
    const size_t bytes = 3 - (lastGroup ? pad : 0);
    for (size_t k = 0; k < bytes; ++k) out[o++] = static_cast<uint8_t>(v >> (16 - 8 * k));
  }
  *len = o;
  return true;
}

bool LineReader::push(uint8_t byte) {
  if (complete_) {
    len_ = 0;
    complete_ = false;
  }
  if (byte == '\n' || byte == '\r') {
    const bool keep = !overflow_ && len_ > 0;
    overflow_ = false;
    if (!keep) {
      len_ = 0;
      return false;
    }
    buf_[len_] = 0;
    complete_ = true;
    return true;
  }
  if (overflow_) return false;
  if (len_ >= kCap) {  // too long: drop it whole, up to the next line end
    memset(buf_, 0, sizeof buf_);
    overflow_ = true;
    len_ = 0;
    return false;
  }
  buf_[len_++] = static_cast<char>(byte);
  return false;
}

void LineReader::wipe() {
  memset(buf_, 0, sizeof buf_);
  reset();
}

Parse parseLine(const char* line, size_t len, size_t maxLine, size_t maxFields, Frame& f) {
  memset(&f, 0, sizeof f);
  if (len + 1 > maxLine) return Parse::Ignore;
  // "TS<digit> <4 hex>" followed by a space, '*' or the end: else noise.
  if (len < 8 || line[0] != 'T' || line[1] != 'S' || line[2] < '0' || line[2] > '9' || line[3] != ' ') {
    return Parse::Ignore;
  }
  if (!hex4(line + 4, &f.id) || (len > 8 && line[8] != ' ' && line[8] != '*')) return Parse::Ignore;
  // "*" + 4 uppercase hex digits at the end.
  if (len < 13 || line[len - 5] != '*' || !hex4(line + len - 4, &f.crc)) return Parse::BadFormat;
  const size_t bodyEnd = len - 5;
  if (crc16(reinterpret_cast<const uint8_t*>(line), bodyEnd) != f.crc) return Parse::BadCrc;
  if (line[2] != kVersion) return Parse::BadVersion;
  if (bodyEnd < 10 || line[8] != ' ') return Parse::BadFormat;
  // Tokens: single spaces between, each made of field bytes.
  size_t i = 9;
  size_t n = 0;  // tokens so far (the word is token 0)
  while (i < bodyEnd) {
    const size_t start = i;
    while (i < bodyEnd && line[i] != ' ') {
      if (!fieldByte(line[i])) return Parse::BadFormat;
      ++i;
    }
    const size_t tlen = i - start;
    // Only UDATA's data field (token 2 of a request) may be longer.
    const bool data = n == 2 && f.wordLen == 5 && memcmp(f.word, "UDATA", 5) == 0;
    if (tlen == 0 || tlen > (data ? kMaxDataField : kMaxField)) return Parse::BadFormat;
    if (n == 0) {
      if (tlen > kMaxWord) return Parse::BadFormat;
      for (size_t k = start; k < i; ++k) {
        if (line[k] < 'A' || line[k] > 'Z') return Parse::BadFormat;
      }
      f.word = line + start;
      f.wordLen = tlen;
    } else {
      if (n > maxFields || n > kMaxReplyFields) return Parse::BadFormat;
      f.field[n - 1] = line + start;
      f.fieldLen[n - 1] = tlen;
    }
    ++n;
    if (i < bodyEnd) {
      ++i;  // the space
      if (i == bodyEnd) return Parse::BadFormat;  // a trailing space
    }
  }
  if (n == 0) return Parse::BadFormat;
  f.fields = n - 1;
  return Parse::Ok;
}

void ReplyBuilder::append(const char* s, size_t n) {
  if (failed_) return;
  if (len_ + n > kMaxReplyLine - 6) {  // room left for "*CRC\n"
    failed_ = true;
    return;
  }
  memcpy(buf_ + len_, s, n);
  len_ += n;
}

void ReplyBuilder::begin(uint16_t id, const char* word) {
  len_ = 0;
  fields_ = 0;
  failed_ = false;
  char head[9] = {'T', 'S', kVersion, ' ', kHex[(id >> 12) & 0xF], kHex[(id >> 8) & 0xF], kHex[(id >> 4) & 0xF],
                  kHex[id & 0xF], ' '};
  append(head, sizeof head);
  append(word, strlen(word));
}

void ReplyBuilder::field(const char* s) {
  const size_t n = s != nullptr ? strlen(s) : 0;
  if (n == 0 || n > kMaxField || fields_ >= kMaxReplyFields) {
    failed_ = true;
    return;
  }
  for (size_t i = 0; i < n; ++i) {
    if (!fieldByte(s[i])) {
      failed_ = true;
      return;
    }
  }
  append(" ", 1);
  append(s, n);
  ++fields_;
}

void ReplyBuilder::text(const uint8_t* s, size_t len) {
  char hex[kMaxField + 1];
  if (encodeText(s, len, hex, sizeof hex) == 0) {
    failed_ = true;
    return;
  }
  field(hex);
}

void ReplyBuilder::text(const char* s) {
  text(reinterpret_cast<const uint8_t*>(s != nullptr ? s : ""), s != nullptr ? strlen(s) : 0);
}

void ReplyBuilder::integer(int32_t v) {
  char d[12];
  char* p = d + sizeof d;
  *--p = 0;
  // Through int64 so INT32_MIN negates safely.
  int64_t u = v;
  const bool neg = u < 0;
  if (neg) u = -u;
  do {
    *--p = static_cast<char>('0' + u % 10);
    u /= 10;
  } while (u > 0);
  if (neg) *--p = '-';
  field(p);
}

size_t ReplyBuilder::finish() {
  if (failed_) return 0;
  const uint16_t c = crc16(reinterpret_cast<const uint8_t*>(buf_), len_);
  const char tail[6] = {'*', kHex[(c >> 12) & 0xF], kHex[(c >> 8) & 0xF], kHex[(c >> 4) & 0xF], kHex[c & 0xF], '\n'};
  memcpy(buf_ + len_, tail, sizeof tail);
  len_ += sizeof tail;
  buf_[len_] = 0;
  failed_ = true;  // one finish() per begin()
  return len_;
}

}  // namespace link
}  // namespace tsync
