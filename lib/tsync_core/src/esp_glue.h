// Decisions of the firmware's ESP32 glue (src/main.cpp), kept here so
// they are unit-tested natively (test/test_esp_glue). Most work around a
// timing detail of the framework (Arduino core 2.0.17, ESP-IDF 4.4.7) that
// the bench showed to matter.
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

// The firmware's own limit for a link scan. Measured on the bench (2026-12-13,
// XIAO ESP32-C3, 15-33 access points in range): 6.2-7.2 s by
// the driver's own event, and the blocking sync scan took 3.0-7.3 s; 10 s
// left only ~2.8 s of margin. The clients give up 15 s after they sent SCAN
// (the radio tool) or after its OK (tools/lua_link.py); the OK waits for
// Wi-Fi to start (up to ~1 s), so 12 s still leaves both 2 s.
constexpr uint32_t kLinkScanMaxMs = 12000;
constexpr uint32_t kClientScanGiveUpMs = 15000;
constexpr uint32_t kWifiStartMaxMs = 1000;  // capTxPower()'s wait for the driver's start
static_assert(kLinkScanMaxMs > 300 * 20, "beyond the core's own async timeout (its default 300 ms x 20)");
static_assert(kLinkScanMaxMs + kWifiStartMaxMs + 2000 <= kClientScanGiveUpMs,
              "a link scan must end (done or failed) well before the clients give up on it");

inline ScanPoll pollScan(bool doneBit, bool scanningBit, uint32_t nowMs, uint32_t startMs, uint32_t maxMs) {
  if (doneBit) return ScanPoll::Done;
  if (!scanningBit) return ScanPoll::Failed;
  return static_cast<uint32_t>(nowMs - startMs) >= maxMs ? ScanPoll::TimedOut : ScanPoll::Running;
}

// ---------------------------------------------------- the NTP server used --
// The server STATUS reports (1-based; 0 = none yet): the one whose reply set
// the clock in the latest attempt that synced (ntp_client.h, answeredBy()).
// An attempt without an answer (0) keeps the one that answered last.
inline uint8_t keepNtpServer(uint8_t last, uint8_t read) { return read != 0 ? read : last; }

// ------------------------------------------------------- the USB log kick --
// The USB log (HWCDC, arduino-esp32 2.0.17 cores/esp32/HWCDC.cpp) can leave
// a line in its TX ring with nothing to send it until the next write (bench
// bench, 2026-12-13: lines up to 89 s late). Nothing sends ring data but the ISR, on
// "IN empty"; the ISR disables that interrupt when it finds the ring empty
// (:129), and every ISR path that moves data or sees "unplugged" clears its
// status (:121, :135, :146), so enabling the mask alone fires nothing.
// write() is what has released every stuck line: it flushes the TX FIFO (a
// packet the host then reads, which raises "IN empty" again) and then
// enables the interrupt (:436-437). kickUsbLog() does the same, but only
// when the ring held bytes at two checks in a row (50 ms apart: a line the
// ISR is sending normally is gone within ~1 ms), and only with a host there
// (isPlugged()). Both calls are register writes: no lock, no wait, so they
// can't hold up loop() or the NMEA task. This decides when, and counts.
class UsbLogKick {
 public:
  // One check. plugged: a host sends SOFs; pending: the TX ring holds bytes.
  // True: kick now.
  bool check(bool plugged, bool pending) {
    const bool stuck = plugged && pending;
    const bool kick = stuck && stuckBefore_;
    stuckBefore_ = stuck && !kick;  // after a kick, two more checks before the next
    if (kick) ++kicks_;
    return kick;
  }
  uint32_t kicks() const { return kicks_; }

 private:
  bool stuckBefore_ = false;
  uint32_t kicks_ = 0;
};

// Whether the TX ring holds bytes, from HWCDC::availableForWrite() (the
// ring's free bytes; 0 when its lock was busy). The ring's size is the most
// that was ever free: an empty ring at some check before. Until one was seen
// (and for a busy lock), "pending": at worst one kick too many, harmless.
class RingFill {
 public:
  bool pending(uint32_t freeBytes) {
    if (freeBytes > maxFree_) maxFree_ = freeBytes;
    return freeBytes < maxFree_ || maxFree_ == 0;
  }

 private:
  uint32_t maxFree_ = 0;
};

}  // namespace tsync
