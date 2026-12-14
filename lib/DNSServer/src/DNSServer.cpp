#include "DNSServer.h"

bool DNSServer::start(const uint16_t& port, const String& domainName, const IPAddress& resolvedIP) {
  stop();
  if (domainName != "*") return false;  // captive only
  for (int i = 0; i < 4; ++i) cfg_.ip[i] = resolvedIP[i];
  running_ = udp_.begin(port) == 1;
  return running_;
}

// Always reaches udp_.stop(): a begin() that failed after its first step
// (the core's WiFiUDP allocates its 1460-byte TX buffer before it creates the
// socket) leaves memory behind while running_ stays false. WiFiUDP::stop() is
// safe on a socket that was never opened.
void DNSServer::stop() {
  udp_.stop();
  running_ = false;
}

void DNSServer::processNextRequest() {
  if (!running_) return;
  const int size = udp_.parsePacket();
  if (size <= 0) return;
  // WiFiUDP keeps the datagram until it is read to the end or flushed, and
  // parsePacket() returns 0 while one is pending: always flush.
  if (static_cast<size_t>(size) > sizeof query_) {
    udp_.flush();
    return;
  }
  const int got = udp_.read(query_, static_cast<size_t>(size));
  udp_.flush();
  if (got != size) return;
  const size_t n = tsync::buildCaptiveDnsReply(query_, static_cast<size_t>(got), cfg_, reply_, sizeof reply_);
  if (n == 0) return;
  if (udp_.beginPacket(udp_.remoteIP(), udp_.remotePort()) != 1) return;
  udp_.write(reply_, n);
  udp_.endPacket();
}
