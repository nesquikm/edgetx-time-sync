// Host stubs for lib/DNSServer (test/test_dns_server only): just what
// DNSServer.h/.cpp use from the Arduino core.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

class String {
 public:
  String(const char* s) : s_(s) {}  // NOLINT: implicit, as in the core
  bool operator!=(const char* o) const { return s_ != o; }

 private:
  std::string s_;
};
