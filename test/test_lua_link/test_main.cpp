// The Lua link (docs/lua-link.md): the line format (lua_link.h) and the
// commands (link_handler.h). Most cases come from the shared vectors in
// test/vectors/lua_link.txt, which the Lua and Python clients are tested
// against too; the rest are the firmware-only rules (rate limit, pacing,
// repeats, the portal, the flash timing) and a fuzz run under ASan/UBSan.
#include <unity.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "link_handler.h"
#include "link_pin.h"
#include "lua_link.h"
#include "sha256.h"
#include "update_session.h"

using namespace tsync;
using namespace tsync::link;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------ fakes --

class MemStore : public NetStore {
 public:
  bool hasList = false;
  std::vector<uint8_t> blob;
  bool hasPw = false;
  std::string pw;
  bool mig = false;
  int writes = 0;
  bool failWrites = false;
  bool hasRetry = false;
  std::vector<uint8_t> retry;
  bool retryReadError = false;
  Read loadLateRetry(uint8_t* buf, size_t cap, size_t* len) override {
    if (retryReadError) return Read::Error;
    if (!hasRetry) return Read::Absent;
    if (retry.size() > cap) return Read::Error;
    memcpy(buf, retry.data(), retry.size());
    *len = retry.size();
    return Read::Ok;
  }
  bool saveLateRetry(const uint8_t* buf, size_t len) override {
    if (failWrites) return false;
    ++writes;
    retry.assign(buf, buf + len);
    hasRetry = true;
    return true;
  }
  Read loadList(uint8_t* buf, size_t cap, size_t* len) override {
    if (!hasList) return Read::Absent;
    if (blob.size() > cap) return Read::Error;
    memcpy(buf, blob.data(), blob.size());
    *len = blob.size();
    return Read::Ok;
  }
  bool saveList(const uint8_t* buf, size_t len) override {
    if (failWrites) return false;
    ++writes;
    blob.assign(buf, buf + len);
    hasList = true;
    return true;
  }
  Read loadPortalPassword(char* out, size_t cap) override {
    if (!hasPw) return Read::Absent;
    if (pw.size() + 1 > cap) return Read::Error;
    memcpy(out, pw.c_str(), pw.size() + 1);
    return Read::Ok;
  }
  bool savePortalPassword(const char* p) override {
    if (failWrites) return false;
    ++writes;
    pw = p;
    hasPw = true;
    return true;
  }
  bool clearPortalPassword() override {
    if (failWrites) return false;
    ++writes;
    pw.clear();
    hasPw = false;
    return true;
  }
  bool migrated() override { return mig; }
  bool setMigrated() override {
    mig = true;
    return true;
  }
  bool wipe() override {
    if (failWrites) return false;
    ++writes;
    hasList = false;
    blob.clear();
    hasPw = false;
    pw.clear();
    hasRetry = false;
    retry.clear();
    return true;
  }
};

// The fixture of the vectors' header.
class FakeHost : public LinkHost {
 public:
  uint32_t now = 100000;
  bool portal = false;
  Status st;
  ScanState scan = ScanState::None;
  int scanPollsLeft = 0;
  std::vector<ScanResult> results;
  bool syncRunning = false;
  bool scanBusy = false;  // a sync window is open: SCAN refused
  bool haveNetworks = true;
  int listChanges = 0;
  int flashCalls = 0;
  uint32_t flashCost = 0;  // ms the fake clock moves per flash-writing command
  std::vector<uint32_t> tookLog;
  Diag dg;
  int diagCalls = 0;

  FakeHost() {
    memset(&st, 0, sizeof st);
    st.synced = true;
    st.utc = 1765000000;
    st.last = 1764999000;
    st.state = SyncState::Done;
    st.wifi = WifiUse::Off;
    st.src = 'S';
    st.rssi = -61;
    strcpy(st.ssid, "home");
    st.ntp = "pool.ntp.org";
    st.pending = false;
    add("cafe", -50, true);
    add("home", -61, false);
    add("Caf\xC3\xA9 *", -80, true);
    // DIAG: window 2 open, attempt 2 of 3 joining candidate 1 of 2 (priority
    // 1, "home" at -61 dBm); attempt 1 failed: JOIN, PASS (reason 15).
    memset(&dg, 0, sizeof dg);
    dg.windows = 2;
    dg.res = DiagResult::Run;
    dg.att = 2;
    dg.max = 3;
    dg.cand = 1;
    dg.ncand = 2;
    dg.prio = 1;
    dg.rssi = -61;
    strcpy(dg.ssid, "home");
    dg.fail = DiagFail::Join;
    dg.why = DiagWhy::Pass;
    dg.code = 15;
  }
  void add(const char* s, int32_t rssi, bool open) {
    ScanResult r;
    memset(&r, 0, sizeof r);
    strncpy(r.ssid, s, sizeof r.ssid - 1);
    r.rssi = rssi;
    r.open = open;
    results.push_back(r);
  }
  uint32_t nowMs() override { return now; }
  bool portalRunning() override { return portal; }
  void status(Status& s) override { s = st; }
  void diag(Diag& d) override {
    ++diagCalls;
    d = dg;
  }
  ScanStart startScan() override {
    if (scanBusy || syncRunning) return ScanStart::Busy;
    if (scan == ScanState::Running) return ScanStart::Running;
    scan = ScanState::Running;
    scanPollsLeft = 1;
    return ScanStart::Started;
  }
  ScanState scanState() override {
    if (scan == ScanState::Running && scanPollsLeft-- <= 0) scan = ScanState::Done;
    return scan;
  }
  size_t scanCount() override { return results.size(); }
  bool scanEntry(size_t i, ScanResult& r) override {
    if (i >= results.size()) return false;
    r = results[i];
    return true;
  }
  SyncNow requestSync() override {
    if (scan == ScanState::Running) return SyncNow::Busy;
    if (syncRunning) return SyncNow::Running;
    if (!haveNetworks) return SyncNow::NoNetworks;
    syncRunning = true;
    st.state = SyncState::Connecting;
    st.wifi = WifiUse::Sync;
    return SyncNow::Started;
  }
  bool portalDisabled = false;
  int portalOpens = 0;
  PortalOpen openPortal() override {
    if (portalDisabled) return PortalOpen::Disabled;
    if (syncRunning || scan == ScanState::Running) return PortalOpen::Busy;
    ++portalOpens;
    portal = true;  // from now on every request gets ER PORTAL
    return PortalOpen::Opening;
  }
  void listChanged() override { ++listChanges; }
  int retryChanges = 0;
  void lateRetryChanged() override { ++retryChanges; }
  bool wifiInUse() override { return syncRunning || scanBusy || scan == ScanState::Running; }
  int seen = 0;
  const char* boot = "-";
  int restarts = 0;
  void requestSeen() override { ++seen; }
  const char* bootState() override { return boot; }
  void restartAfterReply() override { ++restarts; }
  void beforeFlashWrite() override { ++flashCalls; }
  void flashWriteTook(uint32_t ms) override { tookLog.push_back(ms); }
  // TIME: STATUS's clock (the default), or this one.
  bool ownClock = false;
  TimeNow clock{};
  int timeReads = 0;
  void timeNow(TimeNow& t) override {
    ++timeReads;
    if (ownClock) {
      t = clock;
    } else {
      LinkHost::timeNow(t);
    }
  }
};

// The inactive OTA slot: stores what is written; can fail; may move the
// fake clock per write (a sector erase + program).
class FakeFlash : public update::Flash {
 public:
  uint32_t cap = 1310720;
  FakeHost* host = nullptr;
  uint32_t writeMs = 0;
  bool failBegin = false, failWrite = false, failFinish = false, failActivate = false;
  int begins = 0, writes = 0, finishes = 0, activates = 0, aborts = 0;
  std::vector<uint8_t> data;
  uint32_t capacity() override { return cap; }
  bool begin(uint32_t) override {
    ++begins;
    data.clear();
    return !failBegin;
  }
  bool write(const uint8_t* d, size_t n) override {
    ++writes;
    if (host != nullptr) host->now += writeMs;
    if (failWrite) return false;
    data.insert(data.end(), d, d + n);
    return true;
  }
  bool finish() override {
    ++finishes;
    return !failFinish;
  }
  bool activate() override {
    ++activates;
    return !failActivate;
  }
  void abort() override { ++aborts; }
};

const NetworkRef kBuiltIn[] = {{"home", "homepassword"}, {"hotspot", nullptr}};
const LinkInfo kInfo = {"1.0.0", "XIAO", "NMEA"};

struct Rig {
  MemStore store;
  FakeHost host;
  NetworkManager nets;
  FakeFlash flash;
  Handler h;
  explicit Rig(const char* compiledPw = nullptr)
      : nets(store, compiledPw), h(host, nets, kBuiltIn, 2, kInfo, &flash) {
    flash.host = &host;
    NetworkList l;
    l.save("cafe", "");
    l.save("home", "homepassword");
    l.save("work", "workpassword");
    uint8_t buf[kNetBlobMax];
    const size_t n = serializeNetworks(l, buf, sizeof buf);
    store.blob.assign(buf, buf + n);
    store.hasList = true;
    store.hasPw = true;
    store.pw = "portalpass1";
    nets.load();
  }
  // Sends a line (with its terminator) byte by byte; returns the reply ("" = none).
  std::string send(const std::string& line) {
    std::string reply;
    for (unsigned char c : line) {
      const size_t n = h.feed(c);
      if (n > 0) {
        TEST_ASSERT_TRUE_MESSAGE(reply.empty(), "two replies to one line");
        reply.assign(h.reply(), n);
      }
    }
    return reply;
  }
};

// ---------------------------------------------------------------- vectors --

std::string unescape(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 >= s.size()) {
      o += s[i];
      continue;
    }
    const char c = s[++i];
    if (c == '\\') o += '\\';
    else if (c == 't') o += '\t';
    else if (c == 'n') o += '\n';
    else if (c == 'r') o += '\r';
    else if (c == 'x' && i + 2 < s.size()) {
      o += static_cast<char>(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
      i += 2;
    } else {
      TEST_FAIL_MESSAGE("bad escape in the vectors");
    }
  }
  return o;
}

// Every record kind the vectors' header defines; each test below consumes
// some, and test_vectors_every_kind_used checks that none is left out.
const char* const kKinds[] = {"crc",    "hex",    "badhex",    "int",    "badint",    "frame", "reject",
                              "x",      "decode", "baddecode", "resend", "udatalost", "pace"};
std::set<std::string> g_kindsUsed;

bool knownKind(const std::string& k) {
  for (const char* x : kKinds) {
    if (k == x) return true;
  }
  return false;
}

std::vector<std::vector<std::string>> records(const char* kind) {
  TEST_ASSERT_TRUE_MESSAGE(knownKind(kind), kind);
  g_kindsUsed.insert(kind);
  // This file is test/test_lua_link/test_main.cpp: the vectors are two levels up.
  std::string path = __FILE__;
  path = path.substr(0, path.rfind('/'));
  path = path.substr(0, path.rfind('/')) + "/vectors/lua_link.txt";
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) f = fopen("test/vectors/lua_link.txt", "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, "test/vectors/lua_link.txt not found");
  std::vector<std::vector<std::string>> out;
  char buf[4096];
  while (fgets(buf, sizeof buf, f) != nullptr) {
    std::string l(buf);
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
    if (l.empty() || l[0] == '#') continue;
    std::vector<std::string> fields;
    size_t start = 0;
    for (;;) {
      const size_t t = l.find('\t', start);
      fields.push_back(l.substr(start, t == std::string::npos ? std::string::npos : t - start));
      if (t == std::string::npos) break;
      start = t + 1;
    }
    if (!knownKind(fields[0])) {
      fclose(f);
      TEST_FAIL_MESSAGE(("unknown record kind in the vectors: " + fields[0]).c_str());
    }
    if (fields[0] == kind) {
      for (size_t i = 1; i < fields.size(); ++i) fields[i] = unescape(fields[i]);
      out.push_back(fields);
    }
  }
  fclose(f);
  TEST_ASSERT_TRUE_MESSAGE(!out.empty(), kind);
  return out;
}

static void test_vectors_crc() {
  for (const auto& r : records("crc")) {
    char hex[5];
    snprintf(hex, sizeof hex, "%04X", crc16(reinterpret_cast<const uint8_t*>(r[1].data()), r[1].size()));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r[2].c_str(), hex, r[1].c_str());
  }
}

static void test_vectors_hex() {
  for (const auto& r : records("hex")) {
    char out[kMaxField + 1];
    const size_t n = encodeText(reinterpret_cast<const uint8_t*>(r[1].data()), r[1].size(), out, sizeof out);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_STRING(r[2].c_str(), out);
    uint8_t back[kMaxField];
    size_t len = 99;
    TEST_ASSERT_TRUE(decodeText(r[2].data(), r[2].size(), back, sizeof back, &len));
    TEST_ASSERT_EQUAL_UINT32(r[1].size(), len);
    if (len > 0) TEST_ASSERT_EQUAL_MEMORY(r[1].data(), back, len);
  }
  for (const auto& r : records("badhex")) {
    uint8_t back[kMaxField];
    size_t len = 99;
    TEST_ASSERT_FALSE_MESSAGE(decodeText(r[1].data(), r[1].size(), back, sizeof back, &len), r[1].c_str());
    TEST_ASSERT_EQUAL_UINT32(0, len);
  }
}

static void test_vectors_int() {
  for (const auto& r : records("int")) {
    int32_t v = 7;
    TEST_ASSERT_TRUE_MESSAGE(decodeInt(r[1].data(), r[1].size(), INT32_MIN, INT32_MAX, &v), r[1].c_str());
    TEST_ASSERT_EQUAL_INT32(strtoll(r[2].c_str(), nullptr, 10), v);
    ReplyBuilder b;
    b.begin(0, "OK");
    b.integer(v);
    TEST_ASSERT_TRUE(b.finish() > 0);
    TEST_ASSERT_TRUE(strstr(b.data(), (" " + r[1] + "*").c_str()) != nullptr);
  }
  for (const auto& r : records("badint")) {
    int32_t v = 7;
    TEST_ASSERT_FALSE_MESSAGE(decodeInt(r[1].data(), r[1].size(), INT32_MIN, INT32_MAX, &v), r[1].c_str());
    TEST_ASSERT_EQUAL_INT32(7, v);
  }
}

static std::vector<std::string> split(const std::string& s) {
  std::vector<std::string> t;
  size_t start = 0;
  for (;;) {
    const size_t sp = s.find(' ', start);
    t.push_back(s.substr(start, sp == std::string::npos ? std::string::npos : sp - start));
    if (sp == std::string::npos) return t;
    start = sp + 1;
  }
}

static void test_vectors_frame() {
  for (const auto& r : records("frame")) {
    const std::string& line = r[1];
    TEST_ASSERT_EQUAL_CHAR('\n', line.back());
    const uint16_t id = static_cast<uint16_t>(strtol(r[2].c_str(), nullptr, 16));
    const std::vector<std::string> tok = split(r[3]);
    // A request is parsed by the request rules (UDATA's long data field
    // makes a line up to 234 bytes), a reply by the reply rules.
    const bool reply = tok[0] == "OK" || tok[0] == "ER";
    Frame f;
    TEST_ASSERT_TRUE_MESSAGE(parseLine(line.data(), line.size() - 1, reply ? kMaxReplyLine : kMaxRequestLine,
                                       reply ? kMaxReplyFields : kMaxRequestFields, f) == Parse::Ok,
                             line.c_str());
    TEST_ASSERT_EQUAL_HEX16(id, f.id);
    TEST_ASSERT_EQUAL_STRING(tok[0].c_str(), std::string(f.word, f.wordLen).c_str());
    TEST_ASSERT_EQUAL_UINT32(tok.size() - 1, f.fields);
    for (size_t i = 1; i < tok.size(); ++i) {
      TEST_ASSERT_EQUAL_STRING(tok[i].c_str(), std::string(f.field[i - 1], f.fieldLen[i - 1]).c_str());
    }
    // Encoding: the id and tokens, then the CRC.
    char head[16];
    snprintf(head, sizeof head, "TS1 %04X ", id);
    const std::string body = head + r[3];
    char tail[8];
    snprintf(tail, sizeof tail, "*%04X\n", crc16(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
    TEST_ASSERT_EQUAL_STRING(line.c_str(), (body + tail).c_str());
    // The reply builder writes the same line when it is within the reply
    // rules (it never writes the longer UDATA line).
    ReplyBuilder b;
    b.begin(id, tok[0].c_str());
    bool fits = line.size() <= kMaxReplyLine;
    for (size_t i = 1; i < tok.size(); ++i) {
      b.field(tok[i].c_str());
      fits = fits && tok[i].size() <= kMaxField;
    }
    const size_t n = b.finish();
    if (fits) {
      TEST_ASSERT_EQUAL_STRING(line.c_str(), std::string(b.data(), n).c_str());
    } else {
      TEST_ASSERT_EQUAL_UINT32(0, n);
    }
  }
}

static void test_vectors_reject() {
  for (const auto& r : records("reject")) {
    std::string line = r[1];
    if (!line.empty() && line.back() == '\n') line.pop_back();
    Frame f;
    const Parse p = parseLine(line.data(), line.size(), kMaxRequestLine, kMaxRequestFields, f);
    const char* cls = p == Parse::Ignore      ? "IGNORE"
                      : p == Parse::BadCrc    ? "CRC"
                      : p == Parse::BadVersion ? "VERSION"
                      : p == Parse::BadFormat ? "FORMAT"
                                              : "OK";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r[2].c_str(), cls, r[1].c_str());
    if (r[3] != "-") TEST_ASSERT_EQUAL_HEX16(strtol(r[3].c_str(), nullptr, 16), f.id);
    // The same verdict when the bytes arrive one by one through the handler:
    // IGNORE = no reply, anything else = an ER reply with that id.
    Rig rig;
    const std::string reply = rig.send(r[1]);
    if (r[2] == "IGNORE") {
      TEST_ASSERT_EQUAL_STRING_MESSAGE("", reply.c_str(), r[1].c_str());
    } else {
      TEST_ASSERT_TRUE_MESSAGE(reply.find("TS1 " + r[3] + " ER " + r[2]) == 0, reply.c_str());
    }
  }
}

static void test_vectors_exchanges() {
  Rig rig;
  int n = 0;
  for (const auto& r : records("x")) {
    rig.host.now += 1000;
    const std::string reply = rig.send(r[1]);
    const std::string want = r[2] == "-" ? "" : r[2];
    char msg[64];
    snprintf(msg, sizeof msg, "exchange #%d", ++n);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), reply.c_str(), msg);
  }
  TEST_ASSERT_TRUE(n > 50);
}

// The reply shapes of docs/lua-link.md §4, as the clients check them: a
// reply line (with its LF) to cmd that a client accepts. Each shape is a
// list of field forms: i = integer, n = integer >= 0, f = flag, t = text,
// a = any field, a range "R:lo:hi", or a literal word list "W:A|B|C". Only
// utc, last and rssi are signed (§2); TIME's utc is >= 0, and with utc 0 its
// age is 0 or 1.
static bool fieldFits(const std::string& form, const std::string& v) {
  if (form == "i") {
    int32_t x = 0;
    return decodeInt(v.data(), v.size(), INT32_MIN, INT32_MAX, &x);
  }
  if (form == "n") {
    int32_t x = 0;
    return decodeInt(v.data(), v.size(), 0, INT32_MAX, &x);
  }
  if (form == "f") return v == "0" || v == "1";
  if (form == "t") {
    uint8_t buf[kMaxField];
    size_t n = 0;
    return decodeText(v.data(), v.size(), buf, sizeof buf, &n);
  }
  if (form == "a") return true;
  if (form.compare(0, 2, "R:") == 0) {
    const size_t colon = form.find(':', 2);
    const int32_t lo = static_cast<int32_t>(strtol(form.substr(2, colon - 2).c_str(), nullptr, 10));
    const int32_t hi = static_cast<int32_t>(strtol(form.substr(colon + 1).c_str(), nullptr, 10));
    int32_t x = 0;
    return decodeInt(v.data(), v.size(), lo, hi, &x);
  }
  const std::string words = "|" + form.substr(2) + "|";  // "W:..."
  return words.find("|" + v + "|") != std::string::npos;
}

static bool replyFits(const std::string& cmd, const std::string& line) {
  static const std::map<std::string, std::vector<std::vector<std::string>>> kShapes = {
      {"HELLO", {{"n", "a", "W:XIAO|SUPERMINI|OTHER", "n"}}},
      {"STATUS",
       {{"f", "i", "i", "W:IDLE|CONNECT|NTP|DONE|GAVEUP|NONETS", "W:OFF|SYNC|SCAN", "W:COMPILED|SET|OPEN|LOCKED",
         "W:S|P|-", "i", "t", "a", "n", "f"}}},
      {"NET", {{"n", "n", "W:S|P", "n", "f", "f", "t"}}},
      {"SCAN", {{"W:RUN"}}},
      {"SCANR", {{"W:RUN"}, {"n"}, {"n", "n", "i", "f", "t"}}},
      {"ADD", {{"W:ADDED|UPDATED|SAME", "n"}}},
      {"FORGET", {{}}},
      {"UP", {{"n"}}},
      {"DOWN", {{"n"}}},
      {"SYNC", {{"W:STARTED|RUNNING"}}},
      {"DIAG",
       {{"n", "W:-|RUN|OK|FAIL", "n", "n", "n", "n", "n", "i", "t", "W:-|RADIO|NONE|JOIN|NTP|WINDOW",
         "W:-|PASS|NOAP|TIMEOUT|OTHER", "n"}}},
      {"PPWSET", {{}}},
      {"PPWCLR", {{}}},
      {"WIPE", {{}}},
      {"PORTAL", {{}}},
      // variant: only an NMEA build runs the link (config.h refuses CRSF + link)
      {"UINFO", {{"a", "W:XIAO|SUPERMINI|OTHER", "W:NMEA", "n", "W:NEW|RB|-", "W:IDLE|RECV|READY"}}},
      {"UBEGIN", {{"n", "n"}}},
      {"UDATA", {{"n"}}},
      {"UEND", {{}}},
      {"UAPPLY", {{}}},
      {"UABORT", {{}}},
      // TIME: a usable utc with the hours since the sync, or utc 0 with 0
      // (still trying) or 1 (gave up for this power-up)
      {"TIME", {{"R:1:2147483647", "R:0:9"}, {"R:0:0", "R:0:1"}}},
      {"RXWIN", {{"R:0:0"}, {"R:16:200"}}},
      // the late retry: on, minutes, hard cap in seconds
      {"RETRY", {{"f", "R:5:240", "R:30:150"}}},
      {"RETRYSET", {{"f", "R:5:240", "R:30:150"}}},
  };
  if (line.empty() || line.back() != '\n') return false;
  Frame f;
  if (parseLine(line.data(), line.size() - 1, kMaxReplyLine, kMaxReplyFields, f) != Parse::Ok) return false;
  const std::string word(f.word, f.wordLen);
  std::vector<std::string> fields;
  for (size_t i = 0; i < f.fields; ++i) fields.push_back(std::string(f.field[i], f.fieldLen[i]));
  if (word == "ER") {
    if (fields.empty() || fields.size() > 2) return false;
    for (char c : fields[0]) {
      if (c < 'A' || c > 'Z') return false;
    }
    // ER GAP <next>, ER SIZE <max>, ER VERSION <v>: the number, >= 0 (§2)
    if (fields[0] == "GAP" || fields[0] == "SIZE" || fields[0] == "VERSION") {
      return fields.size() == 2 && fieldFits("n", fields[1]);
    }
    return true;
  }
  if (word != "OK") return false;
  const auto it = kShapes.find(cmd);
  if (it == kShapes.end()) return false;
  for (const auto& shape : it->second) {
    if (shape.size() != fields.size()) continue;
    bool ok = true;
    for (size_t i = 0; i < shape.size() && ok; ++i) ok = fieldFits(shape[i], fields[i]);
    if (ok) return true;
  }
  return false;
}

// Every decode reply fits its command's shape (and says ok= right); every
// baddecode reply doesn't. The firmware has no reply decoder, so this pins
// down the shapes the exchanges' replies are checked against below.
static void test_vectors_decode_shapes() {
  for (const auto& r : records("decode")) {
    TEST_ASSERT_TRUE_MESSAGE(replyFits(r[2], r[1]), r[1].c_str());
    Frame f;
    TEST_ASSERT_TRUE(parseLine(r[1].data(), r[1].size() - 1, kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
    const bool ok = std::string(f.word, f.wordLen) == "OK";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(ok ? "ok=1" : "ok=0", r[3].substr(0, 4).c_str(), r[1].c_str());
  }
  for (const auto& r : records("baddecode")) TEST_ASSERT_FALSE_MESSAGE(replyFits(r[2], r[1]), r[1].c_str());
}

// Every reply the handler gives in the exchanges is one the clients accept
// for that command.
static void test_vectors_exchange_replies_fit() {
  Rig rig;
  for (const auto& r : records("x")) {
    rig.host.now += 1000;
    const std::string reply = rig.send(r[1]);
    if (reply.empty()) continue;
    Frame f;
    std::string line = r[1];
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    const Parse p = parseLine(line.data(), line.size(), kMaxRequestLine, kMaxRequestFields, f);
    const std::string cmd = p == Parse::Ok ? std::string(f.word, f.wordLen) : "";
    TEST_ASSERT_TRUE_MESSAGE(replyFits(cmd, reply), reply.c_str());
  }
}

static std::string withCrc(const std::string& body) {
  char tail[8];
  snprintf(tail, sizeof tail, "*%04X\n", crc16(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
  return body + tail;
}

// Whether the handler sends exactly `answer` ("ER CODE [detail]") to the
// request "TS1 0100 <request>" in some state a client can meet: each setup
// starts from a fresh fixture (the vectors' header) and provokes one kind of
// ER reply; the command's own ER replies (ARGS, NOSESS, ...) come from the
// fixture as it is or from an update session.
static bool handlerMaySend(const std::string& request, const std::string& answer) {
  const std::string want = withCrc("TS1 0100 " + answer);
  for (int setup = 0; setup <= 9; ++setup) {
    Rig rig;
    std::string line = withCrc("TS1 0100 " + request);
    switch (setup) {
      case 0:  // the fixture as it is
        break;
      case 1:  // the line damaged on the way: a wrong CRC
        line[line.size() - 2] = line[line.size() - 2] == '0' ? '1' : '0';
        break;
      case 2:  // another protocol version
        line = withCrc("TS2 0100 " + request);
        break;
      case 3:  // malformed (an empty field)
        line = withCrc("TS1 0100 " + request + " ");
        break;
      case 4:  // the 11th request within 1 s
        for (const char i : std::string("123456789A")) rig.send(withCrc(std::string("TS1 000") + i + " HELLO"));
        break;
      case 5:  // the setup portal runs
        rig.host.portal = true;
        break;
      case 6:  // right after a flash write
        rig.send(withCrc("TS1 0001 PPWCLR"));
        break;
      case 7:  // an update session is open
        TEST_ASSERT_TRUE(rig.send(withCrc("TS1 0001 UBEGIN 1000 " + std::string(64, 'A'))).find(" OK 156 7*") == 8);
        break;
      case 8:  // a sync attempt runs (Wi-Fi in use)
        rig.host.syncRunning = true;
        break;
      default:  // a scan runs
        rig.host.scan = ScanState::Running;
        rig.host.scanPollsLeft = 100;
        break;
    }
    if (rig.send(line) == want) return true;
  }
  return false;
}

static void test_handler_may_send_sanity() {
  // each setup does provoke what it is meant to (else the check below proves nothing)
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "OK 1 1.0.0 XIAO 5"));
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "ER CRC"));
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "ER VERSION 1"));
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "ER FORMAT"));
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "ER RATE"));
  TEST_ASSERT_TRUE(handlerMaySend("HELLO", "ER PORTAL"));
  TEST_ASSERT_TRUE(handlerMaySend("PPWCLR", "ER WAIT"));
  TEST_ASSERT_TRUE(handlerMaySend("SYNC", "ER BUSY"));      // in an update session, or while a scan runs
  TEST_ASSERT_TRUE(handlerMaySend("PORTAL OPEN", "ER BUSY"));
  TEST_ASSERT_TRUE(handlerMaySend("SCAN", "ER BUSY"));
  TEST_ASSERT_TRUE(handlerMaySend("UAPPLY", "ER STATE"));
  TEST_ASSERT_TRUE(handlerMaySend("UAPPLY", "ER NOSESS"));
  // ... and not what a command can't get
  TEST_ASSERT_FALSE(handlerMaySend("HELLO", "ER WAIT"));    // not a changing command
  TEST_ASSERT_FALSE(handlerMaySend("HELLO", "ER BUSY"));    // not blocked by Wi-Fi or an update
  TEST_ASSERT_FALSE(handlerMaySend("PORTAL OPEN", "ER WAIT"));
  TEST_ASSERT_FALSE(handlerMaySend("UAPPLY", "ER WAIT"));
  TEST_ASSERT_FALSE(handlerMaySend("UDATA 0 AAAA", "ER RATE"));  // UDATA is exempt
  TEST_ASSERT_FALSE(handlerMaySend("STATUS", "ER NOSESS"));
}

// The resend records are client behaviour (§3); the ESP32's side: each
// request is one it parses, every ER reply listed is one the handler sends
// that command in some state, and every reply fits a client's shape for it.
static void test_vectors_resend_replies_fit() {
  int n = 0;
  for (const auto& r : records("resend")) {
    const std::string head = "TS1 0100 ";
    const std::string req = withCrc(head + r[1]);
    Frame f;
    TEST_ASSERT_TRUE_MESSAGE(parseLine(req.data(), req.size() - 1, kMaxRequestLine, kMaxRequestFields, f) == Parse::Ok,
                             req.c_str());
    const std::string cmd(f.word, f.wordLen);
    size_t start = 0;
    for (;;) {
      const size_t bar = r[2].find('|', start);
      const std::string a = r[2].substr(start, bar == std::string::npos ? std::string::npos : bar - start);
      if (a != "-") {
        const std::string reply = withCrc(head + a);
        TEST_ASSERT_TRUE_MESSAGE(replyFits(cmd, reply), reply.c_str());
        if (a.compare(0, 3, "ER ") == 0) {
          const std::string what = r[1] + " -> " + a + ": the ESP32 never sends that";
          TEST_ASSERT_TRUE_MESSAGE(handlerMaySend(r[1], a), what.c_str());
        }
      }
      if (bar == std::string::npos) break;
      start = bar + 1;
    }
    TEST_ASSERT_TRUE_MESSAGE(r[4].compare(0, 3, "ok=") == 0, r[4].c_str());
    ++n;
  }
  TEST_ASSERT_TRUE(n > 10);
}

// The udatalost records: replies to UDATA a client counts as lost. The ESP32
// sends ER CRC/FORMAT for a damaged line; anything else listed there must be
// a reply it never sends to UDATA (none of them fits UDATA's reply shape).
static void test_vectors_udatalost_never_sent() {
  int n = 0;
  for (const auto& r : records("udatalost")) {
    const std::string line = withCrc("TS1 0100 " + r[1]);
    if (r[1] == "ER CRC" || r[1] == "ER FORMAT") {
      TEST_ASSERT_TRUE_MESSAGE(handlerMaySend("UDATA 0 AAAA", r[1]), r[1].c_str());
    } else {
      TEST_ASSERT_FALSE_MESSAGE(replyFits("UDATA", line), line.c_str());
    }
    ++n;
  }
  TEST_ASSERT_TRUE(n >= 5);
}

// The pace records (§3.1): RXWIN W on a fresh fixture, then the request; the
// reply comes as the listed pieces, each next one after "+<bytes so far>"
// 100 ms later, and joined they are the unpaced reply.
static void test_vectors_pace() {
  int n = 0;
  for (const auto& r : records("pace")) {
    Rig rig;
    rig.host.now += 1000;
    const std::string w = r[1];
    const std::string ok = rig.send(withCrc("TS1 0100 RXWIN " + w));
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0100 OK " + w).c_str(), ok.c_str());
    rig.host.now += 100;
    std::string got = rig.send(r[2]);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r[3].c_str(), got.c_str(), r[2].c_str());
    std::string all = got;
    for (size_t k = 4; k < r.size(); ++k) {
      rig.host.now += 100;
      got = rig.send("+" + std::to_string(all.size()) + "\n");
      TEST_ASSERT_EQUAL_STRING_MESSAGE(r[k].c_str(), got.c_str(), r[2].c_str());
      TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Piece);
      all += got;
    }
    // Nothing past the end; the joined pieces are the reply without pacing.
    TEST_ASSERT_EQUAL_STRING("", rig.send("+" + std::to_string(all.size()) + "\n").c_str());
    Rig plain;
    plain.host.now += 1000;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(plain.send(r[2]).c_str(), all.c_str(), r[2].c_str());
    std::string cmdLine = r[2];
    Frame f;
    TEST_ASSERT_TRUE(parseLine(cmdLine.data(), cmdLine.size() - 1, kMaxRequestLine, kMaxRequestFields, f) == Parse::Ok);
    TEST_ASSERT_TRUE_MESSAGE(replyFits(std::string(f.word, f.wordLen), all), all.c_str());
    ++n;
  }
  TEST_ASSERT_TRUE(n >= 5);
}

// After every other vectors test: no record kind went unread.
static void test_vectors_every_kind_used() {
  for (const char* k : kKinds) TEST_ASSERT_TRUE_MESSAGE(g_kindsUsed.count(k) == 1, k);
}

// ---------------------------------------------------------- TIME (§4) --

static std::string timeReply(Rig& rig, uint16_t id = 0x0070) {
  char head[16];
  snprintf(head, sizeof head, "TS1 %04X TIME", id);
  rig.host.now += 1000;
  return rig.send(withCrc(head));
}

static void test_time_reads_the_clock_now() {
  Rig rig;
  rig.host.ownClock = true;
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000 - 3 * 3600 - 59, false};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 3").c_str(), timeReply(rig).c_str());
  // Read again for each request: never a cached value.
  rig.host.clock.sec = 1765000123;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000123 3").c_str(), timeReply(rig).c_str());
  TEST_ASSERT_EQUAL_INT(2, rig.host.timeReads);
  // Rounded to the nearest second.
  rig.host.clock.usec = 499999;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000123 3").c_str(), timeReply(rig).c_str());
  rig.host.clock.usec = 500000;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000124 3").c_str(), timeReply(rig).c_str());
  // Age: whole hours since the last sync, at most 9.
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000, false};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 0").c_str(), timeReply(rig).c_str());
  rig.host.clock.lastSync = 1765000000 - 3599;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 0").c_str(), timeReply(rig).c_str());
  rig.host.clock.lastSync = 1765000000 - 3600;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 1").c_str(), timeReply(rig).c_str());
  rig.host.clock.lastSync = 1765000000 - 10 * 3600 + 1;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 9").c_str(), timeReply(rig).c_str());
  rig.host.clock.lastSync = 1000;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 9").c_str(), timeReply(rig).c_str());
  // No last sync, or one "after" now (the clock stepped back): age 0.
  rig.host.clock.lastSync = 0;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 0").c_str(), timeReply(rig).c_str());
  rig.host.clock.lastSync = 1765000001;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 0").c_str(), timeReply(rig).c_str());
}

// A TIME reply that waits (the link pin's hand-over, link_pin.h) is built
// again right before it goes out; nothing else is.
static void test_time_refresh() {
  Rig rig;
  rig.host.ownClock = true;
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000, false};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0071 OK 1765000000 0").c_str(), timeReply(rig, 0x0071).c_str());
  rig.host.clock.usec = 600000;
  size_t n = rig.h.refreshTime();
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0071 OK 1765000001 0").c_str(), std::string(rig.h.reply(), n).c_str());
  rig.host.clock = TimeNow{false, 0, 0, 0, false};  // the clock may even have become unusable meanwhile
  n = rig.h.refreshTime();
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0071 OK 0 0").c_str(), std::string(rig.h.reply(), n).c_str());
  // Not after anything else.
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000, false};
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0072 HELLO"));
  TEST_ASSERT_EQUAL_UINT(0, rig.h.refreshTime());
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0073 TIME 1"));
  TEST_ASSERT_EQUAL_UINT(0, rig.h.refreshTime());
  timeReply(rig, 0x0074);
  rig.send("+0\n");
  TEST_ASSERT_EQUAL_UINT(0, rig.h.refreshTime());
  timeReply(rig, 0x0075);
  rig.send("TS1 0076 TIME*0000\n");  // damaged
  TEST_ASSERT_EQUAL_UINT(0, rig.h.refreshTime());
  // Rate-limited: ER RATE, nothing to refresh.
  for (int i = 0; i < 12; ++i) rig.send(withCrc("TS1 0077 TIME"));
  TEST_ASSERT_EQUAL_UINT(0, rig.h.refreshTime());
}

// utc 0 = the radio must not take it: never synced, or a year the NMEA stream
// would call invalid too (sync_policy.h), or past the 32-bit field.
static void test_time_not_usable_is_zero() {
  Rig rig;
  rig.host.ownClock = true;
  const std::string zero = withCrc("TS1 0070 OK 0 0");
  rig.host.clock = TimeNow{false, 1765000000, 0, 0, false};
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{false, 1765000000, 0, 1764999000, false};  // not synced: whatever the rest says
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 1704067199, 0, 1704067000, false};  // 2023-12-31 23:59:59
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 1704067199, 500000, 1704067000, false};  // rounds up to 2024-01-01 00:00:00
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1704067200 0").c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 0, 0, 0, false};
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, -5, 0, 0, false};
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 2147483647, 0, 2147483000, false};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 2147483647 0").c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 2147483647, 500000, 2147483000, false};  // rounds past INT32_MAX
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 2147483648LL, 0, 2147483000, false};
  TEST_ASSERT_EQUAL_STRING(zero.c_str(), timeReply(rig).c_str());
  // The skip minutes are NOT hidden: rtcAdjust skips them itself.
  rig.host.clock = TimeNow{true, 1765065540, 0, 1765065000, false};  // 2025-12-06 23:59:00
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765065540 0").c_str(), timeReply(rig).c_str());
}

// TIME with utc 0 says whether the ESP32 still tries (age 0: a window is
// open, IDLE/CONNECT/NTP) or gave up for this power-up (age 1: GAVEUP,
// NONETS, or DONE with a clock the radio may not use). With a usable clock
// age is the hours since the sync, whatever the schedule does.
static void test_time_zero_says_trying_or_gave_up() {
  const struct {
    SyncState s;
    const char* age;
  } kCases[] = {{SyncState::Idle, "0"},  {SyncState::Connecting, "0"}, {SyncState::WaitNtp, "0"},
                {SyncState::GaveUp, "1"}, {SyncState::NoNetworks, "1"}, {SyncState::Done, "1"}};
  for (const auto& c : kCases) {
    Rig rig;  // the default TIME source: STATUS's data
    rig.host.st.synced = false;
    rig.host.st.utc = 0;
    rig.host.st.last = 0;
    rig.host.st.state = c.s;
    TEST_ASSERT_EQUAL_STRING(withCrc(std::string("TS1 0070 OK 0 ") + c.age).c_str(), timeReply(rig).c_str());
  }
  Rig rig;
  rig.host.ownClock = true;
  rig.host.clock = TimeNow{false, 0, 0, 0, true};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 0 1").c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{false, 1765000000, 0, 0, false};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 0 0").c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 1704067199, 0, 1704067000, true};  // synced, but a year the radio mustn't take
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 0 1").c_str(), timeReply(rig).c_str());
  // A usable clock: the hours, not the flag.
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000 - 3 * 3600, true};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 3").c_str(), timeReply(rig).c_str());
  rig.host.clock = TimeNow{true, 1765000000, 0, 1765000000, true};
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0070 OK 1765000000 0").c_str(), timeReply(rig).c_str());
}

// Every reply to TIME, OK or ER, is at most 30 bytes with its LF (a
// monochrome radio's 32-byte RX ring takes it whole), and it is never paced.
static void test_time_worst_case_fits() {
  size_t longest = 0;
  for (uint32_t id : {0x0000u, 0xFFFFu, 0x1234u}) {
    for (int64_t sec : {0LL, 1704067200LL, 1999999999LL, 2147483647LL}) {
      for (int64_t last : {0LL, 1LL, 1704067200LL, 2147483647LL}) {
        Rig rig;
        rig.host.ownClock = true;
        rig.host.clock = TimeNow{true, sec, 0, last, false};
        const std::string r = timeReply(rig, static_cast<uint16_t>(id));
        TEST_ASSERT_TRUE(replyFits("TIME", r));
        if (r.size() > longest) longest = r.size();
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT(kTimeReplyMax, longest);  // OK 2147483647 9
  // The ER replies a TIME can get.
  const std::string reqs[] = {withCrc("TS1 FFFF TIME X"), "TS1 FFFF TIME*0000\n", withCrc("TS2 FFFF TIME"),
                              withCrc("TS1 FFFF  TIME"), withCrc("TS1 FFFF FOO")};
  for (const std::string& q : reqs) {
    Rig rig;
    rig.host.now += 1000;
    const std::string r = rig.send(q);
    TEST_ASSERT_TRUE_MESSAGE(!r.empty() && r.size() <= kTimeReplyMax, r.c_str());
  }
  {
    Rig rig;  // ER RATE
    for (int i = 0; i < 10; ++i) rig.send(withCrc("TS1 0001 HELLO"));
    const std::string r = rig.send(withCrc("TS1 FFFF TIME"));
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 FFFF ER RATE").c_str(), r.c_str());
  }
  {
    Rig rig;  // ER PORTAL
    rig.host.portal = true;
    const std::string r = rig.send(withCrc("TS1 FFFF TIME"));
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 FFFF ER PORTAL").c_str(), r.c_str());
    TEST_ASSERT_TRUE(r.size() <= kTimeReplyMax);
  }
  // A firmware that predates TIME answers ER UNKNOWN: 25 bytes.
  TEST_ASSERT_TRUE(withCrc("TS1 FFFF ER UNKNOWN").size() <= kTimeReplyMax);
}

// TIME is an ordinary request: rate limited, refused during the portal,
// allowed during an update, and it confirms a firmware on trial.
static void test_time_rules() {
  Rig rig;
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(rig.send(withCrc("TS1 0001 UBEGIN 1000 " + std::string(64, 'A'))).find(" OK 156 7*") == 8);
  const int seen = rig.host.seen;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0002 OK 1765000000 0").c_str(), rig.send(withCrc("TS1 0002 TIME")).c_str());
  TEST_ASSERT_EQUAL_INT(seen + 1, rig.host.seen);
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
}

// ------------------------------------------------------- pacing (§3.1) --

static void test_rxwin_values() {
  Rig rig;
  const struct {
    const char* req;
    const char* reply;
    uint8_t window;
  } kCases[] = {{"RXWIN 16", "OK 16", 16},   {"RXWIN 200", "OK 200", 200}, {"RXWIN 0", "OK 0", 0},
                {"RXWIN 15", "ER ARGS", 0},  {"RXWIN 24", "OK 24", 24},    {"RXWIN 201", "ER ARGS", 24},
                {"RXWIN 1", "ER ARGS", 24},  {"RXWIN", "ER ARGS", 24},     {"RXWIN 24 1", "ER ARGS", 24},
                {"RXWIN 00", "ER ARGS", 24}, {"RXWIN -16", "ER ARGS", 24}, {"RXWIN 4294967312", "ER ARGS", 24}};
  for (const auto& c : kCases) {
    rig.host.now += 1000;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(withCrc(std::string("TS1 0100 ") + c.reply).c_str(),
                                     rig.send(withCrc(std::string("TS1 0100 ") + c.req)).c_str(), c.req);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(c.window, rig.h.window(), c.req);
  }
  // A new handler (an ESP32 restart) starts with whole replies.
  Rig fresh;
  TEST_ASSERT_EQUAL_UINT8(0, fresh.h.window());
}

static std::string statusReply() { return withCrc("TS1 0102 OK 1 1765000000 1764999000 DONE OFF SET S -61 686F6D65 pool.ntp.org 0 0"); }

static void test_pieces_idempotent_any_offset() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  const std::string full = statusReply();
  TEST_ASSERT_EQUAL_STRING(full.substr(0, 24).c_str(), rig.send(withCrc("TS1 0102 STATUS")).c_str());
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
  TEST_ASSERT_TRUE(rig.h.piecePending());
  // The same offset twice (a lost piece), out of order, any byte offset.
  TEST_ASSERT_EQUAL_UINT(86, full.size());
  for (size_t off : {24u, 24u, 0u, 5u, 48u, 47u, 72u, 80u, 85u}) {
    rig.host.now += 50;
    const std::string want = full.substr(off, 24);
    TEST_ASSERT_EQUAL_STRING(want.c_str(), rig.send("+" + std::to_string(off) + "\n").c_str());
    TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Piece);
  }
  // Past the end, malformed: nothing.
  for (const char* bad : {"+86\n", "+87\n", "+200\n", "+201\n", "+\n", "+01\n", "+-1\n", "+-0\n", "+abc\n",
                          "+ 1\n", "++1\n", "+1 \n", "+99999999999\n", "+2147483648\n", "+24*\n"}) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", rig.send(bad).c_str(), bad);
    TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Noise);
  }
  // ... and a valid one still works after them.
  TEST_ASSERT_EQUAL_STRING(full.substr(72, 24).c_str(), rig.send("+72\n").c_str());
}

// A reply of exactly w bytes goes out whole and leaves nothing pending (no
// "+" can fetch anything of it); one byte more is paced.
static void test_reply_of_exactly_the_window_is_whole() {
  Rig rig;
  const std::string full = statusReply();
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN " + std::to_string(full.size())));
  TEST_ASSERT_EQUAL_STRING(full.c_str(), rig.send(withCrc("TS1 0102 STATUS")).c_str());
  TEST_ASSERT_FALSE(rig.h.piecePending());
  TEST_ASSERT_EQUAL_STRING("", rig.send("+0\n").c_str());
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN " + std::to_string(full.size() - 1)));
  TEST_ASSERT_EQUAL_STRING(full.substr(0, full.size() - 1).c_str(), rig.send(withCrc("TS1 0102 STATUS")).c_str());
  TEST_ASSERT_TRUE(rig.h.piecePending());
}

static void test_pieces_expire_after_1s_without_plus() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  const std::string full = statusReply();
  rig.send(withCrc("TS1 0102 STATUS"));
  // Each "+" keeps it another second.
  for (int i = 0; i < 5; ++i) {
    rig.host.now += 999;
    TEST_ASSERT_EQUAL_STRING(full.substr(24, 24).c_str(), rig.send("+24\n").c_str());
  }
  rig.host.now += 1000;
  TEST_ASSERT_EQUAL_STRING("", rig.send("+24\n").c_str());
  TEST_ASSERT_FALSE(rig.h.piecePending());
  // idle() drops it too (no + line needed).
  rig.send(withCrc("TS1 0103 STATUS"));
  TEST_ASSERT_TRUE(rig.h.piecePending());
  rig.host.now += 999;
  rig.h.idle();
  TEST_ASSERT_TRUE(rig.h.piecePending());
  rig.host.now += 1;
  rig.h.idle();
  TEST_ASSERT_FALSE(rig.h.piecePending());
}

static void test_pieces_new_request_replaces() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 16"));
  rig.send(withCrc("TS1 0102 STATUS"));
  TEST_ASSERT_TRUE(rig.h.piecePending());
  // TIME goes out whole and drops the paced STATUS.
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0103 OK 1765000000 0").c_str(), rig.send(withCrc("TS1 0103 TIME")).c_str());
  TEST_ASSERT_FALSE(rig.h.piecePending());
  TEST_ASSERT_EQUAL_STRING("", rig.send("+16\n").c_str());
  // A damaged line's ER CRC (21 bytes) goes out whole: at most 30 bytes
  // never are paced, whatever the window (§3.1 step 6). It replaces the
  // pending reply all the same.
  rig.send(withCrc("TS1 0102 STATUS"));
  TEST_ASSERT_TRUE(rig.h.piecePending());
  const std::string crc = rig.send("TS1 0104 HELLO*0000\n");
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0104 ER CRC").c_str(), crc.c_str());
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Damaged);
  TEST_ASSERT_FALSE(rig.h.piecePending());
  TEST_ASSERT_EQUAL_STRING("", rig.send("+16\n").c_str());
  // Noise doesn't touch the pending reply.
  rig.send(withCrc("TS1 0105 HELLO"));
  rig.send("garbage\n");
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0105 OK 1 1.0.0 XIAO 5").substr(16, 16).c_str(), rig.send("+16\n").c_str());
  // RXWIN 0: whole replies again; RXWIN's own reply is never paced.
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0106 OK 0").c_str(), rig.send(withCrc("TS1 0106 RXWIN 0")).c_str());
  TEST_ASSERT_EQUAL_STRING(statusReply().substr(9).c_str(), rig.send(withCrc("TS1 0102 STATUS")).substr(9).c_str());
  TEST_ASSERT_FALSE(rig.h.piecePending());
}

// "+" lines are not requests: no rate limit, no trial confirmation, and with
// no window set (an old-style client) nothing changes.
static void test_plus_lines_are_not_requests() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 16"));
  rig.send(withCrc("TS1 0102 STATUS"));
  const int seen = rig.host.seen;
  for (int i = 0; i < 50; ++i) TEST_ASSERT_EQUAL_UINT(16, rig.send("+16\n").size());
  TEST_ASSERT_EQUAL_INT(seen, rig.host.seen);
  // 8 more requests in the same second are let through (with RXWIN and
  // STATUS, 10 in all).
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(rig.send(withCrc("TS1 0103 TIME")).find(" OK ") == 8);
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0103 ER RATE").c_str(), rig.send(withCrc("TS1 0103 TIME")).c_str());
  Rig plain;
  plain.host.now += 1000;
  TEST_ASSERT_EQUAL_STRING("", plain.send("+0\n").c_str());
  TEST_ASSERT_TRUE(plain.h.lastLine() == LineKind::Noise);
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0102 OK 1 1765000000 1764999000 DONE OFF SET S -61 686F6D65 pool.ntp.org 0 0").c_str(),
                           plain.send(withCrc("TS1 0102 STATUS")).c_str());
}

// A changing request's repeat gets its cached reply, the same way: every
// changing command's reply is at most 30 bytes, so whole at any window.
static void test_paced_repeat_of_a_changing_request() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 16"));
  const std::string req = withCrc("TS1 0101 FORGET 1 686F6D65");
  const std::string first = rig.send(req);
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK").c_str(), first.c_str());
  TEST_ASSERT_FALSE(rig.h.piecePending());
  rig.host.now += 100;
  TEST_ASSERT_EQUAL_STRING(first.c_str(), rig.send(req).c_str());
  TEST_ASSERT_EQUAL_UINT(2, rig.nets.list().size());  // forgotten once
  // The longest changing replies: ADD's (OK UPDATED 4, ER UNAVAIL ...).
  for (const char* r : {"TS1 FFFF OK UPDATED 4", "TS1 FFFF OK ADDED 4", "TS1 FFFF ER UNAVAIL", "TS1 FFFF ER NOSUCH",
                        "TS1 FFFF ER PPWCHARS", "TS1 FFFF ER STORE", "TS1 FFFF ER FIXED", "TS1 FFFF ER PPWLEN",
                        "TS1 FFFF OK STARTED", "TS1 FFFF OK RUNNING", "TS1 FFFF ER NONETS", "TS1 FFFF ER PORTAL",
                        "TS1 FFFF ER UNKNOWN"}) {
    TEST_ASSERT_TRUE_MESSAGE(withCrc(r).size() <= kWholeMax, r);
  }
}

// At most kWholeMax (30) bytes: whole at any window; 31 and more: paced.
static void test_short_replies_never_paced() {
  for (int w : {16, 24, 29}) {
    Rig rig;
    rig.host.now += 1000;
    rig.send(withCrc("TS1 0100 RXWIN " + std::to_string(w)));
    // SYNC's OK STARTED (25 bytes) at w = 24: whole, nothing pending.
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK STARTED").c_str(), rig.send(withCrc("TS1 0101 SYNC")).c_str());
    TEST_ASSERT_FALSE(rig.h.piecePending());
    TEST_ASSERT_EQUAL_STRING("", rig.send("+" + std::to_string(w) + "\n").c_str());
    // HELLO's reply is 32 bytes: paced.
    const std::string hello = withCrc("TS1 0102 OK 1 1.0.0 XIAO 5");
    TEST_ASSERT_EQUAL_UINT(32, hello.size());
    TEST_ASSERT_EQUAL_STRING(hello.substr(0, w).c_str(), rig.send(withCrc("TS1 0102 HELLO")).c_str());
    TEST_ASSERT_EQUAL_STRING(hello.substr(w).c_str(), rig.send("+" + std::to_string(w) + "\n").c_str());
  }
  // A 31-byte reply is paced, a 30-byte one isn't (DIAG's ER ARGS: 22; an
  // ER with a detail: ER VERSION 1, 24; the boundary itself is TIME's).
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 16"));
  rig.host.ownClock = true;
  rig.host.clock = TimeNow{true, 2147483647, 0, 1, false};
  TEST_ASSERT_EQUAL_UINT(kWholeMax, rig.send(withCrc("TS1 FFFF TIME")).size());
}

// ------------------------------------------------ stalls (docs/lua-link.md §5) --

// A paced reply in flight when loop() stalls (the 30 s retry's scan, 7 s):
// the client's one "+24", queued during the stall, still gets its piece once
// the poll resumes (resumed() moves the 1 s on by the stall). Without it the
// reply was gone (bench, 2026-12-13).
static void test_stall_keeps_a_paced_reply() {
  const std::string full = statusReply();
  for (bool told : {true, false}) {
    Rig rig;
    rig.host.now += 1000;
    rig.send(withCrc("TS1 0100 RXWIN 24"));
    TEST_ASSERT_EQUAL_STRING(full.substr(0, 24).c_str(), rig.send(withCrc("TS1 0102 STATUS")).c_str());
    rig.host.now += 20;  // the rest of this loop pass, then the scan
    StallWatch w;
    w.end(rig.host.now);
    rig.host.now += 7000;
    const std::string plus = "+24\n";
    const uint32_t gap = w.begin(rig.host.now);
    TEST_ASSERT_EQUAL_UINT32(7000, gap);
    if (told) rig.h.resumed(gap, plus.size());
    rig.host.now += 1;
    const std::string got = rig.send(plus);
    if (!told) {
      TEST_ASSERT_EQUAL_STRING("", got.c_str());  // the old behaviour
      continue;
    }
    TEST_ASSERT_EQUAL_STRING(full.substr(24, 24).c_str(), got.c_str());
    // From here on the second counts as before.
    rig.host.now += 999;
    TEST_ASSERT_EQUAL_STRING(full.substr(48, 24).c_str(), rig.send("+48\n").c_str());
    rig.host.now += 1000;
    TEST_ASSERT_EQUAL_STRING("", rig.send("+72\n").c_str());
  }
}

// SYNC at w = 24 (a monochrome tool) with a single "+24" and no re-send, the
// attempt's scan stalling the loop 7 s: OK STARTED went out whole (25 bytes),
// the "+24" gets nothing, and nothing else comes: the radio's 31-byte ring
// holds the reply. The next request after the stall is answered as usual.
static void test_stall_sync_at_w24_one_plus() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK STARTED").c_str(), rig.send(withCrc("TS1 0101 SYNC")).c_str());
  StallWatch w;
  w.end(rig.host.now);
  rig.host.now += 7000;
  const std::string q = "+24\n";
  rig.h.resumed(w.begin(rig.host.now), q.size());
  TEST_ASSERT_EQUAL_STRING("", rig.send(q).c_str());
  w.end(rig.host.now);
  rig.host.now += 50;
  TEST_ASSERT_EQUAL_UINT32(0, w.begin(rig.host.now));  // a normal pass: no stall
  const std::string st = rig.send(withCrc("TS1 0102 STATUS"));
  TEST_ASSERT_EQUAL_UINT(24, st.size());
}

// A client that does re-send SYNC during the stall (3 tries): one OK RUNNING
// for its copies, not one each (the burst would overflow a 31-byte ring).
static void test_stall_resent_sync_answered_once() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  const std::string sync = withCrc("TS1 0101 SYNC");
  rig.send(sync);
  rig.host.now += 7000;
  const std::string queued = "+24\n" + sync + sync;
  rig.h.resumed(7000, queued.size());
  std::vector<std::string> replies;
  for (unsigned char c : queued) {
    const size_t n = rig.h.feed(c);
    if (n > 0) replies.push_back(std::string(rig.h.reply(), n));
  }
  TEST_ASSERT_EQUAL_UINT(1, replies.size());
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK RUNNING").c_str(), replies[0].c_str());
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
  // After the backlog, the same line is answered again (a new re-send).
  rig.host.now += 1000;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK RUNNING").c_str(), rig.send(sync).c_str());
  // Copies are only skipped right behind each other: A A B A gets A, B, A.
  rig.host.now += 7000;
  const std::string a = withCrc("TS1 0103 HELLO"), b = withCrc("TS1 0104 TIME");
  const std::string q2 = a + a + b + a;
  rig.h.resumed(7000, q2.size());
  std::vector<std::string> r2;
  for (unsigned char c : q2) {
    const size_t n = rig.h.feed(c);
    if (n > 0) r2.push_back(std::string(rig.h.reply(), n >= 9 ? 9 : n));
  }
  TEST_ASSERT_EQUAL_UINT(3, r2.size());
  TEST_ASSERT_EQUAL_STRING("TS1 0103 ", r2[0].c_str());
  TEST_ASSERT_EQUAL_STRING("TS1 0104 ", r2[1].c_str());
  TEST_ASSERT_EQUAL_STRING("TS1 0103 ", r2[2].c_str());
}

// Feeds a backlog after resumed(); returns every reply.
static std::vector<std::string> feedBacklog(Rig& rig, const std::string& q, size_t queued) {
  rig.h.resumed(7000, queued);
  std::vector<std::string> out;
  for (unsigned char c : q) {
    const size_t n = rig.h.feed(c);
    if (n > 0) out.push_back(std::string(rig.h.reply(), n));
  }
  return out;
}

// A copy is the same id AND the same CRC: two different requests that share
// an id (a client that reuses ids, or a damaged-then-fixed line) both get
// their reply. And each stall starts afresh: the request answered last in
// one backlog doesn't silence its copy at the head of the next one, even if
// the first backlog wasn't used up (the poll's budget, or bytes the UART
// dropped).
static void test_stall_copies_are_same_id_and_crc() {
  Rig rig;
  rig.host.now += 1000;
  const std::string hello = withCrc("TS1 0103 HELLO"), time = withCrc("TS1 0103 TIME");
  std::vector<std::string> r = feedBacklog(rig, hello + time, hello.size() + time.size());
  TEST_ASSERT_EQUAL_UINT(2, r.size());
  const std::string helloOk = withCrc("TS1 0103 OK 1 1.0.0 XIAO 5");
  TEST_ASSERT_EQUAL_STRING(helloOk.c_str(), r[0].c_str());
  TEST_ASSERT_EQUAL_STRING(timeReply(rig, 0x0103).c_str(), r[1].c_str());
  // A backlog larger than what was read before the next stall.
  rig.host.now += 1000;
  r = feedBacklog(rig, hello, hello.size() * 3);
  TEST_ASSERT_EQUAL_UINT(1, r.size());
  rig.host.now += 1000;
  r = feedBacklog(rig, hello, hello.size());
  TEST_ASSERT_EQUAL_UINT(1, r.size());
  TEST_ASSERT_EQUAL_STRING(helloOk.c_str(), r[0].c_str());
}

// Noise half a second before the stall (no LF: e.g. a GPS-mode port's bytes)
// is not kept across it: the request the client sent meanwhile is answered,
// not glued onto the noise. Also a too-long line being dropped. A head that
// starts "TS" is kept (test_stall_splits_a_line).
static void test_stall_drops_a_noise_head() {
  const std::string req = withCrc("TS1 0102 STATUS");
  for (const std::string& noise : {std::string("$GPGGA,1234"), std::string("T"), std::string("TX1 0102 STA"),
                                   std::string(kMaxRequestLine + 10, 'x')}) {
    Rig rig;
    rig.host.now += 1000;
    TEST_ASSERT_EQUAL_STRING("", rig.send(noise).c_str());
    rig.host.now += 500;
    rig.h.idle();
    rig.host.now += 7000;
    rig.h.resumed(7000, req.size());
    const std::string got = rig.send(req);
    if (noise == "T") {
      TEST_ASSERT_EQUAL_STRING("", got.c_str());  // "T" may be a frame's start: kept, the line is spoilt
    } else {
      TEST_ASSERT_EQUAL_STRING_MESSAGE(statusReply().c_str(), got.c_str(), noise.substr(0, 12).c_str());
    }
  }
}

// The whole-reply rule's edge on a reply that is not exempt anyway (TIME and
// RXWIN are): HELLO with a firmware version that makes it 30 bytes goes out
// whole at w = 16, 31 bytes is paced.
static void test_whole_max_edge_on_a_paced_command() {
  for (const char* fw : {"1.0", "1.00"}) {
    const LinkInfo info = {fw, "XIAO", "NMEA"};
    FakeHost host;
    MemStore store;
    NetworkManager nets(store, nullptr);
    nets.load();
    Handler h(host, nets, nullptr, 0, info);
    auto send = [&](const std::string& l) {
      std::string out;
      for (unsigned char c : l) {
        const size_t k = h.feed(c);
        if (k) out.assign(h.reply(), k);
      }
      return out;
    };
    host.now += 1000;
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0100 OK 16").c_str(), send(withCrc("TS1 0100 RXWIN 16")).c_str());
    const std::string got = send(withCrc("TS1 0101 HELLO"));
    const std::string full = std::string("TS1 0101 OK 1 ") + fw + " XIAO 5";
    const bool whole = withCrc(full).size() <= kWholeMax;
    TEST_ASSERT_EQUAL_UINT(fw[3] == 0 ? 30 : 31, withCrc(full).size());
    TEST_ASSERT_EQUAL_STRING(whole ? withCrc(full).c_str() : withCrc(full).substr(0, 16).c_str(), got.c_str());
    TEST_ASSERT_EQUAL(!whole, h.piecePending());
  }
}

// A request half read when the loop stalls: the rest, read after the stall,
// completes it (the 1 s line gap counts only time the link could run).
static void test_stall_splits_a_line() {
  for (bool told : {true, false}) {
    Rig rig;
    rig.host.now += 1000;
    const std::string line = withCrc("TS1 0102 STATUS");
    const std::string head = line.substr(0, 9), tail = line.substr(9);
    TEST_ASSERT_EQUAL_STRING("", rig.send(head).c_str());
    rig.h.idle();
    rig.host.now += 7000;
    if (told) rig.h.resumed(7000, tail.size());
    rig.h.idle();
    const std::string got = rig.send(tail);
    if (told) {
      TEST_ASSERT_EQUAL_STRING(statusReply().substr(9).c_str(), got.substr(9).c_str());
      TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
    } else {
      TEST_ASSERT_EQUAL_STRING("", got.c_str());  // the old behaviour: the head was dropped, the tail is noise
    }
  }
  // A line that really stopped (1 s of link time without a byte) still goes.
  Rig rig;
  rig.host.now += 1000;
  rig.send("TS1 0102 STA");
  rig.host.now += 999 + 5000;  // 0.999 s of link time, then a stall of 5 s
  rig.h.resumed(5000, 0);
  rig.h.idle();
  TEST_ASSERT_EQUAL_STRING("", rig.send("").c_str());
  rig.host.now += 1;
  rig.h.idle();
  TEST_ASSERT_EQUAL_STRING("", rig.send("TUS*0000\n").c_str());
}

// ADD to an empty list (it starts a sync, whose scan stalls the loop 7 s),
// its reply lost, re-sent twice during the stall: answered once, with the
// cached OK ADDED 0 (not executed again: not SAME), the list written once.
static void test_stall_add_to_empty_list_resent() {
  Rig rig;
  TEST_ASSERT_TRUE(rig.nets.wipe() == NetResult::Ok);
  TEST_ASSERT_EQUAL_UINT(0, rig.nets.list().size());
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  const std::string add = withCrc("TS1 0101 ADD 6C6162 -");
  const std::string first = rig.send(add);
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK ADDED 0").c_str(), first.c_str());  // 27 bytes, whole
  const int changes = rig.host.listChanges;
  rig.host.now += 7000;
  const std::string queued = add + add;
  rig.h.resumed(7000, queued.size());
  std::vector<std::string> replies;
  for (unsigned char c : queued) {
    const size_t n = rig.h.feed(c);
    if (n > 0) replies.push_back(std::string(rig.h.reply(), n));
  }
  TEST_ASSERT_EQUAL_UINT(1, replies.size());
  TEST_ASSERT_EQUAL_STRING(first.c_str(), replies[0].c_str());
  TEST_ASSERT_EQUAL_INT(changes, rig.host.listChanges);
  TEST_ASSERT_EQUAL_UINT(1, rig.nets.list().size());
  // Without resumed() the replay window (5 s) was used up by the stall: the
  // copy ran again and said SAME.
  Rig old;
  TEST_ASSERT_TRUE(old.nets.wipe() == NetResult::Ok);
  old.host.now += 1000;
  old.send(add);
  old.host.now += 7000;
  TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK SAME 0").c_str(), old.send(add).c_str());
}

// src/main.cpp linkPoll()/linkSend() with a late pin hand-over (link_pin.h
// HeldOutput): the reply is held over several polls, nothing is read
// meanwhile. The hold must reach the handler as ONE stall, told once the held
// reply is out (resumed() moves the stamps taken before it on by the hold).
// The first version of this (2026-12-13) returned early without StallWatch::end(): every
// poll more than kStallMs after the last end() called resumed() again with
// the whole gap so far, so the replay cache and a paced reply's piece stamp
// ended up seconds in the future (now - stamp wraps): the client's re-send
// of a held ADD missed the cache, and the rest of a held paced reply went at
// the next idle(). `fixed` = the poll as it is now; false = that control.
struct HeldPollModel {
  Rig rig;
  StallWatch watch;
  bool fixed;
  uint32_t readyAt = 0;  // the NMEA task hands the pin over then
  bool held = false;
  size_t heldN = 0;
  int resumedCalls = 0;
  std::vector<std::pair<uint32_t, std::string>> rx;  // lines, by arrival time
  size_t rxLine = 0, rxPos = 0;
  std::vector<std::string> sent;
  explicit HeldPollModel(bool f) : fixed(f) {}
  bool available() const { return rxLine < rx.size() && rx[rxLine].first <= rig.host.now; }
  size_t queued() const {
    size_t q = 0;
    for (size_t i = rxLine; i < rx.size() && rx[i].first <= rig.host.now; ++i)
      q += rx[i].second.size() - (i == rxLine ? rxPos : 0);
    return q;
  }
  uint8_t read() {
    const uint8_t c = static_cast<uint8_t>(rx[rxLine].second[rxPos++]);
    if (rxPos == rx[rxLine].second.size()) {
      ++rxLine;
      rxPos = 0;
    }
    return c;
  }
  void send(size_t n) {  // linkSend(): waits kLinkPinWaitMs at most, then holds
    const uint32_t t0 = rig.host.now;
    while (rig.host.now < readyAt && rig.host.now - t0 < kLinkPinWaitMs) ++rig.host.now;
    if (rig.host.now < readyAt) {
      held = true;
      heldN = n;
      if (fixed) rig.h.replyHeld();
      return;
    }
    sent.push_back(std::string(rig.h.reply(), n));
  }
  bool justSent = false;  // flushHeldOutput()'s *sent
  bool flush() {  // flushHeldOutput(): true while still held
    justSent = false;
    if (!held) return false;
    if (rig.host.now < readyAt) return true;
    held = false;
    sent.push_back(std::string(rig.h.reply(), heldN));
    justSent = true;
    return false;
  }
  void stall() {
    const uint32_t gap = watch.begin(rig.host.now);
    // linkPoll(): the poll that sends a held reply tells the handler even
    // when the hold was no stall (gap 0).
    if (gap > 0 || (fixed && justSent)) {
      ++resumedCalls;
      rig.h.resumed(gap, queued());
    }
  }
  void poll() {
    if (fixed) {
      if (flush()) return;
      stall();
    } else {
      stall();
      if (flush()) return;
    }
    while (available()) {
      const size_t n = rig.h.feed(read());
      if (n > 0) send(n);
      if (held) {
        if (fixed) watch.end(rig.host.now);
        return;
      }
    }
    rig.h.idle();
    watch.end(rig.host.now);
  }
  void runUntil(uint32_t t) {
    while (rig.host.now < t) {
      poll();
      rig.host.now += 20;  // loop()'s delay
    }
  }
};

static void test_held_reply_is_one_stall() {
  const uint32_t holds[] = {350, 500, 900, 2000};
  for (bool fixed : {true, false}) {
    for (uint32_t hold : holds) {
      // A changing request (ADD), its reply held; the client re-sends the same
      // line 1 s after its first try and again 1 s later.
      HeldPollModel m(fixed);
      m.rig.host.now = 10000;
      m.watch.end(m.rig.host.now);
      const std::string add = withCrc("TS1 0101 ADD 6C6162 -");
      m.rx.push_back(std::make_pair(10020u, add));
      m.rx.push_back(std::make_pair(11020u, add));
      m.rx.push_back(std::make_pair(12020u, add));
      m.readyAt = 10020 + hold;
      const int changes = m.rig.host.listChanges;
      m.runUntil(14000);
      char what[64];
      snprintf(what, sizeof what, "fixed %d, hold %u ms", fixed ? 1 : 0, static_cast<unsigned>(hold));
      // Three tries, or fewer when re-sends queued behind the hold: they reach
      // the handler as one stall's backlog, and the held reply answers them
      // (replyHeld(), since 0.2.0: one reply in all when both queued; the
      // control answers one of them).
      if (fixed && hold > 1000) {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1, m.sent.size(), what);
      } else {
        TEST_ASSERT_TRUE_MESSAGE(m.sent.size() == 3 || (hold > 1000 && m.sent.size() == 2), what);
      }
      const std::string ok = withCrc("TS1 0101 OK ADDED 3");
      bool allCached = true;
      for (size_t i = 0; i < m.sent.size(); ++i) allCached = allCached && m.sent[i] == ok;
      if (fixed) {
        TEST_ASSERT_EQUAL_STRING(ok.c_str(), m.sent[0].c_str());
        TEST_ASSERT_TRUE_MESSAGE(allCached, what);
        TEST_ASSERT_EQUAL_INT(changes + 1, m.rig.host.listChanges);
        TEST_ASSERT_TRUE(m.resumedCalls <= 1);
      } else if (hold >= 500) {
        TEST_ASSERT_FALSE(allCached);  // the control loses it
      }

      // A paced reply (RXWIN 24: STATUS in pieces), its first piece held:
      // the "+" for the next piece, 150 ms after it arrives, still gets it.
      HeldPollModel p(fixed);
      p.rig.host.now = 10000;
      p.rig.send(withCrc("TS1 0100 RXWIN 24"));
      p.watch.end(p.rig.host.now);
      p.rx.push_back(std::make_pair(10020u, withCrc("TS1 0102 STATUS")));
      p.readyAt = 10020 + hold;
      p.runUntil(p.readyAt + 150);
      TEST_ASSERT_EQUAL_UINT(1, p.sent.size());
      p.rx.push_back(std::make_pair(p.rig.host.now, std::string("+24\n")));
      p.runUntil(p.rig.host.now + 100);
      if (fixed) {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(2, p.sent.size(), what);
        TEST_ASSERT_TRUE(p.resumedCalls <= 1);
      } else if (hold >= 500) {
        TEST_ASSERT_EQUAL_UINT(1, p.sent.size());  // the control: dropped by idle()
      }
    }
  }
}

// A monochrome tool opened while the ESP32 boots (3+ s at power-up): its
// RXWIN 24, its HELLO and the HELLO's one re-send queue up during setup().
// The first poll counts setup() as a stall, so the copy gets no reply of its
// own: RXWIN's OK and HELLO's first piece go out (2 replies), not a third
// 24-byte piece behind them. Until 0.2.0 the first poll was never a stall
// and all three were answered (68+ bytes back to back for a 31-byte ring).
static void test_boot_backlog_deduped() {
  for (uint32_t bootMs : {3400u, 600u}) {  // power-up, a software restart
    Rig rig;
    rig.host.now = bootMs;  // millis() at the first poll
    const std::string hello = withCrc("TS1 0102 HELLO");
    const std::string queued = withCrc("TS1 0101 RXWIN 24") + hello + hello;
    StallWatch w;  // the firmware's g_linkStall: fresh at every boot
    const uint32_t gap = w.begin(rig.host.now);
    TEST_ASSERT_EQUAL_UINT32(bootMs, gap);
    rig.h.resumed(gap, queued.size());
    std::vector<std::string> replies;
    size_t bytes = 0;
    for (unsigned char c : queued) {
      const size_t n = rig.h.feed(c);
      if (n > 0) {
        replies.push_back(std::string(rig.h.reply(), n));
        bytes += n;
      }
    }
    TEST_ASSERT_EQUAL_UINT(2, replies.size());
    TEST_ASSERT_EQUAL_STRING(withCrc("TS1 0101 OK 24").c_str(), replies[0].c_str());
    TEST_ASSERT_EQUAL_UINT(24, replies[1].size());
    TEST_ASSERT_TRUE(bytes < 2 * 24 + 30);
    // The rest of HELLO's reply is still there for the tool's "+24".
    rig.host.now += 50;
    TEST_ASSERT_TRUE(rig.send("+24\n").size() > 0);
  }
}

// A reply held for the pin (HeldOutput) and the client's re-sends of its
// request queued behind the hold: the held reply answers them. STATUS has no
// replay cache, so until 0.2.0 each copy ran again: at RXWIN 24 a second
// first piece went out right behind the held one (2 x 24 bytes), and the next
// "+" could stitch two builds of the reply together. A different request
// behind the hold is still answered, and so is a copy read as it came.
static void test_held_status_copies_deduped() {
  for (uint32_t hold : {1200u, 2200u}) {
    HeldPollModel p(true);
    p.rig.host.now = 10000;
    p.rig.send(withCrc("TS1 0100 RXWIN 24"));
    p.watch.end(p.rig.host.now);
    const std::string status = withCrc("TS1 0102 STATUS");
    p.rx.push_back(std::make_pair(10020u, status));
    p.rx.push_back(std::make_pair(11020u, status));  // the re-sends, 1 s apart
    p.rx.push_back(std::make_pair(12020u, status));
    p.readyAt = 10020 + hold;
    p.runUntil(12500);
    char what[48];
    snprintf(what, sizeof what, "hold %u ms", static_cast<unsigned>(hold));
    const std::string first = statusReply().substr(0, 24);
    TEST_ASSERT_EQUAL_STRING(first.c_str(), p.sent[0].c_str());
    // The copies that queued behind the hold get nothing; one sent after the
    // hold (hold 1200: the 12020 copy) is a fresh re-send and is answered.
    const size_t expect = hold > 2000 ? 1 : 2;
    TEST_ASSERT_EQUAL_UINT_MESSAGE(expect, p.sent.size(), what);
    // A different request queued behind a hold is answered.
    HeldPollModel q(true);
    q.rig.host.now = 10000;
    q.rig.send(withCrc("TS1 0100 RXWIN 24"));
    q.watch.end(q.rig.host.now);
    q.rx.push_back(std::make_pair(10020u, status));
    q.rx.push_back(std::make_pair(11020u, withCrc("TS1 0103 TIME")));
    q.readyAt = 10020 + hold;
    q.runUntil(q.readyAt + 100);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, q.sent.size(), what);
  }
}

// A reply held only briefly (the pin came within kStallMs of the hold's
// start, so no stall is reported): its request must not carry over to a
// later backlog. The STATUS reply went out; a stall later, a copy of STATUS
// (the client re-sent it: its reply came damaged) is queued and gets its
// reply, as it would without the hold. Until the poll that sent the held
// reply called resumed() itself, the carry waited for the next stall and
// swallowed that copy. And a held reply that is dropped (HeldOutput::stale())
// leaves its request's queued copies to be answered.
static void test_brief_hold_carries_nothing_over() {
  HeldPollModel p(true);
  p.rig.host.now = 10000;
  p.rig.send(withCrc("TS1 0100 RXWIN 24"));
  p.watch.end(p.rig.host.now);
  const std::string status = withCrc("TS1 0102 STATUS");
  p.rx.push_back(std::make_pair(10020u, status));
  p.readyAt = 10020 + kLinkPinWaitMs + 100;  // held for ~100 ms
  p.runUntil(10600);
  TEST_ASSERT_EQUAL_UINT(1, p.sent.size());
  TEST_ASSERT_EQUAL_INT(1, p.resumedCalls);  // the flush's poll, gap 0
  p.rx.push_back(std::make_pair(10700u, status));
  p.rig.host.now = 12000;  // loop() blocked from 10600 to 12000: a stall
  p.poll();
  TEST_ASSERT_EQUAL_UINT(2, p.sent.size());
  TEST_ASSERT_EQUAL_UINT(24, p.sent[1].size());
  TEST_ASSERT_EQUAL_STRING(p.sent[0].substr(0, 12).c_str(), p.sent[1].substr(0, 12).c_str());  // "TS1 0102 OK "

  // Dropped: replyHeld(), then replyDropped(); the copy behind it is answered.
  Rig rig;
  rig.host.now = 10000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  rig.host.now = 10020;
  TEST_ASSERT_TRUE(rig.send(status).size() > 0);
  rig.h.replyHeld();
  rig.h.replyDropped();
  rig.host.now = 25100;
  rig.h.resumed(15000, status.size());
  TEST_ASSERT_EQUAL_UINT(24, rig.send(status).size());
  // The control: not dropped, the copy is the held reply's.
  Rig c;
  c.host.now = 10000;
  c.send(withCrc("TS1 0100 RXWIN 24"));
  c.host.now = 10020;
  c.send(status);
  c.h.replyHeld();
  c.host.now = 12000;
  c.h.resumed(1980, status.size());
  TEST_ASSERT_EQUAL_UINT(0, c.send(status).size());
  // Held output that answered no request (a "+" piece): nothing carries over,
  // a copy of the earlier request behind it is answered.
  Rig q;
  q.host.now = 10000;
  q.send(withCrc("TS1 0100 RXWIN 24"));
  q.host.now = 10020;
  q.send(status);
  q.host.now = 10200;
  TEST_ASSERT_TRUE(q.send("+24\n").size() > 0);
  q.h.replyHeld();
  q.host.now = 12000;
  q.h.resumed(1800, status.size());
  TEST_ASSERT_EQUAL_UINT(24, q.send(status).size());
}

// StallWatch: > kStallMs since the end of the previous poll is a stall, and
// the first poll counts from the boot (setup() is one); wrap-safe.
static void test_stall_watch() {
  StallWatch w;
  TEST_ASSERT_EQUAL_UINT32(123456, w.begin(123456));  // until 0.2.0: 0, the first poll was never a stall
  TEST_ASSERT_EQUAL_UINT32(0, w.begin(kStallMs));      // a quick boot is no stall
  TEST_ASSERT_EQUAL_UINT32(0, StallWatch(5000).begin(5000 + kStallMs));
  TEST_ASSERT_EQUAL_UINT32(kStallMs + 1, StallWatch(5000).begin(5000 + kStallMs + 1));
  w.end(1000);
  TEST_ASSERT_EQUAL_UINT32(0, w.begin(1000 + kStallMs));
  TEST_ASSERT_EQUAL_UINT32(kStallMs + 1, w.begin(1000 + kStallMs + 1));
  w.end(0xFFFFFF00u);
  TEST_ASSERT_EQUAL_UINT32(0x100u + 7000, w.begin(7000));
}

// The pin went back to NMEA: window 0 again, nothing pending.
static void test_reset_window() {
  Rig rig;
  rig.host.now += 1000;
  rig.send(withCrc("TS1 0100 RXWIN 24"));
  rig.send(withCrc("TS1 0102 STATUS"));
  TEST_ASSERT_TRUE(rig.h.piecePending());
  rig.h.resetWindow();
  TEST_ASSERT_EQUAL_UINT8(0, rig.h.window());
  TEST_ASSERT_FALSE(rig.h.piecePending());
  TEST_ASSERT_EQUAL_STRING("", rig.send("+24\n").c_str());
  TEST_ASSERT_EQUAL_STRING(statusReply().c_str(), rig.send(withCrc("TS1 0102 STATUS")).c_str());
}

static void test_line_kinds() {
  Rig rig;
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::None);
  rig.host.now += 1000;
  rig.send("hello\n");
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Noise);
  rig.send(withCrc("TS1 0001 HELLO"));
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
  rig.send(withCrc("TS2 0001 HELLO"));
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Damaged);
  rig.send(withCrc("TS1 0001  HELLO"));
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Damaged);
  rig.send("TS1 0001 HELLO*0000\n");
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Damaged);
  rig.send(withCrc("TS1 0002 FOO"));  // ER UNKNOWN: still a valid request
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
  rig.host.portal = true;
  rig.send(withCrc("TS1 0003 HELLO"));  // ER PORTAL: still a valid request
  TEST_ASSERT_TRUE(rig.h.lastLine() == LineKind::Request);
}

// ------------------------------------------------------------ line reader --

static void test_line_reader() {
  LineReader r;
  const std::string in = "\r\nAB\r\nCD\n\n\rEF";
  std::vector<std::string> got;
  for (char c : in) {
    if (r.push(static_cast<uint8_t>(c))) got.push_back(std::string(r.line(), r.length()));
  }
  TEST_ASSERT_EQUAL_UINT32(2, got.size());
  TEST_ASSERT_EQUAL_STRING("AB", got[0].c_str());
  TEST_ASSERT_EQUAL_STRING("CD", got[1].c_str());
  TEST_ASSERT_TRUE(r.push('\n'));
  TEST_ASSERT_EQUAL_STRING("EF", r.line());
}

// 239 bytes + LF = 240: kept. 240 + LF: dropped whole, and the next line is fine.
static void test_line_reader_limits() {
  LineReader r;
  std::string ok(kMaxRequestLine - 1, 'a');
  for (char c : ok) TEST_ASSERT_FALSE(r.push(static_cast<uint8_t>(c)));
  TEST_ASSERT_TRUE(r.push('\n'));
  TEST_ASSERT_EQUAL_UINT32(kMaxRequestLine - 1, r.length());
  std::string big(kMaxRequestLine + 500, 'b');
  for (char c : big) TEST_ASSERT_FALSE(r.push(static_cast<uint8_t>(c)));
  TEST_ASSERT_FALSE(r.push('\n'));
  std::string exact(kMaxRequestLine, 'c');
  for (char c : exact) TEST_ASSERT_FALSE(r.push(static_cast<uint8_t>(c)));
  TEST_ASSERT_FALSE(r.push('\n'));
  TEST_ASSERT_FALSE(r.push('x'));
  TEST_ASSERT_TRUE(r.push('\r'));
  TEST_ASSERT_EQUAL_STRING("x", r.line());
}

static void test_line_reader_partial() {
  LineReader r;
  TEST_ASSERT_FALSE(r.partial());
  r.push('a');
  TEST_ASSERT_TRUE(r.partial());
  TEST_ASSERT_TRUE(r.push('\n'));
  TEST_ASSERT_FALSE(r.partial());  // a complete line isn't partial
  for (size_t i = 0; i < kMaxRequestLine + 5; ++i) r.push('b');
  TEST_ASSERT_TRUE(r.partial());  // dropping a too-long one
  r.push('\n');
  TEST_ASSERT_FALSE(r.partial());
}

static void test_line_reader_wipe() {
  LineReader r;
  for (char c : std::string("secret")) r.push(static_cast<uint8_t>(c));
  TEST_ASSERT_TRUE(r.push('\n'));
  const char* buf = r.line();
  r.wipe();
  TEST_ASSERT_EQUAL_UINT32(0, r.length());
  for (int i = 0; i < 7; ++i) TEST_ASSERT_EQUAL_CHAR(0, buf[i]);
  // Still a working reader, also when wiped mid-line.
  r.push('a');
  r.wipe();
  r.push('b');
  TEST_ASSERT_TRUE(r.push('\r'));
  TEST_ASSERT_EQUAL_STRING("b", r.line());
}

// --------------------------------------------------------------- the rules --

static std::string req(uint16_t id, const std::string& body) {
  char head[16];
  snprintf(head, sizeof head, "TS1 %04X ", id);
  const std::string b = head + body;
  char tail[8];
  snprintf(tail, sizeof tail, "*%04X\n", crc16(reinterpret_cast<const uint8_t*>(b.data()), b.size()));
  return b + tail;
}

static std::string hex(const std::string& s) {
  char out[kMaxField + 1];
  encodeText(reinterpret_cast<const uint8_t*>(s.data()), s.size(), out, sizeof out);
  return out;
}

static bool replyIs(const std::string& reply, uint16_t id, const std::string& body) {
  return reply == req(id, body);
}

static void test_rate_limit() {
  Rig rig;
  for (int i = 0; i < 10; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(i, "HELLO")), i, "OK 1 1.0.0 XIAO 5"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, "HELLO")), 10, "ER RATE"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "NET 0")), 11, "ER RATE"));
  rig.host.now += 999;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(12, "HELLO")), 12, "ER RATE"));
  rig.host.now += 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(13, "HELLO")), 13, "OK 1 1.0.0 XIAO 5"));
  // Rate-limited changes do nothing.
  for (int i = 0; i < 10; ++i) rig.send(req(14, "HELLO"));
  const int w = rig.store.writes;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(15, "FORGET 0 " + hex("cafe"))), 15, "ER RATE"));
  TEST_ASSERT_EQUAL_INT(w, rig.store.writes);
  // Noise doesn't count.
  rig.host.now += 1000;
  for (int i = 0; i < 50; ++i) TEST_ASSERT_EQUAL_STRING("", rig.send("noise\n").c_str());
  TEST_ASSERT_TRUE(replyIs(rig.send(req(16, "HELLO")), 16, "OK 1 1.0.0 XIAO 5"));
}

static std::string badCrc(uint16_t id) {
  std::string l = req(id, "HELLO");
  l[l.size() - 2] = l[l.size() - 2] == '0' ? '1' : '0';  // the last CRC digit
  return l;
}

// A sliding window: never more than 10 requests through in any 1 s span.
static void test_rate_limit_slides() {
  Rig rig;
  const std::string ok = "OK 1 1.0.0 XIAO 5";
  for (int i = 0; i < 5; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(i, "HELLO")), i, ok));
  rig.host.now += 500;
  for (int i = 5; i < 10; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(i, "HELLO")), i, ok));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, "HELLO")), 10, "ER RATE"));
  // 1 s after the first five: five more, not ten.
  rig.host.now += 500;
  for (int i = 11; i < 16; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(i, "HELLO")), i, ok));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(16, "HELLO")), 16, "ER RATE"));
  rig.host.now += 499;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(17, "HELLO")), 17, "ER RATE"));
  rig.host.now += 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(18, "HELLO")), 18, ok));
  // Right after boot (clock near 0) and across the millis() wrap: ten, not
  // nine or eleven.
  for (uint32_t start : {0u, 0xFFFFFE00u}) {
    Rig r;
    r.host.now = start;
    for (int i = 0; i < 10; ++i) {
      TEST_ASSERT_TRUE(replyIs(r.send(req(i, "HELLO")), i, ok));
      r.host.now += 60;
    }
    TEST_ASSERT_TRUE(replyIs(r.send(req(10, "HELLO")), 10, "ER RATE"));
    r.host.now = start + 1000;
    TEST_ASSERT_TRUE(replyIs(r.send(req(11, "HELLO")), 11, ok));
    TEST_ASSERT_TRUE(replyIs(r.send(req(12, "HELLO")), 12, "ER RATE"));
  }
}

// Damaged lines are answered for what they are and use none of the budget;
// requests answered ER RATE don't either.
static void test_rate_limit_counts_only_frames_let_through() {
  Rig rig;
  const std::string ok = "OK 1 1.0.0 XIAO 5";
  for (int i = 0; i < 50; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(badCrc(1)), 1, "ER CRC"));
  for (int i = 0; i < 10; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "HELLO")), 2, ok));
  // Budget used up: a damaged line still gets ER CRC, a bad version ER VERSION.
  TEST_ASSERT_TRUE(replyIs(rig.send(badCrc(3)), 3, "ER CRC"));
  std::string v2 = "TS2 0004 HELLO";
  char tail[8];
  snprintf(tail, sizeof tail, "*%04X\n", crc16(reinterpret_cast<const uint8_t*>(v2.data()), v2.size()));
  TEST_ASSERT_TRUE(replyIs(rig.send(v2 + tail), 4, "ER VERSION 1"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "HELLO")), 5, "ER RATE"));
  rig.host.now += 500;
  for (int i = 0; i < 100; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "HELLO")), 6, "ER RATE"));
  rig.host.now += 500;
  for (int i = 0; i < 10; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "HELLO")), 7, ok));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "HELLO")), 8, "ER RATE"));
}

static void test_write_pacing() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UP 2 " + hex("work"))), 1, "OK 1"));
  rig.host.now += 499;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UP 1 " + hex("work"))), 2, "ER WAIT"));
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(1).ssid);
  // Reads are never paced.
  TEST_ASSERT_TRUE(rig.send(req(3, "NET 0")).find(" OK ") != std::string::npos);
  rig.host.now += 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UP 1 " + hex("work"))), 2, "OK 0"));
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(0).ssid);
  // Pacing counts from the END of the write.
  rig.host.flashCost = 0;
  rig.host.now += 10000;
}

// A slow write: timed, logged and reported in STATUS; pacing starts after it.
class SlowHost : public FakeHost {
 public:
  void beforeFlashWrite() override {
    FakeHost::beforeFlashWrite();
    now += 40;  // waiting for the NMEA gap
  }
};

static void test_flash_time_measured() {
  MemStore store;
  SlowHost host;
  NetworkManager nets(store, nullptr);
  nets.load();
  // The NetStore write itself is instantaneous here; make the clock move by
  // wrapping the manager call through a store that advances it.
  struct TimedStore : public MemStore {
    FakeHost* h = nullptr;
    bool saveList(const uint8_t* b, size_t n) override {
      h->now += 120;
      return MemStore::saveList(b, n);
    }
  } ts;
  ts.h = &host;
  NetworkManager n2(ts, nullptr);
  n2.load();
  Handler h(host, n2, nullptr, 0, kInfo);
  auto send = [&](const std::string& l) {
    std::string out;
    for (unsigned char c : l) {
      const size_t k = h.feed(c);
      if (k) out.assign(h.reply(), k);
    }
    return out;
  };
  TEST_ASSERT_TRUE(replyIs(send(req(1, "ADD " + hex("lab") + " -")), 1, "OK ADDED 0"));
  TEST_ASSERT_EQUAL_INT(1, host.flashCalls);
  TEST_ASSERT_EQUAL_UINT32(1, host.tookLog.size());
  TEST_ASSERT_EQUAL_UINT32(120, host.tookLog[0]);  // the wait for the gap is not counted
  TEST_ASSERT_EQUAL_UINT32(120, h.longestFlashMs());
  const std::string st = send(req(2, "STATUS"));
  TEST_ASSERT_TRUE_MESSAGE(st.find(" 120 0*") != std::string::npos, st.c_str());
  host.now += 499;
  TEST_ASSERT_TRUE(replyIs(send(req(3, "FORGET 0 " + hex("lab"))), 3, "ER WAIT"));
  host.now += 1;
  TEST_ASSERT_TRUE(replyIs(send(req(3, "FORGET 0 " + hex("lab"))), 3, "OK"));
  TEST_ASSERT_EQUAL_UINT32(120, h.longestFlashMs());
  (void)nets;
}

static void test_repeat_is_not_executed_again() {
  Rig rig;
  const std::string up = req(7, "UP 2 " + hex("work"));
  TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "OK 1"));
  const int w = rig.store.writes;
  const int changes = rig.host.listChanges;
  rig.host.now += 600;
  TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "OK 1"));  // the cached reply
  rig.host.now += 4399;                                 // 4999 ms after the first
  TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "OK 1"));
  TEST_ASSERT_EQUAL_INT(w, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(changes, rig.host.listChanges);
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(1).ssid);
  // 5 s later the same line is a new request: executed (work moves to 0).
  rig.host.now += 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "ER NOSUCH"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UP 1 " + hex("work"))), 7, "OK 0"));  // same id, other CRC
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(0).ssid);
  // A read in between doesn't clear the cache of the last change.
  rig.host.now += 1000;
  const std::string down = req(9, "DOWN 0 " + hex("work"));
  TEST_ASSERT_TRUE(replyIs(rig.send(down), 9, "OK 1"));
  rig.send(req(10, "STATUS"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(down), 9, "OK 1"));
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(1).ssid);
}

static void test_portal_answers_portal_only() {
  Rig rig;
  rig.host.portal = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "HELLO")), 1, "ER PORTAL"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "WIPE ERASE")), 2, "ER PORTAL"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "SCAN")), 3, "ER PORTAL"));
  TEST_ASSERT_EQUAL_INT(0, rig.store.writes);
  TEST_ASSERT_EQUAL_UINT32(3, rig.nets.list().size());
  TEST_ASSERT_EQUAL_STRING("", rig.send("garbage\n").c_str());
  // A damaged line still gets its frame error.
  TEST_ASSERT_TRUE(rig.send("TS1 0004 HELLO*0000\n").find("TS1 0004 ER CRC") == 0);
}

// The password is write-only: not in any reply, not left in the handler.
// docs/lua-link.md section 4, ADD: a 64-character key is accepted in lowercase
// hex as in uppercase (as WPA takes it); a 64-character password with a
// non-hex character is refused (ER PASS). Bench, 2026-12-13 saw the lowercase one
// accepted; the spec now says so.
static void test_add_64_hex_key_any_case() {
  Rig rig;
  const std::string lower = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "ADD " + hex("lab") + " " + hex(lower))), 1, "OK ADDED 3"));
  TEST_ASSERT_EQUAL_STRING(lower.c_str(), rig.nets.list().at(3).pass);
  rig.host.now += 1000;
  std::string upper = lower;
  for (char& c : upper) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "ADD " + hex("lab") + " " + hex(upper))), 2, "OK UPDATED 3"));
  rig.host.now += 1000;
  std::string bad = lower;
  bad[63] = 'g';
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "ADD " + hex("lab") + " " + hex(bad))), 3, "ER PASS"));
}

static void test_password_never_echoed() {
  Rig rig;
  const std::string pw = "s3cret-Pa55word";
  const std::string r1 = rig.send(req(1, "ADD " + hex("lab") + " " + hex(pw)));
  TEST_ASSERT_TRUE(replyIs(r1, 1, "OK ADDED 3"));
  TEST_ASSERT_EQUAL_STRING(pw.c_str(), rig.nets.list().at(3).pass);
  std::string all = r1;
  rig.host.now += 1000;
  all += rig.send(req(1, "ADD " + hex("lab") + " " + hex(pw)));  // the repeat
  for (int i = 0; i < 7; ++i) all += rig.send(req(10 + i, "NET " + std::to_string(i)));
  all += rig.send(req(20, "STATUS"));
  rig.host.now += 1000;
  const std::string ppw = "new-portal-pw";
  all += rig.send(req(21, "PPWSET " + hex(ppw)));
  TEST_ASSERT_TRUE(all.find(hex(pw)) == std::string::npos);
  TEST_ASSERT_TRUE(all.find(pw) == std::string::npos);
  TEST_ASSERT_TRUE(all.find(hex(ppw)) == std::string::npos);
  TEST_ASSERT_TRUE(all.find("homepassword") == std::string::npos);
  TEST_ASSERT_TRUE(all.find(hex("homepassword")) == std::string::npos);
  TEST_ASSERT_TRUE(all.find(hex("workpassword")) == std::string::npos);
  // The handler's own memory (its object) holds neither password.
  const uint8_t* p = reinterpret_cast<const uint8_t*>(&rig.h);
  const std::string mem(reinterpret_cast<const char*>(p), sizeof rig.h);
  TEST_ASSERT_TRUE(mem.find(pw) == std::string::npos);
  TEST_ASSERT_TRUE(mem.find(ppw) == std::string::npos);
  TEST_ASSERT_TRUE(mem.find(hex(pw)) == std::string::npos);
  TEST_ASSERT_TRUE(mem.find(hex(ppw)) == std::string::npos);  // the line just handled
}

static bool handlerHolds(const Handler& h, const std::string& s) {
  const std::string mem(reinterpret_cast<const char*>(&h), sizeof h);
  return mem.find(s) != std::string::npos;
}

// The received line is zeroed once handled, whatever the outcome, and so is
// a line too long to keep.
static void test_secret_lines_wiped() {
  const std::string pw = "password1";
  {
    Rig rig;
    rig.send(req(1, "ADD " + hex("lab") + " " + hex(pw)));
    TEST_ASSERT_FALSE(handlerHolds(rig.h, hex(pw)));
  }
  {
    Rig rig;  // refused: ER ARGS (three fields)
    TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "ADD " + hex("lab") + " " + hex(pw) + " 1")), 1, "ER ARGS"));
    TEST_ASSERT_FALSE(handlerHolds(rig.h, hex(pw)));
  }
  {
    Rig rig;  // a damaged line: ER CRC
    std::string l = req(1, "PPWSET " + hex(pw));
    l[l.size() - 2] = l[l.size() - 2] == '0' ? '1' : '0';
    TEST_ASSERT_TRUE(replyIs(rig.send(l), 1, "ER CRC"));
    TEST_ASSERT_FALSE(handlerHolds(rig.h, hex(pw)));
  }
  {
    Rig rig;  // too long: dropped, no reply
    const std::string l = req(1, "ADD " + hex("lab") + " " + hex(pw) + " " + std::string(kMaxRequestLine, 'A'));
    TEST_ASSERT_EQUAL_STRING("", rig.send(l).c_str());
    TEST_ASSERT_FALSE(handlerHolds(rig.h, hex(pw)));
  }
}

// Bytes fed one at a time; returns the reply ("" = none).
static std::string feedAll(Handler& h, const std::string& bytes) {
  std::string out;
  for (unsigned char c : bytes) {
    const size_t k = h.feed(c);
    if (k) out.assign(h.reply(), k);
  }
  return out;
}

// A line whose bytes stop for kLineIdleMs before its LF is dropped: what
// follows starts a new line.
static void test_partial_line_dropped_after_gap() {
  const std::string ok = "OK 1 1.0.0 XIAO 5";
  const std::string l = req(1, "HELLO");
  for (uint32_t start : {100000u, 0xFFFFFF00u}) {
    Rig rig;
    rig.host.now = start;
    TEST_ASSERT_EQUAL_STRING("", feedAll(rig.h, l.substr(0, 12)).c_str());
    rig.host.now += 999;  // not yet
    TEST_ASSERT_TRUE(replyIs(feedAll(rig.h, l.substr(12)), 1, ok));
    TEST_ASSERT_EQUAL_STRING("", feedAll(rig.h, l.substr(0, 12)).c_str());
    rig.host.now += 1000;  // the head is gone; the tail alone is noise
    TEST_ASSERT_EQUAL_STRING("", feedAll(rig.h, l.substr(12)).c_str());
    TEST_ASSERT_TRUE(replyIs(feedAll(rig.h, req(2, "HELLO")), 2, ok));
  }
  // The gap counts from the LAST byte, not the first.
  Rig r2;
  std::string got;
  for (size_t i = 0; i < l.size(); ++i) {
    r2.host.now += 900;
    got = feedAll(r2.h, l.substr(i, 1));
  }
  TEST_ASSERT_TRUE(replyIs(got, 1, ok));
  // A too-long line being dropped ends at a gap too: the next line is heard.
  Rig big;
  TEST_ASSERT_EQUAL_STRING("", feedAll(big.h, std::string(kMaxRequestLine + 10, 'A')).c_str());
  big.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(feedAll(big.h, req(3, "HELLO")), 3, ok));
  // ...and without a gap it stays dropped up to its LF.
  Rig big2;
  feedAll(big2.h, std::string(kMaxRequestLine + 10, 'A'));
  big2.host.now += 999;
  TEST_ASSERT_EQUAL_STRING("", feedAll(big2.h, req(3, "HELLO")).c_str());
}

// idle() zeroes a half-received line (a password, maybe) once the gap is
// over, with no further byte needed; before that it keeps it.
static void test_idle_wipes_partial_line() {
  const std::string pw = "password1";
  const std::string l = req(1, "ADD " + hex("lab") + " " + hex(pw));
  Rig rig;
  feedAll(rig.h, l.substr(0, l.size() - 6));  // up to the CRC
  rig.host.now += 999;
  rig.h.idle();
  TEST_ASSERT_TRUE(handlerHolds(rig.h, hex(pw)));
  rig.host.now += 1;
  rig.h.idle();
  TEST_ASSERT_FALSE(handlerHolds(rig.h, hex(pw)));
  // The rest of it is noise now; nothing was stored.
  TEST_ASSERT_EQUAL_STRING("", feedAll(rig.h, l.substr(l.size() - 6)).c_str());
  TEST_ASSERT_EQUAL_INT(3, static_cast<int>(rig.nets.list().size()));
  // idle() with no partial line, or a complete one handled: harmless.
  rig.host.now += 5000;
  rig.h.idle();
  TEST_ASSERT_TRUE(replyIs(feedAll(rig.h, req(2, "HELLO")), 2, "OK 1 1.0.0 XIAO 5"));
  rig.h.idle();
  TEST_ASSERT_TRUE(replyIs(feedAll(rig.h, req(3, "HELLO")), 3, "OK 1 1.0.0 XIAO 5"));
}

static void test_status_worst_case_fits() {
  Rig rig;
  memset(rig.host.st.ssid, 0xFF, kSsidMaxLen);
  rig.host.st.ssid[kSsidMaxLen] = 0;
  rig.host.st.utc = INT32_MAX;
  rig.host.st.last = INT32_MAX;
  rig.host.st.rssi = -2147483647 - 1;
  rig.host.st.state = SyncState::NoNetworks;
  rig.host.st.src = 'P';
  rig.host.st.wifi = WifiUse::Scan;
  static const char ntp[] = "a234567890123456789012345678901234567890";  // 40
  rig.host.st.ntp = ntp;
  rig.host.st.pending = true;
  Rig locked("compiledpw");
  (void)locked;
  const std::string r = rig.send(req(0xFFFF, "STATUS"));
  TEST_ASSERT_TRUE_MESSAGE(r.find("TS1 FFFF OK 1 2147483647 2147483647 NONETS SCAN SET P -2147483648 ") == 0,
                           r.c_str());
  TEST_ASSERT_TRUE(r.find(ntp) != std::string::npos);
  TEST_ASSERT_TRUE(r.size() <= kMaxReplyLine);
  Frame f;
  TEST_ASSERT_TRUE(parseLine(r.data(), r.size() - 1, kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
  TEST_ASSERT_EQUAL_UINT32(12, f.fields);
}

static void test_status_field_rules() {
  Rig rig;
  rig.host.st.ntp = "a2345678901234567890123456789012345678901";  // 41: too long
  TEST_ASSERT_TRUE(rig.send(req(1, "STATUS")).find(" ? 0 0*") != std::string::npos);
  rig.host.st.ntp = "time server";
  TEST_ASSERT_TRUE(rig.send(req(2, "STATUS")).find(" ? 0 0*") != std::string::npos);
  rig.host.st.ntp = "";
  TEST_ASSERT_TRUE(rig.send(req(3, "STATUS")).find(" - 0 0*") != std::string::npos);
  rig.host.st.ntp = nullptr;
  TEST_ASSERT_TRUE(rig.send(req(4, "STATUS")).find(" - 0 0*") != std::string::npos);
  // Not synced: utc 0, whatever the host says; no network: "-" and rssi 0.
  rig.host.st.synced = false;
  rig.host.st.src = '-';
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "STATUS")), 5, "OK 0 0 1764999000 DONE OFF SET - 0 - - 0 0"));
  rig.host.st.src = 'X';
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "STATUS")), 6, "OK 0 0 1764999000 DONE OFF SET - 0 - - 0 0"));
  rig.host.st.src = 'P';
  rig.host.st.ssid[0] = 0;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "STATUS")), 7, "OK 0 0 1764999000 DONE OFF SET - 0 - - 0 0"));
  rig.host.now += 2000;
  rig.host.st.pending = true;
  rig.host.st.state = SyncState::GaveUp;
  TEST_ASSERT_TRUE(rig.send(req(8, "STATUS")).find(" GAVEUP ") != std::string::npos);
  rig.host.st.state = SyncState::Idle;
  TEST_ASSERT_TRUE(rig.send(req(9, "STATUS")).find(" IDLE ") != std::string::npos);
  rig.host.st.state = SyncState::WaitNtp;
  const std::string r = rig.send(req(10, "STATUS"));
  TEST_ASSERT_TRUE(r.find(" NTP ") != std::string::npos);
  TEST_ASSERT_TRUE(r.find(" 0 1*") != std::string::npos);
}

static void test_portal_password_states() {
  Rig compiled("compiledpw");
  TEST_ASSERT_TRUE(compiled.send(req(1, "STATUS")).find(" COMPILED ") != std::string::npos);
  TEST_ASSERT_TRUE(replyIs(compiled.send(req(2, "PPWSET " + hex("abcdefgh"))), 2, "ER FIXED"));
  compiled.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(compiled.send(req(3, "PPWCLR")), 3, "ER FIXED"));
  TEST_ASSERT_TRUE(compiled.store.pw == "portalpass1");
  Rig locked;
  locked.store.pw = "short";  // invalid in flash: the portal refuses
  locked.nets.load();
  TEST_ASSERT_TRUE(locked.send(req(4, "STATUS")).find(" LOCKED ") != std::string::npos);
  TEST_ASSERT_TRUE(replyIs(locked.send(req(5, "PPWSET " + hex("abcdefgh"))), 5, "OK"));
  TEST_ASSERT_TRUE(locked.send(req(6, "STATUS")).find(" SET ") != std::string::npos);
  TEST_ASSERT_TRUE(locked.store.pw == "abcdefgh");
  // 63 characters fit, 64 don't.
  Rig r;
  TEST_ASSERT_TRUE(replyIs(r.send(req(7, "PPWSET " + hex(std::string(63, 'p')))), 7, "OK"));
  r.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(r.send(req(8, "PPWSET " + hex(std::string(64, 'p')))), 8, "ER PPWLEN"));
  r.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(r.send(req(9, "PPWSET " + hex(std::string("abcd\0efgh", 9)))), 9, "ER PPWCHARS"));
  r.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(r.send(req(10, "PPWSET -")), 10, "ER PPWLEN"));
  r.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(r.send(req(11, "PPWSET")), 11, "ER ARGS"));
}

static void test_store_failures() {
  Rig rig;
  rig.store.failWrites = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "ADD " + hex("lab") + " -")), 1, "ER STORE"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "FORGET 0 " + hex("cafe"))), 2, "ER STORE"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "PPWCLR")), 3, "ER STORE"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "WIPE ERASE")), 4, "ER STORE"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.listChanges - 1);  // only the wipe says "changed": its RAM list is empty
  // After a failed wipe nothing can be changed and the portal is locked.
  rig.store.failWrites = false;
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "ADD " + hex("lab") + " -")), 5, "ER UNAVAIL"));
  TEST_ASSERT_TRUE(rig.send(req(6, "STATUS")).find(" LOCKED ") != std::string::npos);
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "WIPE ERASE")), 7, "OK"));
  TEST_ASSERT_TRUE(rig.send(req(8, "STATUS")).find(" OPEN ") != std::string::npos);
}

static void test_list_changed_only_on_change() {
  Rig rig;
  int c = rig.host.listChanges;
  rig.send(req(1, "ADD " + hex("work") + " " + hex("workpassword")));  // SAME
  TEST_ASSERT_EQUAL_INT(c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(2, "UP 0 " + hex("cafe")));  // EDGE
  TEST_ASSERT_EQUAL_INT(c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(3, "ADD " + hex("lab") + " -"));
  TEST_ASSERT_EQUAL_INT(++c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(4, "DOWN 0 " + hex("cafe")));
  TEST_ASSERT_EQUAL_INT(++c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(5, "FORGET 0 " + hex("home")));
  TEST_ASSERT_EQUAL_INT(++c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(6, "PPWCLR"));
  TEST_ASSERT_EQUAL_INT(c, rig.host.listChanges);
  rig.host.now += 1000;
  rig.send(req(7, "WIPE ERASE"));
  TEST_ASSERT_EQUAL_INT(++c, rig.host.listChanges);
}

static void test_ssid_with_nul_never_matches() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "FORGET 2 " + hex(std::string("work\0x", 6)))), 1, "ER NOSUCH"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UP 2 " + hex(std::string("work\0", 5)))), 2, "ER NOSUCH"));
  TEST_ASSERT_EQUAL_UINT32(3, rig.nets.list().size());
  TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(2).ssid);
}

static void test_scan_results_and_limits() {
  Rig rig;
  rig.host.results.clear();
  for (int i = 0; i < 20; ++i) rig.host.add(("net" + std::to_string(i)).c_str(), -40 - i, i % 2 == 0);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "SCAN")), 1, "OK RUN"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "SCAN")), 2, "OK RUN"));  // already running
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "SCANR 0")), 3, "OK RUN"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "SCANR 15")), 4, "OK 16 15 -55 0 " + hex("net15")));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "SCANR 16")), 5, "OK 16"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "SCANR 65535")), 6, "OK 16"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "SCANR 65536")), 7, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "SCANR")), 8, "ER ARGS"));
  rig.host.now += 1000;
  rig.host.scan = ScanState::Failed;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(9, "SCANR 0")), 9, "ER SCAN"));
  rig.host.scanBusy = true;
  rig.host.scan = ScanState::None;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, "SCAN")), 10, "ER BUSY"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "SCAN X")), 11, "ER ARGS"));
}

class FailingScanHost : public FakeHost {
 public:
  ScanStart startScan() override { return ScanStart::Failed; }
};

static void test_scan_start_failure_and_sync_cases() {
  MemStore s;
  FailingScanHost host;
  NetworkManager n(s, nullptr);
  n.load();
  Handler h(host, n, nullptr, 0, kInfo);
  std::string out;
  for (unsigned char c : req(1, "SCAN")) {
    const size_t k = h.feed(c);
    if (k) out.assign(h.reply(), k);
  }
  TEST_ASSERT_TRUE(replyIs(out, 1, "ER SCAN"));
  Rig rig;
  rig.host.haveNetworks = false;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "SYNC")), 2, "ER NONETS"));
  rig.host.scan = ScanState::Running;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "SYNC")), 3, "ER BUSY"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "SYNC 1")), 4, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "STATUS 1")), 5, "ER ARGS"));
}

// ADD only stores and reports the change; waking a schedule parked in
// NONETS is the firmware's job (on listChanged()), not a second sync request
// from here.
static void test_add_leaves_sync_to_the_firmware() {
  const SyncState states[] = {SyncState::NoNetworks, SyncState::Idle, SyncState::Done, SyncState::GaveUp};
  for (SyncState st : states) {
    Rig r;
    r.host.st.state = st;
    TEST_ASSERT_TRUE(replyIs(r.send(req(1, "ADD " + hex("lab") + " -")), 1, "OK ADDED 3"));
    TEST_ASSERT_EQUAL_INT(1, r.host.listChanges);
    TEST_ASSERT_FALSE(r.host.syncRunning);
  }
}

// The wired link may open the setup portal (physical access, like the power
// trick or BOOT); a retry of a lost OK then meets the portal: ER PORTAL.
static void test_portal_open() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "PORTAL")), 1, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "PORTAL OPEN X")), 2, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "PORTAL open")), 3, "ER ARGS"));
  rig.host.portalDisabled = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "PORTAL OPEN")), 4, "ER NOPORTAL"));
  rig.host.portalDisabled = false;
  rig.host.scan = ScanState::Running;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "PORTAL OPEN")), 5, "ER BUSY"));
  rig.host.scan = ScanState::Done;
  TEST_ASSERT_EQUAL_INT(0, rig.host.portalOpens);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "PORTAL OPEN")), 6, "OK"));
  TEST_ASSERT_EQUAL_INT(1, rig.host.portalOpens);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "PORTAL OPEN")), 6, "ER PORTAL"));
  TEST_ASSERT_EQUAL_INT(1, rig.host.portalOpens);
  TEST_ASSERT_EQUAL_INT(0, rig.store.writes);
}

static void test_net_lists_with_no_builtin() {
  MemStore s;
  FakeHost host;
  NetworkManager n(s, nullptr);
  n.load();
  Handler h(host, n, nullptr, 3, kInfo);  // a null array counts as empty
  std::string out;
  for (unsigned char c : req(1, "NET 0")) {
    const size_t k = h.feed(c);
    if (k) out.assign(h.reply(), k);
  }
  TEST_ASSERT_TRUE(replyIs(out, 1, "ER RANGE"));
}

// Within a portal list two identical entries can't exist, but a secrets.h
// entry may repeat; the second is "unused". An open built-in (nullptr) is
// identical to an open portal entry ("").
static void test_net_used_flags() {
  MemStore s;
  FakeHost host;
  NetworkManager n(s, nullptr);
  n.load();
  n.addOrUpdate("hotspot", "");
  n.addOrUpdate("home", "otherpassword");
  const NetworkRef b[] = {{"home", "homepassword"}, {"hotspot", nullptr}, {"home", "homepassword"}};
  Handler h(host, n, b, 3, kInfo);
  auto send = [&](const std::string& l) {
    std::string out;
    for (unsigned char c : l) {
      const size_t k = h.feed(c);
      if (k) out.assign(h.reply(), k);
    }
    return out;
  };
  TEST_ASSERT_TRUE(replyIs(send(req(1, "NET 2")), 1, "OK 2 5 S 2 0 0 " + hex("home")));
  TEST_ASSERT_TRUE(replyIs(send(req(2, "NET 3")), 2, "OK 3 5 P 0 1 0 " + hex("hotspot")));
  TEST_ASSERT_TRUE(replyIs(send(req(3, "NET 4")), 3, "OK 4 5 P 1 0 1 " + hex("home")));
}

// The entry right above is compared too: a portal entry identical to the
// last secrets.h one is unused, with a password or open.
static void test_net_used_flag_right_above() {
  const struct {
    NetworkRef builtIn;
    const char* portalPass;
    int open;
  } kCases[] = {{{"Home", "password1"}, "password1", 0}, {{"Home", nullptr}, "", 1}};
  for (const auto& c : kCases) {
    MemStore s;
    FakeHost host;
    NetworkManager n(s, nullptr);
    n.load();
    TEST_ASSERT_TRUE(n.addOrUpdate("Home", c.portalPass) == NetResult::Added);
    Handler h(host, n, &c.builtIn, 1, kInfo);
    auto send = [&](const std::string& l) {
      std::string out;
      for (unsigned char ch : l) {
        const size_t k = h.feed(ch);
        if (k) out.assign(h.reply(), k);
      }
      return out;
    };
    const std::string flag = c.open ? "1" : "0";
    TEST_ASSERT_TRUE(replyIs(send(req(1, "NET 0")), 1, "OK 0 2 S 0 " + flag + " 1 " + hex("Home")));
    TEST_ASSERT_TRUE(replyIs(send(req(2, "NET 1")), 2, "OK 1 2 P 0 " + flag + " 0 " + hex("Home")));
  }
  // A different password right above: both used.
  MemStore s;
  FakeHost host;
  NetworkManager n(s, nullptr);
  n.load();
  n.addOrUpdate("Home", "password2");
  const NetworkRef b = {"Home", "password1"};
  Handler h(host, n, &b, 1, kInfo);
  std::string out;
  for (unsigned char ch : req(1, "NET 1")) {
    const size_t k = h.feed(ch);
    if (k) out.assign(h.reply(), k);
  }
  TEST_ASSERT_TRUE(replyIs(out, 1, "OK 1 2 P 0 0 1 " + hex("Home")));
}

// Random bytes, and random mutations of valid requests: never a crash (ASan,
// UBSan), never more than one reply per line, and every reply a valid frame
// of at most 200 bytes.
static void test_fuzz() {
  Rig rig;
  uint32_t seed = 12345;
  auto rnd = [&]() {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7FFF;
  };
  const std::vector<std::string> base = {req(1, "HELLO"), req(2, "NET 1"), req(3, "ADD " + hex("x") + " -"),
                                         req(4, "UP 1 " + hex("home")), req(5, "SCANR 0"), req(6, "WIPE ERASE"),
                                         req(7, "PPWSET " + hex("abcdefgh")), req(8, "UINFO"),
                                         req(9, "UBEGIN 1000 " + std::string(64, 'A')), req(10, "UDATA 0 AAAA"),
                                         req(11, "UEND"), req(12, "UAPPLY"), req(13, "UABORT"),
                                         req(14, "RETRY"), req(15, "RETRYSET 1 30 90")};
  int replies = 0;
  for (int iter = 0; iter < 20000; ++iter) {
    std::string l;
    if (iter % 3 == 0) {
      const size_t n = rnd() % 300;
      for (size_t i = 0; i < n; ++i) l += static_cast<char>(rnd() & 0xFF);
    } else {
      l = base[rnd() % base.size()];
      const int muts = 1 + rnd() % 3;
      for (int m = 0; m < muts && !l.empty(); ++m) {
        const size_t at = rnd() % l.size();
        switch (rnd() % 3) {
          case 0:
            l[at] = static_cast<char>(rnd() & 0xFF);
            break;
          case 1:
            l.erase(at, 1);
            break;
          default:
            l.insert(at, 1, static_cast<char>(rnd() & 0xFF));
        }
      }
    }
    for (unsigned char c : l) {
      const size_t n = rig.h.feed(c);
      if (n == 0) continue;
      ++replies;
      TEST_ASSERT_TRUE(n <= kMaxReplyLine);
      TEST_ASSERT_EQUAL_CHAR('\n', rig.h.reply()[n - 1]);
      Frame f;
      TEST_ASSERT_TRUE(parseLine(rig.h.reply(), n - 1, kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
    }
    rig.host.now += 150;
  }
  TEST_ASSERT_TRUE(replies > 100);
}

static void test_reply_builder_never_writes_a_bad_line() {
  ReplyBuilder b;
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());  // no begin()
  b.begin(1, "OK");
  b.field("has space");
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.field("star*");
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.field("");
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.field(nullptr);
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.field("tab\tx");
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  for (int i = 0; i < 13; ++i) b.field("1");
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  for (int i = 0; i < 12; ++i) b.field("1");
  TEST_ASSERT_TRUE(b.finish() > 0);
  // Length: 200 with the LF is the limit.
  b.begin(1, "OK");  // "TS1 0001 OK" = 11
  b.field(std::string(128, 'a').c_str());  // +129 = 140
  b.field(std::string(54, 'b').c_str());   // +55 = 195; "*XXXX\n" = 6 -> 201
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.field(std::string(128, 'a').c_str());
  b.field(std::string(53, 'b').c_str());  // 194 + 6 = 200
  TEST_ASSERT_EQUAL_UINT32(200, b.finish());
  b.begin(1, "OK");
  b.field(std::string(129, 'a').c_str());
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  b.begin(1, "OK");
  b.text(reinterpret_cast<const uint8_t*>("x"), 65);  // 130 hex digits
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
  // A second finish() without begin() fails.
  b.begin(1, "OK");
  TEST_ASSERT_TRUE(b.finish() > 0);
  TEST_ASSERT_EQUAL_UINT32(0, b.finish());
}

static void test_encode_text_caps() {
  char out[5];
  const uint8_t two[2] = {0xAB, 0x01};
  TEST_ASSERT_EQUAL_UINT32(4, encodeText(two, 2, out, 5));
  TEST_ASSERT_EQUAL_STRING("AB01", out);
  TEST_ASSERT_EQUAL_UINT32(0, encodeText(two, 2, out, 4));
  TEST_ASSERT_EQUAL_UINT32(1, encodeText(two, 0, out, 2));
  TEST_ASSERT_EQUAL_UINT32(0, encodeText(two, 0, out, 1));
  uint8_t back[1];
  size_t len = 0;
  TEST_ASSERT_FALSE(decodeText("AB01", 4, back, 1, &len));  // over cap
  TEST_ASSERT_TRUE(decodeText("AB", 2, back, 1, &len));
  TEST_ASSERT_EQUAL_HEX8(0xAB, back[0]);
}

// Parser bounds the vectors don't pin down byte for byte.
static void test_parse_bounds() {
  Frame f;
  // DEL (0x7F) is not a field byte, nor is a space inside one (that splits it).
  std::string body = "TS1 0001 OK a\x7F";
  char tail[8];
  snprintf(tail, sizeof tail, "*%04X", crc16(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
  std::string l = body + tail;
  TEST_ASSERT_TRUE(parseLine(l.data(), l.size(), kMaxReplyLine, kMaxReplyFields, f) == Parse::BadFormat);
  // maxLine counts the LF: a line of maxLine - 1 bytes is fine, maxLine bytes is noise.
  ReplyBuilder b;
  b.begin(1, "OK");
  b.field(std::string(128, 'a').c_str());
  b.field(std::string(53, 'b').c_str());
  const size_t n = b.finish();
  TEST_ASSERT_EQUAL_UINT32(kMaxReplyLine, n);
  TEST_ASSERT_TRUE(parseLine(b.data(), n - 1, kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
  TEST_ASSERT_TRUE(parseLine(b.data(), n - 1, kMaxReplyLine - 1, kMaxReplyFields, f) == Parse::Ignore);
  // Requests: 4 fields at most.
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "HELLO 1 2 3 4")), 1, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "HELLO 1 2 3 4 5")), 2, "ER FORMAT"));
}

// The longest flash write is kept (a faster one doesn't lower it), and
// clamped to int32 in STATUS.
static void test_flash_longest_kept_and_clamped() {
  struct ClockStore : public MemStore {
    FakeHost* h = nullptr;
    uint32_t cost = 0;
    bool saveList(const uint8_t* b, size_t n) override {
      h->now += cost;
      return MemStore::saveList(b, n);
    }
  } st;
  FakeHost host;
  st.h = &host;
  NetworkManager nets(st, nullptr);
  nets.load();
  Handler h(host, nets, nullptr, 0, kInfo);
  auto send = [&](const std::string& l) {
    std::string out;
    for (unsigned char c : l) {
      const size_t k = h.feed(c);
      if (k) out.assign(h.reply(), k);
    }
    return out;
  };
  st.cost = 90;
  TEST_ASSERT_TRUE(replyIs(send(req(1, "ADD " + hex("a") + " -")), 1, "OK ADDED 0"));
  host.now += 1000;
  st.cost = 5;
  TEST_ASSERT_TRUE(replyIs(send(req(2, "ADD " + hex("b") + " -")), 2, "OK ADDED 1"));
  TEST_ASSERT_EQUAL_UINT32(90, h.longestFlashMs());
  host.now += 1000;
  st.cost = 0x80000005u;
  TEST_ASSERT_TRUE(replyIs(send(req(3, "ADD " + hex("c") + " -")), 3, "OK ADDED 2"));
  TEST_ASSERT_EQUAL_UINT32(0x80000005u, h.longestFlashMs());
  const std::string s = send(req(4, "STATUS"));
  TEST_ASSERT_TRUE_MESSAGE(s.find(" 2147483647 0*") != std::string::npos, s.c_str());
}

// RFC 4648 §10 and the strict rules: canonical only, padding only at the
// end, the length a multiple of 4, nothing past cap.
static void test_base64() {
  const char* const kVec[][2] = {{"", ""},         {"f", "Zg=="},         {"fo", "Zm8="},     {"foo", "Zm9v"},
                                 {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"}};
  for (const auto& v : kVec) {
    uint8_t out[16];
    size_t len = 99;
    TEST_ASSERT_TRUE_MESSAGE(decodeBase64(v[1], strlen(v[1]), out, sizeof out, &len), v[1]);
    TEST_ASSERT_EQUAL_UINT32(strlen(v[0]), len);
    if (len > 0) TEST_ASSERT_EQUAL_MEMORY(v[0], out, len);
    // Exactly enough room is enough; one byte less isn't.
    TEST_ASSERT_TRUE(decodeBase64(v[1], strlen(v[1]), out, strlen(v[0]), &len));
    if (len > 0) {
      len = 99;
      TEST_ASSERT_FALSE(decodeBase64(v[1], strlen(v[1]), out, strlen(v[0]) - 1, &len));
      TEST_ASSERT_EQUAL_UINT32(0, len);
    }
  }
  const char* const kBad[] = {"Zg",       "Zg=",      "Zm9vY",    "Zm9vYg=",  "Zm9vYg===", "Z===",     "====",
                              "=Zm9",     "Zm=v",     "Zg==Zg==", "Zm8=Zm9v", "Zm9-",      "Zm9_",     "Zm9 ",
                              "Zm9.",     "Zh==",     "Zm9=",     "Zm-=",     "Zg=a",      "AB=\x00", "Zm9vYh=="};
  for (const char* b : kBad) {
    // An exact-size heap copy: a read past its end is caught (ASan).
    const size_t n = strlen(b);
    char* p = static_cast<char*>(malloc(n ? n : 1));
    memcpy(p, b, n);
    uint8_t out[16];
    size_t len = 99;
    TEST_ASSERT_FALSE_MESSAGE(decodeBase64(p, n, out, sizeof out, &len), b);
    TEST_ASSERT_EQUAL_UINT32(0, len);
    free(p);
  }
  // A NUL inside the field is not a digit.
  uint8_t out[160];
  size_t len = 0;
  TEST_ASSERT_FALSE(decodeBase64("Zm\0v", 4, out, sizeof out, &len));
  // Every byte value, at every position of a group: encoded here, decoded there.
  static const char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (int pos = 0; pos < 3; ++pos) {
    for (int v = 0; v < 256; ++v) {
      for (int n = pos + 1; n <= 3; ++n) {
        uint8_t in[3] = {0x5A, 0xA5, 0x3C};
        in[pos] = static_cast<uint8_t>(v);
        const uint32_t g = (static_cast<uint32_t>(in[0]) << 16) | (n > 1 ? in[1] << 8 : 0) | (n > 2 ? in[2] : 0);
        char e[5] = {kAlpha[(g >> 18) & 63], kAlpha[(g >> 12) & 63], n > 1 ? kAlpha[(g >> 6) & 63] : '=',
                     n > 2 ? kAlpha[g & 63] : '=', 0};
        TEST_ASSERT_TRUE_MESSAGE(decodeBase64(e, 4, out, 3, &len), e);
        TEST_ASSERT_EQUAL_UINT32(n, len);
        TEST_ASSERT_EQUAL_MEMORY(in, out, n);
      }
    }
  }
  // Non-canonical: any non-zero unused bit is refused, every canonical form taken.
  for (int a = 0; a < 64; ++a) {
    for (int b = 0; b < 64; ++b) {
      const char e2[5] = {kAlpha[a], kAlpha[b], '=', '=', 0};
      TEST_ASSERT_EQUAL((b & 15) == 0, decodeBase64(e2, 4, out, 3, &len));
      const char e3[5] = {kAlpha[a], kAlpha[a ^ b], kAlpha[b], '=', 0};
      TEST_ASSERT_EQUAL((b & 3) == 0, decodeBase64(e3, 4, out, 3, &len));
    }
  }
  // A whole chunk: 156 bytes = 208 characters, no padding.
  std::string chunk;
  for (int i = 0; i < 52; ++i) chunk += "AAEC";
  TEST_ASSERT_TRUE(decodeBase64(chunk.data(), chunk.size(), out, 156, &len));
  TEST_ASSERT_EQUAL_UINT32(156, len);
  TEST_ASSERT_EQUAL_HEX8(0x02, out[155]);
  TEST_ASSERT_FALSE(decodeBase64(chunk.data(), chunk.size(), out, 155, &len));
}

// Only UDATA's data field (field 1 of a request whose word is exactly
// UDATA) may be longer than 128 bytes: up to 208.
static void test_parse_udata_field() {
  auto line = [](const std::string& body) {
    char tail[8];
    const std::string b = "TS1 0001 " + body;
    snprintf(tail, sizeof tail, "*%04X", crc16(reinterpret_cast<const uint8_t*>(b.data()), b.size()));
    return b + tail;
  };
  auto parse = [](const std::string& l, size_t maxLine, size_t maxFields) {
    Frame f;
    return parseLine(l.data(), l.size(), maxLine, maxFields, f);
  };
  const std::string f128(128, 'A'), f129(129, 'A'), f208(208, 'A'), f209(209, 'A');
  const size_t L = kMaxRequestLine, F = kMaxRequestFields;
  TEST_ASSERT_TRUE(parse(line("UDATA 9999 " + f208), L, F) == Parse::Ok);
  TEST_ASSERT_TRUE(parse(line("UDATA 0 " + f129), L, F) == Parse::Ok);
  TEST_ASSERT_TRUE(parse(line("UDATA 9999 " + f209), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UDATA " + f129 + " 0"), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UDATA 0 " + f128 + " " + f129), 400, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UDATA 0 1 " + f129), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UDATAX 0 " + f129), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UDAT 0 " + f129), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("XDATA 0 " + f129), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("UBEGIN 0 " + f129), L, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("ADD " + f128 + " " + f128), 400, F) == Parse::Ok);
  TEST_ASSERT_TRUE(parse(line("ADD " + f128 + " " + f129), 400, F) == Parse::BadFormat);
  TEST_ASSERT_TRUE(parse(line("OK 0 " + f129), 400, kMaxReplyFields) == Parse::BadFormat);
  // The longest UDATA line, 234 bytes with its LF, fits a request.
  const std::string longest = line("UDATA 9999 " + f208);
  TEST_ASSERT_EQUAL_UINT32(233, longest.size());
  Frame f;
  TEST_ASSERT_TRUE(parseLine(longest.data(), longest.size(), L, F, f) == Parse::Ok);
  TEST_ASSERT_EQUAL_UINT32(208, f.fieldLen[1]);
}

static void test_decode_int_ranges() {
  int32_t v = 0;
  TEST_ASSERT_TRUE(decodeInt("65535", 5, 0, 65535, &v));
  TEST_ASSERT_FALSE(decodeInt("65536", 5, 0, 65535, &v));
  TEST_ASSERT_FALSE(decodeInt("-1", 2, 0, 65535, &v));
  TEST_ASSERT_FALSE(decodeInt("12345678901", 11, INT32_MIN, INT32_MAX, &v));
  TEST_ASSERT_FALSE(decodeInt("-", 1, INT32_MIN, INT32_MAX, &v));
  TEST_ASSERT_FALSE(decodeInt("9999999999", 10, INT32_MIN, INT32_MAX, &v));
}

// ------------------------------------------------------- firmware update --

static std::string b64(const uint8_t* d, size_t n) {
  static const char kA[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t g = (static_cast<uint32_t>(d[i]) << 16) | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
    o += kA[(g >> 18) & 63];
    o += kA[(g >> 12) & 63];
    o += i + 1 < n ? kA[(g >> 6) & 63] : '=';
    o += i + 2 < n ? kA[g & 63] : '=';
  }
  return o;
}

// An app image of size bytes with a valid head (§7.1) and its SHA-256 appended.
static std::vector<uint8_t> appImage(uint32_t size, const char* desc = "TSYNC-IMAGE 1 XIAO NMEA 1.1.0") {
  std::vector<uint8_t> b(size);
  for (uint32_t i = 0; i < size; ++i) b[i] = static_cast<uint8_t>(i * 13 + (i >> 9));
  memset(b.data(), 0, image::kHeadLen);
  const uint8_t head[] = {0xE9, 5};
  memcpy(b.data(), head, 2);
  b[12] = 5;
  b[23] = 1;
  const uint8_t seg[] = {0x20, 0x00, 0x0B, 0x3C, 0xA8, 0xC3, 0x02, 0x00, 0x32, 0x54, 0xCD, 0xAB};
  memcpy(&b[24], seg, sizeof seg);
  memcpy(&b[image::kDescOffset], desc, strlen(desc));
  Sha256 h;
  h.update(b.data(), size - 32);
  h.finish(&b[size - 32]);
  return b;
}

static std::string shaHex(const std::vector<uint8_t>& img) {
  char out[65];
  encodeText(img.data() + img.size() - 32, 32, out, sizeof out);
  return out;
}

static std::string udata(const std::vector<uint8_t>& img, uint32_t seq) {
  const size_t off = update::kChunk * seq;
  const size_t n = img.size() - off < update::kChunk ? img.size() - off : update::kChunk;
  return "UDATA " + std::to_string(seq) + " " + b64(img.data() + off, n);
}

static void test_uinfo() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UINFO")), 1, "OK 1.0.0 XIAO NMEA 1310720 - IDLE"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UINFO 1")), 2, "ER ARGS"));
  rig.host.boot = "NEW";
  rig.flash.cap = 0xFFFFFFFF;  // capped at what UBEGIN takes: 9999 chunks of 156
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UINFO")), 3, "OK 1.0.0 XIAO NMEA 1559844 NEW IDLE"));
  const std::string sha64(64, 'A');
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN 1559845 " + sha64)), 3, "ER SIZE 1559844"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN 1559844 " + sha64)), 3, "OK 156 9999"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UABORT")), 3, "OK"));
  rig.host.now += 1000;
  rig.host.boot = "RB";
  rig.flash.cap = 0;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UINFO")), 4, "OK 1.0.0 XIAO NMEA 0 RB IDLE"));
  rig.host.boot = "bad field";  // a host bug: never a bad line
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "UINFO")), 5, "ER INTERNAL"));
  // No flash at all, and a LinkInfo without a variant (NMEA: CRSF has no link).
  MemStore s;
  FakeHost host;
  NetworkManager n(s, nullptr);
  n.load();
  const LinkInfo old = {"0.9", "SUPERMINI", nullptr};
  Handler h(host, n, nullptr, 0, old);
  TEST_ASSERT_TRUE(replyIs(feedAll(h, req(6, "UINFO")), 6, "OK 0.9 SUPERMINI NMEA 0 - IDLE"));
  TEST_ASSERT_TRUE(replyIs(feedAll(h, req(7, "UBEGIN 1000 " + std::string(64, 'A'))), 7, "ER NOOTA"));
  TEST_ASSERT_FALSE(h.updating());
  // The longest UINFO fits a reply.
  const std::string fw(kMaxField, '~');
  const LinkInfo big = {fw.c_str(), "SUPERMINI", "NMEA"};
  FakeFlash fl;
  fl.cap = 0x7FFFFFFF;
  host.boot = "NEW";
  Handler h2(host, n, nullptr, 0, big, &fl);
  const std::string sha = std::string(64, 'A');
  host.now += 2000;
  TEST_ASSERT_TRUE(replyIs(feedAll(h2, req(8, "UBEGIN 1000 " + sha)), 8, "OK 156 7"));
  const std::string r = feedAll(h2, req(0xFFFF, "UINFO"));
  TEST_ASSERT_TRUE(replyIs(r, 0xFFFF, "OK " + fw + " SUPERMINI NMEA 1559844 NEW RECV"));
  TEST_ASSERT_TRUE(r.size() <= kMaxReplyLine);
}

static void test_ubegin() {
  Rig rig;
  const std::string sha(64, 'A');
  const char* bad[] = {"UBEGIN", "UBEGIN 1000", "UBEGIN 1000 AAAA", "UBEGIN 01000 AA", "UBEGIN -1 AA",
                       "UBEGIN 2147483648 AA", "UBEGIN X AA", "UBEGIN 1000 -"};
  for (const char* b : bad) {
    std::string l = b;
    if (l.size() > 7 && l.substr(l.size() - 3) == " AA") l = l.substr(0, l.size() - 2) + sha;
    TEST_ASSERT_TRUE_MESSAGE(replyIs(rig.send(req(1, l)), 1, "ER ARGS"), b);
    rig.host.now += 1000;
  }
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UBEGIN 1000 " + std::string(62, 'A'))), 2, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN 1000 " + std::string(66, 'A'))), 3, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UBEGIN 1000 " + std::string(64, 'a'))), 4, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "UBEGIN 1000 " + sha + " 1")), 5, "ER ARGS"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "UBEGIN 383 " + sha)), 6, "ER SIZE 1310720"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UBEGIN 1310721 " + sha)), 7, "ER SIZE 1310720"));
  TEST_ASSERT_EQUAL_INT(0, rig.flash.begins);
  // Wi-Fi in use (a sync window or a scan): BUSY, nothing started.
  rig.host.syncRunning = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "UBEGIN 1000 " + sha)), 8, "ER BUSY"));
  rig.host.syncRunning = false;
  rig.host.scan = ScanState::Running;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(9, "UBEGIN 1000 " + sha)), 9, "ER BUSY"));
  rig.host.scan = ScanState::None;
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_EQUAL_INT(0, rig.flash.begins);
  rig.host.now += 1000;
  rig.flash.failBegin = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, "UBEGIN 1000 " + sha)), 10, "ER FLASH"));
  TEST_ASSERT_FALSE(rig.h.updating());
  rig.flash.failBegin = false;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "UBEGIN 1310720 " + sha)), 11, "OK 156 8403"));
  TEST_ASSERT_TRUE(rig.h.updating());
  TEST_ASSERT_TRUE(replyIs(rig.send(req(12, "UBEGIN 384 " + sha)), 12, "OK 156 3"));
  // The same line again (a lost reply): executed again, not a cached reply.
  const int b = rig.flash.begins;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(12, "UBEGIN 384 " + sha)), 12, "OK 156 3"));
  TEST_ASSERT_EQUAL_INT(b + 1, rig.flash.begins);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(13, "UINFO")), 13, "OK 1.0.0 XIAO NMEA 1310720 - RECV"));
}

static void test_udata_errors() {
  Rig rig;
  const auto img = appImage(1000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, udata(img, 0))), 1, "ER NOSESS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UDATA 0 A")), 1, "ER NOSESS"));  // no session comes first
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UDATA 01 AAAA")), 1, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UBEGIN 1000 " + shaHex(img))), 2, "OK 156 7"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, udata(img, 0) + " X")), 2, "ER ARGS"));
  const char* bad[] = {"UDATA", "UDATA 0", "UDATA -1 AAAA", "UDATA 01 AAAA", "UDATA X AAAA", "UDATA 0 AAA",
                       "UDATA 0 AA=A", "UDATA 0 AB==", "UDATA 0 AAAA AAAA", "UDATA 7 AAAA", "UDATA 0 AAAA",
                       "UDATA 2147483648 AAAA"};
  for (const char* b : bad) TEST_ASSERT_TRUE_MESSAGE(replyIs(rig.send(req(3, b)), 3, "ER ARGS"), b);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, udata(img, 1))), 4, "ER GAP 0"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, udata(img, 0))), 5, "OK 1"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, udata(img, 0))), 5, "OK 1"));  // a repeat
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, udata(img, 6))), 6, "ER GAP 1"));
  // The last chunk is short: a full-length one there is wrong.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UDATA 1 " + b64(img.data(), 155))), 7, "ER ARGS"));
  TEST_ASSERT_TRUE(rig.h.updating());
  // A wrong board: IMAGE BOARD at chunk 2, nothing written, session over.
  const auto other = appImage(1000, "TSYNC-IMAGE 1 SUPERMINI NMEA 1.1.0");
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "UBEGIN 1000 " + shaHex(other))), 8, "OK 156 7"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(9, udata(other, 0))), 9, "OK 1"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, udata(other, 1))), 10, "OK 2"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, udata(other, 2))), 11, "ER IMAGE BOARD"));
  TEST_ASSERT_EQUAL_INT(0, rig.flash.writes);
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_TRUE(replyIs(rig.send(req(12, udata(other, 3))), 12, "ER NOSESS"));
  const auto crsf = appImage(1000, "TSYNC-IMAGE 1 XIAO CRSF 1.1.0");
  TEST_ASSERT_TRUE(replyIs(rig.send(req(13, "UBEGIN 1000 " + shaHex(crsf))), 13, "OK 156 7"));
  for (uint32_t k = 0; k < 2; ++k) rig.send(req(14, udata(crsf, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(15, udata(crsf, 2))), 15, "ER IMAGE VARIANT"));
  // A failed sector write: FLASH, session over.
  rig.host.now += 2000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(16, "UBEGIN 1000 " + shaHex(img))), 16, "OK 156 7"));
  rig.flash.failWrite = true;
  for (uint32_t k = 0; k < 6; ++k) rig.send(req(17, udata(img, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(18, udata(img, 6))), 18, "ER FLASH"));
  TEST_ASSERT_FALSE(rig.h.updating());
}

static void test_uend_uapply() {
  Rig rig;
  const auto img = appImage(1000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UEND")), 1, "ER NOSESS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UAPPLY")), 2, "ER NOSESS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN 1000 " + shaHex(img))), 3, "OK 156 7"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UEND 1")), 4, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "UAPPLY 1")), 5, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "UEND")), 6, "ER GAP 0"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UAPPLY")), 7, "ER STATE"));
  for (uint32_t k = 0; k < 3; ++k) rig.send(req(8, udata(img, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(9, "UEND")), 9, "ER GAP 3"));
  for (uint32_t k = 3; k < 7; ++k) rig.send(req(10, udata(img, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "UEND")), 11, "OK"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(12, "UEND")), 12, "OK"));
  rig.host.now += 1000;  // ten requests (not UDATA) so far
  TEST_ASSERT_TRUE(replyIs(rig.send(req(13, "UINFO")), 13, "OK 1.0.0 XIAO NMEA 1310720 - READY"));
  TEST_ASSERT_EQUAL_INT(1, rig.flash.finishes);
  TEST_ASSERT_EQUAL_INT(0, rig.host.restarts);
  rig.flash.failActivate = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(14, "UAPPLY")), 14, "ER STORE"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.restarts);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(15, "UAPPLY")), 15, "ER NOSESS"));
  // Hash and verify failures.
  rig.host.now += 2000;
  std::string wrong = shaHex(img);
  wrong[0] = wrong[0] == '0' ? '1' : '0';
  TEST_ASSERT_TRUE(replyIs(rig.send(req(16, "UBEGIN 1000 " + wrong)), 16, "OK 156 7"));
  for (uint32_t k = 0; k < 7; ++k) rig.send(req(17, udata(img, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(18, "UEND")), 18, "ER HASH"));
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_TRUE(replyIs(rig.send(req(19, "UBEGIN 1000 " + shaHex(img))), 19, "OK 156 7"));
  for (uint32_t k = 0; k < 7; ++k) rig.send(req(20, udata(img, k)));
  rig.flash.failFinish = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(21, "UEND")), 21, "ER VERIFY"));
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_EQUAL_INT(0, rig.host.restarts);
}

static void test_uabort() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UABORT")), 1, "OK"));
  TEST_ASSERT_EQUAL_INT(0, rig.flash.aborts);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UABORT X")), 2, "ER ARGS"));
  const auto img = appImage(5000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN 5000 " + shaHex(img))), 3, "OK 156 33"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UABORT X")), 4, "ER ARGS"));
  TEST_ASSERT_TRUE(rig.h.updating());
  for (uint32_t k = 0; k < 30; ++k) rig.send(req(5, udata(img, k)));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "UABORT")), 6, "OK"));
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_EQUAL_INT(1, rig.flash.aborts);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UABORT")), 7, "OK"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, udata(img, 30))), 8, "ER NOSESS"));
  TEST_ASSERT_EQUAL_INT(0, rig.flash.activates);
}

// The whole update through feed(), byte by byte, as the radio sends it.
static void test_full_update() {
  for (uint32_t size : {384u, 4097u, 159744u, 200001u}) {
    Rig rig;
    rig.flash.writeMs = 37;  // erase + program, per sector
    const auto img = appImage(size);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "HELLO")), 1, "OK 1 1.0.0 XIAO 5"));
    TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UINFO")), 2, "OK 1.0.0 XIAO NMEA 1310720 - IDLE"));
    const uint32_t count = update::Session::chunkCount(size);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "UBEGIN " + std::to_string(size) + " " + shaHex(img))), 3,
                             "OK 156 " + std::to_string(count)));
    uint16_t id = 4;
    for (uint32_t k = 0; k < count; ++k, ++id) {
      const std::string l = req(id, udata(img, k));
      TEST_ASSERT_TRUE(l.size() <= kMaxRequestLine);
      TEST_ASSERT_TRUE(replyIs(rig.send(l), id, "OK " + std::to_string(k + 1)));
      rig.host.now += 25;  // ~40 a second: never rate-limited
    }
    TEST_ASSERT_EQUAL_UINT32(size, rig.flash.data.size());
    TEST_ASSERT_EQUAL_MEMORY(img.data(), rig.flash.data.data(), size);
    // Each chunk that wrote flash was timed; the longest is in STATUS.
    TEST_ASSERT_TRUE(rig.host.tookLog.size() >= 1);
    TEST_ASSERT_EQUAL_UINT32(rig.flash.writes > static_cast<int>(rig.host.tookLog.size()) ? 74 : 37,
                             rig.h.longestFlashMs());
    for (uint32_t ms : rig.host.tookLog) TEST_ASSERT_TRUE(ms == 37 || ms == 74);
    TEST_ASSERT_EQUAL_INT(0, rig.host.flashCalls);  // the NMEA alignment is the Flash's own job
    TEST_ASSERT_EQUAL_INT(0, rig.host.restarts);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(id, "UEND")), id, "OK"));
    ++id;
    TEST_ASSERT_EQUAL_INT(0, rig.host.restarts);
    TEST_ASSERT_EQUAL_INT(0, rig.flash.activates);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(id, "UAPPLY")), id, "OK"));
    TEST_ASSERT_EQUAL_INT(1, rig.host.restarts);
    TEST_ASSERT_EQUAL_INT(1, rig.flash.activates);
    TEST_ASSERT_FALSE(rig.h.updating());
    // A re-sent UAPPLY (it would reach the restarted ESP32): NOSESS.
    TEST_ASSERT_TRUE(replyIs(rig.send(req(id, "UAPPLY")), id, "ER NOSESS"));
    TEST_ASSERT_EQUAL_INT(1, rig.host.restarts);
  }
}

// UDATA neither counts towards the rate limit nor gets ER RATE; everything
// else still does.
static void test_udata_rate_exempt() {
  Rig rig;
  const auto img = appImage(10000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UBEGIN 10000 " + shaHex(img))), 1, "OK 156 65"));
  for (uint32_t k = 0; k < 50; ++k) {
    TEST_ASSERT_TRUE(replyIs(rig.send(req(static_cast<uint16_t>(2 + k), udata(img, k))), 2 + k,
                             "OK " + std::to_string(k + 1)));
  }
  for (int i = 0; i < 9; ++i) TEST_ASSERT_TRUE(replyIs(rig.send(req(100, "UINFO")), 100,
                                                       "OK 1.0.0 XIAO NMEA 1310720 - RECV"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(101, "UINFO")), 101, "ER RATE"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(102, "UEND")), 102, "ER RATE"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(103, "HELLO")), 103, "ER RATE"));
  // UDATA still goes through while everything else is limited.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(104, udata(img, 50))), 104, "OK 51"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(105, udata(img, 52))), 105, "ER GAP 51"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(106, "UDATA 0 A")), 106, "ER ARGS"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(107, "UEND")), 107, "ER GAP 51"));
}

// While a session is open, the commands that would use Wi-Fi, write flash or
// open the portal get ER BUSY; reads and the update itself go on.
static void test_busy_during_update() {
  Rig rig;
  const auto img = appImage(1000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UBEGIN 1000 " + shaHex(img))), 1, "OK 156 7"));
  const std::vector<std::string> blocked = {"ADD " + hex("lab") + " -", "FORGET 0 " + hex("cafe"),
                                            "UP 2 " + hex("work"), "DOWN 0 " + hex("cafe"), "PPWSET " + hex("abcdefgh"),
                                            "PPWCLR", "WIPE ERASE", "RETRYSET 1 30 90", "SYNC", "SCAN", "PORTAL OPEN"};
  uint16_t id = 10;
  for (const auto& b : blocked) {
    rig.host.now += 1000;
    TEST_ASSERT_TRUE_MESSAGE(replyIs(rig.send(req(id, b)), id, "ER BUSY"), b.c_str());
    ++id;
  }
  TEST_ASSERT_EQUAL_INT(0, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(0, rig.host.listChanges);
  TEST_ASSERT_FALSE(rig.host.syncRunning);
  TEST_ASSERT_TRUE(rig.host.scan == ScanState::None);
  TEST_ASSERT_EQUAL_INT(0, rig.host.portalOpens);
  TEST_ASSERT_EQUAL_UINT32(3, rig.nets.list().size());
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(30, "HELLO")), 30, "OK 1 1.0.0 XIAO 5"));
  TEST_ASSERT_TRUE(rig.send(req(31, "STATUS")).find(" OK 1 ") != std::string::npos);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(32, "NET 0")), 32, "OK 0 5 S 0 0 1 " + hex("home")));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(33, "SCANR 0")), 33, "ER NOSCAN"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(34, "UINFO")), 34, "OK 1.0.0 XIAO NMEA 1310720 - RECV"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(35, "FOO")), 35, "ER UNKNOWN"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(37, "RETRY")), 37, "OK 0 30 90"));
  // A refused change was not executed: the same line after the session runs.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(36, "UABORT")), 36, "OK"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(10, blocked[0])), 10, "OK ADDED 3"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(19, "SCAN")), 19, "OK RUN"));
}

// The update commands are neither paced nor replayed, and a change just
// before UBEGIN doesn't hold it up.
static void test_update_not_paced() {
  Rig rig;
  const auto img = appImage(1000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "ADD " + hex("lab") + " -")), 1, "OK ADDED 3"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "UBEGIN 1000 " + shaHex(img))), 2, "OK 156 7"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, udata(img, 0))), 3, "OK 1"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UABORT")), 4, "OK"));
  // A repeat of the cached change is still answered from the cache (it was
  // executed before the session), even during one.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "UBEGIN 1000 " + shaHex(img))), 5, "OK 156 7"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "ADD " + hex("lab") + " -")), 1, "OK ADDED 3"));
  TEST_ASSERT_EQUAL_INT(1, rig.store.writes);
  // A new change during the session: BUSY, and the pacing clock untouched.
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "FORGET 3 " + hex("lab"))), 6, "ER BUSY"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "UABORT")), 7, "OK"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "FORGET 3 " + hex("lab"))), 6, "OK"));
}

// requestSeen() (a firmware on trial confirms itself) for every request that
// gets past the frame checks, the rate limit and the portal; never for noise
// or a refused line.
static void test_request_seen() {
  Rig rig;
  rig.send("noise\n");
  rig.send(badCrc(1));
  rig.send("TS1 0002  HELLO*" + std::string("0000") + "\n");
  std::string v2 = "TS2 0003 HELLO";
  char tail[8];
  snprintf(tail, sizeof tail, "*%04X\n", crc16(reinterpret_cast<const uint8_t*>(v2.data()), v2.size()));
  TEST_ASSERT_TRUE(replyIs(rig.send(v2 + tail), 3, "ER VERSION 1"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "HELLO  X")), 4, "ER FORMAT"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.seen);
  rig.host.portal = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "HELLO")), 5, "ER PORTAL"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.seen);
  rig.host.portal = false;
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "HELLO")), 6, "OK 1 1.0.0 XIAO 5"));
  TEST_ASSERT_EQUAL_INT(1, rig.host.seen);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "FOO")), 7, "ER UNKNOWN"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "NET 01")), 8, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(9, "UDATA 0 AAAA")), 9, "ER NOSESS"));
  TEST_ASSERT_EQUAL_INT(4, rig.host.seen);
  for (int i = 0; i < 10; ++i) rig.send(req(10, "HELLO"));
  TEST_ASSERT_EQUAL_INT(11, rig.host.seen);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "HELLO")), 11, "ER RATE"));
  TEST_ASSERT_EQUAL_INT(11, rig.host.seen);
}

// idle() ends a session after 15 s without an update request.
static void test_session_times_out() {
  Rig rig;
  const auto img = appImage(1000);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UBEGIN 1000 " + shaHex(img))), 1, "OK 156 7"));
  rig.host.now += update::kIdleMs - 1;
  rig.h.idle();
  TEST_ASSERT_TRUE(rig.h.updating());
  // Other requests don't keep it alive.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "HELLO")), 2, "OK 1 1.0.0 XIAO 5"));
  rig.host.now += 1;
  rig.h.idle();
  TEST_ASSERT_FALSE(rig.h.updating());
  TEST_ASSERT_EQUAL_INT(1, rig.flash.aborts);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, udata(img, 0))), 3, "ER NOSESS"));
  // UDATA does keep it alive.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "UBEGIN 1000 " + shaHex(img))), 4, "OK 156 7"));
  rig.host.now += update::kIdleMs - 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, udata(img, 0))), 5, "OK 1"));
  rig.host.now += update::kIdleMs - 1;
  rig.h.idle();
  TEST_ASSERT_TRUE(rig.h.updating());
}


// DIAG (docs/lua-link.md §4): every field as the host gives it, each word of
// each enum, and the worst case fits a reply line.
static void test_diag_fields() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "DIAG")), 1, "OK 2 RUN 2 3 1 2 1 -61 " + hex("home") + " JOIN PASS 15"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "DIAG X")), 2, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "DIAG 0")), 3, "ER ARGS"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "DIAG A B C D")), 4, "ER ARGS"));
  TEST_ASSERT_EQUAL_INT(1, rig.host.diagCalls);  // ER ARGS asks nothing
  memset(&rig.host.dg, 0, sizeof rig.host.dg);
  rig.host.dg.max = 2;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(5, "DIAG")), 5, "OK 0 - 0 2 0 0 0 0 - - - 0"));
  struct {
    DiagResult res;
    DiagFail fail;
    DiagWhy why;
    const char* words;
  } const kWords[] = {
      {DiagResult::Ok, DiagFail::Radio, DiagWhy::None, "OK RADIO -"},
      {DiagResult::Fail, DiagFail::NoneInRange, DiagWhy::None, "FAIL NONE -"},
      {DiagResult::Fail, DiagFail::Ntp, DiagWhy::None, "FAIL NTP -"},
      {DiagResult::Fail, DiagFail::Window, DiagWhy::None, "FAIL WINDOW -"},
      {DiagResult::Run, DiagFail::Join, DiagWhy::NoAp, "RUN JOIN NOAP"},
      {DiagResult::Run, DiagFail::Join, DiagWhy::Timeout, "RUN JOIN TIMEOUT"},
      {DiagResult::Run, DiagFail::Join, DiagWhy::Other, "RUN JOIN OTHER"},
  };
  uint16_t id = 10;
  for (const auto& w : kWords) {
    rig.host.now += 1000;
    rig.host.dg.res = w.res;
    rig.host.dg.fail = w.fail;
    rig.host.dg.why = w.why;
    const std::string r = rig.send(req(id, "DIAG"));
    const std::string words = w.words;
    const std::string res = words.substr(0, words.find(' '));
    const std::string rest = words.substr(words.find(' ') + 1);
    TEST_ASSERT_TRUE_MESSAGE(replyIs(r, id, "OK 0 " + res + " 0 2 0 0 0 0 - " + rest + " 0"), r.c_str());
    ++id;
  }
}

static void test_diag_worst_case_fits() {
  Rig rig;
  Diag& d = rig.host.dg;
  d.windows = 0xFFFFFFFFu;  // sent clamped
  d.res = DiagResult::Fail;
  d.att = d.max = d.cand = d.ncand = d.prio = 255;
  d.rssi = -2147483647 - 1;
  memset(d.ssid, 0xFF, kDiagSsidMax);  // a 32-byte SSID: Wi-Fi's limit
  d.ssid[kDiagSsidMax] = 0;
  d.fail = DiagFail::Window;
  d.why = DiagWhy::Timeout;
  d.code = 65535;
  const std::string r = rig.send(req(0xFFFF, "DIAG"));
  TEST_ASSERT_TRUE_MESSAGE(replyIs(r, 0xFFFF,
                                   "OK 2147483647 FAIL 255 255 255 255 255 -2147483648 " +
                                       std::string(64, 'F') + " WINDOW TIMEOUT 65535"),
                           r.c_str());
  TEST_ASSERT_TRUE(r.size() <= kMaxReplyLine);
  TEST_ASSERT_TRUE(replyFits("DIAG", r));
  Frame f;
  TEST_ASSERT_TRUE(parseLine(r.data(), r.size() - 1, kMaxReplyLine, kMaxReplyFields, f) == Parse::Ok);
  TEST_ASSERT_EQUAL_UINT32(12, f.fields);
  TEST_ASSERT_EQUAL_UINT32(kMaxReplyFields, f.fields);
  // An SSID the host left unterminated is cut at 32 bytes, never read past.
  memset(d.ssid, 'z', sizeof d.ssid);
  rig.host.now += 1000;
  const std::string r2 = rig.send(req(2, "DIAG"));
  TEST_ASSERT_TRUE_MESSAGE(r2.find(" " + hex(std::string(kDiagSsidMax, 'z')) + " ") != std::string::npos, r2.c_str());
}

// Read-only: allowed during an update session, refused (like everything)
// while the portal runs, rate-limited, and no part of the changing
// commands' replay cache or flash pacing.
static void test_diag_rules() {
  {
    Rig rig;
    const auto img = appImage(1000);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "UBEGIN 1000 " + shaHex(img))), 1, "OK 156 7"));
    TEST_ASSERT_TRUE(rig.h.updating());
    TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "DIAG")), 2, "OK 2 RUN 2 3 1 2 1 -61 " + hex("home") + " JOIN PASS 15"));
    TEST_ASSERT_TRUE(rig.h.updating());  // the session goes on
    TEST_ASSERT_TRUE(replyIs(rig.send(req(3, udata(img, 0))), 3, "OK 1"));
  }
  {
    Rig rig;
    rig.host.portal = true;
    TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "DIAG")), 1, "ER PORTAL"));
    TEST_ASSERT_EQUAL_INT(0, rig.host.diagCalls);
  }
  {
    Rig rig;
    for (int i = 0; i < 10; ++i) TEST_ASSERT_TRUE(rig.send(req(i, "DIAG")).find(" OK 2 RUN ") != std::string::npos);
    TEST_ASSERT_TRUE(replyIs(rig.send(req(10, "DIAG")), 10, "ER RATE"));
    TEST_ASSERT_EQUAL_INT(10, rig.host.diagCalls);
  }
  {
    // A change, a DIAG, then the change's retry: still its cached reply
    // (not executed again), and a DIAG right after a change isn't paced.
    Rig rig;
    const std::string up = req(7, "UP 2 " + hex("work"));
    TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "OK 1"));
    const int writes = rig.store.writes;
    TEST_ASSERT_TRUE(replyIs(rig.send(req(8, "DIAG")), 8, "OK 2 RUN 2 3 1 2 1 -61 " + hex("home") + " JOIN PASS 15"));
    rig.host.now += 600;
    TEST_ASSERT_TRUE(replyIs(rig.send(up), 7, "OK 1"));
    TEST_ASSERT_EQUAL_INT(writes, rig.store.writes);
    TEST_ASSERT_EQUAL_STRING("work", rig.nets.list().at(1).ssid);
    // A DIAG with the cached change's id is a DIAG all the same.
    TEST_ASSERT_TRUE(replyIs(rig.send(req(7, "DIAG")), 7, "OK 2 RUN 2 3 1 2 1 -61 " + hex("home") + " JOIN PASS 15"));
    // ...and doesn't make the next new change wait (no flash write).
    rig.host.now += 600;
    TEST_ASSERT_TRUE(replyIs(rig.send(req(9, "DIAG")), 9, "OK 2 RUN 2 3 1 2 1 -61 " + hex("home") + " JOIN PASS 15"));
    TEST_ASSERT_TRUE(replyIs(rig.send(req(11, "DOWN 1 " + hex("work"))), 11, "OK 2"));
    TEST_ASSERT_EQUAL_INT(2, rig.host.flashCalls);  // the two changes only
  }
}

// ------------------------------------------------------ RETRY, RETRYSET --

static void test_retry_set_and_read() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "RETRY")), 1, "OK 0 30 90"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.flashCalls);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "RETRYSET 1 5 150")), 2, "OK 1 5 150"));
  TEST_ASSERT_EQUAL_INT(1, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(1, rig.host.retryChanges);
  TEST_ASSERT_EQUAL_INT(1, rig.host.flashCalls);
  TEST_ASSERT_EQUAL_UINT32(1, rig.host.tookLog.size());
  TEST_ASSERT_EQUAL_INT(0, rig.host.listChanges);
  TEST_ASSERT_TRUE(rig.nets.lateRetry() == LateRetry(true, 5, 150));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "RETRY")), 3, "OK 1 5 150"));
  // The same again (a new request): OK, no write, the schedule isn't touched.
  rig.host.now += 6000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "RETRYSET 1 5 150")), 4, "OK 1 5 150"));
  TEST_ASSERT_EQUAL_INT(1, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(1, rig.host.retryChanges);
  // It survives a restart.
  NetworkManager again(rig.store, nullptr);
  again.load();
  TEST_ASSERT_TRUE(again.lateRetry() == LateRetry(true, 5, 150));
  // Never paced: at most 30 bytes.
  rig.host.now += 1000;
  rig.send(req(5, "RXWIN 16"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(6, "RETRYSET 1 240 150")), 6, "OK 1 240 150"));
  TEST_ASSERT_FALSE(rig.h.piecePending());
}

static void test_retry_set_refused() {
  Rig rig;
  const struct {
    const char* args;
    const char* reply;
  } kCases[] = {{"", "ER ARGS"},           {" 1", "ER ARGS"},          {" 1 30", "ER ARGS"},
                {" 1 30 90 0", "ER ARGS"}, {" 2 30 90", "ER ARGS"},    {" -1 30 90", "ER ARGS"},
                {" ON 30 90", "ER ARGS"},  {" 01 30 90", "ER ARGS"},   {" 1 030 90", "ER ARGS"},
                {" 1 30 9O", "ER ARGS"},   {" 1 -30 90", "ER ARGS"},   {" 1 30 -90", "ER ARGS"},
                {" 1 2147483648 90", "ER ARGS"},
                {" 1 0 90", "ER RANGE"},   {" 1 4 90", "ER RANGE"},    {" 1 241 90", "ER RANGE"},
                {" 1 30 29", "ER RANGE"},  {" 1 30 151", "ER RANGE"},  {" 0 4 90", "ER RANGE"},
                {" 1 261 90", "ER RANGE"}, {" 1 30 346", "ER RANGE"},  // 5 and 90 in a byte
                {" 1 2147483647 90", "ER RANGE"}};
  uint16_t id = 1;
  for (const auto& c : kCases) {
    rig.host.now += 1000;
    TEST_ASSERT_TRUE_MESSAGE(replyIs(rig.send(req(id, std::string("RETRYSET") + c.args)), id, c.reply), c.args);
    ++id;
  }
  TEST_ASSERT_TRUE(replyIs(rig.send(req(90, "RETRY 1")), 90, "ER ARGS"));
  TEST_ASSERT_TRUE(rig.nets.lateRetry() == LateRetry(false, 30, 90));
  TEST_ASSERT_EQUAL_INT(0, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(0, rig.host.flashCalls);
  TEST_ASSERT_EQUAL_INT(0, rig.host.retryChanges);
}

static void test_retry_set_paced_and_repeated() {
  Rig rig;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "RETRYSET 1 10 60")), 1, "OK 1 10 60"));
  rig.host.now += 499;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "RETRYSET 0 10 60")), 2, "ER WAIT"));
  TEST_ASSERT_TRUE(rig.nets.lateRetry().on);
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "RETRY")), 3, "OK 1 10 60"));  // reads aren't paced
  // A repeat gets its reply again, not executed again.
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "RETRYSET 1 10 60")), 1, "OK 1 10 60"));
  TEST_ASSERT_EQUAL_INT(1, rig.store.writes);
  TEST_ASSERT_EQUAL_INT(1, rig.host.flashCalls);
  rig.host.now += 1;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "RETRYSET 0 10 60")), 2, "OK 0 10 60"));
  TEST_ASSERT_EQUAL_INT(2, rig.host.retryChanges);
  // And so does the newer one.
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "RETRYSET 0 10 60")), 2, "OK 0 10 60"));
  TEST_ASSERT_EQUAL_INT(2, rig.store.writes);
}

static void test_retry_storage_failures() {
  Rig rig;
  rig.store.failWrites = true;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(1, "RETRYSET 1 10 60")), 1, "ER STORE"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "RETRY")), 2, "OK 0 30 90"));
  TEST_ASSERT_EQUAL_INT(0, rig.host.retryChanges);
  rig.store.failWrites = false;
  rig.store.retryReadError = true;
  rig.nets.load();
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "RETRYSET 1 10 60")), 3, "ER UNAVAIL"));
  TEST_ASSERT_TRUE(replyIs(rig.send(req(4, "RETRY")), 4, "OK 0 30 90"));
  TEST_ASSERT_EQUAL_INT(0, rig.store.writes);
}

static void test_retry_reset_by_wipe() {
  Rig rig;
  rig.send(req(1, "RETRYSET 1 10 60"));
  rig.host.now += 1000;
  TEST_ASSERT_TRUE(replyIs(rig.send(req(2, "WIPE ERASE")), 2, "OK"));
  TEST_ASSERT_EQUAL_INT(2, rig.host.retryChanges);  // the schedule hears of it
  TEST_ASSERT_TRUE(replyIs(rig.send(req(3, "RETRY")), 3, "OK 0 30 90"));
  TEST_ASSERT_FALSE(rig.store.hasRetry);
}

// The real schedule behind TIME and STATUS, wired as src/main.cpp does it:
// between late retries the state is GAVEUP and TIME says "still trying".
static void test_retry_time_age_with_the_schedule() {
  class NoNetHal : public SyncHal {
   public:
    uint32_t* now = nullptr;
    int scans = 0;
    uint32_t nowMs() override { return *now; }
    bool radioOn() override { return true; }
    uint8_t scan() override {
      ++scans;
      return 0;
    }
    void join(uint8_t) override {}
    bool connected() override { return false; }
    bool joinFailed() override { return false; }
    bool startNtp() override { return false; }
    uint32_t ntpSyncCount() override { return 0; }
    void radioOff() override {}
  } hal;
  class Host : public FakeHost {
   public:
    SyncMachine* m = nullptr;
    NetworkManager* nets = nullptr;
    void status(Status& s) override {
      FakeHost::status(s);
      s.synced = false;
      s.state = m->state();
    }
    void timeNow(TimeNow& t) override { t.gaveUp = !m->stillTrying(); }
    void lateRetryChanged() override {
      const LateRetry& r = nets->lateRetry();
      m->setLateRetry(r.on, r.minutes * 60000u, r.capS * 1000u);
    }
  } host;
  hal.now = &host.now;
  SyncMachine m(hal, SyncConfig{2, 30000, 30000, 30000, 150000, 0, 10000});
  MemStore store;
  NetworkManager nets(store, nullptr);
  nets.load();
  host.m = &m;
  host.nets = &nets;
  Handler h(host, nets, nullptr, 0, kInfo);
  uint16_t id = 0;
  auto ask = [&](const std::string& cmd) {
    host.now += 1000;
    std::string out;
    for (unsigned char c : req(++id, cmd)) {
      const size_t k = h.feed(c);
      if (k) out.assign(h.reply(), k);
    }
    return out;
  };
  // Two statements: ask() changes id, and a call's arguments have no fixed order.
  auto answers = [&](const char* cmd, const char* want) {
    const std::string out = ask(cmd);
    return replyIs(out, id, want);
  };
  auto run = [&](uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 20) {
      m.step();
      host.now += 20;
    }
  };
  m.begin(true);
  TEST_ASSERT_TRUE(answers("TIME", "OK 0 0"));
  run(60000);
  TEST_ASSERT_TRUE(ask("STATUS").find(" GAVEUP ") != std::string::npos);
  TEST_ASSERT_TRUE(answers("TIME", "OK 0 1"));
  TEST_ASSERT_TRUE(answers("RETRYSET 1 5 30", "OK 1 5 30"));
  TEST_ASSERT_TRUE(ask("STATUS").find(" GAVEUP ") != std::string::npos);
  TEST_ASSERT_TRUE(answers("TIME", "OK 0 0"));
  const int before = hal.scans;
  run(320000);
  TEST_ASSERT_EQUAL_INT(before + 1, hal.scans);
  TEST_ASSERT_TRUE(answers("TIME", "OK 0 0"));  // the next one is scheduled
  TEST_ASSERT_TRUE(answers("RETRYSET 0 5 30", "OK 0 5 30"));
  TEST_ASSERT_TRUE(answers("TIME", "OK 0 1"));
  run(700000);
  TEST_ASSERT_EQUAL_INT(before + 1, hal.scans);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_vectors_crc);
  RUN_TEST(test_vectors_hex);
  RUN_TEST(test_vectors_int);
  RUN_TEST(test_vectors_frame);
  RUN_TEST(test_vectors_reject);
  RUN_TEST(test_vectors_exchanges);
  RUN_TEST(test_vectors_decode_shapes);
  RUN_TEST(test_vectors_exchange_replies_fit);
  RUN_TEST(test_handler_may_send_sanity);
  RUN_TEST(test_vectors_resend_replies_fit);
  RUN_TEST(test_vectors_udatalost_never_sent);
  RUN_TEST(test_vectors_pace);
  RUN_TEST(test_vectors_every_kind_used);
  RUN_TEST(test_time_reads_the_clock_now);
  RUN_TEST(test_time_refresh);
  RUN_TEST(test_time_not_usable_is_zero);
  RUN_TEST(test_time_worst_case_fits);
  RUN_TEST(test_time_zero_says_trying_or_gave_up);
  RUN_TEST(test_time_rules);
  RUN_TEST(test_rxwin_values);
  RUN_TEST(test_pieces_idempotent_any_offset);
  RUN_TEST(test_reply_of_exactly_the_window_is_whole);
  RUN_TEST(test_pieces_expire_after_1s_without_plus);
  RUN_TEST(test_pieces_new_request_replaces);
  RUN_TEST(test_plus_lines_are_not_requests);
  RUN_TEST(test_paced_repeat_of_a_changing_request);
  RUN_TEST(test_short_replies_never_paced);
  RUN_TEST(test_stall_keeps_a_paced_reply);
  RUN_TEST(test_stall_sync_at_w24_one_plus);
  RUN_TEST(test_stall_resent_sync_answered_once);
  RUN_TEST(test_stall_copies_are_same_id_and_crc);
  RUN_TEST(test_whole_max_edge_on_a_paced_command);
  RUN_TEST(test_stall_drops_a_noise_head);
  RUN_TEST(test_stall_splits_a_line);
  RUN_TEST(test_stall_add_to_empty_list_resent);
  RUN_TEST(test_boot_backlog_deduped);
  RUN_TEST(test_held_status_copies_deduped);
  RUN_TEST(test_brief_hold_carries_nothing_over);
  RUN_TEST(test_stall_watch);
  RUN_TEST(test_held_reply_is_one_stall);
  RUN_TEST(test_reset_window);
  RUN_TEST(test_line_kinds);
  RUN_TEST(test_line_reader);
  RUN_TEST(test_line_reader_limits);
  RUN_TEST(test_line_reader_wipe);
  RUN_TEST(test_line_reader_partial);
  RUN_TEST(test_rate_limit);
  RUN_TEST(test_rate_limit_slides);
  RUN_TEST(test_rate_limit_counts_only_frames_let_through);
  RUN_TEST(test_write_pacing);
  RUN_TEST(test_flash_time_measured);
  RUN_TEST(test_repeat_is_not_executed_again);
  RUN_TEST(test_portal_answers_portal_only);
  RUN_TEST(test_password_never_echoed);
  RUN_TEST(test_secret_lines_wiped);
  RUN_TEST(test_partial_line_dropped_after_gap);
  RUN_TEST(test_idle_wipes_partial_line);
  RUN_TEST(test_status_worst_case_fits);
  RUN_TEST(test_status_field_rules);
  RUN_TEST(test_portal_password_states);
  RUN_TEST(test_store_failures);
  RUN_TEST(test_list_changed_only_on_change);
  RUN_TEST(test_ssid_with_nul_never_matches);
  RUN_TEST(test_scan_results_and_limits);
  RUN_TEST(test_scan_start_failure_and_sync_cases);
  RUN_TEST(test_add_leaves_sync_to_the_firmware);
  RUN_TEST(test_portal_open);
  RUN_TEST(test_net_lists_with_no_builtin);
  RUN_TEST(test_net_used_flags);
  RUN_TEST(test_net_used_flag_right_above);
  RUN_TEST(test_fuzz);
  RUN_TEST(test_reply_builder_never_writes_a_bad_line);
  RUN_TEST(test_encode_text_caps);
  RUN_TEST(test_decode_int_ranges);
  RUN_TEST(test_base64);
  RUN_TEST(test_parse_udata_field);
  RUN_TEST(test_uinfo);
  RUN_TEST(test_ubegin);
  RUN_TEST(test_udata_errors);
  RUN_TEST(test_uend_uapply);
  RUN_TEST(test_uabort);
  RUN_TEST(test_full_update);
  RUN_TEST(test_udata_rate_exempt);
  RUN_TEST(test_busy_during_update);
  RUN_TEST(test_update_not_paced);
  RUN_TEST(test_request_seen);
  RUN_TEST(test_session_times_out);
  RUN_TEST(test_parse_bounds);
  RUN_TEST(test_flash_longest_kept_and_clamped);
  RUN_TEST(test_diag_fields);
  RUN_TEST(test_diag_worst_case_fits);
  RUN_TEST(test_diag_rules);
  RUN_TEST(test_add_64_hex_key_any_case);
  RUN_TEST(test_retry_set_and_read);
  RUN_TEST(test_retry_set_refused);
  RUN_TEST(test_retry_set_paced_and_repeated);
  RUN_TEST(test_retry_storage_failures);
  RUN_TEST(test_retry_reset_by_wipe);
  RUN_TEST(test_retry_time_age_with_the_schedule);
  return UNITY_END();
}
