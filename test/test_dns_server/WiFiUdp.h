// Host stub of the core's WiFiUDP (test/test_dns_server only): counts the
// calls DNSServer makes, and can be told to fail begin().
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "IPAddress.h"

struct UdpStats {
  int begins = 0;
  int stops = 0;
  bool beginFails = false;
};
extern UdpStats g_udp;

class WiFiUDP {
 public:
  uint8_t begin(uint16_t) {
    ++g_udp.begins;
    return g_udp.beginFails ? 0 : 1;
  }
  void stop() { ++g_udp.stops; }
  int parsePacket() { return 0; }
  void flush() {}
  int read(uint8_t*, size_t) { return 0; }
  IPAddress remoteIP() { return IPAddress(0, 0, 0, 0); }
  uint16_t remotePort() { return 0; }
  int beginPacket(IPAddress, uint16_t) { return 0; }
  size_t write(const uint8_t*, size_t n) { return n; }
  int endPacket() { return 0; }
};
