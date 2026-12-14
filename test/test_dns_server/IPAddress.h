// Host stub (test/test_dns_server only).
#pragma once

#include <stdint.h>

class IPAddress {
 public:
  IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) : b_{a, b, c, d} {}
  uint8_t operator[](int i) const { return b_[i]; }

 private:
  uint8_t b_[4];
};
