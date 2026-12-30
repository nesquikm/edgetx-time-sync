#include "network_manager.h"
#include "secure_zero.h"

#include <string.h>

namespace tsync {

const char* describe(NetResult r) {
  switch (r) {
    case NetResult::Ok:
      return "Done.";
    case NetResult::Added:
      return "Network added at the bottom of the list.";
    case NetResult::Updated:
      return "Password of a saved network changed; its place is kept.";
    case NetResult::ListFull:
      return "The list is full (5 networks): forget one first.";
    case NetResult::InvalidSsid:
      return "The network name (SSID) must be 1-31 bytes.";
    case NetResult::InvalidPassword:
      return "The network password must be empty (open network), 8-63 characters, or 64 hex digits.";
    case NetResult::NoSuchNetwork:
      return "That network is not in the list (any more). Reload the page.";
    case NetResult::AtEdge:
      return "It can't move further.";
    case NetResult::PortalPwMissing:
      return "First setup: choose a password for this setup access point (twice).";
    case NetResult::PortalPwLength:
      return "The setup password must be 8-63 characters.";
    case NetResult::PortalPwChars:
      return "The setup password may only use printable ASCII characters (no accents, no emoji).";
    case NetResult::PortalPwMismatch:
      return "The two setup passwords differ.";
    case NetResult::PortalPwFixed:
      return "The setup password is compiled into this firmware.";
    case NetResult::StoreFailed:
      return "Could not write to flash: nothing changed.";
    case NetResult::Unavailable:
      return "The settings in flash could not be read: nothing can be changed.";
    case NetResult::Unchanged:
      return "Already saved with this password: nothing changed.";
    case NetResult::RetryRange:
      return "The interval must be 5-240 minutes and the hard cap 30-150 seconds.";
  }
  return "?";
}

static_assert(TSYNC_PORTAL_MAX_NETWORKS == 5, "update the ListFull text in describe()");
static_assert(kLateRetryMinMinutes == 5 && kLateRetryMaxMinutes == 240 && kLateRetryMinCapS == 30 &&
                  kLateRetryMaxCapS == 150,
              "update the RetryRange text in describe()");

namespace {

bool printableAscii(const char* s, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x20 || c > 0x7E) return false;
  }
  return true;
}

bool validPortalPassword(const char* s, size_t len) {
  return s != nullptr && len >= kPortalPwMin && len <= kPortalPwMax && printableAscii(s, len);
}

// Off, with the defaults' numbers: what unreadable settings count as.
LateRetry lateOff(const LateRetry& def) {
  return def.valid() ? LateRetry(false, def.minutes, def.capS) : LateRetry();
}

}  // namespace

NetResult checkPortalPassword(const char* a, size_t alen, const char* b, size_t blen) {
  if (a == nullptr) alen = 0;
  if (b == nullptr) blen = 0;
  if (alen == 0 && blen == 0) return NetResult::PortalPwMissing;
  if (alen != blen || (alen > 0 && memcmp(a, b, alen) != 0)) return NetResult::PortalPwMismatch;
  if (alen < kPortalPwMin || alen > kPortalPwMax) return NetResult::PortalPwLength;
  if (!printableAscii(a, alen)) return NetResult::PortalPwChars;
  return NetResult::Ok;
}

NetworkManager::NetworkManager(NetStore& store, const char* compiledPortalPw, const LateRetry& lateDefault)
    : store_(store),
      compiled_(compiledPortalPw),
      pw_(Pw::Absent),
      unavailable_(false),
      locked_(false),
      lateDefault_(lateDefault.valid() ? lateDefault : LateRetry()),
      late_(lateOff(lateDefault)),
      lateUnreadable_(false) {
  stored_[0] = 0;
}

NetBlobStatus NetworkManager::load(bool* unavailable) {
  unavailable_ = false;
  locked_ = false;
  list_.clear();
  NetBlobStatus st = NetBlobStatus::Ok;
  uint8_t buf[kNetBlobMax];
  size_t len = 0;
  switch (store_.loadList(buf, sizeof buf, &len)) {
    case NetStore::Read::Absent:
      break;
    case NetStore::Read::Ok:
      st = len <= sizeof buf ? deserializeNetworks(buf, len, list_) : NetBlobStatus::Corrupt;
      locked_ = st == NetBlobStatus::UnknownVersion;
      break;
    case NetStore::Read::Error:
      unavailable_ = true;
      break;
  }
  stored_[0] = 0;
  switch (store_.loadPortalPassword(stored_, sizeof stored_)) {
    case NetStore::Read::Absent:
      pw_ = Pw::Absent;
      break;
    case NetStore::Read::Ok:
      stored_[sizeof stored_ - 1] = 0;
      pw_ = validPortalPassword(stored_, strlen(stored_)) ? Pw::Valid : Pw::Invalid;
      break;
    case NetStore::Read::Error:
      pw_ = Pw::Unreadable;
      unavailable_ = true;
      break;
  }
  switch (store_.loadPwMarker()) {
    case NetStore::Read::Ok:
      // Set once, and the password is gone: lost, not "never set".
      if (pw_ == Pw::Absent) pw_ = Pw::Unreadable;
      break;
    case NetStore::Read::Absent:
      // Stored by a firmware without the marker: add it (if that fails,
      // the next boot tries again).
      if (pw_ == Pw::Valid || pw_ == Pw::Invalid) store_.setPwMarker();
      break;
    case NetStore::Read::Error:
      // Can't tell "never set" from "lost": fail closed.
      if (pw_ == Pw::Absent) pw_ = Pw::Unreadable;
      break;
  }
  if (pw_ != Pw::Valid) memset(stored_, 0, sizeof stored_);
  // Off unless the settings say otherwise. Unreadable ones leave the list and
  // the password usable: only the late retry can't be changed then.
  late_ = lateOff(lateDefault_);
  lateUnreadable_ = false;
  uint8_t retry[kLateRetryBlobLen];
  len = 0;
  switch (store_.loadLateRetry(retry, sizeof retry, &len)) {
    case NetStore::Read::Absent:
      late_ = lateDefault_;
      break;
    case NetStore::Read::Ok:
      if (len == sizeof retry) deserializeLateRetry(retry, len, late_);
      break;
    case NetStore::Read::Error:
      lateUnreadable_ = true;
      break;
  }
  if (unavailable != nullptr) *unavailable = unavailable_;
  return st;
}

PortalAuth NetworkManager::portalAuth() const {
  if (compiled_ != nullptr) return PortalAuth::Compiled;
  switch (pw_) {
    case Pw::Valid:
      return PortalAuth::Stored;
    case Pw::Absent:
      return PortalAuth::OpenFirstSetup;
    case Pw::Invalid:
    case Pw::Unreadable:
      break;
  }
  return PortalAuth::Refuse;
}

const char* NetworkManager::apPassword() const {
  switch (portalAuth()) {
    case PortalAuth::Compiled:
      return compiled_;
    case PortalAuth::Stored:
      return stored_;
    case PortalAuth::OpenFirstSetup:
    case PortalAuth::Refuse:
      break;
  }
  return nullptr;
}

NetResult NetworkManager::storeList(const NetworkList& next, bool replaceLocked) {
  if (locked_ && !replaceLocked) return NetResult::Unavailable;
  uint8_t buf[kNetBlobMax];
  const size_t n = serializeNetworks(next, buf, sizeof buf);
  if (n == 0 || !store_.saveList(buf, n)) return NetResult::StoreFailed;
  list_ = next;
  locked_ = false;
  return NetResult::Ok;
}

NetResult NetworkManager::checkSave(const char* ssid, size_t ssidLen, const char* pass, size_t passLen,
                                    const char* portalPw1, size_t pw1Len, const char* portalPw2,
                                    size_t pw2Len) const {
  if (unavailable_ || locked_) return NetResult::Unavailable;
  if (!validSsid(ssid, ssidLen)) return NetResult::InvalidSsid;
  if (!validNetworkPassword(pass, passLen)) return NetResult::InvalidPassword;
  const bool firstSetup = portalAuth() == PortalAuth::OpenFirstSetup;
  // First setup only adds (commitSave), and must not look at the name here:
  // the answer would tell anyone on the open access point what is saved.
  if (list_.full() && (firstSetup || list_.find(ssid) < 0)) return NetResult::ListFull;
  if (firstSetup) {
    const NetResult r = checkPortalPassword(portalPw1, pw1Len, portalPw2, pw2Len);
    if (r != NetResult::Ok) return r;
  }
  return NetResult::Ok;
}

NetResult NetworkManager::commitSave(const char* ssid, const char* pass, const char* newPortalPw) {
  if (pass == nullptr) pass = "";
  const bool firstSetup = portalAuth() == PortalAuth::OpenFirstSetup;
  const char* pw = firstSetup ? newPortalPw : nullptr;
  const size_t pwLen = pw != nullptr ? strlen(pw) : 0;
  const NetResult ok =
      checkSave(ssid, ssid != nullptr ? strlen(ssid) : 0, pass, strlen(pass), pw, pwLen, pw, pwLen);
  if (ok != NetResult::Ok) return ok;
  // First setup never replaces a saved network's password: whoever is on the
  // open access point may be joining a look-alike of it.
  if (firstSetup && list_.find(ssid) >= 0) return NetResult::Unchanged;
  NetworkList next = list_;
  const NetworkList::SaveResult s = next.save(ssid, pass);
  if (s != NetworkList::SaveResult::Added && s != NetworkList::SaveResult::Updated) return NetResult::InvalidSsid;
  // The password first: a network saved without it would leave the access
  // point open next time.
  if (firstSetup && !store_.savePortalPassword(pw)) return NetResult::StoreFailed;
  if (storeList(next) != NetResult::Ok) {
    // Back to "nothing changed" (the marker isn't set yet). If even that
    // fails, the password IS in flash: use it from now on rather than
    // believe the AP is still open (the next load() marks it).
    if (firstSetup && !store_.clearPortalPassword()) {
      memcpy(stored_, pw, pwLen + 1);
      pw_ = Pw::Valid;
    }
    return NetResult::StoreFailed;
  }
  if (firstSetup) {
    store_.setPwMarker();  // as in setPortalPassword
    memcpy(stored_, pw, pwLen + 1);
    pw_ = Pw::Valid;
  }
  return s == NetworkList::SaveResult::Added ? NetResult::Added : NetResult::Updated;
}

NetResult NetworkManager::addOrUpdate(const char* ssid, const char* pass) {
  if (unavailable_ || locked_) return NetResult::Unavailable;
  const int at = list_.find(ssid);
  if (at >= 0 && validNetworkPassword(pass) && strcmp(list_.at(static_cast<size_t>(at)).pass, pass ? pass : "") == 0) {
    return NetResult::Unchanged;
  }
  NetworkList next = list_;
  switch (next.save(ssid, pass)) {
    case NetworkList::SaveResult::Invalid:
      return validSsid(ssid) ? NetResult::InvalidPassword : NetResult::InvalidSsid;
    case NetworkList::SaveResult::Full:
      return NetResult::ListFull;
    case NetworkList::SaveResult::Added:
      return storeList(next) == NetResult::Ok ? NetResult::Added : NetResult::StoreFailed;
    case NetworkList::SaveResult::Updated:
      return storeList(next) == NetResult::Ok ? NetResult::Updated : NetResult::StoreFailed;
  }
  return NetResult::StoreFailed;
}

NetResult NetworkManager::checkIndex(size_t index, const char* ssid) const {
  if (unavailable_ || locked_) return NetResult::Unavailable;
  if (ssid == nullptr || index >= list_.size() || strcmp(list_.at(index).ssid, ssid) != 0) {
    return NetResult::NoSuchNetwork;
  }
  return NetResult::Ok;
}

NetResult NetworkManager::forget(size_t index, const char* ssid) {
  const NetResult c = checkIndex(index, ssid);
  if (c != NetResult::Ok) return c;
  NetworkList next = list_;
  next.forget(index);
  return storeList(next);
}

NetResult NetworkManager::forgetAll() {
  if (unavailable_) return NetResult::Unavailable;
  return storeList(NetworkList(), true);  // also replaces a list of an unknown format
}

NetResult NetworkManager::moveUp(size_t index, const char* ssid) {
  const NetResult c = checkIndex(index, ssid);
  if (c != NetResult::Ok) return c;
  NetworkList next = list_;
  if (!next.moveUp(index)) return NetResult::AtEdge;
  return storeList(next);
}

NetResult NetworkManager::moveDown(size_t index, const char* ssid) {
  const NetResult c = checkIndex(index, ssid);
  if (c != NetResult::Ok) return c;
  NetworkList next = list_;
  if (!next.moveDown(index)) return NetResult::AtEdge;
  return storeList(next);
}

NetResult NetworkManager::setPortalPassword(const char* a, size_t alen, const char* b, size_t blen) {
  if (compiled_ != nullptr) return NetResult::PortalPwFixed;
  if (unavailable_) return NetResult::Unavailable;
  const NetResult r = checkPortalPassword(a, alen, b, blen);
  if (r != NetResult::Ok) return r;
  char pw[kPortalPwMax + 1];
  memcpy(pw, a, alen);
  pw[alen] = 0;
  const bool saved = store_.savePortalPassword(pw);
  secureZero(pw, sizeof pw);
  if (!saved) return NetResult::StoreFailed;
  // After the password: a marker without it would refuse the portal. If
  // this fails, the next load() adds it.
  store_.setPwMarker();
  memcpy(stored_, a, alen);
  stored_[alen] = 0;
  pw_ = Pw::Valid;
  return NetResult::Ok;
}

NetResult NetworkManager::clearPortalPassword() {
  if (compiled_ != nullptr) return NetResult::PortalPwFixed;
  if (unavailable_) return NetResult::Unavailable;  // fail closed: only wipe() reopens
  // The marker first: if the password then stays, it is simply still set
  // (and the next load() marks it again).
  if (!store_.clearPwMarker() || !store_.clearPortalPassword()) return NetResult::StoreFailed;
  memset(stored_, 0, sizeof stored_);
  pw_ = Pw::Absent;
  return NetResult::Ok;
}

NetResult NetworkManager::setLateRetry(const LateRetry& r) {
  if (!r.valid()) return NetResult::RetryRange;
  if (unavailable_ || lateUnreadable_) return NetResult::Unavailable;
  if (r == late_) return NetResult::Unchanged;
  uint8_t buf[kLateRetryBlobLen];
  serializeLateRetry(r, buf);
  if (!store_.saveLateRetry(buf, sizeof buf)) return NetResult::StoreFailed;
  late_ = r;
  return NetResult::Ok;
}

NetResult NetworkManager::wipe() {
  // Marked first: if the wipe then fails half-way, the old driver network
  // still can't come back.
  const bool marked = store_.setMigrated();
  const bool wiped = store_.wipe();
  list_.clear();
  memset(stored_, 0, sizeof stored_);
  pw_ = Pw::Absent;
  unavailable_ = false;
  locked_ = false;
  late_ = lateDefault_;
  lateUnreadable_ = false;
  if (!marked || !wiped) {
    // Unknown state in flash: fail closed until a wipe succeeds.
    pw_ = Pw::Unreadable;
    unavailable_ = true;
    late_ = lateOff(lateDefault_);
    return NetResult::StoreFailed;
  }
  return NetResult::Ok;
}

Migration NetworkManager::migrateLegacy(const char* ssid, const char* pass) {
  if (unavailable_) return Migration::StoreFailed;
  if (store_.migrated()) return Migration::AlreadyDone;
  Migration m = Migration::NothingToImport;
  if (ssid != nullptr && ssid[0] != 0) {
    NetworkList next = list_;
    const NetworkList::SaveResult s = next.save(ssid, pass);
    // Updated: an earlier boot imported it but couldn't set the flag. A
    // locked list refuses the write (StoreFailed): the driver's copy stays
    // until the list is replaced.
    if (s == NetworkList::SaveResult::Added || s == NetworkList::SaveResult::Updated) {
      if (storeList(next) != NetResult::Ok) return Migration::StoreFailed;
      m = Migration::Imported;
    } else {
      m = Migration::NotImported;
    }
  }
  // Without the flag the driver's copy must stay: the next boot repeats this
  // (harmlessly, see Updated above).
  if (!store_.setMigrated()) return Migration::StoreFailed;
  return m;
}

}  // namespace tsync
