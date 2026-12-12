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
#include <initializer_list>
#include <lwip/tcpip.h>
#include <sys/time.h>
#include <type_traits>

#include "config.h"
#include "crsf.h"
#include "civil_time.h"
#include "nmea.h"
#include "portal_guard.h"
#include "button.h"
#include "power_cycle_trigger.h"
#include "sync_policy.h"
#include "wifi_sync.h"

// WiFiManager must get this project's bounds-checked DNSServer (lib/DNSServer),
// not the framework's, which overflows on a crafted query.
#ifndef TSYNC_OWN_DNSSERVER
#error "<DNSServer.h> did not resolve to lib/DNSServer"
#endif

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

#if TSYNC_HAVE_SECRETS || defined(TSYNC_PORTAL_PASSWORD)
// Credentials are compiled in. tools/merge_bin.sh refuses to merge an image
// that contains this string (unless --allow-secrets). Logged at boot, so it
// is always linked.
const char kPrivateBuildMarker[] = "TSYNC-PRIVATE-BUILD: Wi-Fi credentials compiled in";
#endif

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
  bool radioOn() override;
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
  char buf[tsync::kNmeaPairMax];
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    const size_t n = tsync::buildNmeaPair(buf, sizeof buf, static_cast<int64_t>(tv.tv_sec),
                                          static_cast<uint32_t>(tv.tv_usec), g_clockSynced);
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
void crsfSend(const uint8_t* frame, size_t len, uint32_t baud) {
  crsfPinToTx();
  RadioSerial.write(frame, len);
  RadioSerial.flush();
  // The pin stays an input too, so our own bytes echo into RX. flush() polls
  // the TX-idle flag, which can lag the line on the C3; the echo cannot: the
  // UART hands RX bytes over only after their stop bit plus ~2 idle symbols.
  // So hold the line until the whole echo is in (~0.4 ms at 400k), with a
  // timeout derived from the baud in case it never comes.
  const uint32_t waitUs = tsync::crsfEchoWaitUs(len, baud);
  const uint32_t t0 = micros();
  while (RadioSerial.available() < static_cast<int>(len) && micros() - t0 < waitUs) {
  }
  crsfPinToRx();
  while (RadioSerial.available() > 0) RadioSerial.read();  // drop the echo
}

void crsfTask(void*) {
  tsync::CrsfResponder responder(TSYNC_CRSF_BAUD, TSYNC_CRSF_BAUD_ALT, TSYNC_CRSF_BAUD_SWITCH_MS,
                                 TSYNC_CRSF_PERIOD_MS);
  uint8_t frame[tsync::kCrsfGpsTimeFrameLen];
  responder.start(millis());
  for (;;) {
    while (RadioSerial.available() > 0) {
      if (responder.onByte(static_cast<uint8_t>(RadioSerial.read()), millis())) {
        LOG("[crsf] radio frames at %lu baud\n", static_cast<unsigned long>(responder.baud()));
      }
    }
    const uint32_t now = millis();
    // Never answer while Wi-Fi is busy (a sync or the setup portal): the
    // Wi-Fi tasks may then delay this one past the gap between radio frames.
    const bool mayTransmit = !g_sync.radioActive() && !g_portalRunning;
    switch (responder.poll(now, RadioSerial.available() == 0, mayTransmit)) {
      case tsync::CrsfResponder::Action::SwitchBaud:
        RadioSerial.updateBaudRate(responder.baud());
        LOG("[crsf] no valid frame, trying %lu baud\n", static_cast<unsigned long>(responder.baud()));
        break;
      case tsync::CrsfResponder::Action::Send: {
        const UtcTime t = nowUtc();
        if (tsync::decideStatus(g_clockSynced, t) == FixStatus::Active &&
            tsync::buildCrsfGpsTime(frame, sizeof frame, t) == sizeof frame) {
          crsfSend(frame, sizeof frame, responder.baud());
          responder.onSent(now);
        }
        break;
      }
      case tsync::CrsfResponder::Action::None:
        break;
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
// The TX power cap in esp_wifi_set_max_tx_power units (0.25 dBm: 34 = 8.5 dBm).
// The IDF accepts 8..84 (2..20 dBm) and rounds down to its own steps.
constexpr int8_t kTxPowerCap = static_cast<int8_t>(TSYNC_WIFI_TX_POWER);
static_assert(TSYNC_WIFI_TX_POWER >= 8 && TSYNC_WIFI_TX_POWER <= 84,
              "TSYNC_WIFI_TX_POWER: 8..84 (0.25 dBm units, e.g. WIFI_POWER_8_5dBm = 34)");

// Re-applies the cap whenever the driver starts an interface or joins a
// network: the blob doesn't document whether a mode change, an AP config or a
// country change (a join may bring one) resets max_tx_power. Runs in the
// core's "arduino_events" task, which the core itself uses for driver calls
// (esp_wifi_set_ps on STA_START), so it also covers the scans and joins that
// WiFiManager runs blocking inside process(). Hooked only to events that
// bring the radio up, never to the stop/disconnect events that wifiOff()
// causes on its way to esp_wifi_deinit(). If the driver is already stopped,
// the call just fails.
void recapTxPower(arduino_event_id_t) { esp_wifi_set_max_tx_power(kTxPowerCap); }

// Registered once, in setup(), before the first WiFi.mode() call.
void hookTxPowerCap() {
  for (const arduino_event_id_t e :
       {ARDUINO_EVENT_WIFI_STA_START, ARDUINO_EVENT_WIFI_AP_START, ARDUINO_EVENT_WIFI_STA_CONNECTED}) {
    WiFi.onEvent(recapTxPower, e);
  }
}

// True if the driver's max TX power is at or below the cap, re-capping first
// if it isn't; false if it can't be read or brought down.
bool txPowerWithinCap() {
  int8_t p = 0;
  if (esp_wifi_get_max_tx_power(&p) != ESP_OK) return false;
  if (p <= kTxPowerCap) return true;
  LOG("[wifi] TX power %d (0.25 dBm) above the cap: re-capping\n", p);
  return esp_wifi_set_max_tx_power(kTxPowerCap) == ESP_OK && esp_wifi_get_max_tx_power(&p) == ESP_OK &&
         p <= kTxPowerCap;
}

// Caps the transmit power; false if that failed. The driver must have
// started first: WiFi.mode() returns before it has (STA_STARTED_BIT /
// AP_STARTED_BIT come from its start event), and until then setTxPower()
// refuses. Without the wait, the cap failed and the next scan or join ran at
// the default ~20 dBm.
bool capTxPower(int startedBits) {
  // Waits for all the bits, but on a timeout returns those that are set.
  if ((WiFi.waitStatusBits(startedBits, 1000) & startedBits) != startedBits) {
    LOG("[wifi] driver did not start\n");
    return false;
  }
  if (!WiFi.setTxPower(TSYNC_WIFI_TX_POWER)) {
    LOG("[wifi] could not set TX power\n");
    return false;
  }
  return true;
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
    LOG("[wifi] network from %s skipped (SSID over 31 or password over 64 chars?): %s\n", from, ssid);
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

bool EspSyncHal::radioOn() { return WiFi.mode(WIFI_STA) && capTxPower(STA_STARTED_BIT); }

// WiFiMulti.run() scans once, starts joining the strongest known network and
// waits up to the budget. It may return early (e.g. "SSID not found") while
// the core's auto-reconnect keeps trying; the state machine then just polls
// WiFi.status(). Calling run() again during a join would break it: its scan
// fails while the station is connecting, and it then disconnects.
void EspSyncHal::joinBest(uint32_t budgetMs) { g_wifiMulti.run(budgetMs); }

void EspSyncHal::startNtp() {
  capTxPower(STA_STARTED_BIT);  // again, in case the join changed it; just logged if it fails
  LOG("[wifi] connected to %s, asking NTP\n", WiFi.SSID().c_str());
  if (tcpip_callback(sntpStartInLwip, nullptr) != ERR_OK) LOG("[ntp] could not start SNTP\n");
}

void EspSyncHal::radioOff() {
  // Queued before the netif goes down.
  if (tcpip_callback(sntpStopInLwip, nullptr) != ERR_OK) LOG("[ntp] could not stop SNTP\n");
  wifiOff();
}

void EspSyncHal::onEvent(SyncEvent e) {
  switch (e) {
    case SyncEvent::AttemptStarted:
      LOG("[wifi] attempt %u/%u\n", g_sync.attempts(), TSYNC_MAX_ATTEMPTS);
      break;
    case SyncEvent::RadioFailed:
      LOG("[wifi] radio not started at the capped TX power: attempt skipped\n");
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
// The reset-reason mapping lives in lib/tsync_core (tested); make sure its
// mirror of the IDF values is right.
static_assert(ESP_RST_UNKNOWN == tsync::esp_reason::kUnknown && ESP_RST_POWERON == tsync::esp_reason::kPowerOn &&
                  ESP_RST_EXT == tsync::esp_reason::kExternal && ESP_RST_SW == tsync::esp_reason::kSoftware &&
                  ESP_RST_PANIC == tsync::esp_reason::kPanic && ESP_RST_INT_WDT == tsync::esp_reason::kIntWdt &&
                  ESP_RST_TASK_WDT == tsync::esp_reason::kTaskWdt && ESP_RST_WDT == tsync::esp_reason::kWdt &&
                  ESP_RST_DEEPSLEEP == tsync::esp_reason::kDeepSleep &&
                  ESP_RST_BROWNOUT == tsync::esp_reason::kBrownout && ESP_RST_SDIO == tsync::esp_reason::kSdio,
              "esp_reset_reason_t values changed: update tsync::esp_reason");

// The quick-boot counter in NVS.
class PrefsBootStore : public tsync::BootStore {
 public:
  explicit PrefsBootStore(Preferences& prefs) : prefs_(prefs) {}
  uint8_t loadCount() override { return prefs_.getUChar("boots", 0); }
  void saveCount(uint8_t n) override { prefs_.putUChar("boots", n); }

 private:
  Preferences& prefs_;
};

// Returns true if the user asked for the portal: BOOT pressed (held 100 ms)
// during the first TSYNC_BOOT_BUTTON_WINDOW_MS after power-up (not held AT
// power-up: GPIO9 is a strapping pin and holding it at reset enters the ROM
// bootloader), or TSYNC_PORTAL_POWER_CYCLES quick power cycles in a row (see
// tsync::beginBoot). A brownout LOOP caused by Wi-Fi current can't open the
// portal: the caller ends the quick window right after this function, before
// the first RF activity, so only boots that end before Wi-Fi starts add up.
// The NMEA/CRSF output already runs in its own task, so waiting here is fine.
bool portalRequested(tsync::BootStore& store) {
  const tsync::PowerCycleTrigger trig(TSYNC_PORTAL_POWER_CYCLES);
  const esp_reset_reason_t why = esp_reset_reason();
  const tsync::BootPlan plan = tsync::beginBoot(store, trig, tsync::resetKindFromEspReason(why));
  const bool cycles = plan.openPortal;

  bool button = false;
  if (!cycles) {
    g_ledManual = true;
    pinMode(TSYNC_BOOT_BUTTON_PIN, INPUT_PULLUP);
    tsync::ButtonDebouncer debounce(100);
    const uint32_t start = millis();
    while (!button && millis() - start < TSYNC_BOOT_BUTTON_WINDOW_MS) {
      const uint32_t now = millis();
      button = debounce.update(digitalRead(TSYNC_BOOT_BUTTON_PIN) == LOW, now);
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

// WiFiManager registers its firmware upload (/update, /u), /erase, /restart
// and /info pages on every portal start, whatever the menu shows. They are
// unauthenticated (the AP is open by default), the reboots skip our
// credential restore, and /info shows the saved SSID, MACs and chip ID. WiFiManager's names aren't constexpr, so this runs at
// portal start and fails closed: no portal if the guard list doesn't cover
// WiFiManager's routes, or if WiFiManager isn't the audited version (re-read
// WiFiManager::setupHTTPServer before changing kAuditedWifiManagerVersion).
bool portalGuardHolds() {
  if (strcmp(WM_VERSION_STR, tsync::kAuditedWifiManagerVersion) != 0) {
    LOG("[portal] WiFiManager %s is not the audited %s: portal disabled\n", WM_VERSION_STR,
        tsync::kAuditedWifiManagerVersion);
    return false;
  }
  for (const char* route : {R_update, R_updatedone, R_erase, R_restart, R_info}) {
    if (!tsync::isBlockedPortalRoute(route)) {
      LOG("[portal] WiFiManager route %s is not blocked: portal disabled\n", route);
      return false;
    }
  }
  return true;
}

#ifdef TSYNC_PORTAL_PASSWORD
// A string literal, so that its length is known here (sizeof of a pointer
// would make the length check below meaningless).
static_assert(std::is_array<std::remove_reference<decltype(TSYNC_PORTAL_PASSWORD)>::type>::value,
              "TSYNC_PORTAL_PASSWORD must be a string literal: #define TSYNC_PORTAL_PASSWORD \"...\"");
// WiFiManager refuses to start the AP with any other length (validApPassword).
static_assert(!std::is_array<std::remove_reference<decltype(TSYNC_PORTAL_PASSWORD)>::type>::value ||
                  (sizeof(TSYNC_PORTAL_PASSWORD) - 1 >= 8 && sizeof(TSYNC_PORTAL_PASSWORD) - 1 <= 63),
              "TSYNC_PORTAL_PASSWORD must be 8-63 characters");
#endif

// The portal closes TSYNC_PORTAL_TIMEOUT_S after the last page load
// (WiFiManager), and at the latest after twice that (runPortal), even if a
// client keeps loading pages.
static_assert(TSYNC_PORTAL_TIMEOUT_S >= 10 && TSYNC_PORTAL_TIMEOUT_S <= 3600, "TSYNC_PORTAL_TIMEOUT_S: 10..3600");
constexpr uint32_t kPortalHardLimitMs = 2UL * TSYNC_PORTAL_TIMEOUT_S * 1000UL;

// Runs inside WiFiManager::setupHTTPServer, after it creates the web server
// and BEFORE it registers its own pages. The ESP32 WebServer hands a request
// to the first handler whose method and exact path match, so these 404s win.
// They have no upload function, so an upload POSTed to /u is read and dropped,
// never passed to Update.
void blockPortalRoutes(WiFiManager& wm) {
  for (const char* route : tsync::kBlockedPortalRoutes) {
    wm.server->on(route, HTTP_ANY, [&wm]() {
      LOG("[portal] refused %s\n", wm.server->uri().c_str());
      wm.server->send(404, "text/plain", "Not found");
    });
  }
}

// Puts the network saved before the portal back. WiFiManager's shutdown may
// have just called WiFi.reconnect(), and esp_wifi_set_config() refuses to
// change the station config while it is connecting (ESP_ERR_WIFI_STATE).
void restoreStation(const wifi_config_t& before) {
  esp_err_t err = ESP_FAIL;
  for (int attempt = 0; attempt < 5 && err != ESP_OK; ++attempt) {
    // The disconnect is asynchronous: give the driver time, more per attempt.
    WiFi.disconnect(false, false);
    delay(100 + 200 * attempt);
    wifi_config_t copy = before;  // set_config takes a non-const pointer
    err = esp_wifi_set_config(WIFI_IF_STA, &copy);
  }
  if (err == ESP_OK) {
    LOG("[portal] no successful join: previous network restored\n");
  } else {
    LOG("[portal] restoring the previous network FAILED (%s)\n", esp_err_to_name(err));
  }
}

bool sameStation(const wifi_config_t& a, const wifi_config_t& b) {
  return memcmp(a.sta.ssid, b.sta.ssid, sizeof a.sta.ssid) == 0 &&
         memcmp(a.sta.password, b.sta.password, sizeof a.sta.password) == 0;
}

// Logs the network the next boots will use. On an open portal, anyone in
// range could have saved theirs: check this line after every portal session.
void logSavedStation() {
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK) {
    LOG("[portal] could not read the saved network\n");
    return;
  }
  char ssid[33];
  memcpy(ssid, conf.sta.ssid, 32);
  ssid[32] = 0;
  LOG("[portal] saved network, used from the next boot: %s\n", ssid[0] ? ssid : "(none)");
}

// The way out when the TX power cap can't be kept: radio off and restart at
// once. WiFiManager's own shutdown would keep the AP up for another second
// and then reconnect the station. A network that failed to join during this
// session stays saved (as when the power is cut).
[[noreturn]] void abortPortal(const char* why) {
  LOG("[portal] %s: radio off, restarting\n", why);
  wifiOff();
  delay(200);  // let the log line out
  esp_restart();
}

// Returns only if the portal never started (the guard refused, or the TX
// power cap failed). Once WiFiManager has run, it ends in a reboot (see the
// end).
void runPortal() {
  if (!portalGuardHolds()) return;
  g_portalRunning = true;
  LOG("[portal] AP \"%s\", closes after %u s without activity, %u s at most\n", TSYNC_PORTAL_SSID,
      TSYNC_PORTAL_TIMEOUT_S, 2 * TSYNC_PORTAL_TIMEOUT_S);
  WiFiManager wm;
  // Start the radio at low power as a station first (it doesn't transmit
  // until it scans or joins), and only then add the AP, which beacons from
  // its start: so the AP never starts at the default ~20 dBm. Cap again once
  // it runs; the event hooks (hookTxPowerCap) re-cap on every later start or
  // join, inside WiFiManager too. No portal at full power: if the cap fails
  // now, give up before the AP starts.
  if (!WiFi.mode(WIFI_STA) || !capTxPower(STA_STARTED_BIT) || !WiFi.mode(WIFI_AP_STA) ||
      !capTxPower(STA_STARTED_BIT | AP_STARTED_BIT)) {
    LOG("[portal] not opened: the TX power cap failed\n");
    wifiOff();
    g_portalRunning = false;
    return;
  }
  // WiFiManager writes new credentials to flash BEFORE it knows whether they
  // work, over the single saved network. Keep the old one to put it back if
  // the portal closes without a successful join.
  wifi_config_t before;
  const bool haveBefore = esp_wifi_get_config(WIFI_IF_STA, &before) == ESP_OK;
  // A failed join must not keep retrying (and hopping channels) under the AP.
  WiFi.setAutoReconnect(false);
  wm.setConfigPortalTimeout(TSYNC_PORTAL_TIMEOUT_S);
  wm.setConnectTimeout(20);      // default 0 = a 60 s wait with the portal frozen
  wm.setSaveConnectTimeout(20);
  wm.setConfigPortalBlocking(false);
  wm.setTitle("TX16S Time Sync");
  // Only the Wi-Fi setup and Exit buttons, and no upload/erase buttons on the
  // info page. Hiding is cosmetic: blockPortalRoutes() makes those pages
  // unreachable.
  const char* menu[] = {"wifi", "exit"};
  wm.setMenu(menu, sizeof menu / sizeof menu[0]);
  wm.setShowInfoUpdate(false);
  wm.setShowInfoErase(false);
  wm.setWebServerCallback([&wm]() { blockPortalRoutes(wm); });
#ifdef TSYNC_PORTAL_PASSWORD
  wm.startConfigPortal(TSYNC_PORTAL_SSID, TSYNC_PORTAL_PASSWORD);
#else
  wm.startConfigPortal(TSYNC_PORTAL_SSID);
#endif
  // Non-blocking, startConfigPortal() returns false even on success.
  if (!wm.getConfigPortalActive()) LOG("[portal] could not start the access point\n");
  if (wm.getConfigPortalActive() && !(capTxPower(AP_STARTED_BIT) && txPowerWithinCap())) {
    abortPortal("the TX power cap failed");
  }
  bool joined = false;
  const uint32_t opened = millis();
  uint32_t checked = opened;
  while (wm.getConfigPortalActive()) {
    const uint32_t now = millis();
    // WiFiManager's timeout restarts with every page load, so a client that
    // keeps loading pages would keep the portal open forever.
    if (now - opened >= kPortalHardLimitMs) {
      LOG("[portal] open for %u s: closing\n", 2 * TSYNC_PORTAL_TIMEOUT_S);
      break;
    }
    // Belt and braces for the event hooks.
    if (now - checked >= 250) {
      checked = now;
      if (!txPowerWithinCap()) abortPortal("TX power above the cap");
    }
    if (wm.process()) {  // true once credentials were saved and joined
      joined = true;
      break;
    }
    delay(10);
  }
  // WiFiManager's exits (timeout, Exit button, save) have already shut the
  // portal down; a second shutdown would call into its web server, already
  // reset to null. Only our hard limit leaves it running here.
  if (wm.getConfigPortalActive()) wm.stopConfigPortal();
  if (!joined && haveBefore) {
    wifi_config_t now;
    if (esp_wifi_get_config(WIFI_IF_STA, &now) == ESP_OK && !sameStation(now, before)) restoreStation(before);
  }
  logSavedStation();
  // Reboot rather than return: a form POST can carry a static IP, gateway and
  // DNS server (WiFiManager handleWifiSave, even with the fields hidden), and
  // WiFiManager applies them with WiFi.config() before the join. The core
  // keeps them for the rest of this boot (WiFiSTAClass::_useStaticIp is
  // static), so this boot's NTP sync could use someone else's DNS server. A
  // software reset clears all of it, and it doesn't count as a quick power-up
  // (tsync::countsAsPowerUp), so the next boot simply syncs. g_portalRunning
  // stays set until then: CRSF stays silent.
  LOG("[portal] closed, restarting\n");
  delay(200);  // let the log line out
  esp_restart();
}

}  // namespace

void setup() {
  Serial.begin(115200);
  // Never block on the USB log: with a host attached but not reading, a
  // write could otherwise stall the NMEA/CRSF task for 100+ ms. The price: a
  // log line written while another task holds the USB TX lock is dropped
  // silently (HWCDC::write gives up at once), and so may a line that doesn't
  // fit the TX buffer.
  Serial.setTxTimeoutMs(0);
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
  hookTxPowerCap();  // before anything starts the radio
  WiFi.persistent(true);  // let the portal save credentials in NVS

  Preferences prefs;
  prefs.begin("tsync", false);
  PrefsBootStore store(prefs);
  const bool portal = portalRequested(store);
  tsync::endQuickWindow(store);  // from here on, this boot is no longer "quick"
  prefs.end();

  LOG("\n[tsync] mode %s, TX pin %d\n",
#if defined(TSYNC_MODE_CRSF)
      "CRSF (experimental)",
#else
      "NMEA",
#endif
      TSYNC_TX_PIN);
#if TSYNC_HAVE_SECRETS || defined(TSYNC_PORTAL_PASSWORD)
  LOG("[tsync] %s\n", kPrivateBuildMarker);
#endif

  if (portal) runPortal();  // reboots once the portal has run

  // Normal operation doesn't save Wi-Fi credentials (the driver may still
  // write its own PHY calibration data to NVS on the first radio start).
  WiFi.persistent(false);
  loadNetworks();
  if (g_networkCount == 0) LOG("[wifi] no networks configured: add include/secrets.h or use the portal\n");
  g_sync.begin(g_networkCount > 0);
}

void loop() {
  g_sync.step();
  delay(20);
}
