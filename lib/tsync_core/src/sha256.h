// SHA-256 (FIPS 180-4), portable C++11, no allocation. The firmware update
// hashes the received image with it (docs/lua-link.md §7.2); one
// implementation for the device and the native tests.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {

class Sha256 {
 public:
  static constexpr size_t kDigestLen = 32;
  Sha256() { reset(); }
  void reset();
  void update(const uint8_t* data, size_t len);
  // Writes the digest and resets.
  void finish(uint8_t out[kDigestLen]);

 private:
  void block(const uint8_t* p);
  uint32_t h_[8];
  uint8_t buf_[64];
  size_t used_;
  uint64_t bytes_;
};

}  // namespace tsync
