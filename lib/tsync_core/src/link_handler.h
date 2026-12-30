// The Lua link's commands (docs/lua-link.md §3-4): a thin layer between the
// line format (lua_link.h) and the network list (NetworkManager), with the
// platform (Wi-Fi scan, sync schedule, status, clock) behind LinkHost so it
// runs in native tests.
//
// Single-threaded by design: the firmware feeds it from the task that also
// runs the sync schedule and owns the NetworkManager (Arduino loop()), so the
// list is never touched by two tasks at once.
//
// Rules applied to every request, in this order: frame errors (CRC, VERSION,
// FORMAT), the rate limit (at most 10 requests let through in any 1 s span, a
// sliding window; damaged lines, requests answered ER RATE and UDATA don't
// count), the portal (ER PORTAL), a repeat of the last changing request (same
// id and CRC within 5 s: its reply again, not executed again), flash pacing (a
// changing request within 500 ms of the previous one: ER WAIT), a firmware
// update in progress (ER BUSY for the commands it excludes, docs/lua-link.md
// §3 step 10), then the command.
//
// Pacing (docs/lua-link.md §3.1): after RXWIN <w> a reply longer than w bytes
// goes out in pieces of at most w bytes, the first one at once, each further
// one when the radio asks for it with a "+<offset>" line. A reply of at most
// kWholeMax (30) bytes always goes out whole, whatever the window: TIME and
// RXWIN replies, OK STARTED, OK ADDED 0, most ER replies.
//
// Stalls (docs/lua-link.md §5, "When the ESP32 can't answer"): loop() runs
// the link, so a blocking scan stops it for seconds while bytes queue up in
// the UART. The caller tells the handler when that happened (resumed()): its
// timers then count only the time it could run, and copies of one line that
// queued up during the stall get one answer.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "lua_link.h"
#include "network_manager.h"
#include "network_priority.h"
#include "sync_diag.h"
#include "update_session.h"
#include "wifi_sync.h"

namespace tsync {
namespace link {

constexpr uint32_t kRateWindowMs = 1000;
// A line whose bytes stop this long before its LF is dropped (and zeroed):
// a sender writes a whole line at once (~21 ms at 115200 baud), and a client
// re-sends the whole line after 1 s without a reply anyway.
constexpr uint32_t kLineIdleMs = 1000;
constexpr uint8_t kRateMax = 10;          // accepted requests in any kRateWindowMs span
constexpr uint32_t kReplayMs = 5000;      // how long a changing request's reply is kept for a retry
constexpr uint32_t kWritePacingMs = 500;  // between changing requests
constexpr size_t kMaxScanResults = 16;
constexpr size_t kMaxNtpName = 40;
// RXWIN: 0 (whole replies) or kWindowMin..kWindowMax bytes per piece.
constexpr uint8_t kWindowMin = 16;
constexpr uint8_t kWindowMax = 200;
// A paced reply is dropped this long after its last "+<offset>" line (or
// after its first piece).
constexpr uint32_t kPieceKeepMs = 1000;
// TIME's age field: whole hours since the last NTP sync, at most this.
constexpr int32_t kTimeAgeMaxH = 9;
// The longest TIME reply line, LF included (docs/lua-link.md §4).
constexpr size_t kTimeReplyMax = 30;
// A reply of at most this many bytes (LF included) is never paced (§3.1
// step 6): it fits a monochrome radio's 31-byte receive ring as it is.
constexpr size_t kWholeMax = 30;
// The link's poll (Arduino loop(), every ~20 ms) that ran this much later
// than the previous one was stalled (a blocking scan, a flash write that
// waited): resumed() is due.
constexpr uint32_t kStallMs = 250;

enum class WifiUse : uint8_t { Off, Sync, Scan };

struct Status {
  bool synced;
  int32_t utc;   // Unix seconds, 0 until synced
  int32_t last;  // Unix seconds of the last NTP sync, 0 if none
  SyncState state;
  WifiUse wifi;
  char src;                     // 'S' (secrets.h), 'P' (portal list) or '-'
  int32_t rssi;                 // dBm, 0 if none
  char ssid[kSsidMaxLen + 1];   // "" if none
  const char* ntp;              // the NTP server that answered last; nullptr/"" if none
  bool pending;                 // list changes wait for a running attempt to end
};

enum class ScanStart : uint8_t { Started, Running, Busy, Failed };
enum class ScanState : uint8_t { None, Running, Done, Failed };
enum class SyncNow : uint8_t { Started, Running, NoNetworks, Busy };
// Opening: the portal opens once this reply is out. Busy: Wi-Fi in use (a
// sync window or a scan). Disabled: the portal can't run (unusable stored
// password, or the WiFiManager audit failed).
enum class PortalOpen : uint8_t { Opening, Busy, Disabled };

// DIAG's data (docs/lua-link.md §4): the firmware's SyncDiag report.
using Diag = DiagReport;

// TIME: the clock right now (not a cached reading).
struct TimeNow {
  bool synced;       // NTP has set the clock since power-up
  int64_t sec;       // the clock: Unix seconds ...
  uint32_t usec;     // ... and microseconds (0..999999)
  int64_t lastSync;  // Unix seconds of the last NTP sync, 0 if none
  // The sync schedule has stopped trying: no window is open (state GAVEUP,
  // NONETS or DONE; no attempt runs or is due) and no late retry is
  // scheduled, until SYNC, a list change or a restart opens one. False while
  // a window is open (IDLE, CONNECT, NTP) or a late retry is scheduled
  // (GAVEUP): SyncMachine::stillTrying().
  // TIME's age field says it when utc is 0.
  bool gaveUp;
};

// Tells linkPoll() when it was stalled: begin() at the start of every poll
// returns how long it was since the end of the previous poll if that is
// more than kStallMs (0 otherwise); end() marks the end of a poll. The first
// poll counts from bootMs, when the board started (the firmware's millis()
// is 0 then): setup() is a stall too (3+ s at power-up, ~0.6 s after a
// software restart), and the link's UART has been receiving since its start
// (docs/lua-link.md §5, "After a restart"). Until 0.2.0 the first poll was
// never a stall, so copies queued during the boot each got a reply.
// Wrap-safe (millis()).
class StallWatch {
 public:
  explicit StallWatch(uint32_t bootMs = 0) : lastMs_(bootMs) {}
  uint32_t begin(uint32_t now) const {
    const uint32_t gap = now - lastMs_;
    return gap > kStallMs ? gap : 0;
  }
  void end(uint32_t now) { lastMs_ = now; }

 private:
  uint32_t lastMs_;
};

struct ScanResult {
  char ssid[kSsidMaxLen + 1];
  int32_t rssi;
  bool open;
};

class LinkHost {
 public:
  virtual ~LinkHost() = default;
  virtual uint32_t nowMs() = 0;
  virtual bool portalRunning() = 0;
  virtual void status(Status& s) = 0;
  // DIAG: what the sync schedule is doing (read-only).
  virtual void diag(Diag& d) = 0;
  // TIME: read the clock now. The default takes STATUS's data (whole
  // seconds; a late retry isn't known there); the firmware reads the system
  // clock.
  virtual void timeNow(TimeNow& t);
  virtual ScanStart startScan() = 0;
  virtual ScanState scanState() = 0;
  virtual size_t scanCount() = 0;
  virtual bool scanEntry(size_t i, ScanResult& r) = 0;
  virtual SyncNow requestSync() = 0;
  // Asks for the setup portal: on Opening the firmware sends this reply and
  // then runs the portal (which ends in a restart).
  virtual PortalOpen openPortal() = 0;
  // The portal list changed: rebuild the priority list (now, or once the
  // running attempt is over). Waking a schedule parked with no networks
  // (NoNetworks) is the firmware's job too.
  virtual void listChanged() = 0;
  // The late retry's settings changed (RETRYSET, WIPE): give them to the
  // schedule.
  virtual void lateRetryChanged() {}
  // Right before a command that may write flash (the firmware waits for the
  // NMEA task's next sentence pair here), and the time it took.
  virtual void beforeFlashWrite() {}
  virtual void flashWriteTook(uint32_t) {}

  // Firmware update (docs/lua-link.md §7).
  // Wi-Fi is in use (a sync window is open or a scan runs): UBEGIN gets
  // ER BUSY.
  virtual bool wifiInUse() = 0;
  // A request got past the frame checks, the rate limit and the portal
  // check: the firmware confirms itself if it is on trial (§7.4).
  virtual void requestSeen() {}
  // UINFO's boot field: "NEW", "RB" or "-".
  virtual const char* bootState() { return "-"; }
  // UAPPLY succeeded: restart once this reply is on the wire.
  virtual void restartAfterReply() {}
};

struct LinkInfo {
  const char* fw;       // a field: 1..kMaxField bytes of 0x21..0x7E, no '*'
  const char* board;    // XIAO, SUPERMINI, OTHER
  const char* variant;  // NMEA (the CRSF build has no link)
};

// What the last complete line was (Handler::lastLine()).
enum class LineKind : uint8_t {
  None,     // no line yet
  Noise,    // ignored, no reply (not a frame, or a "+" line with nothing to send)
  Damaged,  // a frame refused with ER CRC, ER VERSION or ER FORMAT
  Request,  // a valid request (the frame's shape and CRC are right): answered
  Piece,    // a "+<offset>" line answered with a piece of the pending reply
};

class Handler {
 public:
  // builtIn: the usable secrets.h networks (valid, non-empty SSIDs), in order.
  // flash: the inactive OTA slot for UBEGIN..UAPPLY; nullptr = no updates.
  Handler(LinkHost& host, NetworkManager& nets, const NetworkRef* builtIn, size_t builtInCount,
          const LinkInfo& info, update::Flash* flash = nullptr);

  // One received byte. Returns the length of the reply to send (in reply()),
  // or 0 when there is nothing to send.
  size_t feed(uint8_t byte);
  // Call often (every loop) when no byte arrives: drops a partial line once
  // kLineIdleMs passed since its last byte, so a half-received password
  // doesn't sit in RAM. feed() checks the same gap before each byte.
  void idle();
  // The caller could not run the link for gapMs (a stall, see StallWatch),
  // and `queued` bytes arrived meanwhile (what the UART holds now). Call it
  // before feeding any of them. The time-outs that wait for the radio (a
  // half-received line, a paced reply's pieces, the replay cache of a
  // changing request) are moved on by gapMs, so the stall doesn't use them
  // up (a partial line only if it starts "TS": noise before the stall would
  // spoil the first request behind it); and among the next `queued` bytes, a
  // request that repeats the request answered just before it among them
  // (same id and CRC: a client's re-sends while it got no answer) gets no
  // reply: the first copy's reply answers them all.
  void resumed(uint32_t gapMs, size_t queued);
  // The reply to the line just handled waits (the link pin's hand-over,
  // link_pin.h HeldOutput) and nothing is read until it is out. If that line
  // was a request, its copies that queue up meanwhile (a client's re-sends)
  // get no reply of their own: the next resumed() takes it as the request
  // answered just before its backlog. The poll that sends the held reply
  // calls resumed() even when the hold was too short to count as a stall
  // (what arrived meanwhile is a backlog all the same), so this never
  // outlives the hold. Forgotten at the next byte read outside a backlog.
  void replyHeld() { dupCarry_ = lastLine_ == LineKind::Request; }
  // The held reply was dropped (HeldOutput::stale()): its request's copies
  // are the only way left to answer it.
  void replyDropped() { dupCarry_ = false; }
  // The pin went back to NMEA (link_pin.h, the hold time ran out): the next
  // client may want whole replies. Back to the power-up state: window 0,
  // nothing pending.
  void resetWindow() {
    window_ = 0;
    pendLen_ = 0;
  }
  // One whole line without its terminator (feed() calls this).
  size_t handleLine(const char* line, size_t len);
  const char* reply() const { return reply_; }
  // What the last complete line was. The link's auto mode (link_pin.h) takes
  // only a Request as proof that a link client is there.
  LineKind lastLine() const { return lastLine_; }
  // RXWIN's window: 0 = whole replies.
  uint8_t window() const { return window_; }
  // If the reply just handed out is TIME's OK, builds it again from the clock
  // as it is now and returns its length (same id; reply() points to it);
  // otherwise 0 (the reply stands). For a reply that waited before going out
  // (the link pin's hand-over, link_pin.h).
  size_t refreshTime();
  // A paced reply has pieces left to ask for (kept for kPieceKeepMs).
  bool piecePending() const { return pendLen_ > 0; }
  // The longest flash-writing command so far (STATUS "flash"), ms.
  uint32_t longestFlashMs() const { return flashMaxMs_; }
  // A firmware update session is open (UBEGIN .. its end): the firmware
  // keeps Wi-Fi off and the sync schedule still meanwhile.
  bool updating() const { return update_.active(); }

 private:
  enum class Cmd : uint8_t {
    Unknown,
    Hello,
    Status,
    Net,
    Scan,
    ScanR,
    Add,
    Forget,
    Up,
    Down,
    Sync,
    Diag,
    PpwSet,
    PpwClr,
    Wipe,
    Portal,
    UInfo,
    UBegin,
    UData,
    UEnd,
    UApply,
    UAbort,
    Time,
    RxWin,
    Retry,
    RetrySet
  };
  static Cmd command(const Frame& f);
  static bool changes(Cmd c);
  // Refused with ER BUSY while a firmware update session is open.
  static bool blockedByUpdate(Cmd c);
  size_t error(uint16_t id, const char* code, const char* detail = nullptr);
  size_t errorNum(uint16_t id, const char* code, uint32_t v);
  size_t finish(uint16_t id);
  size_t run(Cmd c, const Frame& f);
  // The reply to one line (no pacing); *exempt: a TIME or RXWIN reply.
  size_t answer(const char* line, size_t len, bool* exempt);
  // Pacing: the reply of n bytes in reply_ goes out whole or as its first
  // piece; returns what to send now.
  size_t pace(size_t n, bool exempt);
  size_t piece(const char* line, size_t len);
  size_t doTime(const Frame& f);
  size_t doRxWin(const Frame& f);
  bool rateAllow(uint32_t now);
  size_t doStatus(const Frame& f);
  size_t doDiag(const Frame& f);
  size_t doNet(const Frame& f);
  size_t doScanR(const Frame& f);
  size_t doAdd(const Frame& f);
  size_t doMove(Cmd c, const Frame& f);
  size_t doPpwSet(const Frame& f);
  size_t doRetry(const Frame& f);
  size_t doRetrySet(const Frame& f);
  size_t doUInfo(const Frame& f);
  size_t doUBegin(const Frame& f);
  size_t doUData(const Frame& f);
  size_t doUEnd(const Frame& f);
  size_t doUApply(const Frame& f);
  void flashTook(uint32_t ms);
  size_t netResult(uint16_t id, NetResult r);
  // A mutating NetworkManager call, timed and paced.
  void flashBegin();
  void flashEnd();
  size_t entryCount() const;
  // Entry k of the combined list (secrets.h first, then the portal list);
  // k < entryCount(). pass is never nullptr: "" for an open network.
  struct Entry {
    bool fromPortal;
    size_t slot;
    const char* ssid;
    const char* pass;
  };
  Entry entryAt(size_t k) const;

  LinkHost& host_;
  NetworkManager& nets_;
  const NetworkRef* builtIn_;
  size_t builtInCount_;
  LinkInfo info_;
  LineReader reader_;
  uint32_t lastByteMs_;  // when feed() got the last byte
  ReplyBuilder out_;
  // The rate limit: the last kRateMax accepted requests' times, a ring.
  uint32_t rateMs_[kRateMax];
  uint8_t rateNext_;
  uint8_t rateFill_;
  bool wrote_;
  uint32_t lastWriteMs_;
  uint32_t flashStartMs_;
  uint32_t flashMaxMs_;
  // The last changing request and its reply.
  bool cached_;
  uint16_t cacheId_;
  uint16_t cacheCrc_;
  uint32_t cacheMs_;
  char cacheReply_[kMaxReplyLine + 1];
  size_t cacheLen_;
  const char* reply_;
  update::Session update_;
  LineKind lastLine_;
  uint8_t window_;
  // The paced reply being handed out (pendLen_ 0: none).
  char pend_[kMaxReplyLine + 1];
  size_t pendLen_;
  uint32_t pendMs_;  // its first piece or its last "+" line
  // After resumed(): bytes still to come that queued up during the stall;
  // the line being handled ended among them; the last request answered
  // among them (its id and CRC), whose copies get no reply.
  size_t backlog_;
  bool lineQueued_;
  bool dupValid_;
  uint16_t dupId_;
  uint16_t dupCrc_;
  // The last well-formed request (its id and CRC), and replyHeld() was
  // called for it: the next resumed() starts its backlog with it.
  uint16_t lastReqId_;
  uint16_t lastReqCrc_;
  bool dupCarry_;
  // The last line was a TIME request answered OK: its id (refreshTime()).
  bool timeOk_;
  uint16_t timeId_;
};

}  // namespace link
}  // namespace tsync
