#include "portal_networks.h"

#include <string.h>

namespace tsync {

namespace {

bool isHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool noNul(const char* s, size_t len) { return memchr(s, 0, len) == nullptr; }

void copyField(char* dst, size_t cap, const char* src, size_t len) {
  // Callers validated len < cap.
  memcpy(dst, src, len);
  dst[len] = 0;
  (void)cap;
}

}  // namespace

bool validSsid(const char* s, size_t len) { return s != nullptr && len >= 1 && len <= kSsidMaxLen && noNul(s, len); }

bool validNetworkPassword(const char* p, size_t len) {
  if (len == 0) return true;
  if (p == nullptr || !noNul(p, len)) return false;
  if (len >= 8 && len <= 63) return true;
  if (len != 64) return false;
  for (size_t i = 0; i < len; ++i) {
    if (!isHex(p[i])) return false;
  }
  return true;
}

bool validSsid(const char* s) { return s != nullptr && validSsid(s, strnlen(s, kSsidMaxLen + 1)); }

bool validNetworkPassword(const char* p) { return p == nullptr || validNetworkPassword(p, strnlen(p, kPassMaxLen + 1)); }

int NetworkList::find(const char* ssid) const {
  if (ssid == nullptr) return -1;
  for (size_t i = 0; i < n_; ++i) {
    if (strcmp(items_[i].ssid, ssid) == 0) return static_cast<int>(i);
  }
  return -1;
}

NetworkList::SaveResult NetworkList::save(const char* ssid, const char* pass) {
  if (pass == nullptr) pass = "";
  if (!validSsid(ssid) || !validNetworkPassword(pass)) return SaveResult::Invalid;
  const size_t passLen = strlen(pass);
  const int at = find(ssid);
  if (at >= 0) {
    copyField(items_[at].pass, sizeof items_[at].pass, pass, passLen);
    return SaveResult::Updated;
  }
  if (full()) return SaveResult::Full;
  SavedNetwork& n = items_[n_];
  copyField(n.ssid, sizeof n.ssid, ssid, strlen(ssid));
  copyField(n.pass, sizeof n.pass, pass, passLen);
  ++n_;
  return SaveResult::Added;
}

bool NetworkList::forget(size_t i) {
  if (i >= n_) return false;
  for (size_t j = i; j + 1 < n_; ++j) items_[j] = items_[j + 1];
  --n_;
  memset(&items_[n_], 0, sizeof items_[n_]);  // no stale password left behind
  return true;
}

bool NetworkList::moveUp(size_t i) {
  if (i == 0 || i >= n_) return false;
  const SavedNetwork t = items_[i - 1];
  items_[i - 1] = items_[i];
  items_[i] = t;
  return true;
}

bool NetworkList::moveDown(size_t i) { return i + 1 < n_ && moveUp(i + 1); }

uint32_t crc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

size_t serializeNetworks(const NetworkList& list, uint8_t* out, size_t cap) {
  size_t need = kNetBlobHeader + 4;
  for (size_t i = 0; i < list.size(); ++i) need += 2 + strlen(list.at(i).ssid) + strlen(list.at(i).pass);
  if (out == nullptr || cap < need) return 0;
  size_t o = 0;
  out[o++] = 'T';
  out[o++] = 'N';
  out[o++] = kNetBlobVersion;
  out[o++] = static_cast<uint8_t>(list.size());
  for (size_t i = 0; i < list.size(); ++i) {
    const SavedNetwork& n = list.at(i);
    const size_t sl = strlen(n.ssid), pl = strlen(n.pass);
    out[o++] = static_cast<uint8_t>(sl);
    memcpy(out + o, n.ssid, sl);
    o += sl;
    out[o++] = static_cast<uint8_t>(pl);
    memcpy(out + o, n.pass, pl);
    o += pl;
  }
  const uint32_t crc = crc32(out, o);
  for (int k = 0; k < 4; ++k) out[o++] = static_cast<uint8_t>(crc >> (8 * k));
  return o;
}

NetBlobStatus deserializeNetworks(const uint8_t* in, size_t len, NetworkList& list) {
  list.clear();
  if (in == nullptr || len < kNetBlobHeader + 4 || len > kNetBlobMax || in[0] != 'T' || in[1] != 'N') {
    return NetBlobStatus::Corrupt;
  }
  const size_t body = len - 4;
  uint32_t stored = 0;
  for (int k = 0; k < 4; ++k) stored |= static_cast<uint32_t>(in[body + k]) << (8 * k);
  if (crc32(in, body) != stored) return NetBlobStatus::Corrupt;
  if (in[2] != kNetBlobVersion) return NetBlobStatus::UnknownVersion;
  const size_t count = in[3];
  if (count > kPortalMaxNetworks) return NetBlobStatus::Corrupt;
  NetworkList tmp;
  size_t o = kNetBlobHeader;
  for (size_t i = 0; i < count; ++i) {
    char ssid[kSsidMaxLen + 1];
    char pass[kPassMaxLen + 1];
    if (o >= body) return NetBlobStatus::Corrupt;
    const size_t sl = in[o++];
    if (sl > kSsidMaxLen || body - o < sl) return NetBlobStatus::Corrupt;
    const char* s = reinterpret_cast<const char*>(in + o);
    if (!validSsid(s, sl)) return NetBlobStatus::Corrupt;
    copyField(ssid, sizeof ssid, s, sl);
    o += sl;
    if (o >= body) return NetBlobStatus::Corrupt;
    const size_t pl = in[o++];
    if (pl > kPassMaxLen || body - o < pl) return NetBlobStatus::Corrupt;
    const char* p = reinterpret_cast<const char*>(in + o);
    if (!validNetworkPassword(p, pl)) return NetBlobStatus::Corrupt;
    copyField(pass, sizeof pass, p, pl);
    o += pl;
    if (tmp.find(ssid) >= 0) return NetBlobStatus::Corrupt;  // a duplicate SSID
    if (tmp.save(ssid, pass) != NetworkList::SaveResult::Added) return NetBlobStatus::Corrupt;
  }
  if (o != body) return NetBlobStatus::Corrupt;  // trailing bytes
  list = tmp;
  return NetBlobStatus::Ok;
}

}  // namespace tsync
