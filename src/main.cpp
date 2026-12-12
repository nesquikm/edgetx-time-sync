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
#include <sys/time.h>

#include "config.h"
#include "crsf.h"
#include "civil_time.h"
#include "nmea.h"
#include "power_cycle_trigger.h"
#include "sync_policy.h"

#if defined(TSYNC_MODE_CRSF)
#include <driver/gpio.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>
#endif

using tsync::FixStatus;
using tsync::UtcTime;

#define LOG(...) Serial.printf(__VA_ARGS__)

namespace {

// ------------------------------------------------------------------ state --
volatile bool g_clockSynced = false;   // set once SNTP has set the clock
volatile uint32_t g_syncCount = 0;     // incremented on every SNTP sync
uint32_t g_syncCountAtRequest = 0;

enum class WifiState : uint8_t { Idle, Connecting, WaitNtp, Done, GaveUp, NoNetworks };
volatile WifiState g_wifiState = WifiState::Idle;
uint32_t g_stateSinceMs = 0;
uint8_t g_attempts = 0;
uint32_t g_nextAttemptMs = 0;
bool g_resyncScheduled = false;
uint32_t g_wifiDeadlineMs = 0;  // hard end of the current sync window
volatile bool g_portalRunning = false;
volatile bool g_ledManual = false;  // setup() drives the LED itself meanwhile

WiFiMulti g_wifiMulti;
size_t g_networkCount = 0;

HardwareSerial& RadioSerial = Serial1;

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
  } else if (g_wifiState == WifiState::Connecting || g_wifiState == WifiState::WaitNtp) {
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

void crsfTask(void*) {
  tsync::CrsfFrameScanner scanner;
  uint8_t frame[tsync::kCrsfGpsTimeFrameLen];
  uint32_t lastSentMs = 0;
  for (;;) {
    bool frameEnded = false;
    while (RadioSerial.available() > 0) {
      const auto r = scanner.feed(static_cast<uint8_t>(RadioSerial.read()));
      frameEnded = frameEnded || r == tsync::CrsfFrameScanner::Result::FrameOk;
    }
    const uint32_t now = millis();
    if (frameEnded && RadioSerial.available() == 0 && now - lastSentMs >= TSYNC_CRSF_PERIOD_MS) {
      const UtcTime t = nowUtc();
      if (tsync::decideStatus(g_clockSynced, t) == FixStatus::Active &&
          tsync::buildCrsfGpsTime(frame, sizeof frame, t) == sizeof frame) {
        crsfPinToTx();
        RadioSerial.write(frame, sizeof frame);
        RadioSerial.flush();  // waits until the last stop bit has left
        crsfPinToRx();
        // Our own bytes were echoed into RX. The UART hands bytes over only
        // after ~2 idle symbols (50 us at 400k): wait well past that, then
        // drop them and resync.
        delayMicroseconds(200);
        while (RadioSerial.available() > 0) RadioSerial.read();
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

// ------------------------------------------------------------------ Wi-Fi --
void wifiOff() {
  WiFi.disconnect(true, false);  // disconnect and switch the radio off, keep saved config
  WiFi.mode(WIFI_OFF);
}

// Collects networks from secrets.h and the one saved by the setup portal.
void loadNetworks() {
  g_networkCount = 0;
#if TSYNC_HAVE_SECRETS && defined(TSYNC_WIFI_NETWORKS)
  struct Net {
    const char* ssid;
    const char* pass;
  };
  static const Net kNets[] = TSYNC_WIFI_NETWORKS;
  for (const Net& n : kNets) {
    if (n.ssid && n.ssid[0] && g_wifiMulti.addAP(n.ssid, n.pass)) ++g_networkCount;
  }
#endif
  // Credentials saved by WiFiManager live in the Wi-Fi driver's NVS config.
  WiFi.mode(WIFI_STA);
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK && conf.sta.ssid[0] != 0) {
    static char ssid[33];
    static char pass[65];
    memcpy(ssid, conf.sta.ssid, 32);
    ssid[32] = 0;
    memcpy(pass, conf.sta.password, 64);
    pass[64] = 0;
    if (g_wifiMulti.addAP(ssid, pass[0] ? pass : nullptr)) {
      ++g_networkCount;
      LOG("[wifi] saved network from portal: %s\n", ssid);
    }
  }
  wifiOff();
}

void setState(WifiState s) {
  g_wifiState = s;
  g_stateSinceMs = millis();
}

void startAttempt() {
  ++g_attempts;
  LOG("[wifi] attempt %u/%u\n", g_attempts, TSYNC_MAX_ATTEMPTS);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(TSYNC_WIFI_TX_POWER);
  setState(WifiState::Connecting);
}

bool pastDeadline(uint32_t now) { return static_cast<int32_t>(now - g_wifiDeadlineMs) >= 0; }

// Connect timeout for WiFiMulti.run(), never past the sync window's end.
uint32_t connectBudgetMs(uint32_t now) {
  const uint32_t left = static_cast<uint32_t>(g_wifiDeadlineMs - now);
  const uint32_t want = TSYNC_WIFI_CONNECT_TIMEOUT_S * 1000UL;
  return left < want ? left : want;
}

// Joins a known network within the connect budget. WiFiMulti.run() scans,
// joins the strongest known network and waits up to the given time for an
// IP; its wait only ends early on a definitive failure (no SSID, auth failed,
// scan failed), and only then do we call it again. Never call it while a join
// is still in progress: its scan would fail and it would tear the join down.
bool connectWithinBudget(uint32_t start) {
  const uint32_t budget = connectBudgetMs(start);
  for (;;) {
    const uint32_t used = millis() - start;
    if (used >= budget) return false;
    if (g_wifiMulti.run(budget - used) == WL_CONNECTED) return true;
    if (millis() - start + 1000 >= budget) return false;
    delay(1000);
  }
}

// Opens a sync window: attempts may start, and Wi-Fi is forced off at the
// latest TSYNC_WIFI_WINDOW_S seconds from now, whatever state it is in.
void openSyncWindow(uint32_t now) {
  g_attempts = 0;
  g_nextAttemptMs = now;
  g_wifiDeadlineMs = now + TSYNC_WIFI_WINDOW_S * 1000UL;
  setState(WifiState::Idle);
}

void finishAttempt(bool ok) {
  wifiOff();
  if (ok) {
    LOG("[wifi] synced, Wi-Fi off\n");
    setState(WifiState::Done);
    g_attempts = 0;
    g_resyncScheduled = TSYNC_RESYNC_HOURS > 0;
    g_nextAttemptMs = millis() + TSYNC_RESYNC_HOURS * 3600000UL;
  } else if (g_attempts >= TSYNC_MAX_ATTEMPTS || pastDeadline(millis())) {
    if (g_clockSynced && TSYNC_RESYNC_HOURS > 0) {
      // A failed periodic re-sync: keep the old time, try at the next period.
      LOG("[wifi] re-sync failed, next try in %u h\n", TSYNC_RESYNC_HOURS);
      setState(WifiState::Done);
      g_resyncScheduled = true;
      g_nextAttemptMs = millis() + TSYNC_RESYNC_HOURS * 3600000UL;
    } else {
      LOG("[wifi] giving up until next power-up\n");
      setState(WifiState::GaveUp);
    }
  } else {
    LOG("[wifi] failed, retry in %u s\n", TSYNC_RETRY_INTERVAL_S);
    setState(WifiState::Idle);
    g_nextAttemptMs = millis() + TSYNC_RETRY_INTERVAL_S * 1000UL;
  }
}

void wifiStep(uint32_t now) {
  switch (g_wifiState) {
    case WifiState::Idle:
      if (pastDeadline(now)) {
        finishAttempt(false);  // window over before the next attempt
      } else if (static_cast<int32_t>(now - g_nextAttemptMs) >= 0) {
        startAttempt();
      }
      break;
    case WifiState::Connecting:
      if (pastDeadline(now)) {
        LOG("[wifi] sync window over\n");
        finishAttempt(false);
      } else if (connectWithinBudget(now)) {
        WiFi.setTxPower(TSYNC_WIFI_TX_POWER);
        LOG("[wifi] connected to %s, asking NTP\n", WiFi.SSID().c_str());
        g_syncCountAtRequest = g_syncCount;
        configTime(0, 0, TSYNC_NTP_SERVER_1, TSYNC_NTP_SERVER_2, TSYNC_NTP_SERVER_3);
        setState(WifiState::WaitNtp);
      } else {
        LOG("[wifi] no known network joined\n");
        finishAttempt(false);
      }
      break;
    case WifiState::WaitNtp:
      if (g_syncCount == g_syncCountAtRequest && pastDeadline(now)) {
        LOG("[ntp] sync window over\n");
        finishAttempt(false);
      } else if (g_syncCount != g_syncCountAtRequest) {
        const UtcTime t = nowUtc();
        LOG("[ntp] UTC %04ld-%02u-%02u %02u:%02u:%02u\n", static_cast<long>(t.year), t.month, t.day,
            t.hour, t.minute, t.second);
        finishAttempt(true);
      } else if (now - g_stateSinceMs > TSYNC_NTP_TIMEOUT_S * 1000UL) {
        LOG("[ntp] timeout\n");
        finishAttempt(false);
      }
      break;
    case WifiState::Done:
      if (g_resyncScheduled && static_cast<int32_t>(now - g_nextAttemptMs) >= 0) openSyncWindow(now);
      break;
    case WifiState::GaveUp:
    case WifiState::NoNetworks:
      break;
  }
}

// ------------------------------------------------------------ setup portal --
// Returns true if the user asked for the portal: BOOT pressed during the
// first TSYNC_BOOT_BUTTON_WINDOW_MS after power-up (not held AT power-up:
// GPIO9 is a strapping pin and holding it at reset enters the ROM
// bootloader), or TSYNC_PORTAL_POWER_CYCLES quick power cycles in a row.
// The NMEA/CRSF output already runs in its own task, so waiting here is fine.
bool portalRequested(Preferences& prefs) {
  const tsync::PowerCycleTrigger trig(TSYNC_PORTAL_POWER_CYCLES);
  // Count power-ups. Switching the radio's Port power off and on may show up
  // as a power-on OR a brownout reset (the rail may not collapse fully), so
  // both count; crash / watchdog / software resets don't. A brownout LOOP
  // caused by Wi-Fi current can't open the portal: the counter is cleared in
  // clearQuickBootCounter() right before the first RF activity, so only
  // boots that end before Wi-Fi ever starts can add up.
  const esp_reset_reason_t why = esp_reset_reason();
  const bool powerOn = why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT;
  const uint8_t boots = powerOn ? trig.onBoot(prefs.getUChar("boots", 0)) : 0;
  const bool cycles = trig.shouldOpenPortal(boots);
  prefs.putUChar("boots", cycles ? 0 : boots);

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
  LOG("[boot] reset reason %d, quick power-ups: %u/%u, button: %d\n", static_cast<int>(why), boots,
      trig.threshold(), button);
  return button || cycles;
}

void clearQuickBootCounter(Preferences& prefs) {
  if (prefs.getUChar("boots", 0) != 0) prefs.putUChar("boots", 0);
}

void runPortal() {
  g_portalRunning = true;
  LOG("[portal] AP \"%s\" for %u s\n", TSYNC_PORTAL_SSID, TSYNC_PORTAL_TIMEOUT_S);
  WiFiManager wm;
  // Start the radio at low power before the AP comes up, and again after
  // (mode changes inside WiFiManager may reset it).
  WiFi.mode(WIFI_AP_STA);
  WiFi.setTxPower(TSYNC_WIFI_TX_POWER);
  wm.setConfigPortalTimeout(TSYNC_PORTAL_TIMEOUT_S);
  wm.setConfigPortalBlocking(false);
  wm.setTitle("TX16S Time Sync");
#ifdef TSYNC_PORTAL_PASSWORD
  wm.startConfigPortal(TSYNC_PORTAL_SSID, TSYNC_PORTAL_PASSWORD);
#else
  wm.startConfigPortal(TSYNC_PORTAL_SSID);
#endif
  WiFi.setTxPower(TSYNC_WIFI_TX_POWER);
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
  if (g_networkCount == 0) {
    LOG("[wifi] no networks configured: add include/secrets.h or use the portal\n");
    setState(WifiState::NoNetworks);
  } else {
    openSyncWindow(millis());
  }
}

void loop() {
  wifiStep(millis());
  delay(20);
}
