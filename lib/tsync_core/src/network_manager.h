// The saved-network list and the portal password, independent of how they
// are managed (the setup portal today; any other channel must call the same
// API, never the storage directly) and of where they are stored (NetStore:
// NVS on the ESP32, a fake in the tests).
//
// Portal password, trust on first use:
//   - compiled in (TSYNC_PORTAL_PASSWORD): always used, can't be changed here;
//   - else one stored here: the access point uses it (WPA2);
//   - else (first setup) the access point is open, and saving a network
//     REQUIRES setting a portal password at the same time (checkSave). From
//     then on the access point is never open again, until wipe().
//     First setup only ADDS: an SSID that is already saved is refused (so a
//     look-alike network can't take over its entry), but only after the
//     test join (commitSave), so the open access point never tells which
//     names are saved. For the same reason a full list refuses every save
//     during first setup: the setup password must then come from another
//     channel (the Lua link's PPWSET), or a network must be forgotten there
//     first, or the BOOT reset clears everything.
//   - a stored password that fails validation, or storage that can't be
//     read: the portal refuses to open (fail closed); wipe() recovers.
//   - a password that was set but is gone: the portal refuses to open too.
//     Storage may drop a damaged entry silently (the ESP-IDF NVS erases an
//     entry whose CRC fails), which would otherwise look like "never set"
//     and reopen first setup. So a separate marker records "a password was
//     set"; only clearPortalPassword() and wipe() remove it. A password
//     found without the marker (stored by an older firmware) gets it.
// A list stored by a newer firmware (an unknown format version) is not used
// and not overwritten: every list change is refused (Unavailable) except
// forgetAll() and wipe(), so going back to an older firmware and forward
// again loses nothing by accident.
// The late retry's settings (late_retry.h) live here too, so wipe() resets
// them with the rest: absent = the compile-time defaults, unreadable or
// invalid = off. An invalid blob may be overwritten (there is nothing to
// protect); a store that can't be read allows no change until wipe().
// Every change is made on a copy, stored, and only then made current: if the
// storage write fails, nothing changes (StoreFailed).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "late_retry.h"
#include "portal_networks.h"

namespace tsync {

constexpr size_t kPortalPwMin = 8;
constexpr size_t kPortalPwMax = 63;

// Where the list and the password live between boots.
class NetStore {
 public:
  enum class Read : uint8_t { Absent, Ok, Error };
  virtual ~NetStore() = default;
  // The list blob. Ok: *len bytes copied (fails with Error if over cap).
  virtual Read loadList(uint8_t* buf, size_t cap, size_t* len) = 0;
  virtual bool saveList(const uint8_t* buf, size_t len) = 0;
  // The portal password, NUL-terminated (Error if it doesn't fit in cap).
  virtual Read loadPortalPassword(char* out, size_t cap) = 0;
  virtual bool savePortalPassword(const char* pw) = 0;
  virtual bool clearPortalPassword() = 0;
  // The "a portal password was set" marker (Ok = set). The defaults are a
  // store without one: then a lost password reads as never set.
  virtual Read loadPwMarker() { return Read::Absent; }
  virtual bool setPwMarker() { return true; }
  virtual bool clearPwMarker() { return true; }
  // The late retry's settings blob, as loadList() / saveList(). The defaults
  // are a store without it.
  virtual Read loadLateRetry(uint8_t*, size_t, size_t*) { return Read::Absent; }
  virtual bool saveLateRetry(const uint8_t*, size_t) { return false; }
  // "The Wi-Fi driver's single network was imported (or deliberately
  // dropped)": survives wipe(), so a wiped list is never refilled from it.
  virtual bool migrated() = 0;
  virtual bool setMigrated() = 0;
  // Erases the list, the portal password and its marker, and the late
  // retry's settings (not the migrated flag).
  virtual bool wipe() = 0;
};

enum class PortalAuth : uint8_t {
  Compiled,        // TSYNC_PORTAL_PASSWORD
  Stored,          // set on first setup
  OpenFirstSetup,  // no password yet: open AP, a save must set one
  Refuse,          // stored password invalid or unreadable: no portal
};

enum class NetResult : uint8_t {
  Ok,
  Added,
  Updated,
  ListFull,         // a new SSID, and the list holds TSYNC_PORTAL_MAX_NETWORKS
  InvalidSsid,
  InvalidPassword,
  NoSuchNetwork,    // index out of range, or the SSID doesn't match it
  AtEdge,           // move up the first / down the last
  PortalPwMissing,  // first setup: a portal password is required
  PortalPwLength,   // not 8..63 characters
  PortalPwChars,    // not printable ASCII
  PortalPwMismatch, // the two entries differ
  PortalPwFixed,    // compiled in: can't be set or cleared
  StoreFailed,      // nothing changed
  Unavailable,      // storage unreadable at load: no changes allowed
  Unchanged,        // nothing written: addOrUpdate, saved with this password already;
                    // commitSave, first setup and the SSID is saved already;
                    // setLateRetry, the same settings
  RetryRange,       // late retry: interval or hard cap out of range
};

// A short English description, for pages and logs.
const char* describe(NetResult r);

// Checks a new portal password entered twice (pointer + byte count each).
NetResult checkPortalPassword(const char* a, size_t alen, const char* b, size_t blen);

enum class Migration : uint8_t {
  AlreadyDone,      // nothing to do (a network in the driver now is a stray)
  NothingToImport,  // flag set
  Imported,         // added to the list, flag set
  NotImported,      // invalid (or list full): dropped, flag set
  StoreFailed,      // nothing changed: try again next boot, keep the driver's copy
};

class NetworkManager {
 public:
  // compiledPortalPw: TSYNC_PORTAL_PASSWORD, or nullptr. lateDefault: the
  // compile-time late retry settings.
  NetworkManager(NetStore& store, const char* compiledPortalPw, const LateRetry& lateDefault = LateRetry());

  // Reads the list, the password and the late retry's settings. The returned status is about the list:
  // Ok, Corrupt/UnknownVersion (list empty) or, with `unavailable`, unreadable.
  NetBlobStatus load(bool* unavailable = nullptr);

  const NetworkList& list() const { return list_; }
  // The stored list has a format this firmware doesn't know (a newer one):
  // the list is empty here and only forgetAll() / wipe() may replace it.
  bool listLocked() const { return locked_; }
  PortalAuth portalAuth() const;
  // The password the access point must use, or nullptr for an open one.
  // Only meaningful when portalAuth() is not Refuse.
  const char* apPassword() const;

  // --- the list ---
  // Validates a save without changing anything: SSID, password, list room
  // (an update always has room), and the portal password when this is first
  // setup (portalPw1/2 ignored otherwise). The portal checks before joining.
  NetResult checkSave(const char* ssid, size_t ssidLen, const char* pass, size_t passLen, const char* portalPw1,
                      size_t pw1Len, const char* portalPw2, size_t pw2Len) const;
  // After a successful join: re-checks, stores the portal password first if
  // this is first setup (newPortalPw, else ignored), then the network.
  // Returns Added or Updated on success. First setup with an SSID that is
  // already saved: Unchanged, nothing written.
  NetResult commitSave(const char* ssid, const char* pass, const char* newPortalPw);
  // Without the portal-password requirement (a channel that is already
  // trusted, e.g. a wired one): add at the bottom or update in place.
  // Added / Updated, or Unchanged (same SSID and password already: no flash
  // write, so a repeated request costs nothing).
  NetResult addOrUpdate(const char* ssid, const char* pass);
  // index and SSID must BOTH match the entry.
  NetResult forget(size_t index, const char* ssid);
  NetResult forgetAll();
  NetResult moveUp(size_t index, const char* ssid);
  NetResult moveDown(size_t index, const char* ssid);

  // --- the portal password (refused when compiled in) ---
  NetResult setPortalPassword(const char* a, size_t alen, const char* b, size_t blen);
  NetResult clearPortalPassword();

  // --- the late retry ---
  const LateRetry& lateRetry() const { return late_; }
  // Ok (stored), Unchanged (the same already: no flash write), RetryRange,
  // StoreFailed or Unavailable.
  NetResult setLateRetry(const LateRetry& r);

  // Recovery: list and portal password gone, the late retry back to its
  // defaults, migration marked done.
  NetResult wipe();

  // First boot of this firmware: the network the old firmware kept in the
  // Wi-Fi driver's config (ssid null or "" = none) joins the list, once.
  Migration migrateLegacy(const char* ssid, const char* pass);

 private:
  enum class Pw : uint8_t { Absent, Valid, Invalid, Unreadable };
  // Refused (Unavailable) while the list is locked, unless `replaceLocked`.
  NetResult storeList(const NetworkList& next, bool replaceLocked = false);
  NetResult checkIndex(size_t index, const char* ssid) const;

  NetStore& store_;
  const char* compiled_;
  NetworkList list_;
  Pw pw_;
  bool unavailable_;
  bool locked_;
  char stored_[kPortalPwMax + 1];
  const LateRetry lateDefault_;
  LateRetry late_;
  bool lateUnreadable_;
};

}  // namespace tsync
