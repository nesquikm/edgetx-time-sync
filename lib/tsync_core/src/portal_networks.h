// The Wi-Fi networks saved through the setup portal: validation, the list
// (at most TSYNC_PORTAL_MAX_NETWORKS, in priority order) and its storage
// format.
//
// Priority: index 0 is tried first. A newly saved network goes to the BOTTOM,
// so a network someone else saves on your portal is only tried after all of
// yours (the built-in secrets.h ones come before the whole portal list:
// network_priority.h). Saving a
// known SSID again changes its password and keeps its place. A full list
// refuses new networks (no eviction: nobody can push yours out); forget one
// first. The order is changed only with moveUp()/moveDown().
//
// Stored format, version 1 (one NVS blob):
//   'T' 'N' version count | count x (ssidLen ssid passLen pass) | CRC-32 (LE)
// ssid and pass are stored without a terminating NUL; the CRC-32 (IEEE, as in
// zlib) covers every byte before it. A blob that fails any check (magic,
// version, count, a length, an SSID or password rule, a duplicate SSID, a
// missing or extra byte, the CRC) is rejected whole: the list is then empty.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Fixed, not a build option: the stored format depends on it, and a smaller
// value would make an existing list unreadable.
#define TSYNC_PORTAL_MAX_NETWORKS 5

namespace tsync {

constexpr size_t kPortalMaxNetworks = TSYNC_PORTAL_MAX_NETWORKS;
constexpr size_t kSsidMaxLen = 31;  // as the old WiFiMulti limit (32 is legal in Wi-Fi)
constexpr size_t kPassMaxLen = 64;  // 64 = a raw PSK in hex

constexpr uint8_t kNetBlobVersion = 1;
constexpr size_t kNetBlobHeader = 4;
constexpr size_t kNetBlobMax = kNetBlobHeader + kPortalMaxNetworks * (1 + kSsidMaxLen + 1 + kPassMaxLen) + 4;

// 1..31 bytes, no NUL among them (len is the byte count the caller has: a
// form field whose length differs from its strlen carried a NUL).
bool validSsid(const char* s, size_t len);
// Empty (open network), 8..63 bytes, or exactly 64 hex digits; no NUL.
bool validNetworkPassword(const char* p, size_t len);
// The same for C strings: nullptr is an invalid SSID, or an open network.
bool validSsid(const char* s);
bool validNetworkPassword(const char* p);

struct SavedNetwork {
  char ssid[kSsidMaxLen + 1];
  char pass[kPassMaxLen + 1];
};

class NetworkList {
 public:
  enum class SaveResult : uint8_t { Added, Updated, Full, Invalid };

  // Unused slots are always all zero (also after forget()).
  NetworkList() : n_(0) { memset(items_, 0, sizeof items_); }

  size_t size() const { return n_; }
  bool full() const { return n_ == kPortalMaxNetworks; }
  // 0 = the highest priority.
  const SavedNetwork& at(size_t i) const { return items_[i]; }
  // Index of the network with exactly this SSID (bytewise), or -1.
  int find(const char* ssid) const;

  // A known SSID: new password, same place (Updated). A new one: appended at
  // the bottom (Added), or refused when the list is full (Full). Invalid
  // input changes nothing (Invalid).
  SaveResult save(const char* ssid, const char* pass);
  bool forget(size_t i);
  // Swap with the neighbour above / below; false (and no change) at the edge.
  bool moveUp(size_t i);
  bool moveDown(size_t i);
  void clear() {  // passwords too, not just the count
    n_ = 0;
    memset(items_, 0, sizeof items_);
  }

 private:
  SavedNetwork items_[kPortalMaxNetworks];
  size_t n_;
};

uint32_t crc32(const uint8_t* data, size_t len);

// Writes the list; returns the byte count, or 0 if cap is too small.
size_t serializeNetworks(const NetworkList& list, uint8_t* out, size_t cap);

enum class NetBlobStatus : uint8_t { Ok, UnknownVersion, Corrupt };
// Reads a blob into `list`. Anything but Ok leaves `list` empty.
NetBlobStatus deserializeNetworks(const uint8_t* in, size_t len, NetworkList& list);

}  // namespace tsync
