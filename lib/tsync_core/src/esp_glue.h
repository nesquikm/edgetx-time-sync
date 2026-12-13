// Two decisions of the firmware's ESP32 glue (src/main.cpp), kept here so
// they are unit-tested natively (test/test_esp_glue). Each one works around
// a timing detail of the framework (Arduino core 2.0.17, esp-lwip of
// ESP-IDF 4.4.7) that the bench showed to matter.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tsync {

// ---------------------------------------------------------- the link scan --
// The Lua link's SCAN runs the Arduino core's asynchronous scan. The core's
// own WiFi.scanComplete() gives up max_ms_per_chan x 20 ms after the start
// (300 x 20 = 6000 ms with the defaults, WiFiScan.cpp:63) and checks that
// before its "done" bit (WiFiScan.cpp:144 vs :149): a scan whose done event
// came after 6 s was reported failed, every time on the bench (6.1 s).
// So the firmware decides from the core's status bits and its own limit:
//   done     WIFI_SCAN_DONE_BIT is set (the core's _scanDone() has stored the
//            results; it sets the bit before it clears WIFI_SCANNING_BIT);
//   failed   neither bit (nothing runs and nothing finished: the core or the
//            driver dropped the scan), or no done bit within maxMs.
// Elapsed time is millis() arithmetic: correct across the 32-bit wrap.
enum class ScanPoll : uint8_t { Running, Done, Failed, TimedOut };

inline ScanPoll pollScan(bool doneBit, bool scanningBit, uint32_t nowMs, uint32_t startMs, uint32_t maxMs) {
  if (doneBit) return ScanPoll::Done;
  if (!scanningBit) return ScanPoll::Failed;
  return static_cast<uint32_t>(nowMs - startMs) >= maxMs ? ScanPoll::TimedOut : ScanPoll::Running;
}

// ---------------------------------------------------- the NTP server used --
// Which configured server (1-based) answered SNTP's latest request, from
// each server's reachability shift register (sntp_getreachability(): bit 0 =
// its latest request was answered); 0 = none. The lowest one wins if several
// did. Read it in lwIP's thread at the right moment: esp-lwip's sntp_recv()
// runs the time-sync callback (sntp.c:504) before it sets the answering
// server's bit 0 (:508), and sntp_stop() zeroes every register (:688-695).
// So read it right before sntp_stop(), or from a callback queued to lwIP's
// thread from the time-sync callback (it runs after sntp_recv() returns).
inline uint8_t answeredServer(const uint8_t* reach, size_t n) {
  for (size_t i = 0; i < n && i < 255; ++i) {
    if ((reach[i] & 1) != 0) return static_cast<uint8_t>(i + 1);
  }
  return 0;
}

// The server STATUS reports from now on: a newly read one replaces it, a
// reading of "none" (an attempt without an answer, or a second read after
// the first) keeps the one that answered last.
inline uint8_t keepNtpServer(uint8_t last, uint8_t read) { return read != 0 ? read : last; }

}  // namespace tsync
