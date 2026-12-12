#include "link_handler.h"

#include <string.h>

namespace tsync {
namespace link {

namespace {

bool is(const Frame& f, const char* word) {
  const size_t n = strlen(word);
  return f.wordLen == n && memcmp(f.word, word, n) == 0;
}

bool fieldIs(const Frame& f, size_t i, const char* s) {
  const size_t n = strlen(s);
  return f.fields > i && f.fieldLen[i] == n && memcmp(f.field[i], s, n) == 0;
}

const char* stateWord(SyncState s) {
  switch (s) {
    case SyncState::Idle:
      return "IDLE";
    case SyncState::Connecting:
      return "CONNECT";
    case SyncState::WaitNtp:
      return "NTP";
    case SyncState::Done:
      return "DONE";
    case SyncState::GaveUp:
      return "GAVEUP";
    case SyncState::NoNetworks:
      return "NONETS";
  }
  return "IDLE";
}

const char* wifiWord(WifiUse w) {
  switch (w) {
    case WifiUse::Off:
      return "OFF";
    case WifiUse::Sync:
      return "SYNC";
    case WifiUse::Scan:
      return "SCAN";
  }
  return "OFF";
}

const char* ppwWord(PortalAuth a) {
  switch (a) {
    case PortalAuth::Compiled:
      return "COMPILED";
    case PortalAuth::Stored:
      return "SET";
    case PortalAuth::OpenFirstSetup:
      return "OPEN";
    case PortalAuth::Refuse:
      return "LOCKED";
  }
  return "LOCKED";
}

// A host name we can send as a field as it is.
bool plainHostName(const char* s) {
  const size_t n = s != nullptr ? strlen(s) : 0;
  if (n == 0 || n > kMaxNtpName) return false;
  for (size_t i = 0; i < n; ++i) {
    const char c = s[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    if (!ok) return false;
  }
  return true;
}

const char* passOf(const char* p) { return p != nullptr ? p : ""; }

// Decoded text that must be a C string: no NUL inside. out has cap + 1 bytes.
enum class Text : uint8_t { Ok, Malformed, Invalid };
Text cText(const Frame& f, size_t i, char* out, size_t cap, size_t* len) {
  if (!decodeText(f.field[i], f.fieldLen[i], reinterpret_cast<uint8_t*>(out), cap, len)) return Text::Malformed;
  out[*len] = 0;
  return memchr(out, 0, *len) != nullptr ? Text::Invalid : Text::Ok;
}

// Text fields are at most kMaxField hex digits: this many bytes.
constexpr size_t kTextCap = kMaxField / 2;

}  // namespace

Handler::Handler(LinkHost& host, NetworkManager& nets, const NetworkRef* builtIn, size_t builtInCount,
                 const LinkInfo& info)
    : host_(host),
      nets_(nets),
      builtIn_(builtIn),
      builtInCount_(builtIn != nullptr ? builtInCount : 0),
      info_(info),
      lastByteMs_(0),
      rateNext_(0),
      rateFill_(0),
      wrote_(false),
      lastWriteMs_(0),
      flashStartMs_(0),
      flashMaxMs_(0),
      cached_(false),
      cacheId_(0),
      cacheCrc_(0),
      cacheMs_(0),
      cacheLen_(0),
      reply_(cacheReply_) {
  cacheReply_[0] = 0;
  memset(rateMs_, 0, sizeof rateMs_);
}

void Handler::idle() {
  if (reader_.partial() && host_.nowMs() - lastByteMs_ >= kLineIdleMs) reader_.wipe();
}

size_t Handler::feed(uint8_t byte) {
  idle();  // a stale partial line doesn't get this byte glued on
  lastByteMs_ = host_.nowMs();
  if (!reader_.push(byte)) return 0;
  const size_t n = handleLine(reader_.line(), reader_.length());
  reader_.wipe();  // the reply is built: the line (maybe a password) can go
  return n;
}

Handler::Cmd Handler::command(const Frame& f) {
  static const struct {
    const char* word;
    Cmd cmd;
  } kCmds[] = {{"HELLO", Cmd::Hello}, {"STATUS", Cmd::Status}, {"NET", Cmd::Net},       {"SCAN", Cmd::Scan},
               {"SCANR", Cmd::ScanR}, {"ADD", Cmd::Add},       {"FORGET", Cmd::Forget}, {"UP", Cmd::Up},
               {"DOWN", Cmd::Down},   {"SYNC", Cmd::Sync},     {"PPWSET", Cmd::PpwSet}, {"PPWCLR", Cmd::PpwClr},
               {"WIPE", Cmd::Wipe},   {"PORTAL", Cmd::Portal}};
  for (const auto& c : kCmds) {
    if (is(f, c.word)) return c.cmd;
  }
  return Cmd::Unknown;
}

bool Handler::changes(Cmd c) {
  switch (c) {
    case Cmd::Add:
    case Cmd::Forget:
    case Cmd::Up:
    case Cmd::Down:
    case Cmd::PpwSet:
    case Cmd::PpwClr:
    case Cmd::Wipe:
      return true;
    default:
      return false;
  }
}

size_t Handler::finish(uint16_t id) {
  size_t n = out_.finish();
  if (n == 0) {  // a reply that doesn't fit: a bug, but never a bad line
    out_.begin(id, "ER");
    out_.field("INTERNAL");
    n = out_.finish();
  }
  reply_ = out_.data();
  return n;
}

size_t Handler::error(uint16_t id, const char* code, const char* detail) {
  out_.begin(id, "ER");
  out_.field(code);
  if (detail != nullptr) out_.field(detail);
  return finish(id);
}

size_t Handler::handleLine(const char* line, size_t len) {
  Frame f;
  const Parse p = parseLine(line, len, kMaxRequestLine, kMaxRequestFields, f);
  if (p == Parse::Ignore) return 0;
  switch (p) {
    case Parse::BadCrc:
      return error(f.id, "CRC");
    case Parse::BadVersion: {
      const char v[2] = {kVersion, 0};
      return error(f.id, "VERSION", v);
    }
    case Parse::BadFormat:
      return error(f.id, "FORMAT");
    case Parse::Ok:
    case Parse::Ignore:
      break;
  }
  // Only well-formed frames count: a damaged line costs a CRC check and a
  // short reply, the same as an ER RATE would, so counting it would only let
  // line noise lock the radio out.
  const uint32_t now = host_.nowMs();
  if (!rateAllow(now)) return error(f.id, "RATE");
  if (host_.portalRunning()) return error(f.id, "PORTAL");
  const Cmd c = command(f);
  if (!changes(c)) return run(c, f);
  if (cached_ && f.id == cacheId_ && f.crc == cacheCrc_ && now - cacheMs_ < kReplayMs) {
    reply_ = cacheReply_;
    return cacheLen_;
  }
  if (wrote_ && now - lastWriteMs_ < kWritePacingMs) return error(f.id, "WAIT");
  const size_t n = run(c, f);
  wrote_ = true;
  lastWriteMs_ = host_.nowMs();
  memcpy(cacheReply_, reply_, n + 1);
  cacheLen_ = n;
  cached_ = true;
  cacheId_ = f.id;
  cacheCrc_ = f.crc;
  cacheMs_ = lastWriteMs_;
  reply_ = cacheReply_;
  return n;
}

bool Handler::rateAllow(uint32_t now) {
  // rateMs_ holds the times of the last kRateMax accepted requests; when it is
  // full, rateNext_ is the oldest of them. Refused requests aren't recorded,
  // so a client that keeps asking still gets kRateMax through every second.
  if (rateFill_ == kRateMax && now - rateMs_[rateNext_] < kRateWindowMs) return false;
  rateMs_[rateNext_] = now;
  rateNext_ = static_cast<uint8_t>((rateNext_ + 1) % kRateMax);
  if (rateFill_ < kRateMax) ++rateFill_;
  return true;
}

size_t Handler::run(Cmd c, const Frame& f) {
  switch (c) {
    case Cmd::Hello:
      if (f.fields != 0) return error(f.id, "ARGS");
      out_.begin(f.id, "OK");
      out_.integer(1);
      out_.field(info_.fw);
      out_.field(info_.board);
      out_.integer(static_cast<int32_t>(kPortalMaxNetworks));
      return finish(f.id);
    case Cmd::Status:
      return doStatus(f);
    case Cmd::Net:
      return doNet(f);
    case Cmd::Scan:
      if (f.fields != 0) return error(f.id, "ARGS");
      switch (host_.startScan()) {
        case ScanStart::Started:
        case ScanStart::Running:
          out_.begin(f.id, "OK");
          out_.field("RUN");
          return finish(f.id);
        case ScanStart::Busy:
          return error(f.id, "BUSY");
        case ScanStart::Failed:
          break;
      }
      return error(f.id, "SCAN");
    case Cmd::ScanR:
      return doScanR(f);
    case Cmd::Add:
      return doAdd(f);
    case Cmd::Forget:
    case Cmd::Up:
    case Cmd::Down:
      return doMove(c, f);
    case Cmd::Sync:
      if (f.fields != 0) return error(f.id, "ARGS");
      switch (host_.requestSync()) {
        case SyncNow::Started:
          out_.begin(f.id, "OK");
          out_.field("STARTED");
          return finish(f.id);
        case SyncNow::Running:
          out_.begin(f.id, "OK");
          out_.field("RUNNING");
          return finish(f.id);
        case SyncNow::NoNetworks:
          return error(f.id, "NONETS");
        case SyncNow::Busy:
          break;
      }
      return error(f.id, "BUSY");
    case Cmd::PpwSet:
      return doPpwSet(f);
    case Cmd::PpwClr: {
      if (f.fields != 0) return error(f.id, "ARGS");
      flashBegin();
      const NetResult r = nets_.clearPortalPassword();
      flashEnd();
      return netResult(f.id, r);
    }
    case Cmd::Wipe: {
      if (f.fields != 1 || !fieldIs(f, 0, "ERASE")) return error(f.id, "ARGS");
      flashBegin();
      const NetResult r = nets_.wipe();
      flashEnd();
      host_.listChanged();  // whatever happened, the list in RAM is empty now
      return netResult(f.id, r);
    }
    case Cmd::Portal:
      if (f.fields != 1 || !fieldIs(f, 0, "OPEN")) return error(f.id, "ARGS");
      switch (host_.openPortal()) {
        case PortalOpen::Opening:
          out_.begin(f.id, "OK");
          return finish(f.id);
        case PortalOpen::Busy:
          return error(f.id, "BUSY");
        case PortalOpen::Disabled:
          break;
      }
      return error(f.id, "NOPORTAL");
    case Cmd::Unknown:
      break;
  }
  return error(f.id, "UNKNOWN");
}

size_t Handler::doStatus(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  Status s;
  memset(&s, 0, sizeof s);
  s.src = '-';
  host_.status(s);
  s.ssid[sizeof s.ssid - 1] = 0;
  out_.begin(f.id, "OK");
  out_.integer(s.synced ? 1 : 0);
  out_.integer(s.synced ? s.utc : 0);
  out_.integer(s.last);
  out_.field(stateWord(s.state));
  out_.field(wifiWord(s.wifi));
  out_.field(ppwWord(nets_.portalAuth()));
  const bool haveNet = (s.src == 'S' || s.src == 'P') && s.ssid[0] != 0;
  const char src[2] = {haveNet ? s.src : '-', 0};
  out_.field(src);
  out_.integer(haveNet ? s.rssi : 0);
  out_.text(haveNet ? s.ssid : "");
  out_.field(s.ntp == nullptr || s.ntp[0] == 0 ? "-" : plainHostName(s.ntp) ? s.ntp : "?");
  out_.integer(static_cast<int32_t>(flashMaxMs_ > 0x7FFFFFFF ? 0x7FFFFFFF : flashMaxMs_));
  out_.integer(s.pending ? 1 : 0);
  return finish(f.id);
}

size_t Handler::entryCount() const { return builtInCount_ + nets_.list().size(); }

Handler::Entry Handler::entryAt(size_t k) const {
  Entry e;
  e.fromPortal = k >= builtInCount_;
  e.slot = e.fromPortal ? k - builtInCount_ : k;
  if (e.fromPortal) {
    const SavedNetwork& n = nets_.list().at(e.slot);
    e.ssid = n.ssid;
    e.pass = passOf(n.pass);
  } else {
    e.ssid = builtIn_[e.slot].ssid;
    e.pass = passOf(builtIn_[e.slot].pass);  // nullptr = open, the same as ""
  }
  return e;
}

size_t Handler::doNet(const Frame& f) {
  int32_t i = 0;
  if (f.fields != 1 || !decodeInt(f.field[0], f.fieldLen[0], 0, 0xFFFF, &i)) return error(f.id, "ARGS");
  const size_t n = entryCount();
  const size_t k = static_cast<size_t>(i);
  if (k >= n) return error(f.id, "RANGE");
  const Entry e = entryAt(k);
  // Never tried if an identical entry is above it (network_priority.h).
  bool used = true;
  for (size_t j = 0; j < k && used; ++j) {
    const Entry above = entryAt(j);
    used = !(strcmp(above.ssid, e.ssid) == 0 && strcmp(above.pass, e.pass) == 0);
  }
  out_.begin(f.id, "OK");
  out_.integer(i);
  out_.integer(static_cast<int32_t>(n));
  out_.field(e.fromPortal ? "P" : "S");
  out_.integer(static_cast<int32_t>(e.slot));
  out_.integer(e.pass[0] == 0 ? 1 : 0);
  out_.integer(used ? 1 : 0);
  out_.text(e.ssid);
  return finish(f.id);
}

size_t Handler::doScanR(const Frame& f) {
  int32_t i = 0;
  if (f.fields != 1 || !decodeInt(f.field[0], f.fieldLen[0], 0, 0xFFFF, &i)) return error(f.id, "ARGS");
  switch (host_.scanState()) {
    case ScanState::None:
      return error(f.id, "NOSCAN");
    case ScanState::Failed:
      return error(f.id, "SCAN");
    case ScanState::Running:
      out_.begin(f.id, "OK");
      out_.field("RUN");
      return finish(f.id);
    case ScanState::Done:
      break;
  }
  size_t n = host_.scanCount();
  if (n > kMaxScanResults) n = kMaxScanResults;
  out_.begin(f.id, "OK");
  out_.integer(static_cast<int32_t>(n));
  ScanResult r;
  memset(&r, 0, sizeof r);
  if (static_cast<size_t>(i) < n && host_.scanEntry(static_cast<size_t>(i), r)) {
    r.ssid[sizeof r.ssid - 1] = 0;
    out_.integer(i);
    out_.integer(r.rssi);
    out_.integer(r.open ? 1 : 0);
    out_.text(r.ssid);
  }
  return finish(f.id);
}

void Handler::flashBegin() {
  host_.beforeFlashWrite();
  flashStartMs_ = host_.nowMs();
}

void Handler::flashEnd() {
  const uint32_t took = host_.nowMs() - flashStartMs_;
  if (took > flashMaxMs_) flashMaxMs_ = took;
  host_.flashWriteTook(took);
}

size_t Handler::netResult(uint16_t id, NetResult r) {
  const char* code = nullptr;
  switch (r) {
    case NetResult::Ok:
      out_.begin(id, "OK");
      return finish(id);
    case NetResult::Added:
    case NetResult::Updated:
    case NetResult::Unchanged:
      return error(id, "INTERNAL");  // answered by doAdd
    case NetResult::ListFull:
      code = "FULL";
      break;
    case NetResult::InvalidSsid:
      code = "SSID";
      break;
    case NetResult::InvalidPassword:
      code = "PASS";
      break;
    case NetResult::NoSuchNetwork:
      code = "NOSUCH";
      break;
    case NetResult::AtEdge:
      code = "EDGE";
      break;
    case NetResult::PortalPwMissing:
    case NetResult::PortalPwLength:
      code = "PPWLEN";
      break;
    case NetResult::PortalPwChars:
      code = "PPWCHARS";
      break;
    case NetResult::PortalPwMismatch:
      code = "ARGS";
      break;
    case NetResult::PortalPwFixed:
      code = "FIXED";
      break;
    case NetResult::StoreFailed:
      code = "STORE";
      break;
    case NetResult::Unavailable:
      code = "UNAVAIL";
      break;
  }
  return error(id, code != nullptr ? code : "INTERNAL");
}

size_t Handler::doAdd(const Frame& f) {
  if (f.fields != 2) return error(f.id, "ARGS");
  char ssid[kTextCap + 1];
  char pass[kTextCap + 1];
  size_t slen = 0, plen = 0;
  const Text ts = cText(f, 0, ssid, kTextCap, &slen);
  const Text tp = cText(f, 1, pass, kTextCap, &plen);
  size_t n = 0;
  if (ts == Text::Malformed || tp == Text::Malformed) {
    n = error(f.id, "ARGS");
  } else if (ts != Text::Ok || !validSsid(ssid, slen)) {
    n = error(f.id, "SSID");
  } else if (tp != Text::Ok || !validNetworkPassword(pass, plen)) {
    n = error(f.id, "PASS");
  } else {
    flashBegin();
    const NetResult r = nets_.addOrUpdate(ssid, pass);
    flashEnd();
    const char* word = r == NetResult::Added     ? "ADDED"
                       : r == NetResult::Updated ? "UPDATED"
                       : r == NetResult::Unchanged ? "SAME"
                                                   : nullptr;
    if (word == nullptr) {
      n = netResult(f.id, r);
    } else {
      if (r != NetResult::Unchanged) {
        host_.listChanged();
        startSyncIfParked();
      }
      out_.begin(f.id, "OK");
      out_.field(word);
      out_.integer(nets_.list().find(ssid));
      n = finish(f.id);
    }
  }
  memset(pass, 0, sizeof pass);  // write-only: gone as soon as it's stored
  return n;
}

// With no network known the schedule parks (NONETS) until something asks
// for a sync: the first network the radio adds is that ask, as a reboot
// would be.
void Handler::startSyncIfParked() {
  Status s;
  memset(&s, 0, sizeof s);
  host_.status(s);
  if (s.state == SyncState::NoNetworks) host_.requestSync();
}

size_t Handler::doMove(Cmd c, const Frame& f) {
  int32_t slot = 0;
  if (f.fields != 2 || !decodeInt(f.field[0], f.fieldLen[0], 0, 0xFFFF, &slot)) return error(f.id, "ARGS");
  char ssid[kTextCap + 1];
  size_t slen = 0;
  const Text t = cText(f, 1, ssid, kTextCap, &slen);
  if (t == Text::Malformed) return error(f.id, "ARGS");
  if (t != Text::Ok) return error(f.id, "NOSUCH");  // a NUL inside never matches an entry
  const size_t i = static_cast<size_t>(slot);
  flashBegin();
  const NetResult r = c == Cmd::Forget ? nets_.forget(i, ssid) : c == Cmd::Up ? nets_.moveUp(i, ssid)
                                                                             : nets_.moveDown(i, ssid);
  flashEnd();
  if (r != NetResult::Ok) return netResult(f.id, r);
  host_.listChanged();
  out_.begin(f.id, "OK");
  if (c != Cmd::Forget) out_.integer(c == Cmd::Up ? slot - 1 : slot + 1);
  return finish(f.id);
}

size_t Handler::doPpwSet(const Frame& f) {
  if (f.fields != 1) return error(f.id, "ARGS");
  char pw[kTextCap + 1];
  size_t len = 0;
  if (!decodeText(f.field[0], f.fieldLen[0], reinterpret_cast<uint8_t*>(pw), kTextCap, &len)) {
    memset(pw, 0, sizeof pw);  // a malformed field may still have decoded partly
    return error(f.id, "ARGS");
  }
  flashBegin();
  const NetResult r = nets_.setPortalPassword(pw, len, pw, len);
  flashEnd();
  memset(pw, 0, sizeof pw);
  return netResult(f.id, r);
}

}  // namespace link
}  // namespace tsync
