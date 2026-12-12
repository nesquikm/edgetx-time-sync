// This project's own DNSServer, MIT-licensed, written from scratch. It
// replaces the one in the arduino-esp32 framework (libraries/DNSServer), which
// WiFiManager starts on the open setup AP and whose question parser overflows
// a heap buffer on one crafted datagram. PlatformIO's library finder prefers
// the project's lib/ folder, so WiFiManager's `#include <DNSServer.h>` lands
// here, and the framework's DNSServer.cpp is never compiled (README:
// "Checking the DNS override").
//
// Only what WiFiManager 2.0.17 uses: start, stop, processNextRequest,
// setErrorReplyCode, setTTL and DNSReplyCode. Captive only: start() accepts
// the domain "*" and nothing else. The parsing is tsync::buildCaptiveDnsReply
// (lib/tsync_core/src/captive_dns.h), unit-tested and fuzzed natively.
#pragma once

#include <Arduino.h>
#include <IPAddress.h>
#include <WiFiUdp.h>

#include "captive_dns.h"

// Lets src/main.cpp check at compile time that this header won.
#define TSYNC_OWN_DNSSERVER 1

enum class DNSReplyCode : uint8_t {
  NoError = 0,
  FormError = 1,
  ServerFailure = 2,
  NonExistentDomain = 3,
  NotImplemented = 4,
  Refused = 5,
  YXDomain = 6,
  YXRRSet = 7,
  NXRRSet = 8,
};

class DNSServer {
 public:
  DNSServer() = default;
  ~DNSServer() { stop(); }
  DNSServer(const DNSServer&) = delete;
  DNSServer& operator=(const DNSServer&) = delete;

  // Answers every A query with resolvedIP. Returns false if domainName isn't
  // "*" or the socket can't be opened.
  bool start(const uint16_t& port, const String& domainName, const IPAddress& resolvedIP);
  void stop();
  // Handles at most one waiting datagram; never blocks.
  void processNextRequest();
  // Reply code for queries other than A/ANY (the answer is then empty).
  void setErrorReplyCode(const DNSReplyCode& replyCode) { cfg_.errorRcode = static_cast<uint8_t>(replyCode); }
  void setTTL(const uint32_t& ttl) { cfg_.ttl = ttl; }

 private:
  WiFiUDP udp_;
  bool running_ = false;
  tsync::CaptiveDnsConfig cfg_ = {{0, 0, 0, 0}, 60, static_cast<uint8_t>(DNSReplyCode::NonExistentDomain)};
  uint8_t query_[tsync::kDnsMaxQueryLen] = {};
  uint8_t reply_[tsync::kDnsMaxReplyLen] = {};
};
