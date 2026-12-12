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
  // One whole line without its terminator (feed() calls this).
  size_t handleLine(const char* line, size_t len);
  const char* reply() const { return reply_; }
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
    UAbort
  };
  static Cmd command(const Frame& f);
  static bool changes(Cmd c);
  // Refused with ER BUSY while a firmware update session is open.
  static bool blockedByUpdate(Cmd c);
  size_t error(uint16_t id, const char* code, const char* detail = nullptr);
  size_t errorNum(uint16_t id, const char* code, uint32_t v);
  size_t finish(uint16_t id);
  size_t run(Cmd c, const Frame& f);
  bool rateAllow(uint32_t now);
  size_t doStatus(const Frame& f);
  size_t doDiag(const Frame& f);
  size_t doNet(const Frame& f);
  size_t doScanR(const Frame& f);
  size_t doAdd(const Frame& f);
  size_t doMove(Cmd c, const Frame& f);
  size_t doPpwSet(const Frame& f);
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
};

}  // namespace link
}  // namespace tsync
