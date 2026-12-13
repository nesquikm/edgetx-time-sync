// The radio side of the Lua link inside EdgeTX's own test build (gtests-radio), talking to a REAL ESP32 (or
// test/hw/esp32_emu.cpp) on a serial device: test/edgetx/bridge.sh copies this file to radio/src/tests/.
//
// The serial path is EdgeTX's: serialInit(SP_AUX1, UART_MODE_LUA) installs a driver whose sendByte/getByte
// are what serialWrite()/serialRead() call (serial.cpp serialSetCallBacks -> luaSetSendCb /
// luaSetGetSerialByte). This driver stands for the STM32 AUX UART and forwards to the device in TSYNC_TTY
// (raw 115200 8N1, non-blocking), in real time:
//   * TX: a 512-byte ring (511 usable) that DROPS what doesn't fit, drained at 115200 baud (11.52 bytes/ms
//     of wall-clock time), as EdgeTX's LUA-port transmit FIFO;
//   * RX: a circular-DMA ring, 512 bytes on colour radios and 32 on monochrome ones, that keeps one slot free
//     and silently wraps over unread bytes (stm32_serial_driver.cpp; overruns are counted);
//   * g_tmr10ms (getTime()) follows the wall clock, so the ESP32's 1 s / 15 s timers and the script's
//     timeouts meet as on a radio; the RTC ticks once a second.
// Tests (skipped without TSYNC_TTY):
//   TsyncBridge.SetsTheClock: radio/SCRIPTS/FUNCTIONS/tsync.lua as a Global Function (luaTask, the scheduler
//     the radio uses) until EdgeTX's RTC holds the device's TIME + the Time zone (TSYNC_TZ, hours, default 2).
//   UpdateBridge.Install: test/hw/lbench.lua (link.lua + update.lua driven as color.lua drives them) as a
//     standalone script in a Lua state made as standalone_lua.cpp makes one (luaRegisterLibraries,
//     luaLoadScriptFileToState, init, then run() every TSYNC_RUN_MS, 50 by default), with the simulated SD
//     card at TSYNC_SD (tools/lua_bench.py sd ...): installs the image there, through the confirmation.
#include "gtests.h"

#if defined(LUA)

#include <fcntl.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <string>

#include "edgetx.h"
#include "hal/serial_port.h"
#include "location.h"
#include "lua/lua_api.h"
#include "lua/lua_states.h"
#include "rtc.h"

extern tmr10ms_t luaCycleStart;
extern etx_serial_port_t* serialPorts[MAX_AUX_SERIAL];
extern int custom_lua_atpanic(lua_State* L);
void simuFatfsSetPaths(const char* sdPath, const char* settingsPath);

namespace {

#if defined(COLORLCD)
constexpr unsigned kRxRing = 512;
#else
constexpr unsigned kRxRing = 32;
#endif
constexpr unsigned kTxFifo = 511;

int g_fd = -1;
uint8_t g_rx[kRxRing];
unsigned g_rxW = 0, g_rxR = 0, g_rxOverruns = 0;
std::string g_tx;  // the TX FIFO
unsigned g_txDrops = 0, g_txMax = 0;
uint64_t g_txTotal = 0, g_rxTotal = 0;
double g_credit = 0;
std::chrono::steady_clock::time_point g_t0, g_lastPump;
tmr10ms_t g_base = 0;
std::string g_lineTx, g_lineRx;  // for the exchange log
bool g_logLines = true;

int ctx_dummy;
void* d_init(void*, const etx_serial_init*) { return &ctx_dummy; }
void d_deinit(void*) {}
void d_send_byte(void*, uint8_t b) {
  if (g_tx.size() >= kTxFifo) {
    ++g_txDrops;
    return;
  }
  g_tx.push_back((char)b);
  if (g_tx.size() > g_txMax) g_txMax = g_tx.size();
}
void d_send_buffer(void* c, const uint8_t* b, uint32_t l) {
  while (l--) d_send_byte(c, *b++);
}
bool d_tx_completed(void*) { return g_tx.empty(); }
int d_get_byte(void*, uint8_t* b) {
  if (g_rxR == g_rxW) return 0;
  *b = g_rx[g_rxR];
  g_rxR = (g_rxR + 1) % kRxRing;
  return 1;
}
void d_set_baudrate(void*, uint32_t) {}
const etx_serial_driver_t bridge_drv = {
    .init = d_init, .deinit = d_deinit, .sendByte = d_send_byte, .sendBuffer = d_send_buffer,
    .txCompleted = d_tx_completed, .waitForTxCompleted = nullptr, .enableRx = nullptr,
    .getByte = d_get_byte, .getLastByte = nullptr, .getBufferedBytes = nullptr, .copyRxBuffer = nullptr,
    .clearRxBuffer = nullptr, .getBaudrate = nullptr, .setBaudrate = d_set_baudrate, .setPolarity = nullptr,
    .setHWOption = nullptr, .setReceiveCb = nullptr, .setIdleCb = nullptr, .setBaudrateCb = nullptr,
};
etx_serial_port_t bridgePort = {"AUX1", &bridge_drv, nullptr, nullptr};

double wallMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_t0).count();
}

void showLine(const char* dir, std::string& acc, uint8_t b) {
  if (!g_logLines) return;
  if (b == '\n' || b == '\r') {
    if (acc.compare(0, 4, "TS1 ") == 0) {
      // UDATA lines are long and many: show their head only
      bool udata = acc.find(" UDATA ") != std::string::npos;
      printf("  %9.3f s %s %s%s\n", wallMs() / 1000, dir, udata ? acc.substr(0, 24).c_str() : acc.c_str(),
             udata ? "..." : "");
    }
    acc.clear();
  } else if (acc.size() < 240) {
    acc.push_back((char)b);
  }
}

bool openTty(const char* path) {
  g_fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (g_fd < 0) return false;
  // nobody else on the line meanwhile (lua_link.py, a terminal, another bench run): the advisory lock
  // pyserial's exclusive=True takes, and TIOCEXCL so that a later open() fails
  if (flock(g_fd, LOCK_EX | LOCK_NB) != 0 || ioctl(g_fd, TIOCEXCL) != 0) {
    printf("  bridge: %s is in use by another program\n", path);
    close(g_fd);
    g_fd = -1;
    return false;
  }
  struct termios t;
  if (tcgetattr(g_fd, &t) != 0) return false;
  cfmakeraw(&t);
  t.c_cflag |= CLOCAL | CREAD;
  t.c_cflag &= ~(CRTSCTS | CSTOPB | PARENB);
  t.c_cc[VMIN] = 0;
  t.c_cc[VTIME] = 0;
  cfsetispeed(&t, B115200);
  cfsetospeed(&t, B115200);
  if (tcsetattr(g_fd, TCSANOW, &t) != 0) return false;
  tcflush(g_fd, TCIOFLUSH);
  return true;
}

// The UART and the clock, in step with the wall clock.
void pump() {
  auto now = std::chrono::steady_clock::now();
  double ms = std::chrono::duration<double, std::milli>(now - g_lastPump).count();
  g_lastPump = now;
  uint8_t buf[1024];
  ssize_t n = read(g_fd, buf, sizeof buf);
  for (ssize_t i = 0; i < n; i++) {
    g_rx[g_rxW] = buf[i];
    g_rxW = (g_rxW + 1) % kRxRing;
    if (g_rxW == g_rxR) ++g_rxOverruns;  // the DMA lapped the reader: what was unread now reads as empty
    showLine("ESP32 ->", g_lineRx, buf[i]);
  }
  if (n > 0) g_rxTotal += (uint64_t)n;
  g_credit = g_tx.empty() ? 0 : g_credit + ms * 11.52;
  size_t k = std::min((size_t)g_credit, g_tx.size());
  if (k > 0) {
    ssize_t w = write(g_fd, g_tx.data(), k);
    if (w > 0) {
      for (ssize_t i = 0; i < w; i++) showLine("radio ->", g_lineTx, (uint8_t)g_tx[i]);
      g_tx.erase(0, (size_t)w);
      g_credit -= (double)w;
      g_txTotal += (uint64_t)w;
    }
  }
  g_tmr10ms = g_base + (tmr10ms_t)(wallMs() / 10);
}

// Pumps for ms of wall-clock time.
void pumpFor(double ms) {
  double end = wallMs() + ms;
  while (wallMs() < end) {
    pump();
    usleep(500);
  }
}

bool bridgeBegin(tmr10ms_t base) {
  const char* tty = getenv("TSYNC_TTY");
  if (!tty || !*tty) return false;
  if (!openTty(tty)) {
    ADD_FAILURE() << "can't open " << tty;
    return false;
  }
  g_rxW = g_rxR = g_rxOverruns = 0;
  g_tx.clear();
  g_txDrops = g_txMax = 0;
  g_txTotal = g_rxTotal = 0;
  g_credit = 0;
  g_base = base;
  g_t0 = g_lastPump = std::chrono::steady_clock::now();
  g_tmr10ms = base;
  serialPorts[SP_AUX1] = &bridgePort;
  serialInit(SP_AUX1, UART_MODE_LUA);
  printf("  bridge: %s, RX ring %u bytes, TX FIFO %u bytes, 115200 baud\n", tty, kRxRing, kTxFifo + 1);
  return true;
}

void bridgeEnd() {
  serialInit(SP_AUX1, UART_MODE_NONE);
  serialPorts[SP_AUX1] = nullptr;
  if (g_fd >= 0) {
    ioctl(g_fd, TIOCNXCL);  // cleared explicitly: some drivers keep it while another holder has the device
    close(g_fd);
  }
  g_fd = -1;
}

int envInt(const char* name, int def) {
  const char* v = getenv(name);
  return v && *v ? atoi(v) : def;
}

}  // namespace

#if defined(RTCLOCK)
TEST(TsyncBridge, SetsTheClock)
{
  if (!getenv("TSYNC_TTY")) GTEST_SKIP() << "TSYNC_TTY not set: no device to talk to";
  const int tz = envInt("TSYNC_TZ", 2), runMs = envInt("TSYNC_RUN_MS", 50), limitS = envInt("TSYNC_LIMIT_S", 30);
  SYSTEM_RESET(); MODEL_RESET(); MIXER_RESET(); setModelDefaults(); RADIO_RESET();
  TELEMETRY_RESET();
  telemetryStreaming = 0;
  allowNewSensors = false;
  g_eeGeneral.adjustRTC = 1;
  g_eeGeneral.timezone = tz;
  g_eeGeneral.timezoneMinutes = 0;
  TelemetrySensor& s = g_model.telemetrySensors[0];   // tsync.lua's sensor: Custom, 0x5453, subId 0, instance 1
  s.type = TELEM_TYPE_CUSTOM; s.id = 0x5453; s.subId = 0; s.instance = 1; s.unit = UNIT_DATETIME;
  memcpy(s.label, "Date", 4);
  CustomFunctionData& cf = g_eeGeneral.customFn[0];   // SYS > Global Functions: ON, Lua Script, tsync
  memset(&cf, 0, sizeof(cf));
  cf.swtch = SWSRC_ON; cf.func = FUNC_PLAY_SCRIPT; cf.active = 1; cf.repeat = 0;
  strncpy(cf.play.name, "tsync", LEN_FUNCTION_NAME);
  // 60 s after power-on: tsync.lua's first request comes 1 s in (it waits for 61 s, as EdgeTX ignores
  // clock updates before that)
  ASSERT_TRUE(bridgeBegin(6000));
  struct gtm t0 = {};
  t0.tm_year = 2020 - TM_YEAR_BASE; t0.tm_mon = 0; t0.tm_mday = 1; t0.tm_hour = 12;
  g_rtcTime = gmktime(&t0);
  luaInitMainState();
  luaState = INTERPRETER_RELOAD_PERMANENT_SCRIPTS;
  double lastSec = 0, nextRun = 0;
  bool set = false;
  long diff = 0;
  while (wallMs() < limitS * 1000.0) {
    pump();
    if (wallMs() - lastSec >= 1000) { lastSec += 1000; g_rtcTime++; }   // edgetx.cpp ticks it once a second
    if (wallMs() >= nextRun) {
      nextRun += runMs;
      luaTask(false);
      diff = (long)(g_rtcTime - (gtime_t)(time(nullptr) + tz * 3600));
      if (!set && labs(diff) <= 2) {
        set = true;
        struct gtm g; gettime(&g);
        printf("  %9.3f s RTC = %04d-%02d-%02d %02d:%02d:%02d (UTC%+d), this computer's UTC + zone %+ld s\n",
               wallMs() / 1000, g.tm_year + TM_YEAR_BASE, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec,
               tz, diff);
        // tsync.lua's next request is ~65 s away: none may come in the next 1.5 s of its own run()s
        const uint64_t tx = g_txTotal;
        const double until = wallMs() + 1500;
        while (wallMs() < until) {
          pump();
          if (wallMs() >= nextRun) { nextRun += runMs; luaTask(false); }
          usleep(500);
        }
        while (!g_tx.empty()) pumpFor(10);
        EXPECT_EQ(g_txTotal, tx) << "tsync.lua sent again right after setting the clock";
        break;
      }
    }
    usleep(500);
  }
  printf("  luaState=%d, RX overruns %u, TX drops %u, bytes radio->ESP32 %llu, ESP32->radio %llu\n", luaState,
         g_rxOverruns, g_txDrops, (unsigned long long)g_txTotal, (unsigned long long)g_rxTotal);
  bridgeEnd();
  EXPECT_TRUE(set) << "EdgeTX's RTC never got within 2 s of this computer's UTC + " << tz << " h (last diff "
                   << diff << " s; the ESP32's clock must be NTP-synced)";
  EXPECT_EQ(g_txDrops, 0u);
}
#endif

#if defined(COLORLCD)  // the update is the colour tool's (docs/lua-link.md §6.2: none on monochrome radios)
namespace {
std::string luaString(lua_State* L, const char* code) {
  std::string out;
  if (luaL_dostring(L, code) == LUA_OK) {
    if (lua_isstring(L, -1)) out = lua_tostring(L, -1);
  } else {
    out = std::string("lua error: ") + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "?");
  }
  lua_settop(L, 0);
  return out;
}
void drainLog(lua_State* L) {
  std::string s = luaString(L, "local B = LBENCH if not B then return '' end "
                               "local s = table.concat(B.log, '\\n') B.log = {} return s");
  if (!s.empty()) printf("%s\n", s.c_str());
  fflush(stdout);
}
std::string kvGet(lua_State* L, const char* k) {
  std::string code = std::string("return LBENCH and LBENCH.kv['") + k + "'] or ''";
  return luaString(L, code.c_str());
}
}  // namespace

TEST(UpdateBridge, Install)
{
  if (!getenv("TSYNC_TTY")) GTEST_SKIP() << "TSYNC_TTY not set: no device to talk to";
  const char* sd = getenv("TSYNC_SD");
  ASSERT_TRUE(sd && *sd) << "TSYNC_SD: the SD folder (tools/lua_bench.py sd DIR --image F.bin)";
  const int runMs = envInt("TSYNC_RUN_MS", 50), limitS = envInt("TSYNC_LIMIT_S", 900);
  g_logLines = envInt("TSYNC_SHOW_LINES", 0) != 0;
  simuFatfsSetPaths(sd, nullptr);
  ASSERT_TRUE(bridgeBegin(50000));   // the radio has been on for 500 s
  // A state as luaExecStandalone (gui/colorlcd/standalone_lua.cpp) makes one for a tool.
  lua_State* L = luaL_newstate();
  ASSERT_NE(L, nullptr);
  lua_atpanic(L, &custom_lua_atpanic);
  luaRegisterLibraries(L);
  int initRef = LUA_REFNIL, runRef = LUA_REFNIL;
  ASSERT_EQ(luaLoadScriptFileToState(L, "/SCRIPTS/TOOLS/TimeSync/lbench.lua", LUA_SCRIPT_LOAD_MODE), SCRIPT_OK);
  ASSERT_EQ(lua_pcall(L, 0, 1, 0), LUA_OK) << lua_tostring(L, -1);
  ASSERT_TRUE(lua_istable(L, -1));
  lua_getfield(L, -1, "init");
  initRef = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_getfield(L, -1, "run");
  runRef = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_settop(L, 0);
  lua_rawgeti(L, LUA_REGISTRYINDEX, initRef);
  ASSERT_EQ(lua_pcall(L, 0, 0, 0), LUA_OK) << lua_tostring(L, -1);
  drainLog(L);
  // Before init() drained it, the ring took whatever came while nothing read it (auto mode's NMEA junk, as on a
  // radio before the tool opens): laps then are expected. From here on none may happen.
  const unsigned junkOverruns = g_rxOverruns;
  g_rxOverruns = 0;
  double nextRun = runMs, maxRunMs = 0, sumRunMs = 0;
  unsigned runs = 0, late = 0;
  bool ended = false;
  while (wallMs() < limitS * 1000.0) {
    pump();
    if (wallMs() >= nextRun) {
      nextRun += runMs;
      if (nextRun < wallMs()) { ++late; nextRun = wallMs() + runMs; }
      double t = wallMs();
      lua_rawgeti(L, LUA_REGISTRYINDEX, runRef);
      lua_pushunsigned(L, 0);   // no event
      int rc = lua_pcall(L, 1, 1, 0);
      double took = wallMs() - t;
      sumRunMs += took;
      if (took > maxRunMs) maxRunMs = took;
      ++runs;
      if (rc != LUA_OK) {
        ADD_FAILURE() << "run(): " << lua_tostring(L, -1);
        break;
      }
      int ret = lua_isnumber(L, -1) ? (int)lua_tointeger(L, -1) : -1;
      lua_settop(L, 0);
      drainLog(L);
      if (ret != 0) { ended = true; break; }
    }
    usleep(500);
  }
  std::string kind = kvGet(L, "result_kind"), text = kvGet(L, "result_text");
  std::string afterFw = kvGet(L, "after_fw"), afterBoot = kvGet(L, "after_boot"), afterSess = kvGet(L, "after_sess");
  std::string before = kvGet(L, "before_fw"), t0 = kvGet(L, "t_start_ms"), t2 = kvGet(L, "t_data_end_ms");
  // the data phase counts from UBEGIN's answer (t_data_start_ms): the wait before it (ER BUSY while a
  // sync runs, a silence) is printed apart; an older lbench.lua without it counts from t_start_ms
  std::string t1 = kvGet(L, "t_data_start_ms");
  std::string lines = kvGet(L, "lines"), restarts = kvGet(L, "restarts"), bytes = kvGet(L, "line_bytes");
  std::string notes = kvGet(L, "notes"), ubegins = kvGet(L, "ubegins");
  std::string expect = getenv("TSYNC_EXPECT_FW") ? getenv("TSYNC_EXPECT_FW") : "";
  printf("  result: %s: %s\n  before: %s; after: fw %s, boot %s, sess %s\n", kind.c_str(), text.c_str(),
         before.c_str(), afterFw.c_str(), afterBoot.c_str(), afterSess.c_str());
  printf("  UDATA lines %s, restarts %s, line bytes %s, tool notes %s; %u run() calls (%u late), run() max %.2f ms, "
         "mean %.3f ms\n",
         lines.c_str(), restarts.c_str(), bytes.c_str(), notes.empty() ? "0" : notes.c_str(), runs, late, maxRunMs,
         runs ? sumRunMs / runs : 0.0);
  printf("  radio model: TX FIFO max %u of %u, TX drops %u, RX overruns %u (%u before the tool started); "
         "Lua heap now %u KB\n", g_txMax, kTxFifo, g_txDrops, g_rxOverruns, junkOverruns,
         (unsigned)lua_gc(L, LUA_GCCOUNT, 0));
  if (t1.empty()) t1 = t0;
  if (!t1.empty() && !t2.empty()) {
    double secs = (atof(t2.c_str()) - atof(t1.c_str())) / 1000.0;
    const char* sz = getenv("TSYNC_SIZE");
    if (sz && secs > 0) printf("  data phase %.1f s: %.0f B/s\n", secs, atof(sz) / secs);
    else printf("  data phase %.1f s\n", secs);
    if (!t0.empty() && t1 != t0) printf("  begin phase (waiting for UBEGIN's answer) %.1f s, UBEGIN sent %s\n",
                                        (atof(t1.c_str()) - atof(t0.c_str())) / 1000.0,
                                        ubegins.empty() ? "?" : ubegins.c_str());
  }
  lua_close(L);
  bridgeEnd();
  simuFatfsSetPaths(TESTS_PATH, nullptr);
  EXPECT_TRUE(ended) << "the driver didn't finish within " << limitS << " s";
  EXPECT_EQ(kind, "updated");
  EXPECT_EQ(restarts, "0") << "an untouched line needs no restart of the data pipeline (lost lines: pacing)";
  if (!expect.empty()) EXPECT_EQ(afterFw, expect);
  EXPECT_EQ(afterBoot, "NEW");
  EXPECT_EQ(afterSess, "IDLE");
  EXPECT_EQ(g_txDrops, 0u);
  EXPECT_EQ(g_rxOverruns, 0u);
}
#endif

#endif
