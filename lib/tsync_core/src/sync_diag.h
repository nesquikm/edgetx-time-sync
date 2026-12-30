// What the sync schedule is doing, for the Lua link's DIAG (docs/lua-link.md
// §4): which window and attempt runs, which network is being joined, and why
// the newest window's latest failed attempt failed.
//
// Fed by the firmware from the loop task only: every SyncEvent (with the
// machine's windows() count at that moment, and for JoinFailed/NotJoined the
// Wi-Fi driver's reason of the disconnect that failed the join, 0 if none
// counted), plus scanned() and joining() from the platform's scan() and
// join(). A window is told apart from the one before by windows(): when it
// changed, everything about the old window is dropped first.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wifi_sync.h"

namespace tsync {

// The newest window: none yet, open, synced, ended without a sync.
enum class DiagResult : uint8_t { None, Run, Ok, Fail };
// Why the newest window's latest failed attempt failed.
enum class DiagFail : uint8_t { None, Radio, NoneInRange, Join, Ntp, Window };
// How a failed join ended (for DiagFail::Join).
enum class DiagWhy : uint8_t { None, Pass, NoAp, Timeout, Other };

// An SSID as the scan sees it: up to 32 bytes (Wi-Fi's limit).
constexpr size_t kDiagSsidMax = 32;

// The ESP-IDF 4.4 wifi_err_reason_t values the classification below uses
// (esp_wifi_types.h; src/main.cpp static_asserts them against the SDK).
namespace wifi_reason {
constexpr uint16_t kMicFailure = 14;             // WIFI_REASON_MIC_FAILURE
constexpr uint16_t k4WayHandshakeTimeout = 15;   // WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT
constexpr uint16_t k8021xAuthFailed = 23;        // WIFI_REASON_802_1X_AUTH_FAILED
constexpr uint16_t kBeaconTimeout = 200;         // WIFI_REASON_BEACON_TIMEOUT
constexpr uint16_t kNoApFound = 201;             // WIFI_REASON_NO_AP_FOUND
constexpr uint16_t kAuthFail = 202;              // WIFI_REASON_AUTH_FAIL
constexpr uint16_t kHandshakeTimeout = 204;      // WIFI_REASON_HANDSHAKE_TIMEOUT
}  // namespace wifi_reason

// The driver's disconnect reason of a failed join (ESP-IDF wifi_err_reason_t)
// as a hint: 0 = no counted disconnect (the join timed out).
DiagWhy classifyJoinFailure(uint16_t reason);

// True for the two reasons that say the handshake timed out (15, 204): the
// access point's key exchange got no (right) answer in time. A wrong password
// ends that way, but so does a weak signal (bench: reason 15 at
// -66 dBm with the right password). Still DiagWhy::Pass (DIAG's why stays
// PASS for old clients; they tell it apart by DIAG's code).
bool handshakeTimedOut(uint16_t reason);

// How a failed join ended, in words for the USB log (the same classes as
// DIAG's why): "handshake timed out (weak signal, or a wrong password)" for
// 15 and 204, "handshake refused: wrong password?" for the other PASS
// reasons, "access point not found", "timed out", "other".
const char* joinFailureText(uint16_t reason);

struct DiagReport {
  uint32_t windows;  // windows opened since power-up
  DiagResult res;
  uint8_t att;       // attempts started in the newest window
  uint8_t max;       // attempts the newest window may make (TSYNC_MAX_ATTEMPTS; 1 for a late retry)
  uint8_t cand;      // 1-based, 0 = none
  uint8_t ncand;
  uint8_t prio;      // 1-based, 0 = none
  int32_t rssi;      // dBm, 0 = none
  char ssid[kDiagSsidMax + 1];  // "" = none
  DiagFail fail;
  DiagWhy why;
  uint16_t code;     // the driver's reason, 0 = none
};

class SyncDiag {
 public:
  SyncDiag();

  // Every SyncEvent, with the machine's windows() at that moment. reason:
  // for JoinFailed/NotJoined, the driver's reason of the disconnect that
  // failed that join (0: none counted); ignored for the others.
  void onEvent(SyncEvent e, uint32_t windows, uint16_t reason = 0);
  // The attempt's scan heard this many known networks.
  void scanned(uint8_t count);
  // Joining candidate cand (1-based) = priority prio (1-based), as the scan
  // saw it. The SSID is copied (cut at kDiagSsidMax bytes).
  void joining(uint8_t cand, uint8_t prio, int32_t rssi, const char* ssid);

  // The report now. windowOpen: the machine's windowOpen(); maxAttempts:
  // the machine's maxAttempts().
  void report(DiagReport& r, uint32_t windows, bool windowOpen, uint8_t maxAttempts);

 private:
  void track(uint32_t windows);
  void clearAttempt();
  void failed(DiagFail f);

  uint32_t windows_;
  bool synced_;          // NTP set the clock in this window
  bool running_;         // an attempt runs (AttemptStarted .. its end)
  uint8_t att_;
  uint8_t cand_, ncand_, prio_;
  int32_t rssi_;
  char ssid_[kDiagSsidMax + 1];
  DiagFail fail_;
  DiagWhy why_;
  uint16_t code_;
};

}  // namespace tsync
