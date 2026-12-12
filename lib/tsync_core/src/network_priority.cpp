#include "network_priority.h"

#include <string.h>

namespace tsync {

namespace {

bool listed(const PriorityNetwork* out, size_t n, const char* ssid) {
  for (size_t i = 0; i < n; ++i) {
    if (strcmp(out[i].ssid, ssid) == 0) return true;
  }
  return false;
}

}  // namespace

bool invalidBuiltIn(const NetworkRef& n) {
  if (n.ssid == nullptr || n.ssid[0] == 0) return false;
  return !validSsid(n.ssid) || !validNetworkPassword(n.pass);
}

size_t buildPriorityList(const NetworkList& portal, const NetworkRef* builtIn, size_t builtInCount,
                         PriorityNetwork* out, size_t cap) {
  size_t n = 0;
  for (size_t i = 0; i < portal.size() && n < cap; ++i) {
    const SavedNetwork& s = portal.at(i);
    if (listed(out, n, s.ssid)) continue;  // can't happen in a valid list
    out[n].ssid = s.ssid;
    out[n].pass = s.pass[0] ? s.pass : nullptr;
    out[n].fromPortal = true;
    ++n;
  }
  for (size_t i = 0; builtIn != nullptr && i < builtInCount && n < cap; ++i) {
    const NetworkRef& b = builtIn[i];
    if (b.ssid == nullptr || b.ssid[0] == 0 || invalidBuiltIn(b) || listed(out, n, b.ssid)) continue;
    out[n].ssid = b.ssid;
    out[n].pass = (b.pass != nullptr && b.pass[0] != 0) ? b.pass : nullptr;
    out[n].fromPortal = false;
    ++n;
  }
  return n;
}

size_t selectCandidates(const PriorityNetwork* prio, size_t prioCount, const ScanEntry* scan, size_t scanCount,
                        int32_t minRssi, Candidate* out, size_t cap) {
  size_t n = 0;
  for (size_t p = 0; p < prioCount && n < cap && p <= 0xFF; ++p) {
    int best = -1;
    for (size_t s = 0; s < scanCount && s <= 0xFF; ++s) {
      if (scan[s].ssid == nullptr || scan[s].ssid[0] == 0) continue;  // hidden
      if (strcmp(scan[s].ssid, prio[p].ssid) != 0 || scan[s].rssi < minRssi) continue;
      if (best < 0 || scan[s].rssi > scan[best].rssi) best = static_cast<int>(s);
    }
    if (best < 0) continue;
    out[n].network = static_cast<uint8_t>(p);
    out[n].scan = static_cast<uint8_t>(best);
    ++n;
  }
  return n;
}

}  // namespace tsync
