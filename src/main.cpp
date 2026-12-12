// tx16s-mk3-time-sync: get UTC from NTP over Wi-Fi and feed it to an EdgeTX
// radio (RadioMaster TX16S MK3) so the radio sets its own clock.
//
// Default route: pose as an NMEA GPS on the radio's internal AUX serial
// header (AUX port mode = GPS, "Adjust RTC" = ON).
// Experimental route (-DTSYNC_MODE_CRSF): pose as an external CRSF module in
// the back bay and send a CRSF GPS-time frame (0x03). See docs/crsf-bay.md.
//
// Protocol logic lives in lib/tsync_core (pure C++, unit-tested natively).

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <WiFiMulti.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <lwip/tcpip.h>
#include <sys/time.h>

#include "config.h"
#include "crsf.h"
#include "civil_time.h"
#include "nmea.h"
#include "power_cycle_trigger.h"
#include "sync_policy.h"
#include "wifi_sync.h"

#if defined(TSYNC_MODE_CRSF)
#include <driver/gpio.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>
#endif

using tsync::FixStatus;
using tsync::SyncEvent;
using tsync::SyncState;
using tsync::UtcTime;

#define LOG(...) Serial.printf(__VA_ARGS__)

namespace {

// ------------------------------------------------------------------ state --
volatile bool g_clockSynced = false;   // set once SNTP has set the clock
volatile uint32_t g_syncCount = 0;     // incremented on every SNTP sync
volatile bool g_portalRunning = false;
volatile bool g_ledManual = false;  // setup() drives the LED itself meanwhile

WiFiMulti g_wifiMulti;
size_t g_networkCount = 0;

HardwareSerial& RadioSerial = Serial1;

// The Wi-Fi / NTP schedule (lib/tsync_core/wifi_sync.h); the platform side is
// EspSyncHal below.
class EspSyncHal : public tsync::SyncHal {
 public:
  uint32_t nowMs() override { return millis(); }
  void radioOn() override;
  void joinBest(uint32_t budgetMs) override;
  bool connected() override { return WiFi.status() == WL_CONNECTED; }
  void startNtp() override;
  uint32_t ntpSyncCount() override { return g_syncCount; }
  void radioOff() override;
  void onEvent(SyncEvent e) override;
};

constexpr tsync::SyncConfig kSyncConfig = {
    TSYNC_MAX_ATTEMPTS,
    TSYNC_RETRY_INTERVAL_S * 1000UL,
    TSYNC_WIFI_CONNECT_TIMEOUT_S * 1000UL,
    TSYNC_NTP_TIMEOUT_S * 1000UL,
    TSYNC_WIFI_WINDOW_S * 1000UL,
    TSYNC_RESYNC_HOURS * 3600000UL,
};

EspSyncHal g_hal;
tsync::SyncMachine g_sync(g_hal, kSyncConfig);

UtcTime nowUtc() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tsync::utcFromUnix(static_cast<int64_t>(tv.tv_sec), static_cast<uint16_t>(tv.tv_usec / 1000));
}

// -------------------------------------------------------------------- LED --
#if TSYNC_LED_PIN >= 0
void ledWrite(bool on) { digitalWrite(TSYNC_LED_PIN, (on != (TSYNC_LED_ACTIVE_LOW != 0)) ? HIGH : LOW); }
#endif

#if TSYNC_LED_PIN >= 0
// Patterns: connecting = fast blink, portal = slow blink, synced = short blip
// every 3 s, gave up / no networks = double blip every 3 s.
void ledUpdate(uint32_t now) {
  bool on = false;
  if (g_portalRunning) {
    on = (now / 500) % 2;
  } else if (g_sync.radioActive()) {
    on = (now / 125) % 2;
  } else if (g_clockSynced) {
    on = (now % 3000) < 60;
  } else {
    const uint32_t p = now % 3000;
    on = p < 60 || (p >= 200 && p < 260);
  }
  ledWrite(on);
}

#endif

#if TSYNC_LED_PIN >= 0
// Runs the status LED independently of the (sometimes blocking) Wi-Fi code.
void ledTask(void*) {
  for (;;) {
    if (!g_ledManual) ledUpdate(millis());
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif

// ------------------------------------------------------------- NMEA task --
#if !defined(TSYNC_MODE_CRSF)
void nmeaTask(void*) {
  char buf[tsync::kNmeaMaxSentence];
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    const UtcTime t = nowUtc();
    const FixStatus st = tsync::decideStatus(g_clockSynced, t);
    size_t n = tsync::buildGga(buf, sizeof buf, t);
    if (n) RadioSerial.write(reinterpret_cast<const uint8_t*>(buf), n);
    n = tsync::buildRmc(buf, sizeof buf, t, st);
    if (n) RadioSerial.write(reinterpret_cast<const uint8_t*>(buf), n);
    vTaskDelayUntil(&last, pdMS_TO_TICKS(TSYNC_NMEA_PERIOD_MS));
  }
}
#endif

// ------------------------------------------------------------- CRSF task --
#if defined(TSYNC_MODE_CRSF)
// One wire, half duplex, INVERTED. EdgeTX v2.12 on STM32H7 opens the bay's
// S.Port USART for CRSF with polarity "normal", which on H7 means the USART's
// own pin inversion is ON (boards/generic_stm32/module_ports.cpp
// _sport_set_inverted), and it pulls the line down: idle = LOW. We mirror
// that: UART1 runs inverted, and the pin has a weak pull-down while listening.
// Normally the pin is an input routed to UART1 RX. Right after a complete
// frame from the radio, we route UART1 TX to the same pin, send our 13-byte
// frame, and release the pin again.
// Order matters: gpio_set_direction(...OUTPUT) re-routes the pad to the plain
// GPIO output register (IDF gpio_output_enable), so it must come FIRST, with
// that register at 0 (= the line's idle-low level), and only then is UART1 TX
// connected (inverted: its idle high becomes low). No edge at either step.
// gpio_set_direction(INPUT) later disconnects the UART TX signal by itself.
void crsfPinToTx() {
  const gpio_num_t pin = static_cast<gpio_num_t>(TSYNC_TX_PIN);
  gpio_set_level(pin, 0);
  gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT);
  esp_rom_gpio_connect_out_signal(TSYNC_TX_PIN, U1TXD_OUT_IDX, true /* invert */, false);
}

void crsfPinToRx() {
  gpio_set_direction(static_cast<gpio_num_t>(TSYNC_TX_PIN), GPIO_MODE_INPUT);
  gpio_set_pull_mode(static_cast<gpio_num_t>(TSYNC_TX_PIN), GPIO_PULLDOWN_ONLY);
  esp_rom_gpio_connect_in_signal(TSYNC_TX_PIN, U1RXD_IN_IDX, true /* invert */);
}

// Sends one frame in the gap after a radio frame, then releases the line.
void crsfSend(const uint8_t* frame, size_t len) {
  crsfPinToTx();
  RadioSerial.write(frame, len);
  RadioSerial.flush();
  // The pin stays an input too, so our own bytes echo into RX. flush() polls
  // the TX-idle flag, which can lag the line on the C3; the echo cannot: the
  // UART hands RX bytes over only after their stop bit plus ~2 idle symbols.
  // So hold the line until the whole echo is in (~0.4 ms at 400k), with a
  // timeout in case it never comes.
  const uint32_t t0 = micros();
  while (RadioSerial.available() < static_cast<int>(len) && micros() - t0 < 3000) {
  }
  crsfPinToRx();
  while (RadioSerial.available() > 0) RadioSerial.read();  // drop the echo
}

void crsfTask(void*) {
  tsync::CrsfFrameScanner scanner;
  tsync::CrsfBaudHunter hunter(TSYNC_CRSF_BAUD, TSYNC_CRSF_BAUD_ALT, TSYNC_CRSF_BAUD_SWITCH_MS);
  uint8_t frame[tsync::kCrsfGpsTimeFrameLen];
  uint32_t lastSentMs = 0;
  hunter.start(millis());
  for (;;) {
    bool frameEnded = false;  // the LAST byte read ended a valid frame
    while (RadioSerial.available() > 0) {
      const auto r = scanner.feed(static_cast<uint8_t>(RadioSerial.read()));
      frameEnded = r == tsync::CrsfFrameScanner::Result::FrameOk;
      if (frameEnded && hunter.onValidFrame(millis())) LOG("[crsf] radio frames at %lu baud\n", static_cast<unsigned long>(hunter.baud()));
    }
    const uint32_t now = millis();
    if (hunter.poll(now)) {
      RadioSerial.updateBaudRate(hunter.baud());
      scanner.reset();
      LOG("[crsf] no valid frame, trying %lu baud\n", static_cast<unsigned long>(hunter.baud()));
      continue;
    }
    // Never answer while Wi-Fi is busy: the Wi-Fi tasks may then delay this
    // one past the gap between radio frames.
    if (frameEnded && RadioSerial.available() == 0 && !g_sync.radioActive() &&
        now - lastSentMs >= TSYNC_CRSF_PERIOD_MS) {
      const UtcTime t = nowUtc();
      if (tsync::decideStatus(g_clockSynced, t) == FixStatus::Active &&
          tsync::buildCrsfGpsTime(frame, sizeof frame, t) == sizeof frame) {
        crsfSend(frame, sizeof frame);
        scanner.reset();
        lastSentMs = now;
      }
    }
    vTaskDelay(1);
  }
}
#endif

// -------------------------------------------------------------- SNTP glue --
void onTimeSync(struct timeval*) {
  g_clockSynced = true;
  g_syncCount = g_syncCount + 1;
}

// lwIP is not thread-safe here (no core locking in this build), so SNTP is
// started and stopped from lwIP's own thread.
void sntpStartInLwip(void*) {
  if (sntp_enabled()) sntp_stop();
  sntp_setoperatingmode(SNTP_OPMODE_POLL);
  sntp_setservername(0, TSYNC_NTP_SERVER_1);
  sntp_setservername(1, TSYNC_NTP_SERVER_2);
  sntp_setservername(2, TSYNC_NTP_SERVER_3);
  sntp_init();
}

void sntpStopInLwip(void*) {
  if (sntp_enabled()) sntp_stop();
}

// ------------------------------------------------------------------ Wi-Fi --
void setTxPower() {
  if (!WiFi.setTxPower(TSYNC_WIFI_TX_POWER)) LOG("[wifi] could not set TX power\n");
}

void wifiOff() {
  WiFi.disconnect(true, false);  // disconnect and switch the radio off, keep saved config
  WiFi.mode(WIFI_OFF);
}

void addNetwork(const char* ssid, const char* pass, const char* from) {
  // WiFiMulti takes SSIDs of at most 31 characters (32 are legal in Wi-Fi).
  if (g_wifiMulti.addAP(ssid, pass)) {
    ++g_networkCount;
    LOG("[wifi] network from %s: %s\n", from, ssid);
  } else {
    LOG("[wifi] network from %s skipped (SSID longer than 31 chars?): %s\n", from, ssid);
  }
}

// Collects networks from secrets.h and the one saved by the setup portal.
// Leaves the radio in station mode (not transmitting) if there is one.
void loadNetworks() {
  g_networkCount = 0;
#if TSYNC_HAVE_SECRETS && defined(TSYNC_WIFI_NETWORKS)
  struct Net {
    const char* ssid;
    const char* pass;
  };
  static const Net kNets[] = TSYNC_WIFI_NETWORKS;
  for (const Net& n : kNets) {
    if (n.ssid && n.ssid[0]) addNetwork(n.ssid, n.pass, "secrets.h");
  }
#endif
  // Credentials saved by WiFiManager live in the Wi-Fi driver's NVS config,
  // which can be read once the driver runs.
  WiFi.mode(WIFI_STA);
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK && conf.sta.ssid[0] != 0) {
    char ssid[33];
    char pass[65];
    memcpy(ssid, conf.sta.ssid, 32);
    ssid[32] = 0;
    memcpy(pass, conf.sta.password, 64);
    pass[64] = 0;
    addNetwork(ssid, pass[0] ? pass : nullptr, "the portal");  // addAP copies the strings
  }
  if (g_networkCount == 0) wifiOff();
}

void EspSyncHal::radioOn() {
  WiFi.mode(WIFI_STA);
  setTxPower();
}

// WiFiMulti.run() scans once, starts joining the strongest known network and
// waits up to the budget. It may return early (e.g. "SSID not found") while
// the core's auto-reconnect keeps trying; the state machine then just polls
// WiFi.status(). Calling run() again during a join would break it: its scan
// fails while the station is connecting, and it then disconnects.
void EspSyncHal::joinBest(uint32_t budgetMs) { g_wifiMulti.run(budgetMs); }

void EspSyncHal::startNtp() {
  setTxPower();
  LOG("[wifi] connected to %s, asking NTP\n", WiFi.SSID().c_str());
  tcpip_callback(sntpStartInLwip, nullptr);
}

void EspSyncHal::radioOff() {
  tcpip_callback(sntpStopInLwip, nullptr);  // queued before the netif goes down
  wifiOff();
}

void EspSyncHal::onEvent(SyncEvent e) {
  switch (e) {
    case SyncEvent::AttemptStarted:
      LOG("[wifi] attempt %u/%u\n", g_sync.attempts(), TSYNC_MAX_ATTEMPTS);
      break;
    case SyncEvent::Connected:
      break;  // logged by startNtp()
    case SyncEvent::NotJoined:
      LOG("[wifi] no known network joined\n");
      break;
    case SyncEvent::WindowOver:
      LOG("[wifi] sync window over, Wi-Fi off\n");
      break;
    case SyncEvent::NtpSynced: {
      const UtcTime t = nowUtc();
      LOG("[ntp] UTC %04ld-%02u-%02u %02u:%02u:%02u, Wi-Fi off\n", static_cast<long>(t.year), t.month, t.day,
          t.hour, t.minute, t.second);
      break;
    }
    case SyncEvent::NtpTimeout:
      LOG("[ntp] timeout\n");
      break;
    case SyncEvent::RetryScheduled:
      LOG("[wifi] failed, retry in %u s\n", TSYNC_RETRY_INTERVAL_S);
      break;
    case SyncEvent::ResyncFailed:
      LOG("[wifi] re-sync failed, next try in %u h\n", TSYNC_RESYNC_HOURS);
      break;
    case SyncEvent::GaveUp:
      LOG("[wifi] giving up until next power-up\n");
      break;
  }
}

// ------------------------------------------------------------ setup portal --
tsync::ResetKind resetKind(esp_reset_reason_t why) {
  switch (why) {
    case ESP_RST_POWERON:
      return tsync::ResetKind::PowerOn;
    case ESP_RST_BROWNOUT:
      return tsync::ResetKind::Brownout;
    case ESP_RST_SW:
      return tsync::ResetKind::Software;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      return tsync::ResetKind::Watchdog;
    case ESP_RST_PANIC:
      return tsync::ResetKind::Panic;
    default:
      return tsync::ResetKind::Other;
  }
}

// Returns true if the user asked for the portal: BOOT pressed during the
// first TSYNC_BOOT_BUTTON_WINDOW_MS after power-up (not held AT power-up:
// GPIO9 is a strapping pin and holding it at reset enters the ROM
// bootloader), or TSYNC_PORTAL_POWER_CYCLES quick power cycles in a row.
// The NMEA/CRSF output already runs in its own task, so waiting here is fine.
bool portalRequested(Preferences& prefs) {
  const tsync::PowerCycleTrigger trig(TSYNC_PORTAL_POWER_CYCLES);
  // Count power-ups (see tsync::countsAsPowerUp). A brownout LOOP caused by
  // Wi-Fi current can't open the portal: the caller clears the counter right
  // after this function, before the first RF activity, so only boots that end
  // before Wi-Fi ever starts can add up.
  const esp_reset_reason_t why = esp_reset_reason();
  const uint8_t stored = prefs.getUChar("boots", 0);
  const tsync::BootPlan plan = trig.planBoot(resetKind(why), stored);
  prefs.putUChar("boots", plan.countToStore);
  const bool cycles = plan.openPortal;

  bool button = false;
  if (!cycles) {
    g_ledManual = true;
    pinMode(TSYNC_BOOT_BUTTON_PIN, INPUT_PULLUP);
    uint32_t heldSince = 0;
    const uint32_t start = millis();
    while (!button && millis() - start < TSYNC_BOOT_BUTTON_WINDOW_MS) {
      const uint32_t now = millis();
      if (digitalRead(TSYNC_BOOT_BUTTON_PIN) == LOW) {
        if (heldSince == 0) heldSince = now | 1;
        button = now - heldSince >= 100;  // debounce: held 100 ms
      } else {
        heldSince = 0;
      }
#if TSYNC_LED_PIN >= 0
      ledWrite((now / 60) % 2);  // flicker: "press BOOT now for the portal"
#endif
      delay(10);
    }
#if TSYNC_LED_PIN >= 0
    ledWrite(false);
#endif
    g_ledManual = false;
  }
  LOG("[boot] reset reason %d, quick power-ups: %u/%u, button: %d\n", static_cast<int>(why),
      cycles ? trig.threshold() : plan.countToStore, trig.threshold(), button);
  return button || cycles;
}

void clearQuickBootCounter(Preferences& prefs) {
  if (prefs.getUChar("boots", 0) != 0) prefs.putUChar("boots", 0);
}

void runPortal() {
  g_portalRunning = true;
  LOG("[portal] AP \"%s\", closes after %u s without activity\n", TSYNC_PORTAL_SSID, TSYNC_PORTAL_TIMEOUT_S);
  WiFiManager wm;
  // Start the radio at low power before the AP comes up, and again after
  // (mode changes inside WiFiManager may reset it).
  WiFi.mode(WIFI_AP_STA);
  setTxPower();
  wm.setConfigPortalTimeout(TSYNC_PORTAL_TIMEOUT_S);
  wm.setConfigPortalBlocking(false);
  wm.setTitle("TX16S Time Sync");
#ifdef TSYNC_PORTAL_PASSWORD
  wm.startConfigPortal(TSYNC_PORTAL_SSID, TSYNC_PORTAL_PASSWORD);
#else
  wm.startConfigPortal(TSYNC_PORTAL_SSID);
#endif
  setTxPower();
  while (wm.getConfigPortalActive()) {
    if (wm.process()) break;  // true once credentials were saved and joined
    delay(10);
  }
  // Every exit above (timeout, Exit button, save) has already shut the portal
  // down; a second shutdown would dereference its freed web server.
  if (wm.getConfigPortalActive()) wm.stopConfigPortal();
  g_portalRunning = false;
  wifiOff();
  LOG("[portal] closed\n");
}

}  // namespace

void setup() {
  Serial.begin(115200);
#if TSYNC_LED_PIN >= 0
  pinMode(TSYNC_LED_PIN, OUTPUT);
  ledWrite(false);
#endif

  // Start the radio-side output first: from now on the radio sees a steady
  // stream (status V until NTP has synced), which keeps its GPS port locked.
#if defined(TSYNC_MODE_CRSF)
  // The pin is driven through the GPIO matrix with explicit inversion
  // (crsfPinToTx/crsfPinToRx), so the UART itself runs non-inverted.
  // (begin() briefly enables a pull-up on the RX pin; crsfPinToRx() then
  // switches it to the pull-down the idle-low line wants.)
  RadioSerial.begin(TSYNC_CRSF_BAUD, SERIAL_8N1, TSYNC_TX_PIN, -1);
  crsfPinToRx();
  xTaskCreate(crsfTask, "crsf", 3072, nullptr, 3, nullptr);
#else
  RadioSerial.begin(TSYNC_NMEA_BAUD, SERIAL_8N1, -1, TSYNC_TX_PIN);
  xTaskCreate(nmeaTask, "nmea", 3072, nullptr, 3, nullptr);
#endif

#if TSYNC_LED_PIN >= 0
  xTaskCreate(ledTask, "led", 2048, nullptr, 1, nullptr);
#endif
  sntp_set_time_sync_notification_cb(onTimeSync);
  WiFi.persistent(true);  // let the portal save credentials in NVS

  Preferences prefs;
  prefs.begin("tsync", false);
  const bool portal = portalRequested(prefs);
  clearQuickBootCounter(prefs);  // from here on, this boot is no longer "quick"
  prefs.end();

  LOG("\n[tsync] mode %s, TX pin %d\n",
#if defined(TSYNC_MODE_CRSF)
      "CRSF (experimental)",
#else
      "NMEA",
#endif
      TSYNC_TX_PIN);

  if (portal) runPortal();

  WiFi.persistent(false);  // normal operation must not rewrite flash
  loadNetworks();
  if (g_networkCount == 0) LOG("[wifi] no networks configured: add include/secrets.h or use the portal\n");
  g_sync.begin(g_networkCount > 0);
}

void loop() {
  g_sync.step();
  delay(20);
}
