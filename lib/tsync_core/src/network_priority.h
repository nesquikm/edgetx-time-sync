// Which networks to try, and in which order.
//
// 1. The priority list (buildPriorityList): the portal's networks in their
//    portal order (index 0 first), then the built-in secrets.h networks in
//    file order. An SSID that appears twice keeps only its first (higher)
//    place; when one of the two is a portal entry, that is the one kept, so
//    its password wins. Built-in entries with an invalid SSID or password are
//    dropped (the caller logs them: invalidBuiltIn()).
// 2. The candidates (selectCandidates): the priority list filtered to the
//    SSIDs one scan saw at or above a minimum RSSI, in PRIORITY order, never
//    signal order. If one SSID shows on several access points, the candidate
//    is its strongest one (BSSID + channel to join). Hidden networks (empty
//    SSID in the scan) never match.
// The sync machine (wifi_sync.h) then tries the candidates one by one.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "portal_networks.h"

namespace tsync {

// A compile-time network: TSYNC_WIFI_NETWORKS = {{"ssid", "password"}, ...}.
// (Kept an aggregate without default member initializers: C++11.)
struct NetworkRef {
  const char* ssid;
  const char* pass;
};

struct PriorityNetwork {
  const char* ssid;  // points into the inputs
  const char* pass;  // nullptr = open network
  bool fromPortal;
};

// True if a built-in entry can't be used (bad SSID or password); an entry
// with a null or empty SSID is a placeholder, not an error: false.
bool invalidBuiltIn(const NetworkRef& n);

// Returns the count written (at most cap).
size_t buildPriorityList(const NetworkList& portal, const NetworkRef* builtIn, size_t builtInCount,
                         PriorityNetwork* out, size_t cap);

struct ScanEntry {
  const char* ssid;
  int32_t rssi;  // dBm
};

struct Candidate {
  uint8_t network;  // index into the priority list
  uint8_t scan;     // index into the scan: the strongest AP with that SSID
};

// Returns the count written (at most cap), in priority order.
size_t selectCandidates(const PriorityNetwork* prio, size_t prioCount, const ScanEntry* scan, size_t scanCount,
                        int32_t minRssi, Candidate* out, size_t cap);

}  // namespace tsync
