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
// sliding window; damaged lines and requests answered ER RATE don't count),
// the portal (ER PORTAL), a repeat of the last changing request (same id and
// CRC within 5 s: its reply again, not executed again), flash pacing (a
// changing request within 500 ms of the previous one: ER WAIT), then the
// command.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "lua_link.h"
#include "network_manager.h"
#include "network_priority.h"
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
  virtual ScanStart startScan() = 0;
  virtual ScanState scanState() = 0;
  virtual size_t scanCount() = 0;
  virtual bool scanEntry(size_t i, ScanResult& r) = 0;
  virtual SyncNow requestSync() = 0;
  // Asks for the setup portal: on Opening the firmware sends this reply and
  // then runs the portal (which ends in a restart).
  virtual PortalOpen openPortal() = 0;
  // The portal list changed: rebuild the priority list (now, or once the
  // running attempt is over). An ADD that changed the list while status()
  // says NoNetworks is followed by requestSync() (its result is ignored).
  virtual void listChanged() = 0;
  // Right before a command that may write flash (the firmware waits for the
  // NMEA task's next sentence pair here), and the time it took.
  virtual void beforeFlashWrite() {}
  virtual void flashWriteTook(uint32_t) {}
};

struct LinkInfo {
  const char* fw;     // a field: 1..kMaxField bytes of 0x21..0x7E, no '*'
  const char* board;  // XIAO, SUPERMINI, OTHER
};

class Handler {
 public:
  // builtIn: the usable secrets.h networks (valid, non-empty SSIDs), in order.
  Handler(LinkHost& host, NetworkManager& nets, const NetworkRef* builtIn, size_t builtInCount,
          const LinkInfo& info);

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

 private:
  enum class Cmd : uint8_t { Unknown, Hello, Status, Net, Scan, ScanR, Add, Forget, Up, Down, Sync, PpwSet, PpwClr, Wipe, Portal };
  static Cmd command(const Frame& f);
  static bool changes(Cmd c);
  size_t error(uint16_t id, const char* code, const char* detail = nullptr);
  size_t finish(uint16_t id);
  size_t run(Cmd c, const Frame& f);
  bool rateAllow(uint32_t now);
  size_t doStatus(const Frame& f);
  size_t doNet(const Frame& f);
  size_t doScanR(const Frame& f);
  size_t doAdd(const Frame& f);
  void startSyncIfParked();
  size_t doMove(Cmd c, const Frame& f);
  size_t doPpwSet(const Frame& f);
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
};

}  // namespace link
}  // namespace tsync
