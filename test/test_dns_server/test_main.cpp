// lib/DNSServer's start/stop bookkeeping, on host stubs of the Arduino core
// (Arduino.h, IPAddress.h, WiFiUdp.h in this folder). The parser itself is
// tested in test/test_dns. lib/DNSServer is an espressif32-only library, so
// the native build doesn't pick it up: its source is included directly.
#include <unity.h>

#include "captive_dns.h"  // pulls lib/tsync_core into the native build
#include "../../lib/DNSServer/src/DNSServer.cpp"

UdpStats g_udp;

void setUp() { g_udp = UdpStats(); }
void tearDown() {}

// A failed begin() may leave the core's WiFiUDP TX buffer allocated (it is
// allocated before the socket), so stop() must reach udp_.stop() even when
// the server never counted as running.
void test_stop_after_a_failed_start_still_stops_the_socket() {
  DNSServer dns;
  g_udp.beginFails = true;
  TEST_ASSERT_FALSE(dns.start(53, "*", IPAddress(192, 168, 4, 1)));
  const int before = g_udp.stops;
  dns.stop();
  TEST_ASSERT_EQUAL(before + 1, g_udp.stops);
}

void test_stop_on_a_never_started_server_is_harmless() {
  DNSServer dns;
  dns.stop();
  dns.stop();
  TEST_ASSERT_EQUAL(2, g_udp.stops);
}

void test_start_and_stop() {
  {
    DNSServer dns;
    TEST_ASSERT_TRUE(dns.start(53, "*", IPAddress(192, 168, 4, 1)));
    TEST_ASSERT_EQUAL(1, g_udp.begins);
    dns.stop();
    TEST_ASSERT_TRUE(g_udp.stops >= 1);
  }
  // Only the captive wildcard is accepted.
  DNSServer dns;
  TEST_ASSERT_FALSE(dns.start(53, "example.com", IPAddress(192, 168, 4, 1)));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_stop_after_a_failed_start_still_stops_the_socket);
  RUN_TEST(test_stop_on_a_never_started_server_is_harmless);
  RUN_TEST(test_start_and_stop);
  return UNITY_END();
}
