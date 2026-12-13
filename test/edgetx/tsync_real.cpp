// The repo's radio/SCRIPTS/FUNCTIONS/tsync.lua inside EdgeTX's own test build (gtests-radio): test/edgetx/run.sh
// copies this file to radio/src/tests/ and the script to radio/src/tests/SCRIPTS/FUNCTIONS/tsync.lua. EdgeTX's
// scheduler (luaTask) runs it as a Global Function, over the real Lua serial path (serialInit(SP_AUX1,
// UART_MODE_LUA) -> luaSetGetSerialByte / luaSetSendCb) to a fake ESP32 driver that answers TIME. Checks that
// EdgeTX's RTC ends at the pushed UTC + the Time zone, never moves for utc 0 or for a reply that went stale.
#include "gtests.h"

#if defined(LUA) && defined(RTCLOCK)

#include <string>
#include "edgetx.h"
#include "lua/lua_api.h"
#include "lua/lua_states.h"
#include "rtc.h"
#include "hal/serial_port.h"

extern tmr10ms_t luaCycleStart;
extern etx_serial_port_t* serialPorts[MAX_AUX_SERIAL];

static std::string tx, rx;   // radio -> ESP32, ESP32 -> radio
static int ctx_dummy;
static void* f_init(void*, const etx_serial_init*) { return &ctx_dummy; }
static void f_deinit(void*) {}
static void f_send_byte(void*, uint8_t b) { tx.push_back((char)b); }
static void f_send_buffer(void*, const uint8_t* b, uint32_t l) { tx.append((const char*)b, l); }
static bool f_tx_completed(void*) { return true; }
static int f_get_byte(void*, uint8_t* b)
{
  if (rx.empty()) return 0;
  *b = (uint8_t)rx[0];
  rx.erase(0, 1);
  return 1;
}
static void f_set_baudrate(void*, uint32_t) {}
static const etx_serial_driver_t fake_drv = {
  .init = f_init, .deinit = f_deinit, .sendByte = f_send_byte, .sendBuffer = f_send_buffer,
  .txCompleted = f_tx_completed, .waitForTxCompleted = nullptr, .enableRx = nullptr,
  .getByte = f_get_byte, .getLastByte = nullptr, .getBufferedBytes = nullptr, .copyRxBuffer = nullptr,
  .clearRxBuffer = nullptr, .getBaudrate = nullptr, .setBaudrate = f_set_baudrate, .setPolarity = nullptr,
  .setHWOption = nullptr, .setReceiveCb = nullptr, .setIdleCb = nullptr, .setBaudrateCb = nullptr,
};
static etx_serial_port_t fakePort = { "AUX1", &fake_drv, nullptr, nullptr };

static uint16_t crc16(const std::string& s)   // CRC-16/CCITT-FALSE, docs/lua-link.md section 2
{
  uint16_t c = 0xFFFF;
  for (unsigned char ch : s) {
    c ^= (uint16_t)ch << 8;
    for (int i = 0; i < 8; i++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
  }
  return c;
}

static gtime_t mk(int y, int mo, int d, int h, int mi, int s)
{
  struct gtm t = {};
  t.tm_year = y - TM_YEAR_BASE; t.tm_mon = mo - 1; t.tm_mday = d;
  t.tm_hour = h; t.tm_min = mi; t.tm_sec = s;
  return gmktime(&t);
}
static void at(uint32_t s) { g_tmr10ms = s * 100; luaCycleStart = g_tmr10ms; }
static void cycles(int n) { for (int i = 0; i < n; i++) luaTask(false); }
static void show(const char* tag)
{
  struct gtm t; gettime(&t);
  printf("  [%s] t=%us luaState=%d RTC=%04d-%02d-%02d %02d:%02d:%02d tx=\"%s\"\n", tag, (unsigned)(g_tmr10ms / 100),
         luaState, t.tm_year + TM_YEAR_BASE, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
         std::string(tx).erase(tx.find_last_not_of('\n') + 1).c_str());
}

// The radio's last TIME request -> its reply (prefix: what the ESP32 sends first, e.g. auto mode's LF LF)
static bool answerTime(uint32_t utc, const char* prefix = "")
{
  size_t p = tx.rfind("TS1 ");
  if (p == std::string::npos || tx.size() < p + 18) return false;
  std::string req = tx.substr(p, tx.find('\n', p) - p);
  std::string id = req.substr(4, 4);
  std::string want = "TS1 " + id + " TIME";
  char c[8]; snprintf(c, sizeof c, "*%04X", crc16(want));
  if (req != want + c) { printf("  bad request: %s\n", req.c_str()); return false; }
  std::string body = "TS1 " + id + " OK " + std::to_string(utc) + " 0";
  snprintf(c, sizeof c, "*%04X", crc16(body));
  rx += std::string(prefix) + body + c + "\n";
  printf("  ESP32 <- %s\n  ESP32 -> %s%s\n", req.c_str(), body.c_str(), c);
  tx.clear();
  return true;
}

static void setup(int tz)
{
  SYSTEM_RESET(); MODEL_RESET(); MIXER_RESET(); setModelDefaults(); RADIO_RESET();
  TELEMETRY_RESET();
  telemetryStreaming = 0;
  allowNewSensors = false;
  g_eeGeneral.adjustRTC = 1;
  g_eeGeneral.timezone = tz;
  g_eeGeneral.timezoneMinutes = 0;
  // the sensor named in tsync.lua's header: Custom, id 0x5453, subId 0, instance 1
  TelemetrySensor& s = g_model.telemetrySensors[0];
  s.type = TELEM_TYPE_CUSTOM; s.id = 0x5453; s.subId = 0; s.instance = 1; s.unit = UNIT_DATETIME;
  memcpy(s.label, "Date", 4);
  // SYS > Global Functions: switch ON, Lua Script, tsync
  CustomFunctionData& cf = g_eeGeneral.customFn[0];
  memset(&cf, 0, sizeof(cf));
  cf.swtch = SWSRC_ON; cf.func = FUNC_PLAY_SCRIPT; cf.active = 1; cf.repeat = 0;
  strncpy(cf.play.name, "tsync", LEN_FUNCTION_NAME);
  // SYS > Hardware: AUX1 = LUA, on the fake wire
  serialPorts[SP_AUX1] = &fakePort;
  serialInit(SP_AUX1, UART_MODE_LUA);
  tx.clear(); rx.clear();
  luaInitMainState();
}

// utc 2026-12-13 10:20:30 = 1797157230
static const uint32_t UTC = 1797157230;

TEST(TsyncReal, SetsTheClockFromTime)
{
  setup(2);   // Time zone +2: EdgeTX keeps local time in its RTC
  g_rtcTime = mk(2020, 1, 1, 12, 0, 0);
  at(30);
  luaState = INTERPRETER_RELOAD_PERMANENT_SCRIPTS;
  cycles(10);
  show("30 s after boot");
  ASSERT_EQ(luaState, INTERPRETER_RUNNING);
  EXPECT_EQ(tx, "") << "nothing sent in the first 61 s";
  at(62);
  cycles(3);
  show("62 s: the first poll");
  ASSERT_TRUE(answerTime(UTC, "\n\n"));   // with auto mode's LF LF in front
  at(63);
  cycles(3);
  show("63 s: reply read");
  EXPECT_EQ(g_rtcTime, mk(2026, 12, 13, 12, 20, 30)) << "RTC = UTC + 2 h";
  // the next poll is about 65 s later; nothing before
  at(120);
  cycles(3);
  EXPECT_EQ(tx, "");
  at(130);
  cycles(3);
  show("130 s: the next poll");
  EXPECT_NE(tx.find(" TIME*"), std::string::npos);
}

TEST(TsyncReal, NoTimeNoChange)
{
  setup(2);
  g_rtcTime = mk(2020, 1, 1, 12, 0, 0);
  at(5000);
  luaState = INTERPRETER_RELOAD_PERMANENT_SCRIPTS;
  cycles(10);
  ASSERT_TRUE(answerTime(0));   // the ESP32 has no time yet
  at(5001);
  cycles(3);
  show("utc 0");
  EXPECT_EQ(g_rtcTime, mk(2020, 1, 1, 12, 0, 0)) << "utc 0 must never set the clock";
  at(5021);   // asks again after 20 s
  cycles(3);
  show("20 s later");
  EXPECT_NE(tx.find(" TIME*"), std::string::npos);
}

TEST(TsyncReal, StaleReplyNeverPushed)
{
  // a reply that waited in the buffer while the script didn't run (its Global Function switched off a
  // while) must not set the clock: the script drops it, re-sends, and pushes the fresh answer.
  // Far from the other tests: rtcAdjust's once-a-minute window is a static that outlives a test.
  setup(2);
  g_rtcTime = mk(2020, 1, 1, 12, 0, 0);
  at(10000);
  luaState = INTERPRETER_RELOAD_PERMANENT_SCRIPTS;
  cycles(10);   // past 61 s: the first run asks at once
  show("10000 s: loaded, asked");
  ASSERT_TRUE(answerTime(UTC));   // answered at once, but nothing reads it for 13 s
  at(10013);
  cycles(3);
  show("+13 s: the 13 s old reply");
  EXPECT_EQ(g_rtcTime, mk(2020, 1, 1, 12, 0, 0)) << "a 13 s old reply must not set the clock";
  EXPECT_NE(tx.find(" TIME*"), std::string::npos) << "re-sent instead";
  ASSERT_TRUE(answerTime(UTC + 13));
  cycles(3);
  show("+13 s: the fresh reply");
  EXPECT_EQ(g_rtcTime, mk(2026, 12, 13, 12, 20, 43)) << "the fresh time, UTC + 2 h";
}

#endif
