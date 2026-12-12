// Which setup-portal pages must never be reachable.
//
// WiFiManager 2.0.17 registers, on every portal start and whatever the menu
// shows, an unauthenticated firmware upload (/update + /u), /erase (wipes the
// saved Wi-Fi), /restart and /info. The upload lets anyone near an open
// portal flash their own firmware, the other three reboot without our
// credential restore, and /info shows the saved SSID, MACs and chip ID (the
// /wifi form shows the driver's current SSID, unescaped, as a placeholder:
// empty, as the driver keeps no network; see runPortal()). src/main.cpp
// registers a 404 handler for each route below before
// WiFiManager registers its own (the ESP32 WebServer uses the first match),
// and refuses to open the portal at all if the list no longer covers
// WiFiManager's routes or WiFiManager is not the audited version.
#pragma once

#include <stddef.h>

namespace tsync {

// The WiFiManager version whose routes were audited. With any other version
// the firmware never opens the portal, until someone re-reads
// WiFiManager::setupHTTPServer and updates this.
constexpr const char kAuditedWifiManagerVersion[] = "v2.0.17";

constexpr const char* kBlockedPortalRoutes[] = {"/update", "/u", "/erase", "/restart", "/info"};
constexpr size_t kBlockedPortalRouteCount = sizeof kBlockedPortalRoutes / sizeof kBlockedPortalRoutes[0];

constexpr bool sameText(const char* a, const char* b) {
  return *a == *b && (*a == '\0' || sameText(a + 1, b + 1));
}

// Exact match, like the WebServer's plain Uri handler (the query string is
// not part of the path it compares).
constexpr bool isBlockedPortalRoute(const char* path, size_t i = 0) {
  return i < kBlockedPortalRouteCount && (sameText(path, kBlockedPortalRoutes[i]) || isBlockedPortalRoute(path, i + 1));
}

}  // namespace tsync
