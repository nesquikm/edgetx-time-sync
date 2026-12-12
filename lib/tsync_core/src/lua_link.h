// The Lua link's line format (docs/lua-link.md §2), independent of what the
// lines mean (link_handler.h): CRC-16, the text/integer field encodings, a
// line assembler for the UART byte stream, the frame parser and a reply
// builder. Pure C++11, no allocation; tested against the shared vectors in
// test/vectors/lua_link.txt.
//
//   TS1 <id> <word> [<field> ...]*<crc>\n
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {
namespace link {

constexpr char kVersion = '1';
constexpr size_t kMaxRequestLine = 240;  // bytes, including the LF
constexpr size_t kMaxReplyLine = 200;    // bytes, including the LF
constexpr size_t kMaxRequestFields = 4;  // after the command word
constexpr size_t kMaxReplyFields = 12;   // after OK / ER
constexpr size_t kMaxField = 128;        // bytes
// The one longer field: UDATA's data (field 1 of a request whose word is
// UDATA), 156 bytes as base64 (docs/lua-link.md §7.2).
constexpr size_t kMaxDataField = 208;
constexpr size_t kMaxWord = 8;           // command letters

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, not reflected, no final XOR.
uint16_t crc16(const uint8_t* data, size_t len);

// Text -> field: uppercase hex, "" -> "-". Returns the length written (a NUL
// follows), or 0 if it doesn't fit in cap (including that NUL).
size_t encodeText(const uint8_t* text, size_t len, char* out, size_t cap);
// Field -> text: "-" or uppercase, even-length hex. False (and *len = 0) if
// malformed or longer than cap bytes. The text may contain any byte, NUL too:
// the caller checks.
bool decodeText(const char* field, size_t flen, uint8_t* out, size_t cap, size_t* len);
// Decimal, optional '-', no leading zeros, no "-0", within [min, max].
bool decodeInt(const char* field, size_t flen, int32_t min, int32_t max, int32_t* value);
// Field -> bytes, strict base64 (RFC 4648 alphabet A-Z a-z 0-9 + /): a
// length that is a multiple of 4, '=' only as the last one or two
// characters, the unused bits of the last group zero (one encoding per byte
// string). False (and *len = 0) if malformed or longer than cap bytes.
bool decodeBase64(const char* field, size_t flen, uint8_t* out, size_t cap, size_t* len);

// Collects the UART byte stream into lines. LF or CR ends a line; empty lines
// are skipped; a line longer than the buffer is dropped whole (up to the next
// LF/CR; its bytes are zeroed then). The line handed out excludes its
// terminator.
class LineReader {
 public:
  LineReader() : len_(0), overflow_(false), complete_(false) {}
  // True when a complete line is ready: line()/length() until the next push().
  bool push(uint8_t byte);
  const char* line() const { return buf_; }
  // Part of a line (or of a too-long one being dropped) is in: no LF yet.
  bool partial() const { return !complete_ && (len_ > 0 || overflow_); }
  size_t length() const { return len_; }
  void reset() {
    len_ = 0;
    overflow_ = false;
    complete_ = false;
  }
  // reset(), and every byte of the buffer zeroed: a handled line may have
  // carried a password (ADD, PPWSET).
  void wipe();

 private:
  // The longest line kept, without its LF. A NUL follows it.
  static constexpr size_t kCap = kMaxRequestLine - 1;
  char buf_[kCap + 1];
  size_t len_;
  bool overflow_;
  bool complete_;
};

enum class Parse : uint8_t {
  Ok,
  Ignore,      // not a frame (noise): no reply
  BadCrc,      // frame shape, CRC mismatch: reply ER CRC
  BadVersion,  // CRC fine, another version: reply ER VERSION 1
  BadFormat,   // CRC fine (or missing/malformed), something else wrong: reply ER FORMAT
};

struct Frame {
  uint16_t id;
  uint16_t crc;  // as received
  const char* word;
  size_t wordLen;
  size_t fields;
  const char* field[kMaxReplyFields];
  size_t fieldLen[kMaxReplyFields];
};

// Parses one line WITHOUT its LF (the bytes stay where they are; Frame points
// into them). Fields are 1..kMaxField bytes, except UDATA's data field
// (1..kMaxDataField). maxLine counts the LF (kMaxRequestLine / kMaxReplyLine);
// maxFields is kMaxRequestFields / kMaxReplyFields. For BadCrc, BadVersion and
// BadFormat, f.id holds the id to echo.
Parse parseLine(const char* line, size_t len, size_t maxLine, size_t maxFields, Frame& f);

// Builds one reply line: begin(), then words/fields, then finish(). Any field
// that breaks the format or doesn't fit marks the reply failed (finish()
// returns 0) instead of writing a bad line.
class ReplyBuilder {
 public:
  ReplyBuilder() : len_(0), fields_(0), failed_(true) {}
  void begin(uint16_t id, const char* word);  // word: OK or ER
  void field(const char* s);                  // 1..kMaxField bytes, 0x21..0x7E, no '*'
  void text(const uint8_t* s, size_t len);    // hex
  void text(const char* s);                   // a C string, as hex
  void integer(int32_t v);
  // Appends "*CRC\n" and returns the line length (with the LF), or 0.
  size_t finish();
  const char* data() const { return buf_; }
  bool failed() const { return failed_; }

 private:
  void append(const char* s, size_t n);
  char buf_[kMaxReplyLine + 1];
  size_t len_;
  size_t fields_;
  bool failed_;
};

}  // namespace link
}  // namespace tsync
