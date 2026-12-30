// NetworkManager: the saved-network list and the portal password (trust on
// first use), driven through an in-memory NetStore that can be told to fail
// any single operation, hold corrupt bytes, or be unreadable.
#include <unity.h>

#include <string.h>

#include <string>
#include <vector>

#include "network_manager.h"
#include "portal_networks.h"

using namespace tsync;

namespace {

// Fails never (0), always (-1), or only on the Nth call (N >= 1).
struct FailKnob {
  int failOn = 0;
  int calls = 0;
  bool fails() {
    ++calls;
    return failOn == -1 || (failOn > 0 && calls == failOn);
  }
};

class FakeStore : public NetStore {
 public:
  // State "in flash".
  bool hasList = false;
  std::vector<uint8_t> listBlob;
  bool hasPw = false;
  std::string pw;
  bool migratedFlag = false;
  bool marker = false;  // "a password was set"
  bool hasRetry = false;
  std::vector<uint8_t> retryBlob;

  // Knobs.
  bool listReadError = false;
  bool pwReadError = false;
  bool markerReadError = false;
  bool retryReadError = false;
  FailKnob saveListFail, savePwFail, clearPwFail, setMigratedFail, wipeFail, setMarkerFail, clearMarkerFail,
      saveRetryFail;

  // Every successful write, in order.
  std::vector<std::string> log;
  int writes = 0;

  Read loadList(uint8_t* buf, size_t cap, size_t* len) override {
    if (listReadError) return Read::Error;
    if (!hasList) return Read::Absent;
    if (listBlob.size() > cap) return Read::Error;
    memcpy(buf, listBlob.data(), listBlob.size());
    *len = listBlob.size();
    return Read::Ok;
  }
  bool saveList(const uint8_t* buf, size_t len) override {
    if (saveListFail.fails()) return false;
    listBlob.assign(buf, buf + len);
    hasList = true;
    note("saveList");
    return true;
  }
  Read loadPortalPassword(char* out, size_t cap) override {
    if (pwReadError) return Read::Error;
    if (!hasPw) return Read::Absent;
    if (pw.size() + 1 > cap) return Read::Error;
    memcpy(out, pw.c_str(), pw.size() + 1);
    return Read::Ok;
  }
  bool savePortalPassword(const char* p) override {
    if (savePwFail.fails()) return false;
    pw = p;
    hasPw = true;
    note("savePw");
    return true;
  }
  bool clearPortalPassword() override {
    if (clearPwFail.fails()) return false;
    pw.clear();
    hasPw = false;
    note("clearPw");
    return true;
  }
  Read loadPwMarker() override {
    if (markerReadError) return Read::Error;
    return marker ? Read::Ok : Read::Absent;
  }
  bool setPwMarker() override {
    if (setMarkerFail.fails()) return false;
    marker = true;
    note("setMarker");
    return true;
  }
  bool clearPwMarker() override {
    if (clearMarkerFail.fails()) return false;
    marker = false;
    note("clearMarker");
    return true;
  }
  Read loadLateRetry(uint8_t* buf, size_t cap, size_t* len) override {
    if (retryReadError) return Read::Error;
    if (!hasRetry) return Read::Absent;
    *len = retryBlob.size();
    if (retryBlob.size() <= cap) memcpy(buf, retryBlob.data(), retryBlob.size());  // too long: unread, as the firmware
    return Read::Ok;
  }
  bool saveLateRetry(const uint8_t* buf, size_t len) override {
    if (saveRetryFail.fails()) return false;
    retryBlob.assign(buf, buf + len);
    hasRetry = true;
    note("saveRetry");
    return true;
  }
  bool migrated() override { return migratedFlag; }
  bool setMigrated() override {
    if (setMigratedFail.fails()) return false;
    migratedFlag = true;
    note("setMigrated");
    return true;
  }
  bool wipe() override {
    if (wipeFail.fails()) return false;
    hasList = false;
    listBlob.clear();
    hasPw = false;
    pw.clear();
    marker = false;
    hasRetry = false;
    retryBlob.clear();
    note("wipe");
    return true;
  }

  // Helpers for setting up flash contents.
  void putPassword(const char* p) {
    hasPw = true;
    pw = p;
    marker = true;
  }
  void putList(const NetworkList& l) {
    uint8_t buf[kNetBlobMax];
    const size_t n = serializeNetworks(l, buf, sizeof buf);
    listBlob.assign(buf, buf + n);
    hasList = true;
  }
  void resetLog() {
    log.clear();
    writes = 0;
  }

 private:
  void note(const char* what) {
    log.push_back(what);
    ++writes;
  }
};

const char* const kPortalPw = "portal-pw1";
const char* const kCompiledPw = "compiled-pw";

FakeStore* store;

// A fresh store and nothing else.
void freshStore() {
  delete store;
  store = new FakeStore();
}

// The list stored in the fake, as the next boot would see it.
NetworkList storedList() {
  NetworkList l;
  if (store->hasList) deserializeNetworks(store->listBlob.data(), store->listBlob.size(), l);
  return l;
}

// A manager in Stored mode with `n` networks "net0".."net<n-1>" in flash.
void storedWith(size_t n, NetworkList* out = nullptr) {
  NetworkList l;
  for (size_t i = 0; i < n; ++i) {
    const std::string s = "net" + std::to_string(i);
    l.save(s.c_str(), "password1");
  }
  store->putList(l);
  store->putPassword(kPortalPw);
  if (out != nullptr) *out = l;
}

bool listsEqual(const NetworkList& a, const NetworkList& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (strcmp(a.at(i).ssid, b.at(i).ssid) != 0 || strcmp(a.at(i).pass, b.at(i).pass) != 0) return false;
  }
  return true;
}

NetResult checkSaveC(const NetworkManager& m, const char* ssid, const char* pass, const char* pw1,
                     const char* pw2) {
  return m.checkSave(ssid, ssid ? strlen(ssid) : 0, pass, pass ? strlen(pass) : 0, pw1, pw1 ? strlen(pw1) : 0,
                     pw2, pw2 ? strlen(pw2) : 0);
}

}  // namespace

void setUp() { freshStore(); }
void tearDown() {
  delete store;
  store = nullptr;
}

// ---------------------------------------------------------------- load

static void test_load_absent_is_empty_first_setup() {
  NetworkManager m(*store, nullptr);
  bool unavailable = true;
  TEST_ASSERT_TRUE(m.load(&unavailable) == NetBlobStatus::Ok);
  TEST_ASSERT_FALSE(unavailable);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_NULL(m.apPassword());
}

static void test_load_corrupt_blob_is_empty() {
  storedWith(2);
  store->listBlob[5] ^= 0x01;  // breaks the CRC
  NetworkManager m(*store, nullptr);
  bool unavailable = true;
  TEST_ASSERT_TRUE(m.load(&unavailable) == NetBlobStatus::Corrupt);
  TEST_ASSERT_FALSE(unavailable);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
}

static void test_load_garbage_bytes_is_corrupt() {
  store->hasList = true;
  store->listBlob = {0x01, 0x02, 0x03};
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(m.load() == NetBlobStatus::Corrupt);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
}

static void test_load_unknown_version() {
  storedWith(1);
  std::vector<uint8_t>& b = store->listBlob;
  b[2] = kNetBlobVersion + 1;
  const uint32_t crc = crc32(b.data(), b.size() - 4);
  for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = static_cast<uint8_t>(crc >> (8 * i));
  NetworkManager m(*store, nullptr);
  bool unavailable = true;
  TEST_ASSERT_TRUE(m.load(&unavailable) == NetBlobStatus::UnknownVersion);
  TEST_ASSERT_FALSE(unavailable);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
}

// A list stored by a newer firmware: not used, and not overwritten by any
// change but Forget all / wipe (a downgrade must not destroy it).
void storeNewerVersionList() {
  storedWith(2);
  std::vector<uint8_t>& b = store->listBlob;
  b[2] = kNetBlobVersion + 1;
  const uint32_t crc = crc32(b.data(), b.size() - 4);
  for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

static void test_unknown_version_blocks_list_changes() {
  storeNewerVersionList();
  const std::vector<uint8_t> blob = store->listBlob;
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(m.load() == NetBlobStatus::UnknownVersion);
  TEST_ASSERT_TRUE(m.listLocked());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_TRUE(checkSaveC(m, "x", "password1", nullptr, nullptr) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.commitSave("x", "password1", nullptr) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.forget(0, "net0") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.moveUp(1, "net1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.moveDown(0, "net0") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::StoreFailed);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_TRUE(blob == store->listBlob);
  // Nothing to import: the flag is set, the list untouched.
  TEST_ASSERT_TRUE(m.migrateLegacy("", nullptr) == Migration::NothingToImport);
  TEST_ASSERT_TRUE(blob == store->listBlob);
  // The portal password is not part of the list: it can still change.
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Ok);
  TEST_ASSERT_TRUE(blob == store->listBlob);
  TEST_ASSERT_TRUE(m.listLocked());
}

static void test_unknown_version_forget_all_unlocks() {
  storeNewerVersionList();
  NetworkManager m(*store, nullptr);
  m.load();
  store->saveListFail.failOn = 1;
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.listLocked());
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::Ok);
  TEST_ASSERT_FALSE(m.listLocked());
  TEST_ASSERT_EQUAL_UINT(0, storedList().size());
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Added);
  NetworkManager m2(*store, nullptr);
  TEST_ASSERT_TRUE(m2.load() == NetBlobStatus::Ok);
  TEST_ASSERT_FALSE(m2.listLocked());
  TEST_ASSERT_EQUAL_UINT(1, m2.list().size());
}

static void test_unknown_version_wipe_unlocks() {
  storeNewerVersionList();
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_FALSE(m.listLocked());
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Added);
}

// A corrupt list is not locked: there is nothing left to protect.
static void test_corrupt_list_is_not_locked() {
  storedWith(2);
  store->listBlob[5] ^= 0x01;
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(m.load() == NetBlobStatus::Corrupt);
  TEST_ASSERT_FALSE(m.listLocked());
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Added);
}

static void test_load_valid_list_and_password() {
  NetworkList l;
  storedWith(3, &l);
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(m.load() == NetBlobStatus::Ok);
  TEST_ASSERT_TRUE(listsEqual(l, m.list()));
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_EQUAL_STRING(kPortalPw, m.apPassword());
}

static void test_load_list_error_makes_everything_unavailable() {
  storedWith(2);
  store->listReadError = true;
  NetworkManager m(*store, nullptr);
  bool unavailable = false;
  m.load(&unavailable);
  TEST_ASSERT_TRUE(unavailable);
  TEST_ASSERT_TRUE(checkSaveC(m, "x", "password1", nullptr, nullptr) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.commitSave("x", "password1", nullptr) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.forget(0, "net0") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.moveUp(1, "net1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.moveDown(0, "net0") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::StoreFailed);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_load_password_error_refuses() {
  store->pwReadError = true;
  NetworkManager m(*store, nullptr);
  bool unavailable = false;
  m.load(&unavailable);
  TEST_ASSERT_TRUE(unavailable);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_NULL(m.apPassword());
}

static void test_load_invalid_stored_password_refuses() {
  const char* bad[] = {"1234567", "control\x01pw", "caf\xc3\xa9-password"};
  for (const char* p : bad) {
    freshStore();
    store->putPassword(p);
    NetworkManager m(*store, nullptr);
    m.load();
    TEST_ASSERT_TRUE_MESSAGE(m.portalAuth() == PortalAuth::Refuse, p);
    TEST_ASSERT_NULL(m.apPassword());
  }
  // 64 characters don't fit the 63+NUL buffer: the store reports Error.
  freshStore();
  store->putPassword(std::string(64, 'a').c_str());
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
}

static void test_load_password_limits_accepted() {
  for (size_t n : {kPortalPwMin, kPortalPwMax}) {
    freshStore();
    const std::string p(n, 'p');
    store->putPassword(p.c_str());
    NetworkManager m(*store, nullptr);
    m.load();
    TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
    TEST_ASSERT_EQUAL_STRING(p.c_str(), m.apPassword());
  }
}

// ---------------------------------------------------------------- the "password set" marker

// The storage dropped a damaged password: the marker says it existed, so the
// portal stays shut instead of reopening first setup.
static void test_marker_without_password_refuses() {
  storedWith(2);
  store->hasPw = false;
  store->pw.clear();
  NetworkManager m(*store, nullptr);
  bool unavailable = true;
  m.load(&unavailable);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_NULL(m.apPassword());
  // The list itself was read fine: the trusted channels (the Lua link) may
  // still change it, and set a new password, which recovers.
  TEST_ASSERT_FALSE(unavailable);
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Added);
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Ok);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
}

static void test_marker_unreadable_without_password_refuses() {
  store->markerReadError = true;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  // With the password there, it is used.
  freshStore();
  store->putPassword(kPortalPw);
  store->markerReadError = true;
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::Stored);
}

// A password stored by an older firmware (no marker) gets one at load.
static void test_marker_added_to_old_password() {
  store->putPassword(kPortalPw);
  store->marker = false;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_TRUE(store->marker);
  // An invalid one too (it refuses either way; gone later, still refused).
  freshStore();
  store->putPassword("short");
  store->marker = false;
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(store->marker);
  // Nothing stored: no marker.
  freshStore();
  NetworkManager m3(*store, nullptr);
  m3.load();
  TEST_ASSERT_FALSE(store->marker);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  // The marker write fails: still Stored, retried at the next load.
  freshStore();
  store->putPassword(kPortalPw);
  store->marker = false;
  store->setMarkerFail.failOn = 1;
  NetworkManager m4(*store, nullptr);
  m4.load();
  TEST_ASSERT_TRUE(m4.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_FALSE(store->marker);
  m4.load();
  TEST_ASSERT_TRUE(store->marker);
}

static void test_marker_set_with_password() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Ok);
  TEST_ASSERT_TRUE(store->marker);
  TEST_ASSERT_EQUAL_STRING("savePw", store->log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("setMarker", store->log[1].c_str());
  // The password write fails: no marker either (that would refuse the portal).
  freshStore();
  store->savePwFail.failOn = 1;
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::StoreFailed);
  TEST_ASSERT_FALSE(store->marker);
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::OpenFirstSetup);
  // The marker write fails: the password is set all the same.
  freshStore();
  store->setMarkerFail.failOn = 1;
  NetworkManager m3(*store, nullptr);
  m3.load();
  TEST_ASSERT_TRUE(m3.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Ok);
  TEST_ASSERT_TRUE(m3.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_FALSE(store->marker);
}

static void test_marker_cleared_by_clear_and_wipe() {
  store->putPassword(kPortalPw);
  NetworkManager m(*store, nullptr);
  m.load();
  store->resetLog();
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::Ok);
  TEST_ASSERT_FALSE(store->marker);
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_EQUAL_STRING("clearMarker", store->log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("clearPw", store->log[1].c_str());
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::OpenFirstSetup);
  // Wipe.
  freshStore();
  store->putPassword(kPortalPw);
  NetworkManager m3(*store, nullptr);
  m3.load();
  TEST_ASSERT_TRUE(m3.wipe() == NetResult::Ok);
  TEST_ASSERT_FALSE(store->marker);
  NetworkManager m4(*store, nullptr);
  m4.load();
  TEST_ASSERT_TRUE(m4.portalAuth() == PortalAuth::OpenFirstSetup);
}

// Clearing fails half-way: never "marker without password" from it.
static void test_marker_clear_failures() {
  store->putPassword(kPortalPw);
  store->clearMarkerFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(store->marker);
  TEST_ASSERT_TRUE(store->hasPw);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  // The marker went, the password stayed: still set (the next load marks it).
  freshStore();
  store->putPassword(kPortalPw);
  store->clearPwFail.failOn = 1;
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.clearPortalPassword() == NetResult::StoreFailed);
  TEST_ASSERT_FALSE(store->marker);
  TEST_ASSERT_TRUE(store->hasPw);
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::Stored);
  NetworkManager m3(*store, nullptr);
  m3.load();
  TEST_ASSERT_TRUE(m3.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_TRUE(store->marker);
}

// First setup's rollback (the list write failed) leaves no marker.
static void test_marker_not_set_on_failed_first_setup() {
  store->saveListFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::StoreFailed);
  TEST_ASSERT_FALSE(store->marker);
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::OpenFirstSetup);
}

// ---------------------------------------------------------------- TOFU

static void test_first_setup_requires_portal_password() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", nullptr, nullptr) == NetResult::PortalPwMissing);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "", "") == NetResult::PortalPwMissing);
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", nullptr) == NetResult::PortalPwMissing);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_first_setup_portal_password_rules() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "abcdefgh", "abcdefgX") == NetResult::PortalPwMismatch);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "abcdefgh", nullptr) == NetResult::PortalPwMismatch);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "abcdefg", "abcdefg") == NetResult::PortalPwLength);
  const std::string p64(64, 'a');
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", p64.c_str(), p64.c_str()) == NetResult::PortalPwLength);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "caf\xc3\xa9word", "caf\xc3\xa9word") ==
                   NetResult::PortalPwChars);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "tab\there", "tab\there") == NetResult::PortalPwChars);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", "del\x7fhere", "del\x7fhere") == NetResult::PortalPwChars);
  const std::string p8(8, 'b'), p63(63, '~');
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", p8.c_str(), p8.c_str()) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", p63.c_str(), p63.c_str()) == NetResult::Ok);
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", "abcdefg") == NetResult::PortalPwLength);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_first_setup_commit_stores_password_before_list() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::Added);
  TEST_ASSERT_EQUAL_UINT(3, store->log.size());
  TEST_ASSERT_EQUAL_STRING("savePw", store->log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("saveList", store->log[1].c_str());
  TEST_ASSERT_EQUAL_STRING("setMarker", store->log[2].c_str());
  TEST_ASSERT_TRUE(store->marker);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_EQUAL_STRING(kPortalPw, m.apPassword());
  TEST_ASSERT_EQUAL_UINT(1, m.list().size());
  TEST_ASSERT_EQUAL_STRING("home", m.list().at(0).ssid);
}

static void test_first_setup_persists_across_reboot() {
  {
    NetworkManager m(*store, nullptr);
    m.load();
    TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::Added);
  }
  NetworkManager m2(*store, nullptr);
  TEST_ASSERT_TRUE(m2.load() == NetBlobStatus::Ok);
  TEST_ASSERT_TRUE(m2.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_EQUAL_STRING(kPortalPw, m2.apPassword());
  TEST_ASSERT_EQUAL_UINT(1, m2.list().size());
}

static void test_after_first_setup_portal_fields_ignored() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::Added);
  store->resetLog();
  TEST_ASSERT_TRUE(checkSaveC(m, "work", "password2", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "work", "password2", "abc", "xyz") == NetResult::Ok);
  TEST_ASSERT_TRUE(m.commitSave("work", "password2", "otherpass1") == NetResult::Added);
  // The portal password is not changed by a later save.
  TEST_ASSERT_EQUAL_STRING(kPortalPw, m.apPassword());
  TEST_ASSERT_EQUAL_STRING(kPortalPw, store->pw.c_str());
  TEST_ASSERT_EQUAL_UINT(1, store->log.size());
  TEST_ASSERT_EQUAL_STRING("saveList", store->log[0].c_str());
}

// The list is kept, the password gone (e.g. cleared over the Lua link):
// first setup again, on an open access point.
void listWithoutPassword(size_t n) {
  storedWith(n);
  store->hasPw = false;
  store->pw.clear();
  store->marker = false;
}

// First setup only adds: a saved SSID is refused, but only at commit (after
// the join), so checkSave answers the same for saved and unknown names.
static void test_first_setup_never_overwrites_saved_network() {
  listWithoutPassword(2);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_TRUE(checkSaveC(m, "net0", "evil-twin-pw", kPortalPw, kPortalPw) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "other", "evil-twin-pw", kPortalPw, kPortalPw) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "net0", "evil-twin-pw", nullptr, nullptr) == NetResult::PortalPwMissing);
  TEST_ASSERT_TRUE(checkSaveC(m, "other", "evil-twin-pw", nullptr, nullptr) == NetResult::PortalPwMissing);
  TEST_ASSERT_TRUE(m.commitSave("net0", "evil-twin-pw", kPortalPw) == NetResult::Unchanged);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_EQUAL_STRING("password1", m.list().at(0).pass);
  TEST_ASSERT_EQUAL_STRING("password1", storedList().at(0).pass);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_FALSE(store->hasPw);
  // A new name is added, with the password.
  TEST_ASSERT_TRUE(m.commitSave("other", "password2", kPortalPw) == NetResult::Added);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_EQUAL_UINT(3, storedList().size());
  // Once a password is set, updating in place works again.
  TEST_ASSERT_TRUE(m.commitSave("net0", "password9", nullptr) == NetResult::Updated);
  TEST_ASSERT_EQUAL_STRING("password9", storedList().at(0).pass);
}

// A full list during first setup refuses every name alike.
static void test_first_setup_full_list_refuses_every_name() {
  listWithoutPassword(kPortalMaxNetworks);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_TRUE(checkSaveC(m, "net3", "password2", kPortalPw, kPortalPw) == NetResult::ListFull);
  TEST_ASSERT_TRUE(checkSaveC(m, "visitor", "password2", kPortalPw, kPortalPw) == NetResult::ListFull);
  TEST_ASSERT_TRUE(m.commitSave("net3", "password2", kPortalPw) == NetResult::ListFull);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  // The other channel: a password from the link, then the portal works.
  TEST_ASSERT_TRUE(m.setPortalPassword(kPortalPw, strlen(kPortalPw), kPortalPw, strlen(kPortalPw)) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "net3", "password2", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "visitor", "password2", nullptr, nullptr) == NetResult::ListFull);
}

static void test_compiled_password_wins() {
  store->putPassword(kPortalPw);
  NetworkManager m(*store, kCompiledPw);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Compiled);
  TEST_ASSERT_EQUAL_STRING(kCompiledPw, m.apPassword());
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::PortalPwFixed);
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::PortalPwFixed);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Compiled);
}

static void test_compiled_password_never_needs_portal_pw() {
  NetworkManager m(*store, kCompiledPw);  // nothing stored: still Compiled
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Compiled);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "password1", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", nullptr) == NetResult::Added);
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_EQUAL_STRING(kCompiledPw, m.apPassword());
}

static void test_compiled_ignores_invalid_stored_password() {
  store->putPassword("short");
  NetworkManager m(*store, kCompiledPw);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Compiled);
  TEST_ASSERT_EQUAL_STRING(kCompiledPw, m.apPassword());
}

static void test_commit_password_write_fails() {
  store->savePwFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::StoreFailed);
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_FALSE(store->hasList);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_NULL(m.apPassword());
}

static void test_commit_list_write_fails_rolls_back_password() {
  store->saveListFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::StoreFailed);
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_FALSE(store->hasList);
  TEST_ASSERT_EQUAL_UINT(2, store->log.size());
  TEST_ASSERT_EQUAL_STRING("savePw", store->log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("clearPw", store->log[1].c_str());
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  // And a retry then works.
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", kPortalPw) == NetResult::Added);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
}

// ---------------------------------------------------------------- validation

static void test_check_save_writes_nothing() {
  storedWith(2);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(checkSaveC(m, "new", "password1", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_TRUE(checkSaveC(m, "net0", "password9", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_EQUAL_UINT(2, m.list().size());
  TEST_ASSERT_EQUAL_STRING("password1", m.list().at(0).pass);
}

static void test_check_save_validation_results() {
  storedWith(0);
  NetworkManager m(*store, nullptr);
  m.load();
  const std::string ssid32(32, 's');
  TEST_ASSERT_TRUE(checkSaveC(m, "", "password1", nullptr, nullptr) == NetResult::InvalidSsid);
  TEST_ASSERT_TRUE(checkSaveC(m, nullptr, "password1", nullptr, nullptr) == NetResult::InvalidSsid);
  TEST_ASSERT_TRUE(checkSaveC(m, ssid32.c_str(), "password1", nullptr, nullptr) == NetResult::InvalidSsid);
  // An embedded NUL: the byte count differs from strlen.
  TEST_ASSERT_TRUE(m.checkSave("ab\0c", 4, "password1", 9, nullptr, 0, nullptr, 0) == NetResult::InvalidSsid);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "short", nullptr, nullptr) == NetResult::InvalidPassword);
  TEST_ASSERT_TRUE(checkSaveC(m, "home", "", nullptr, nullptr) == NetResult::Ok);  // open network
  TEST_ASSERT_TRUE(m.commitSave("home", "short", nullptr) == NetResult::InvalidPassword);
  TEST_ASSERT_TRUE(m.commitSave(nullptr, "password1", nullptr) == NetResult::InvalidSsid);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_check_save_full_list() {
  storedWith(kPortalMaxNetworks);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.list().full());
  TEST_ASSERT_TRUE(checkSaveC(m, "visitor", "password1", nullptr, nullptr) == NetResult::ListFull);
  TEST_ASSERT_TRUE(checkSaveC(m, "net3", "password2", nullptr, nullptr) == NetResult::Ok);
  TEST_ASSERT_TRUE(m.commitSave("visitor", "password1", nullptr) == NetResult::ListFull);
  TEST_ASSERT_TRUE(m.commitSave("net3", "password2", nullptr) == NetResult::Updated);
  TEST_ASSERT_EQUAL_STRING("password2", m.list().at(3).pass);
}

// ---------------------------------------------------------------- add / update

static void test_add_goes_to_bottom_update_keeps_place() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.addOrUpdate("visitor", "password1") == NetResult::Added);
  TEST_ASSERT_EQUAL_UINT(4, m.list().size());
  TEST_ASSERT_EQUAL_STRING("visitor", m.list().at(3).ssid);
  TEST_ASSERT_TRUE(m.addOrUpdate("net1", "newpassword") == NetResult::Updated);
  TEST_ASSERT_EQUAL_STRING("net1", m.list().at(1).ssid);
  TEST_ASSERT_EQUAL_STRING("newpassword", m.list().at(1).pass);
  TEST_ASSERT_TRUE(listsEqual(m.list(), storedList()));
}

// The same SSID and password again: nothing written, Unchanged; an open
// network ("" or nullptr) likewise. A different password still updates.
static void test_add_same_again_writes_nothing() {
  storedWith(2);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.addOrUpdate("lab", "labpassword") == NetResult::Added);
  TEST_ASSERT_TRUE(m.addOrUpdate("open", nullptr) == NetResult::Added);
  const int w = store->writes;
  TEST_ASSERT_TRUE(m.addOrUpdate("lab", "labpassword") == NetResult::Unchanged);
  TEST_ASSERT_TRUE(m.addOrUpdate("open", "") == NetResult::Unchanged);
  TEST_ASSERT_TRUE(m.addOrUpdate("open", nullptr) == NetResult::Unchanged);
  TEST_ASSERT_EQUAL_INT(w, store->writes);
  TEST_ASSERT_TRUE(m.addOrUpdate("lab", "labpassword2") == NetResult::Updated);
  TEST_ASSERT_TRUE(m.addOrUpdate("lab", "1234567") == NetResult::InvalidPassword);
  TEST_ASSERT_EQUAL_INT(w + 1, store->writes);
  TEST_ASSERT_EQUAL_STRING("Already saved with this password: nothing changed.", describe(NetResult::Unchanged));
}

static void test_visitor_commit_is_last() {
  storedWith(2);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("visitor", "password1", nullptr) == NetResult::Added);
  TEST_ASSERT_EQUAL_STRING("visitor", m.list().at(m.list().size() - 1).ssid);
  TEST_ASSERT_EQUAL_STRING("net0", m.list().at(0).ssid);
}

static void test_add_full_list_writes_nothing() {
  storedWith(kPortalMaxNetworks);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.addOrUpdate("visitor", "password1") == NetResult::ListFull);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_TRUE(m.addOrUpdate("net4", "password2") == NetResult::Updated);
}

static void test_add_invalid_input() {
  storedWith(1);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.addOrUpdate("", "password1") == NetResult::InvalidSsid);
  TEST_ASSERT_TRUE(m.addOrUpdate(nullptr, "password1") == NetResult::InvalidSsid);
  TEST_ASSERT_TRUE(m.addOrUpdate("home", "1234567") == NetResult::InvalidPassword);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_add_store_failure_changes_nothing() {
  NetworkList before;
  storedWith(2, &before);
  store->saveListFail.failOn = -1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.addOrUpdate("visitor", "password1") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.addOrUpdate("net0", "password9") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(listsEqual(before, m.list()));
  TEST_ASSERT_TRUE(listsEqual(before, storedList()));
}

// ---------------------------------------------------------------- forget / move

static void test_forget_needs_index_and_ssid() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.forget(1, "net2") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.forget(3, "net2") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.forget(1, nullptr) == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.forget(static_cast<size_t>(-1), "net0") == NetResult::NoSuchNetwork);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_TRUE(m.forget(1, "net1") == NetResult::Ok);
  TEST_ASSERT_EQUAL_UINT(2, m.list().size());
  TEST_ASSERT_EQUAL_STRING("net0", m.list().at(0).ssid);
  TEST_ASSERT_EQUAL_STRING("net2", m.list().at(1).ssid);
  TEST_ASSERT_TRUE(listsEqual(m.list(), storedList()));
}

static void test_move_needs_index_and_ssid() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.moveUp(1, "net0") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.moveDown(1, "net2") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.moveUp(5, "net0") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.moveDown(1, nullptr) == NetResult::NoSuchNetwork);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_move_up_and_down() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.moveUp(2, "net2") == NetResult::Ok);
  TEST_ASSERT_EQUAL_STRING("net2", m.list().at(1).ssid);
  TEST_ASSERT_EQUAL_STRING("net1", m.list().at(2).ssid);
  TEST_ASSERT_TRUE(m.moveDown(0, "net0") == NetResult::Ok);
  TEST_ASSERT_EQUAL_STRING("net2", m.list().at(0).ssid);
  TEST_ASSERT_EQUAL_STRING("net0", m.list().at(1).ssid);
  TEST_ASSERT_TRUE(listsEqual(m.list(), storedList()));
}

static void test_move_at_edges() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.moveUp(0, "net0") == NetResult::AtEdge);
  TEST_ASSERT_TRUE(m.moveDown(2, "net2") == NetResult::AtEdge);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_forget_and_move_store_failure() {
  NetworkList before;
  storedWith(3, &before);
  store->saveListFail.failOn = -1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.forget(0, "net0") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.moveUp(1, "net1") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.moveDown(1, "net1") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(listsEqual(before, m.list()));
  TEST_ASSERT_TRUE(listsEqual(before, storedList()));
}

static void test_forget_all() {
  storedWith(4);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::Ok);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_EQUAL_UINT(0, storedList().size());
  // The portal password stays.
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  NetworkManager m2(*store, nullptr);
  TEST_ASSERT_TRUE(m2.load() == NetBlobStatus::Ok);
  TEST_ASSERT_EQUAL_UINT(0, m2.list().size());
}

// ---------------------------------------------------------------- portal password

static void test_set_portal_password_stored_mode() {
  storedWith(1);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.setPortalPassword("newpass1", 8, "newpass2", 8) == NetResult::PortalPwMismatch);
  TEST_ASSERT_TRUE(m.setPortalPassword("short", 5, "short", 5) == NetResult::PortalPwLength);
  TEST_ASSERT_TRUE(m.setPortalPassword(nullptr, 0, nullptr, 0) == NetResult::PortalPwMissing);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  TEST_ASSERT_TRUE(m.setPortalPassword("newpass1", 8, "newpass1", 8) == NetResult::Ok);
  TEST_ASSERT_EQUAL_STRING("newpass1", m.apPassword());
  TEST_ASSERT_EQUAL_STRING("newpass1", store->pw.c_str());
}

static void test_set_portal_password_not_nul_terminated() {
  storedWith(0);
  NetworkManager m(*store, nullptr);
  m.load();
  const char buf[] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'X'};  // first 8 bytes only
  TEST_ASSERT_TRUE(m.setPortalPassword(buf, 8, buf, 8) == NetResult::Ok);
  TEST_ASSERT_EQUAL_STRING("abcdefgh", m.apPassword());
}

static void test_set_portal_password_store_failure() {
  storedWith(1);
  store->savePwFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.setPortalPassword("newpass1", 8, "newpass1", 8) == NetResult::StoreFailed);
  TEST_ASSERT_EQUAL_STRING(kPortalPw, m.apPassword());
  TEST_ASSERT_EQUAL_STRING(kPortalPw, store->pw.c_str());
}

static void test_clear_portal_password_stored_mode() {
  storedWith(1);
  NetworkManager m(*store, nullptr);
  m.load();
  store->clearPwFail.failOn = 1;
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::Ok);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_NULL(m.apPassword());
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_EQUAL_UINT(1, m.list().size());  // the list stays
}

// Storage unreadable at load ("no changes allowed"): clearing the password must
// not turn a refused portal into an open one.
static void test_clear_portal_password_when_unavailable_is_refused() {
  storedWith(1);
  store->pwReadError = true;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_TRUE(m.clearPortalPassword() == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
}

// ---------------------------------------------------------------- wipe

static void test_wipe() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_NULL(m.apPassword());
  TEST_ASSERT_FALSE(store->hasList);
  TEST_ASSERT_FALSE(store->hasPw);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_EQUAL_UINT(2, store->log.size());
  TEST_ASSERT_EQUAL_STRING("setMigrated", store->log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("wipe", store->log[1].c_str());
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::AlreadyDone);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
}

static void test_wipe_recovers_from_refuse() {
  storedWith(2);
  store->pwReadError = true;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
  TEST_ASSERT_TRUE(m.addOrUpdate("home", "password1") == NetResult::Added);
}

static void test_wipe_failure_fails_closed() {
  storedWith(2);
  NetworkManager m(*store, nullptr);
  m.load();
  store->wipeFail.failOn = 1;
  TEST_ASSERT_TRUE(m.wipe() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_NULL(m.apPassword());
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.setPortalPassword("abcdefgh", 8, "abcdefgh", 8) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(checkSaveC(m, "x", "password1", "abcdefgh", "abcdefgh") == NetResult::Unavailable);
  // A second, successful wipe recovers.
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::OpenFirstSetup);
}

static void test_wipe_set_migrated_failure_fails_closed() {
  storedWith(1);
  NetworkManager m(*store, nullptr);
  m.load();
  store->setMigratedFail.failOn = 1;
  TEST_ASSERT_TRUE(m.wipe() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Refuse);
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Unavailable);
}

// ---------------------------------------------------------------- migrateLegacy

static void test_migrate_imports_once() {
  storedWith(2);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::Imported);
  TEST_ASSERT_EQUAL_UINT(3, m.list().size());
  TEST_ASSERT_EQUAL_STRING("old", m.list().at(2).ssid);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_TRUE(listsEqual(m.list(), storedList()));
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::AlreadyDone);
  TEST_ASSERT_TRUE(m.migrateLegacy("other", "password1") == Migration::AlreadyDone);
  TEST_ASSERT_EQUAL_UINT(3, m.list().size());
}

static void test_migrate_open_network() {
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy("cafe", nullptr) == Migration::Imported);
  TEST_ASSERT_EQUAL_STRING("", m.list().at(0).pass);
}

static void test_migrate_nothing_to_import() {
  for (const char* ssid : {static_cast<const char*>(nullptr), ""}) {
    freshStore();
    NetworkManager m(*store, nullptr);
    m.load();
    TEST_ASSERT_TRUE(m.migrateLegacy(ssid, "password1") == Migration::NothingToImport);
    TEST_ASSERT_TRUE(store->migratedFlag);
    TEST_ASSERT_FALSE(store->hasList);
  }
}

static void test_migrate_invalid_not_imported() {
  const std::string ssid32(32, 's');
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy(ssid32.c_str(), "password1") == Migration::NotImported);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());

  freshStore();
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.migrateLegacy("home", "12345") == Migration::NotImported);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_FALSE(store->hasList);
}

static void test_migrate_full_list_not_imported() {
  NetworkList before;
  storedWith(kPortalMaxNetworks, &before);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::NotImported);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_TRUE(listsEqual(before, m.list()));
}

static void test_migrate_list_save_fails() {
  store->saveListFail.failOn = 1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::StoreFailed);
  TEST_ASSERT_FALSE(store->migratedFlag);
  TEST_ASSERT_EQUAL_UINT(0, m.list().size());
  // Next boot: works.
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_TRUE(m2.migrateLegacy("old", "password1") == Migration::Imported);
  TEST_ASSERT_TRUE(store->migratedFlag);
}

static void test_migrate_flag_fails_then_retry_is_exactly_once() {
  storedWith(1);
  store->setMigratedFail.failOn = 1;
  {
    NetworkManager m(*store, nullptr);
    m.load();
    TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::StoreFailed);
    TEST_ASSERT_FALSE(store->migratedFlag);
  }
  NetworkManager m2(*store, nullptr);
  m2.load();
  TEST_ASSERT_EQUAL_UINT(2, m2.list().size());  // the first attempt's list write stuck
  TEST_ASSERT_TRUE(m2.migrateLegacy("old", "password1") == Migration::Imported);
  TEST_ASSERT_TRUE(store->migratedFlag);
  TEST_ASSERT_EQUAL_UINT(2, m2.list().size());
  TEST_ASSERT_EQUAL_STRING("old", m2.list().at(1).ssid);
  TEST_ASSERT_EQUAL_UINT(2, storedList().size());
}

static void test_migrate_unavailable_store() {
  store->listReadError = true;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.migrateLegacy("old", "password1") == Migration::StoreFailed);
  TEST_ASSERT_FALSE(store->migratedFlag);
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

// ---------------------------------------------------------------- describe

static void test_describe_every_result() {
  for (int i = static_cast<int>(NetResult::Ok); i <= static_cast<int>(NetResult::RetryRange); ++i) {
    const char* s = describe(static_cast<NetResult>(i));
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_TRUE(strlen(s) > 1);
    TEST_ASSERT_TRUE(strcmp(s, "?") != 0);
  }
}

// --- Gaps found by mutation testing ---------------------------------------

static void test_portal_password_with_unit_separator_is_refused() {
  const char pw[] = "abcd\x1f" "efgh";
  TEST_ASSERT_TRUE(checkPortalPassword(pw, 9, pw, 9) == NetResult::PortalPwChars);
  const char ok[] = "abcd efgh";  // 0x20 is printable
  TEST_ASSERT_TRUE(checkPortalPassword(ok, 9, ok, 9) == NetResult::Ok);
}

// The largest possible list, exactly kNetBlobMax bytes, loads.
static void test_load_full_size_blob() {
  NetworkList l;
  for (int i = 0; i < 5; ++i) {
    std::string s(31, static_cast<char>('a' + i));
    TEST_ASSERT_TRUE(l.save(s.c_str(), std::string(64, 'f').c_str()) == NetworkList::SaveResult::Added);
  }
  store->putList(l);
  TEST_ASSERT_EQUAL_UINT32(kNetBlobMax, store->listBlob.size());
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(m.load() == NetBlobStatus::Ok);
  TEST_ASSERT_EQUAL_UINT32(5, m.list().size());
}

// On a full list, re-saving the FIRST network is an update, not ListFull.
static void test_full_list_update_of_the_first_entry() {
  storedWith(5);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.checkSave("net0", 4, "password2", 9, nullptr, 0, nullptr, 0) == NetResult::Ok);
  TEST_ASSERT_TRUE(m.commitSave("net0", "password2", nullptr) == NetResult::Updated);
  TEST_ASSERT_EQUAL_STRING("net0", m.list().at(0).ssid);
  TEST_ASSERT_EQUAL_STRING("password2", m.list().at(0).pass);
}

// First setup: the list write fails, and so does the rollback of the
// password. The password IS in flash, so the AP must use it.
static void test_failed_rollback_keeps_the_password_in_force() {
  store->saveListFail.failOn = -1;
  store->clearPwFail.failOn = -1;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.commitSave("home", "password1", "new-portal-pw") == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(store->hasPw);
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_EQUAL_STRING("new-portal-pw", m.apPassword());
  TEST_ASSERT_EQUAL_UINT32(0, m.list().size());
}

// An index equal to the size (one past the last) is not an entry, even with
// an SSID that matches the empty slot.
static void test_index_one_past_the_end() {
  storedWith(3);
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.forget(2, "net2") == NetResult::Ok);  // slot 2 is now empty (all zero)
  TEST_ASSERT_TRUE(m.forget(2, "") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.moveUp(2, "") == NetResult::NoSuchNetwork);
  TEST_ASSERT_TRUE(m.moveDown(2, "") == NetResult::NoSuchNetwork);
  TEST_ASSERT_EQUAL_UINT32(2, m.list().size());
}

// -------------------------------------------------------- the late retry --

static bool retryIs(const LateRetry& r, bool on, int minutes, int cap) {
  return r.on == on && r.minutes == minutes && r.capS == cap;
}

static void storeRetry(const LateRetry& r) {
  uint8_t b[kLateRetryBlobLen];
  serializeLateRetry(r, b);
  store->retryBlob.assign(b, b + sizeof b);
  store->hasRetry = true;
}

// Recomputes the CRC after a test changed a byte.
static void fixRetryCrc() {
  std::vector<uint8_t>& b = store->retryBlob;
  const uint32_t crc = crc32(b.data(), b.size() - 4);
  for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

static void test_retry_absent_is_the_default() {
  NetworkManager m(*store, nullptr);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 30, 90));  // before load() too
  m.load();
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 30, 90));
  // Compiled in as on: only once the store said "nothing stored".
  NetworkManager on(*store, nullptr, LateRetry(true, 60, 45));
  TEST_ASSERT_TRUE(retryIs(on.lateRetry(), false, 60, 45));
  on.load();
  TEST_ASSERT_TRUE(retryIs(on.lateRetry(), true, 60, 45));
  TEST_ASSERT_EQUAL_INT(0, store->writes);
  // An invalid compile-time default (main.cpp refuses to build one): off.
  NetworkManager bad(*store, nullptr, LateRetry(true, 4, 90));
  bad.load();
  TEST_ASSERT_TRUE(retryIs(bad.lateRetry(), false, 30, 90));
}

static void test_retry_store_and_reload() {
  NetworkManager m(*store, nullptr);
  m.load();
  for (const LateRetry& r : {LateRetry(true, 5, 30), LateRetry(true, 240, 150), LateRetry(false, 240, 150)}) {
    TEST_ASSERT_TRUE(m.setLateRetry(r) == NetResult::Ok);
    TEST_ASSERT_TRUE(m.lateRetry() == r);
    NetworkManager again(*store, nullptr, LateRetry(true, 60, 45));
    again.load();
    TEST_ASSERT_TRUE(again.lateRetry() == r);  // stored settings beat the defaults
  }
  // The same again: no flash write.
  const int w = store->writes;
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(false, 240, 150)) == NetResult::Unchanged);
  TEST_ASSERT_EQUAL_INT(w, store->writes);
  // The format is fixed: a byte-exact blob.
  const std::vector<uint8_t> head = {'T', 'R', 1, 0, 240, 150};
  TEST_ASSERT_EQUAL_UINT(kLateRetryBlobLen, store->retryBlob.size());
  TEST_ASSERT_EQUAL_MEMORY(head.data(), store->retryBlob.data(), head.size());
}

static void test_retry_range() {
  NetworkManager m(*store, nullptr);
  m.load();
  for (const LateRetry& r : {LateRetry(true, 4, 90), LateRetry(true, 241, 90), LateRetry(true, 0, 90),
                             LateRetry(true, 30, 29), LateRetry(true, 30, 151), LateRetry(false, 30, 0)}) {
    TEST_ASSERT_TRUE(m.setLateRetry(r) == NetResult::RetryRange);
  }
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 30, 90));
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

// Anything stored that isn't exactly right is OFF, even where the
// compile-time default is on; saving again repairs it.
static void test_retry_damaged_is_off() {
  const LateRetry on(true, 10, 60);
  for (int c = 0; c < 12; ++c) {
    storeRetry(on);
    std::vector<uint8_t>& b = store->retryBlob;
    switch (c) {
      case 0: b[4] ^= 0x01; break;                             // the CRC doesn't match
      case 1: b[2] = kLateRetryBlobVersion + 1; fixRetryCrc(); break;  // a newer version
      case 2: b[2] = 0; fixRetryCrc(); break;
      case 3: b[3] = 2; fixRetryCrc(); break;                  // on: neither 0 nor 1
      case 4: b[4] = 4; fixRetryCrc(); break;                  // out of range
      case 5: b[4] = 241; fixRetryCrc(); break;
      case 6: b[5] = 29; fixRetryCrc(); break;
      case 7: b[5] = 151; fixRetryCrc(); break;
      case 8: b[1] = 'N'; fixRetryCrc(); break;                // another blob
      case 9: b.pop_back(); break;
      case 10: b.push_back(0); break;                          // too long: not even read
      default: b.assign(1, 'T'); break;
    }
    NetworkManager m(*store, nullptr, LateRetry(true, 20, 40));
    bool unavailable = true;
    TEST_ASSERT_TRUE(m.load(&unavailable) == NetBlobStatus::Ok);
    TEST_ASSERT_FALSE(unavailable);
    TEST_ASSERT_TRUE_MESSAGE(retryIs(m.lateRetry(), false, 20, 40), std::to_string(c).c_str());
    TEST_ASSERT_TRUE(m.setLateRetry(on) == NetResult::Ok);
    NetworkManager again(*store, nullptr);
    again.load();
    TEST_ASSERT_TRUE(again.lateRetry() == on);
  }
}

// The settings alone can't be read: off, no change until wipe(), and the
// networks and the password work as ever.
static void test_retry_unreadable() {
  storedWith(2);
  storeRetry(LateRetry(true, 10, 60));
  store->retryReadError = true;
  NetworkManager m(*store, nullptr, LateRetry(true, 20, 40));
  bool unavailable = true;
  TEST_ASSERT_TRUE(m.load(&unavailable) == NetBlobStatus::Ok);
  TEST_ASSERT_FALSE(unavailable);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 20, 40));
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(true, 10, 60)) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(false, 20, 40)) == NetResult::Unavailable);
  TEST_ASSERT_EQUAL_UINT(2, m.list().size());
  TEST_ASSERT_TRUE(m.portalAuth() == PortalAuth::Stored);
  TEST_ASSERT_TRUE(m.addOrUpdate("x", "password1") == NetResult::Added);
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), true, 20, 40));
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(true, 10, 60)) == NetResult::Ok);
}

static void test_retry_refused_when_storage_is_unavailable() {
  store->listReadError = true;
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(true, 10, 60)) == NetResult::Unavailable);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 30, 90));
  TEST_ASSERT_EQUAL_INT(0, store->writes);
}

static void test_retry_write_failure_changes_nothing() {
  storeRetry(LateRetry(true, 10, 60));
  const std::vector<uint8_t> blob = store->retryBlob;
  NetworkManager m(*store, nullptr);
  m.load();
  store->saveRetryFail.failOn = 1;
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(false, 10, 60)) == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), true, 10, 60));
  TEST_ASSERT_TRUE(blob == store->retryBlob);
  TEST_ASSERT_TRUE(m.setLateRetry(LateRetry(false, 10, 60)) == NetResult::Ok);
}

static void test_retry_wipe_restores_the_default() {
  storeRetry(LateRetry(true, 10, 60));
  NetworkManager m(*store, nullptr);
  m.load();
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), true, 10, 60));
  TEST_ASSERT_TRUE(m.forgetAll() == NetResult::Ok);  // only the networks
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), true, 10, 60));
  TEST_ASSERT_TRUE(m.wipe() == NetResult::Ok);
  TEST_ASSERT_TRUE(retryIs(m.lateRetry(), false, 30, 90));
  TEST_ASSERT_FALSE(store->hasRetry);
  // A failed wipe: unknown state, so off whatever the default is.
  storeRetry(LateRetry(true, 10, 60));
  NetworkManager on(*store, nullptr, LateRetry(true, 20, 40));
  on.load();
  store->wipeFail.failOn = store->wipeFail.calls + 1;
  TEST_ASSERT_TRUE(on.wipe() == NetResult::StoreFailed);
  TEST_ASSERT_TRUE(retryIs(on.lateRetry(), false, 20, 40));
  TEST_ASSERT_TRUE(on.setLateRetry(LateRetry(true, 10, 60)) == NetResult::Unavailable);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_load_absent_is_empty_first_setup);
  RUN_TEST(test_load_corrupt_blob_is_empty);
  RUN_TEST(test_load_garbage_bytes_is_corrupt);
  RUN_TEST(test_unknown_version_blocks_list_changes);
  RUN_TEST(test_unknown_version_forget_all_unlocks);
  RUN_TEST(test_unknown_version_wipe_unlocks);
  RUN_TEST(test_corrupt_list_is_not_locked);
  RUN_TEST(test_load_unknown_version);
  RUN_TEST(test_load_valid_list_and_password);
  RUN_TEST(test_load_list_error_makes_everything_unavailable);
  RUN_TEST(test_load_password_error_refuses);
  RUN_TEST(test_load_invalid_stored_password_refuses);
  RUN_TEST(test_load_password_limits_accepted);
  RUN_TEST(test_marker_without_password_refuses);
  RUN_TEST(test_marker_unreadable_without_password_refuses);
  RUN_TEST(test_marker_added_to_old_password);
  RUN_TEST(test_marker_set_with_password);
  RUN_TEST(test_marker_cleared_by_clear_and_wipe);
  RUN_TEST(test_marker_clear_failures);
  RUN_TEST(test_marker_not_set_on_failed_first_setup);
  RUN_TEST(test_first_setup_requires_portal_password);
  RUN_TEST(test_first_setup_portal_password_rules);
  RUN_TEST(test_first_setup_commit_stores_password_before_list);
  RUN_TEST(test_first_setup_persists_across_reboot);
  RUN_TEST(test_after_first_setup_portal_fields_ignored);
  RUN_TEST(test_first_setup_never_overwrites_saved_network);
  RUN_TEST(test_first_setup_full_list_refuses_every_name);
  RUN_TEST(test_compiled_password_wins);
  RUN_TEST(test_compiled_password_never_needs_portal_pw);
  RUN_TEST(test_compiled_ignores_invalid_stored_password);
  RUN_TEST(test_commit_password_write_fails);
  RUN_TEST(test_commit_list_write_fails_rolls_back_password);
  RUN_TEST(test_check_save_writes_nothing);
  RUN_TEST(test_check_save_validation_results);
  RUN_TEST(test_check_save_full_list);
  RUN_TEST(test_add_goes_to_bottom_update_keeps_place);
  RUN_TEST(test_add_same_again_writes_nothing);
  RUN_TEST(test_visitor_commit_is_last);
  RUN_TEST(test_add_full_list_writes_nothing);
  RUN_TEST(test_add_invalid_input);
  RUN_TEST(test_add_store_failure_changes_nothing);
  RUN_TEST(test_forget_needs_index_and_ssid);
  RUN_TEST(test_move_needs_index_and_ssid);
  RUN_TEST(test_move_up_and_down);
  RUN_TEST(test_move_at_edges);
  RUN_TEST(test_forget_and_move_store_failure);
  RUN_TEST(test_forget_all);
  RUN_TEST(test_set_portal_password_stored_mode);
  RUN_TEST(test_set_portal_password_not_nul_terminated);
  RUN_TEST(test_set_portal_password_store_failure);
  RUN_TEST(test_clear_portal_password_stored_mode);
  RUN_TEST(test_clear_portal_password_when_unavailable_is_refused);
  RUN_TEST(test_wipe);
  RUN_TEST(test_wipe_recovers_from_refuse);
  RUN_TEST(test_wipe_failure_fails_closed);
  RUN_TEST(test_wipe_set_migrated_failure_fails_closed);
  RUN_TEST(test_migrate_imports_once);
  RUN_TEST(test_migrate_open_network);
  RUN_TEST(test_migrate_nothing_to_import);
  RUN_TEST(test_migrate_invalid_not_imported);
  RUN_TEST(test_migrate_full_list_not_imported);
  RUN_TEST(test_migrate_list_save_fails);
  RUN_TEST(test_migrate_flag_fails_then_retry_is_exactly_once);
  RUN_TEST(test_migrate_unavailable_store);
  RUN_TEST(test_describe_every_result);
  RUN_TEST(test_portal_password_with_unit_separator_is_refused);
  RUN_TEST(test_load_full_size_blob);
  RUN_TEST(test_full_list_update_of_the_first_entry);
  RUN_TEST(test_failed_rollback_keeps_the_password_in_force);
  RUN_TEST(test_index_one_past_the_end);
  RUN_TEST(test_retry_absent_is_the_default);
  RUN_TEST(test_retry_store_and_reload);
  RUN_TEST(test_retry_range);
  RUN_TEST(test_retry_damaged_is_off);
  RUN_TEST(test_retry_unreadable);
  RUN_TEST(test_retry_refused_when_storage_is_unavailable);
  RUN_TEST(test_retry_write_failure_changes_nothing);
  RUN_TEST(test_retry_wipe_restores_the_default);
  return UNITY_END();
}
