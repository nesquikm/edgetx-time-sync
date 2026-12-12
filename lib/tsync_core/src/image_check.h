// Checks the head of an ESP32-C3 app image before a firmware update writes
// anything to flash (docs/lua-link.md §7.1): the ESP image header, the IDF's
// app descriptor, and the TimeSync descriptor that says which board and build
// variant the image is for. Pure C++11, no allocation; fuzzed in
// test/test_image_check.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {
namespace image {

constexpr uint8_t kMagic = 0xE9;            // esp_image_header_t.magic
constexpr uint16_t kChipEsp32C3 = 0x0005;   // esp_image_header_t.chip_id (ESP_CHIP_ID_ESP32C3)
constexpr uint32_t kAppDescMagic = 0xABCD5432;  // esp_app_desc_t.magic_word
constexpr size_t kAppDescOffset = 32;       // 24-byte image header + 8-byte segment header
constexpr size_t kAppDescLen = 256;         // sizeof(esp_app_desc_t)
// The TimeSync descriptor follows the IDF's (section .rodata_custom_desc).
constexpr size_t kDescOffset = kAppDescOffset + kAppDescLen;  // 288 = 0x120
constexpr size_t kDescLen = 64;
// Bytes needed for checkHead().
constexpr size_t kHeadLen = kDescOffset + kDescLen;  // 352
constexpr size_t kHashLen = 32;                      // the appended SHA-256
constexpr size_t kMinImage = kHeadLen + kHashLen;    // 384
constexpr size_t kMaxVersion = 32;
// "TSYNC-IMAGE 1 <board> <variant> <version>", NUL-padded to kDescLen.
constexpr char kDescPrefix[] = "TSYNC-IMAGE 1 ";

enum class Check : uint8_t {
  Ok,
  Magic,    // not 0xE9 at offset 0
  Chip,     // not an ESP32-C3 image, or a segment count outside 1..16
  NoHash,   // no SHA-256 appended (hash_appended != 1)
  Segment,  // the first segment isn't flash data at 0x3C000000.. or is too short
  AppDesc,  // no esp_app_desc_t where it belongs
  Desc,     // no (valid) TimeSync descriptor: not a TimeSync app image
  Board,    // made for another board
  Variant,  // made for another build variant (NMEA / CRSF)
};

// The word ER IMAGE carries: MAGIC, CHIP, NOHASH, SEGMENT, APPDESC, DESC,
// BOARD, VARIANT ("OK" for Check::Ok).
const char* checkWord(Check c);

struct Desc {
  char board[12];                 // XIAO, SUPERMINI, OTHER
  char variant[8];                // NMEA, CRSF, NOLINK
  char version[kMaxVersion + 1];  // 1..32 bytes of 0x21..0x7E except '*'
};

// Parses a TimeSync descriptor: exactly kDescLen bytes, the text
// "TSYNC-IMAGE 1 <board> <variant> <version>" with single spaces, then NULs
// to the end. False if anything differs (out is then cleared).
bool parseDesc(const uint8_t* d, size_t len, Desc& out);

// Checks the first len (>= kHeadLen) bytes of an app image against the
// running firmware's board and variant. On Ok (and on Board/Variant) *desc,
// if given, gets the image's descriptor. len < kHeadLen is Check::Magic if
// even the first byte is wrong, else Check::Desc.
Check checkHead(const uint8_t* head, size_t len, const char* board, const char* variant, Desc* desc);

}  // namespace image
}  // namespace tsync
