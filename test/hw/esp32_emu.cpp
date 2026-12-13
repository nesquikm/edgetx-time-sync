// A bench stand-in for the ESP32 on a pseudo-terminal: the firmware's own Lua-link code
// (lib/tsync_core: link_handler, lua_link, update_session, image_check, sha256, network_manager) behind
// a host that models what the radio's tools can see of the real board:
//   * the UART at 115200 baud: replies leave at 11.52 bytes/ms, never faster;
//   * auto mode (docs/lua-link.md §1.1): junk on the line (the 9600-baud NMEA read at 115200) until the
//     first valid request, then the pin hand-over (0..100 ms), LF, 100 ms, LF, the reply (TIME rebuilt);
//     back to junk after 90 s without a valid request;
//   * a firmware update (§7): each 4 KB sector write blocks the loop for the NMEA wait (0..120 ms) plus
//     erase + program (55 ms); meanwhile the UART keeps only 128 bytes (the hardware FIFO), the rest is
//     lost, as the spec's sender rule assumes. UEND reads the slot back (300 ms) and checks the appended
//     SHA-256. UAPPLY's OK goes out, then a restart (silent for --boot-ms) into the new image, on trial:
//     the first request past the portal check confirms it (UINFO boot NEW); none within --trial-s and it
//     rolls back (another restart, UINFO boot RB, the old version).
// Not modelled: Wi-Fi, NTP (the clock is this computer's, always "synced"), the portal, flash wear.
//
//   S=lib/tsync_core/src; c++ -std=gnu++17 -O1 -I$S test/hw/esp32_emu.cpp $S/{link_handler,lua_link,update_session,
//     image_check,sha256,network_manager,network_priority,sync_diag,civil_time,sync_policy,wifi_sync,portal_networks}.cpp
//     -o esp32_emu                                  (tools/lua_bench.py emu does this)
//   ./esp32_emu [--fw 0.2.0+emu] [--board XIAO] [--trial-s 300] [--boot-ms 1500] [--auto 1] [--new-dead]
// prints "PTY /dev/ttysNNN" on stdout once the pty is ready, and its log (as the USB log would) on stderr.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include <chrono>
#include <deque>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "image_check.h"
#include "link_handler.h"
#include "link_pin.h"
#include "network_manager.h"
#include "sha256.h"
#include "update_session.h"

using namespace tsync;
using namespace tsync::link;

static const auto kStart = std::chrono::steady_clock::now();
static uint32_t nowMs() {
  return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - kStart)
      .count();
}
static void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "[%7.3f] ", nowMs() / 1000.0);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fflush(stderr);
}

// ------------------------------------------------------------------ options --
struct Opts {
  std::string fw = "0.2.0+emu", board = "XIAO", variant = "NMEA";
  uint32_t trialS = 300, bootMs = 1500, holdS = 90, flashMs = 55, nmeaWaitMax = 120, busyS = 0;
  bool autoMode = true, newDead = false;
  unsigned seed = 1;
};
static Opts O;

// -------------------------------------------------------------------- store --
class MemStore : public NetStore {
 public:
  bool hasList = false;
  std::vector<uint8_t> blob;
  Read loadList(uint8_t* buf, size_t cap, size_t* len) override {
    if (!hasList) return Read::Absent;
    if (blob.size() > cap) return Read::Error;
    memcpy(buf, blob.data(), blob.size());
    *len = blob.size();
    return Read::Ok;
  }
  bool saveList(const uint8_t* b, size_t n) override {
    blob.assign(b, b + n);
    hasList = true;
    return true;
  }
  Read loadPortalPassword(char*, size_t) override { return Read::Absent; }
  bool savePortalPassword(const char*) override { return true; }
  bool clearPortalPassword() override { return true; }
  bool migrated() override { return true; }
  bool setMigrated() override { return true; }
  bool wipe() override {
    hasList = false;
    blob.clear();
    return true;
  }
};

// ---------------------------------------------------------- the two OTA slots --
struct Slot {
  std::string version;
  std::vector<uint8_t> image;
  bool invalid = false;
};
static Slot g_slot[2];
static int g_running = 0, g_bootSlot = 0;
static bool g_trial = false, g_confirmed = false;
static uint32_t g_trialStart = 0;
static uint32_t g_busyUntil = 0;  // the loop task is blocked (flash write, link settle) until then
static std::mt19937 g_rng(1);

static uint32_t rnd(uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(g_rng); }

class EmuFlash : public update::Flash {
 public:
  std::vector<uint8_t> buf;
  uint32_t want = 0, sectors = 0;
  bool open = false, verified = false;
  int target() const { return 1 - g_running; }
  uint32_t capacity() override { return 1310720; }
  bool begin(uint32_t size) override {
    buf.clear();
    want = size;
    sectors = 0;
    open = true;
    verified = false;
    logf("[ota] receiving %u bytes into slot ota_%d (Wi-Fi stays off until the update ends)\n", size, target());
    return true;
  }
  bool write(const uint8_t* d, size_t n) override {
    const uint32_t wait = rnd(0, O.nmeaWaitMax), ms = wait + O.flashMs;
    g_busyUntil = nowMs() + ms;
    buf.insert(buf.end(), d, d + n);
    ++sectors;
    if (sectors % 32 == 1 || buf.size() >= want)
      logf("[link] flash write: %u ms (update, %zu bytes in, %u ms waiting for NMEA)\n", ms, buf.size(), wait);
    return true;
  }
  bool finish() override {
    open = false;
    g_busyUntil = nowMs() + 300;  // esp_ota_end reads the slot back
    if (buf.size() != want || want < image::kMinImage) return false;
    uint8_t h[32];
    Sha256 s;
    s.update(buf.data(), buf.size() - 32);
    s.finish(h);
    if (memcmp(h, buf.data() + buf.size() - 32, 32) != 0) {
      logf("[ota] the image in slot ota_%d failed the IDF check\n", target());
      return false;
    }
    verified = true;
    logf("[ota] image verified (%zu bytes): waiting for UAPPLY\n", buf.size());
    return true;
  }
  bool activate() override {
    if (!verified) return false;
    g_busyUntil = nowMs() + 30;
    image::Desc d;
    Slot& s = g_slot[target()];
    s.image = buf;
    s.version = image::parseDesc(buf.data() + image::kDescOffset, image::kDescLen, d) ? d.version : "?";
    s.invalid = false;
    g_bootSlot = target();
    logf("[ota] slot ota_%d (%s) is the boot slot: restarting into it once the reply is out\n", target(),
         s.version.c_str());
    verified = false;
    return true;
  }
  void abort() override {
    if (open) logf("[ota] update discarded (%zu bytes were in): the running firmware stays\n", buf.size());
    open = false;
    verified = false;
    buf.clear();
  }
};

// ------------------------------------------------------------------- host --
static bool g_restartAfterReply = false;

class EmuHost : public LinkHost {
 public:
  uint32_t nowMs() override { return ::nowMs(); }
  bool portalRunning() override { return false; }
  void status(Status& s) override {
    memset(&s, 0, sizeof s);
    s.synced = true;
    s.utc = (int32_t)time(nullptr);
    s.last = s.utc - 600;
    s.state = SyncState::Done;
    s.wifi = WifiUse::Off;
    s.src = 'S';
    s.rssi = -61;
    strcpy(s.ssid, "bench");
    s.ntp = "pool.ntp.org";
  }
  void diag(Diag& d) override {
    memset(&d, 0, sizeof d);
    d.windows = 1;
    d.res = DiagResult::Ok;
    d.att = 1;
    d.max = 3;
  }
  void timeNow(TimeNow& t) override {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    t.synced = true;
    t.sec = ts.tv_sec;
    t.usec = (uint32_t)(ts.tv_nsec / 1000);
    t.lastSync = ts.tv_sec - 600;
  }
  ScanStart startScan() override { return ScanStart::Failed; }
  ScanState scanState() override { return ScanState::Failed; }
  size_t scanCount() override { return 0; }
  bool scanEntry(size_t, ScanResult&) override { return false; }
  SyncNow requestSync() override { return SyncNow::Running; }
  PortalOpen openPortal() override { return PortalOpen::Disabled; }
  void listChanged() override {}
  bool wifiInUse() override { return ::nowMs() < O.busyS * 1000; }
  void requestSeen() override {
    if (!g_trial) return;
    g_trial = false;
    g_confirmed = true;
    logf("[ota] the link works: new firmware %s confirmed\n", g_slot[g_running].version.c_str());
  }
  const char* bootState() override {
    if (g_confirmed) return "NEW";
    return g_slot[1 - g_running].invalid ? "RB" : "-";
  }
  void restartAfterReply() override { g_restartAfterReply = true; }
};

// ------------------------------------------------------------- the wire out --
struct OutByte {
  uint8_t b;
  uint32_t at;  // not before
};
static std::deque<OutByte> g_out;
static void sendOut(const char* p, size_t n, uint32_t at) {
  for (size_t i = 0; i < n; i++) g_out.push_back({(uint8_t)p[i], at});
}

static int g_master = -1, g_slave = -1;
static double g_credit = 0;
static uint64_t g_unheard = 0;  // bytes sent while the pty was full  // bytes the 115200-baud UART may send now
static uint32_t g_lastPump = 0;
static void pumpOut() {
  const uint32_t now = nowMs();
  g_credit += (now - g_lastPump) * 11.52;
  g_lastPump = now;
  if (g_credit > 24) g_credit = 24;
  uint8_t buf[64];
  size_t n = 0;
  while (!g_out.empty() && g_out.front().at <= now && g_credit >= 1 && n < sizeof buf) {
    buf[n++] = g_out.front().b;
    g_out.pop_front();
    g_credit -= 1;
  }
  if (n > 0) {
    // A UART never waits for its listener: what the pty can't take (nobody reads it) is gone, as bytes on a
    // wire nobody listens to.
    ssize_t w = write(g_master, buf, n);
    if (w < (ssize_t)n) g_unheard += n - (size_t)(w < 0 ? 0 : w);
  }
}

// ---------------------------------------------------------------- firmware --
enum class Run : uint8_t { Booting, Up, Dead };
static Run g_run = Run::Booting;
static uint32_t g_bootDone = 0;
static MemStore g_store;
static std::unique_ptr<NetworkManager> g_nets;
static EmuHost g_host;
static EmuFlash g_flash;
static std::unique_ptr<Handler> g_link;
static LinkInfo g_info;
static std::string g_fwField;
// auto mode
static bool g_pinLink = false, g_needLf = true;
static uint32_t g_lastRequest = 0, g_nextJunk = 0;
static uint64_t g_lost = 0;  // bytes lost in the 128-byte FIFO during flash writes

static void boot(int slot, const char* why) {
  g_running = slot;
  g_link.reset();
  g_nets.reset(new NetworkManager(g_store, nullptr));
  g_nets->load();
  g_fwField = g_slot[slot].version;
  g_info = {g_fwField.c_str(), O.board.c_str(), O.variant.c_str()};
  g_link.reset(new Handler(g_host, *g_nets, nullptr, 0, g_info, &g_flash));
  g_pinLink = false;
  g_needLf = true;
  g_out.clear();
  g_run = Run::Booting;
  g_bootDone = nowMs() + O.bootMs;
  logf("[boot] %s: firmware %s (slot ota_%d)%s; link up in %u ms\n", why, g_fwField.c_str(), slot,
       g_trial ? ", ON TRIAL" : "", O.bootMs);
}

static void restartInto(int slot, bool trial, const char* why) {
  g_trial = trial;
  g_confirmed = false;
  if (trial) g_trialStart = nowMs();
  boot(slot, why);
  if (trial && O.newDead) {
    g_run = Run::Dead;
    logf("[boot] --new-dead: this firmware's link never answers\n");
  }
}

// One reply from feed(): through the auto-mode pin rules, after any flash write it caused.
static void linkSend(size_t n) {
  const uint32_t now = nowMs();
  const bool request = g_link->lastLine() == LineKind::Request;
  uint32_t at = g_busyUntil > now ? g_busyUntil : now;
  if (O.autoMode) {
    if (!g_pinLink) {
      if (!request) return;  // only a valid request takes the pin from NMEA
      at += rnd(0, 100);     // the NMEA task hands the pin over at its next period
      g_pinLink = true;
      logf("[link] GPIO6: Lua link, 115200 baud (a valid request came; NMEA again after %u s without one)\n",
           O.holdS);
    }
    if (request) g_lastRequest = now;
    if (g_needLf) {
      g_needLf = false;
      sendOut("\n", 1, at);
      at += kLinkSettleMs;
      sendOut("\n", 1, at);
      g_busyUntil = at;  // the loop task waits (delay) meanwhile
      // The firmware rebuilds TIME after the wait, so it tells the clock as it goes out. Here the
      // wait is only scheduled: rebuilt now, it reads 0.1-0.2 s early (TIME rounds to whole seconds).
      const size_t m = g_link->refreshTime();
      if (m > 0) n = m;
    }
  }
  sendOut(g_link->reply(), n, at);
}

static void onByte(uint8_t b) {
  const size_t n = g_link->feed(b);
  if (n > 0) linkSend(n);
}

static void setRaw(int fd) {
  struct termios t;
  if (tcgetattr(fd, &t) != 0) return;
  cfmakeraw(&t);
  cfsetispeed(&t, B115200);
  cfsetospeed(&t, B115200);
  tcsetattr(fd, TCSANOW, &t);
}

static volatile sig_atomic_t g_stop = 0;
static void onSig(int) { g_stop = 1; }

int main(int argc, char** argv) {
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) {
        fprintf(stderr, "%s needs a value\n", a.c_str());
        exit(2);
      }
      return argv[++i];
    };
    if (a == "--fw") O.fw = val();
    else if (a == "--board") O.board = val();
    else if (a == "--variant") O.variant = val();
    else if (a == "--trial-s") O.trialS = (uint32_t)atoi(val().c_str());
    else if (a == "--boot-ms") O.bootMs = (uint32_t)atoi(val().c_str());
    else if (a == "--hold-s") O.holdS = (uint32_t)atoi(val().c_str());
    else if (a == "--flash-ms") O.flashMs = (uint32_t)atoi(val().c_str());
    else if (a == "--busy-s") O.busyS = (uint32_t)atoi(val().c_str());
    else if (a == "--auto") O.autoMode = atoi(val().c_str()) != 0;
    else if (a == "--seed") O.seed = (unsigned)atoi(val().c_str());
    else if (a == "--new-dead") O.newDead = true;
    else {
      fprintf(stderr, "unknown option %s\n", a.c_str());
      return 2;
    }
  }
  g_rng.seed(O.seed);
  signal(SIGINT, onSig);
  signal(SIGTERM, onSig);
  signal(SIGHUP, onSig);
  signal(SIGPIPE, SIG_IGN);
  char name[128];
  if (openpty(&g_master, &g_slave, name, nullptr, nullptr) != 0) {
    perror("openpty");
    return 1;
  }
  setRaw(g_slave);  // no echo, no line discipline: a client sees bytes as a UART would deliver them
  setRaw(g_master);
  fcntl(g_master, F_SETFL, fcntl(g_master, F_GETFL) | O_NONBLOCK);
  // g_slave stays open: the master never sees a hang-up between two clients
  g_slot[0].version = O.fw;
  g_slot[1].version = "";
  restartInto(0, false, "power-up");
  printf("PTY %s\n", name);
  fflush(stdout);

  std::deque<uint8_t> in;  // bytes received, not yet read by the loop task
  bool lastBusy = false;
  size_t fifoDuringBusy = 0;
  const pid_t parent = getppid();
  while (!g_stop) {
    // the bench that started it is gone (killed, not stopped): no emulator left behind
    if (parent != 1 && getppid() != parent) {
      logf("[emu] the parent process is gone\n");
      break;
    }
    const uint32_t now = nowMs();
    // the wire in
    uint8_t buf[512];
    ssize_t r = read(g_master, buf, sizeof buf);
    const bool busy = now < g_busyUntil;
    if (busy && !lastBusy) fifoDuringBusy = in.size();
    lastBusy = busy;
    for (ssize_t i = 0; i < r; i++) {
      if (g_run != Run::Up || g_restartAfterReply) continue;  // booting, dead, or restarting: nothing reads
      if (busy) {
        if (fifoDuringBusy >= 128) {
          ++g_lost;
          continue;
        }
        ++fifoDuringBusy;
      }
      in.push_back(buf[i]);
    }
    if (g_run == Run::Booting && now >= g_bootDone) {
      g_run = Run::Up;
      if (g_trial) g_trialStart = now;  // trialBegin() runs in setup(): the trial counts from there
      logf("[boot] link up (UART0 115200%s)\n", O.autoMode ? ", TX pin carries NMEA until a request" : "");
    }
    // the loop task
    if (g_run == Run::Up && !g_restartAfterReply) {
      int budget = 512;
      while (!in.empty() && nowMs() >= g_busyUntil && budget-- > 0 && !g_restartAfterReply) {
        const uint8_t b = in.front();
        in.pop_front();
        onByte(b);
      }
      if (nowMs() >= g_busyUntil) g_link->idle();
      if (O.autoMode && g_pinLink && g_out.empty() && now - g_lastRequest > O.holdS * 1000) {
        g_pinLink = false;
        g_needLf = true;
        logf("[link] GPIO6: NMEA, 9600 baud (no valid link request for %u s)\n", O.holdS);
      }
      if (O.autoMode && !g_pinLink && now >= g_nextJunk) {
        // a 9600-baud NMEA pair seen by a 115200-baud UART: bytes of broken frames, no LF/CR
        static const uint8_t junk[] = {0x00, 0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF, 0x9F, 0xE6};
        char j[80];
        for (auto& c : j) c = (char)junk[rnd(0, sizeof junk - 1)];
        sendOut(j, sizeof j, now);
        g_nextJunk = now + 100;
      }
    }
    if (g_trial && !g_confirmed && now - g_trialStart >= O.trialS * 1000) {
      logf("[ota] no link request within %u s of the update\n", O.trialS);
      logf("[ota] rolling back to the previous firmware\n");
      g_slot[g_running].invalid = true;
      restartInto(1 - g_running, false, "rollback");
      in.clear();
    }
    pumpOut();
    if (g_restartAfterReply && g_out.empty() && nowMs() >= g_busyUntil) {
      g_restartAfterReply = false;
      in.clear();
      const bool fresh = g_bootSlot != g_running;
      restartInto(g_bootSlot, fresh, "restart after UAPPLY");
    }
    if (g_lost > 0) {
      logf("[uart] %llu bytes lost: the RX FIFO overflowed during a flash write\n", (unsigned long long)g_lost);
      g_lost = 0;
    }
    usleep(500);
  }
  logf("[emu] stopped\n");
  return 0;
}
