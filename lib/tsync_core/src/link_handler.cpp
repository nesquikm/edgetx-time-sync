#include "link_handler.h"
#include "civil_time.h"
#include "secure_zero.h"
#include "sync_policy.h"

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

// The CRSF build has no link, so a firmware that runs this is NMEA unless
// it says otherwise.
const char* variantOf(const LinkInfo& info) { return info.variant != nullptr ? info.variant : "NMEA"; }

const char* sessionWord(update::State s) {
  switch (s) {
    case update::State::Idle:
      return "IDLE";
    case update::State::Receiving:
      return "RECV";
    case update::State::Ready:
      return "READY";
  }
  return "IDLE";
}

const char* diagResultWord(DiagResult r) {
  switch (r) {
    case DiagResult::None:
      return "-";
    case DiagResult::Run:
      return "RUN";
    case DiagResult::Ok:
      return "OK";
    case DiagResult::Fail:
      return "FAIL";
  }
  return "-";
}

const char* diagFailWord(DiagFail f) {
  switch (f) {
    case DiagFail::None:
      return "-";
    case DiagFail::Radio:
      return "RADIO";
    case DiagFail::NoneInRange:
      return "NONE";
    case DiagFail::Join:
      return "JOIN";
    case DiagFail::Ntp:
      return "NTP";
    case DiagFail::Window:
      return "WINDOW";
  }
  return "-";
}

const char* diagWhyWord(DiagWhy w) {
  switch (w) {
    case DiagWhy::None:
      return "-";
    case DiagWhy::Pass:
      return "PASS";
    case DiagWhy::NoAp:
      return "NOAP";
    case DiagWhy::Timeout:
      return "TIMEOUT";
    case DiagWhy::Other:
      return "OTHER";
  }
  return "-";
}

int32_t clampInt(uint32_t v) { return static_cast<int32_t>(v > 0x7FFFFFFF ? 0x7FFFFFFF : v); }

}  // namespace

void LinkHost::timeNow(TimeNow& t) {
  Status s;
  memset(&s, 0, sizeof s);
  status(s);
  t.synced = s.synced;
  t.sec = s.utc;
  t.usec = 0;
  t.lastSync = s.last;
  t.gaveUp = s.state == SyncState::Done || s.state == SyncState::GaveUp || s.state == SyncState::NoNetworks;
}

Handler::Handler(LinkHost& host, NetworkManager& nets, const NetworkRef* builtIn, size_t builtInCount,
                 const LinkInfo& info, update::Flash* flash)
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
      reply_(cacheReply_),
      update_(flash, info.board, variantOf(info)),
      lastLine_(LineKind::None),
      window_(0),
      pendLen_(0),
      pendMs_(0),
      backlog_(0),
      lineQueued_(false),
      dupValid_(false),
      dupId_(0),
      dupCrc_(0),
      lastReqId_(0),
      lastReqCrc_(0),
      dupCarry_(false),
      timeOk_(false),
      timeId_(0) {
  cacheReply_[0] = 0;
  pend_[0] = 0;
  memset(rateMs_, 0, sizeof rateMs_);
}

void Handler::idle() {
  const uint32_t now = host_.nowMs();
  if (reader_.partial() && now - lastByteMs_ >= kLineIdleMs) reader_.wipe();
  if (pendLen_ > 0 && now - pendMs_ >= kPieceKeepMs) pendLen_ = 0;
  update_.tick(now);
}

void Handler::resumed(uint32_t gapMs, size_t queued) {
  // Each of these stamps was taken before the stall (during an earlier
  // poll), so moving it on by the gap never puts it after now.
  lastByteMs_ += gapMs;
  // A partial line is kept across the stall only if it can still become a
  // frame (its bytes so far start "TS"). Noise, or a too-long line being
  // dropped, would have gone after 1 s; kept, it would swallow the first
  // request queued behind it (parseLine() ignores a line that doesn't start
  // "TS<digit> "). Such a head spoils its line anyway, so nothing is lost.
  const char* part = reader_.line();
  const size_t partLen = reader_.length();
  if (reader_.partial() && (partLen == 0 || part[0] != 'T' || (partLen > 1 && part[1] != 'S'))) reader_.wipe();
  if (pendLen_ > 0) pendMs_ += gapMs;
  if (cached_) cacheMs_ += gapMs;
  backlog_ = queued;
  // A held reply (replyHeld()) answered its request before the backlog:
  // copies of that request in it get none (until 0.2.0 a STATUS re-sent
  // during a hold ran again, and two builds of its reply went out).
  dupValid_ = dupCarry_;
  dupId_ = lastReqId_;
  dupCrc_ = lastReqCrc_;
  dupCarry_ = false;
}

size_t Handler::feed(uint8_t byte) {
  idle();  // a stale partial line doesn't get this byte glued on
  lastByteMs_ = host_.nowMs();
  const bool queued = backlog_ > 0;
  if (queued) --backlog_;
  else dupCarry_ = false;  // read as it came: a held reply's copies can't be behind it
  if (!reader_.push(byte)) return 0;
  lineQueued_ = queued;
  const size_t n = handleLine(reader_.line(), reader_.length());
  lineQueued_ = false;
  if (backlog_ == 0) dupValid_ = false;
  reader_.wipe();  // the reply is built: the line (maybe a password) can go
  return n;
}

Handler::Cmd Handler::command(const Frame& f) {
  static const struct {
    const char* word;
    Cmd cmd;
  } kCmds[] = {{"HELLO", Cmd::Hello}, {"STATUS", Cmd::Status}, {"NET", Cmd::Net},       {"SCAN", Cmd::Scan},
               {"SCANR", Cmd::ScanR}, {"ADD", Cmd::Add},       {"FORGET", Cmd::Forget}, {"UP", Cmd::Up},
               {"DOWN", Cmd::Down},   {"SYNC", Cmd::Sync},     {"DIAG", Cmd::Diag},     {"PPWSET", Cmd::PpwSet}, {"PPWCLR", Cmd::PpwClr},
               {"WIPE", Cmd::Wipe},   {"PORTAL", Cmd::Portal}, {"UINFO", Cmd::UInfo}, {"UBEGIN", Cmd::UBegin},
               {"UDATA", Cmd::UData}, {"UEND", Cmd::UEnd},     {"UAPPLY", Cmd::UApply}, {"UABORT", Cmd::UAbort},
               {"TIME", Cmd::Time},   {"RXWIN", Cmd::RxWin},
               {"RETRY", Cmd::Retry}, {"RETRYSET", Cmd::RetrySet}};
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
    case Cmd::RetrySet:
    case Cmd::Wipe:
      return true;
    default:
      return false;
  }
}

bool Handler::blockedByUpdate(Cmd c) {
  switch (c) {
    case Cmd::Add:
    case Cmd::Forget:
    case Cmd::Up:
    case Cmd::Down:
    case Cmd::PpwSet:
    case Cmd::PpwClr:
    case Cmd::RetrySet:
    case Cmd::Wipe:
    case Cmd::Sync:
    case Cmd::Scan:
    case Cmd::Portal:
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
  timeOk_ = false;
  if (len > 0 && line[0] == '+') return piece(line, len);
  bool exempt = false;
  const size_t n = answer(line, len, &exempt);
  return n > 0 ? pace(n, exempt) : 0;
}

size_t Handler::pace(size_t n, bool exempt) {
  pendLen_ = 0;  // a new reply replaces any older one
  if (window_ == 0 || exempt || n <= window_ || n <= kWholeMax) return n;
  memcpy(pend_, reply_, n);
  pend_[n] = 0;
  pendLen_ = n;
  pendMs_ = host_.nowMs();
  reply_ = pend_;
  return window_;
}

// "+<offset>": decimal, no leading zeros, below the pending reply's length.
// Anything else, or nothing pending: no reply.
size_t Handler::piece(const char* line, size_t len) {
  lastLine_ = LineKind::Noise;
  const uint32_t now = host_.nowMs();
  if (pendLen_ > 0 && now - pendMs_ >= kPieceKeepMs) pendLen_ = 0;
  int32_t off = 0;
  if (pendLen_ == 0 || !decodeInt(line + 1, len - 1, 0, static_cast<int32_t>(kMaxReplyLine), &off) ||
      static_cast<size_t>(off) >= pendLen_) {
    return 0;
  }
  pendMs_ = now;
  lastLine_ = LineKind::Piece;
  reply_ = pend_ + off;
  const size_t left = pendLen_ - static_cast<size_t>(off);
  return left < window_ ? left : window_;
}

size_t Handler::answer(const char* line, size_t len, bool* exempt) {
  Frame f;
  const Parse p = parseLine(line, len, kMaxRequestLine, kMaxRequestFields, f);
  lastLine_ = p == Parse::Ok ? LineKind::Request : p == Parse::Ignore ? LineKind::Noise : LineKind::Damaged;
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
  // A firmware update streams ~40 UDATA a second: they neither count nor
  // get ER RATE.
  // A re-send that queued up during a stall behind its first copy: that
  // copy's reply (just sent) answers it. No reply, nothing counted or done.
  lastReqId_ = f.id;
  lastReqCrc_ = f.crc;
  if (lineQueued_ && dupValid_ && f.id == dupId_ && f.crc == dupCrc_) return 0;
  if (lineQueued_) {
    dupValid_ = true;
    dupId_ = f.id;
    dupCrc_ = f.crc;
  }
  const uint32_t now = host_.nowMs();
  const Cmd c = command(f);
  *exempt = c == Cmd::Time || c == Cmd::RxWin;
  if (c != Cmd::UData && !rateAllow(now)) return error(f.id, "RATE");
  if (host_.portalRunning()) return error(f.id, "PORTAL");
  host_.requestSeen();  // the link works: a firmware on trial confirms itself
  if (!changes(c)) {
    if (blockedByUpdate(c) && update_.active()) return error(f.id, "BUSY");
    return run(c, f);
  }
  if (cached_ && f.id == cacheId_ && f.crc == cacheCrc_ && now - cacheMs_ < kReplayMs) {
    reply_ = cacheReply_;
    return cacheLen_;
  }
  if (wrote_ && now - lastWriteMs_ < kWritePacingMs) return error(f.id, "WAIT");
  if (blockedByUpdate(c) && update_.active()) return error(f.id, "BUSY");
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
    case Cmd::Diag:
      return doDiag(f);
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
      host_.lateRetryChanged();  // and the late retry is at its defaults, or off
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
    case Cmd::UInfo:
      return doUInfo(f);
    case Cmd::UBegin:
      return doUBegin(f);
    case Cmd::UData:
      return doUData(f);
    case Cmd::UEnd:
      return doUEnd(f);
    case Cmd::UApply:
      return doUApply(f);
    case Cmd::UAbort:
      if (f.fields != 0) return error(f.id, "ARGS");
      update_.abort();
      out_.begin(f.id, "OK");
      return finish(f.id);
    case Cmd::Time:
      return doTime(f);
    case Cmd::RxWin:
      return doRxWin(f);
    case Cmd::Retry:
      return doRetry(f);
    case Cmd::RetrySet:
      return doRetrySet(f);
    case Cmd::Unknown:
      break;
  }
  return error(f.id, "UNKNOWN");
}

// TIME: the clock as it is now, rounded to the nearest second, or 0 when the
// radio must not take it (no NTP sync since power-up, or a year outside what
// the NMEA stream would call valid). Age: whole hours since the last sync;
// with utc 0, whether the ESP32 still tries (0; also while it waits for a late
// retry) or has given up for this power-up (1).
size_t Handler::doTime(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  TimeNow t;
  memset(&t, 0, sizeof t);
  host_.timeNow(t);
  const int64_t utc = t.sec + (t.usec >= 500000 ? 1 : 0);
  const bool usable = t.synced && utc > 0 && utc <= INT32_MAX && yearIsReportable(utcFromUnix(utc, 0).year);
  int64_t age = 0;
  if (usable && t.lastSync > 0 && t.lastSync <= utc) {
    age = (utc - t.lastSync) / 3600;
    if (age > kTimeAgeMaxH) age = kTimeAgeMaxH;
  }
  out_.begin(f.id, "OK");
  if (!usable) age = t.gaveUp ? 1 : 0;
  out_.integer(usable ? static_cast<int32_t>(utc) : 0);
  out_.integer(static_cast<int32_t>(age));
  const size_t n = finish(f.id);
  timeOk_ = true;
  timeId_ = f.id;
  return n;
}

size_t Handler::refreshTime() {
  if (!timeOk_ || lastLine_ != LineKind::Request) return 0;
  Frame f;
  memset(&f, 0, sizeof f);
  f.id = timeId_;
  return doTime(f);  // TIME replies are never paced
}

// RXWIN <w>: 0 (whole replies) or kWindowMin..kWindowMax.
size_t Handler::doRxWin(const Frame& f) {
  int32_t w = 0;
  if (f.fields != 1 || !decodeInt(f.field[0], f.fieldLen[0], 0, kWindowMax, &w) || (w != 0 && w < kWindowMin)) {
    return error(f.id, "ARGS");
  }
  window_ = static_cast<uint8_t>(w);
  out_.begin(f.id, "OK");
  out_.integer(w);
  return finish(f.id);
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
  out_.integer(clampInt(flashMaxMs_));
  out_.integer(s.pending ? 1 : 0);
  return finish(f.id);
}

size_t Handler::doDiag(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  Diag d;
  memset(&d, 0, sizeof d);
  host_.diag(d);
  d.ssid[sizeof d.ssid - 1] = 0;
  out_.begin(f.id, "OK");
  out_.integer(clampInt(d.windows));
  out_.field(diagResultWord(d.res));
  out_.integer(d.att);
  out_.integer(d.max);
  out_.integer(d.cand);
  out_.integer(d.ncand);
  out_.integer(d.prio);
  out_.integer(d.rssi);
  out_.text(d.ssid);
  out_.field(diagFailWord(d.fail));
  out_.field(diagWhyWord(d.why));
  out_.integer(d.code);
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

void Handler::flashEnd() { flashTook(host_.nowMs() - flashStartMs_); }

void Handler::flashTook(uint32_t ms) {
  if (ms > flashMaxMs_) flashMaxMs_ = ms;
  host_.flashWriteTook(ms);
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
    case NetResult::RetryRange:
      code = "RANGE";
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
      if (r != NetResult::Unchanged) host_.listChanged();
      out_.begin(f.id, "OK");
      out_.field(word);
      out_.integer(nets_.list().find(ssid));
      n = finish(f.id);
    }
  }
  // Write-only: this copy goes as soon as it's stored (the network list keeps
  // its own in RAM and in flash, which joining needs).
  secureZero(pass, sizeof pass);
  return n;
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
    secureZero(pw, sizeof pw);  // a malformed field may still have decoded partly
    return error(f.id, "ARGS");
  }
  flashBegin();
  const NetResult r = nets_.setPortalPassword(pw, len, pw, len);
  flashEnd();
  secureZero(pw, sizeof pw);
  return netResult(f.id, r);
}

// RETRY: the late retry's settings (late_retry.h).
size_t Handler::doRetry(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  const LateRetry& r = nets_.lateRetry();
  out_.begin(f.id, "OK");
  out_.integer(r.on ? 1 : 0);
  out_.integer(r.minutes);
  out_.integer(r.capS);
  return finish(f.id);
}

// RETRYSET <on> <min> <cap>: the reply is RETRY's, with the new settings.
size_t Handler::doRetrySet(const Frame& f) {
  int32_t on = 0, minutes = 0, cap = 0;
  if (f.fields != 3 || !decodeInt(f.field[0], f.fieldLen[0], 0, 1, &on) ||
      !decodeInt(f.field[1], f.fieldLen[1], 0, INT32_MAX, &minutes) ||
      !decodeInt(f.field[2], f.fieldLen[2], 0, INT32_MAX, &cap)) {
    return error(f.id, "ARGS");
  }
  // Before the narrowing below.
  if (!lateRetryMinutesOk(minutes) || !lateRetryCapOk(cap)) return error(f.id, "RANGE");
  flashBegin();
  const NetResult r =
      nets_.setLateRetry(LateRetry(on == 1, static_cast<uint8_t>(minutes), static_cast<uint8_t>(cap)));
  flashEnd();
  if (r != NetResult::Ok && r != NetResult::Unchanged) return netResult(f.id, r);
  if (r == NetResult::Ok) host_.lateRetryChanged();
  Frame none;
  memset(&none, 0, sizeof none);
  none.id = f.id;
  return doRetry(none);
}

// ------------------------------------------------------- firmware update --

size_t Handler::doUInfo(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  out_.begin(f.id, "OK");
  out_.field(info_.fw);
  out_.field(info_.board);
  out_.field(variantOf(info_));
  out_.integer(clampInt(update_.capacity()));
  out_.field(host_.bootState());
  out_.field(sessionWord(update_.state()));
  return finish(f.id);
}

size_t Handler::doUBegin(const Frame& f) {
  int32_t size = 0;
  uint8_t sha[Sha256::kDigestLen];
  size_t shaLen = 0;
  if (f.fields != 2 || !decodeInt(f.field[0], f.fieldLen[0], 0, INT32_MAX, &size) ||
      !decodeText(f.field[1], f.fieldLen[1], sha, sizeof sha, &shaLen) || shaLen != sizeof sha) {
    return error(f.id, "ARGS");
  }
  if (host_.wifiInUse()) return error(f.id, "BUSY");
  switch (update_.begin(static_cast<uint32_t>(size), sha, host_.nowMs())) {
    case update::Result::Ok:
      out_.begin(f.id, "OK");
      out_.integer(static_cast<int32_t>(update::kChunk));
      out_.integer(static_cast<int32_t>(update_.chunks()));
      return finish(f.id);
    case update::Result::Size:
      return errorNum(f.id, "SIZE", update_.capacity());
    case update::Result::NoOta:
      return error(f.id, "NOOTA");
    case update::Result::FlashFail:
      return error(f.id, "FLASH");
    default:
      break;
  }
  return error(f.id, "INTERNAL");
}

size_t Handler::errorNum(uint16_t id, const char* code, uint32_t v) {
  out_.begin(id, "ER");
  out_.field(code);
  out_.integer(clampInt(v));
  return finish(id);
}

size_t Handler::doUData(const Frame& f) {
  int32_t seq = 0;
  if (f.fields != 2 || !decodeInt(f.field[0], f.fieldLen[0], 0, INT32_MAX, &seq)) return error(f.id, "ARGS");
  if (!update_.active()) return error(f.id, "NOSESS");
  uint8_t chunk[update::kChunk];
  size_t n = 0;
  if (!decodeBase64(f.field[1], f.fieldLen[1], chunk, sizeof chunk, &n)) return error(f.id, "ARGS");
  // A sector chunk erases and programs 4 KB before the reply: timed like
  // any other flash write the link causes (STATUS flash).
  const uint32_t start = host_.nowMs();
  const update::Result r = update_.data(static_cast<uint32_t>(seq), chunk, n, start);
  if (update_.flushed()) flashTook(host_.nowMs() - start);
  switch (r) {
    case update::Result::Ok:
      out_.begin(f.id, "OK");
      out_.integer(clampInt(update_.next()));
      return finish(f.id);
    case update::Result::Gap:
      return errorNum(f.id, "GAP", update_.next());
    case update::Result::NoSession:
      return error(f.id, "NOSESS");
    case update::Result::Args:
      return error(f.id, "ARGS");
    case update::Result::Image:
      return error(f.id, "IMAGE", image::checkWord(update_.imageError()));
    case update::Result::FlashFail:
      return error(f.id, "FLASH");
    default:
      break;
  }
  return error(f.id, "INTERNAL");
}

size_t Handler::doUEnd(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  switch (update_.end(host_.nowMs())) {
    case update::Result::Ok:
      out_.begin(f.id, "OK");
      return finish(f.id);
    case update::Result::Gap:
      return errorNum(f.id, "GAP", update_.next());
    case update::Result::NoSession:
      return error(f.id, "NOSESS");
    case update::Result::Hash:
      return error(f.id, "HASH");
    case update::Result::Verify:
      return error(f.id, "VERIFY");
    default:
      break;
  }
  return error(f.id, "INTERNAL");
}

size_t Handler::doUApply(const Frame& f) {
  if (f.fields != 0) return error(f.id, "ARGS");
  switch (update_.apply(host_.nowMs())) {
    case update::Result::Ok:
      host_.restartAfterReply();
      out_.begin(f.id, "OK");
      return finish(f.id);
    case update::Result::NoSession:
      return error(f.id, "NOSESS");
    case update::Result::NotReady:
      return error(f.id, "STATE");
    case update::Result::Store:
      return error(f.id, "STORE");
    default:
      break;
  }
  return error(f.id, "INTERNAL");
}

}  // namespace link
}  // namespace tsync
