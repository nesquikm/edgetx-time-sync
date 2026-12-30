// edgetx-time-sync: get UTC from NTP over Wi-Fi and feed it to an EdgeTX
// radio so the radio sets its own clock.
//
// Default route: pose as an NMEA GPS on one of the radio's AUX serial
// ports (AUX port mode = GPS, "Adjust RTC" = ON).
// Experimental route (-DTSYNC_MODE_CRSF): pose as an external CRSF module in
// the module bay and send a CRSF GPS-time frame (0x03). See docs/crsf-bay.md.
//
// Protocol logic lives in lib/tsync_core (pure C++, unit-tested natively).

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_event.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <initializer_list>
#include <fcntl.h>
#include <lwip/dns.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>
#include <string.h>
#include <sys/time.h>
#include <type_traits>
#include <unistd.h>

#include "boot_gesture.h"
#include "config.h"
#include "crsf.h"
#include "civil_time.h"
#include "esp_glue.h"
#include "image_check.h"
#include "join_watch.h"
#include "link_handler.h"
#include "link_pin.h"
#include "network_manager.h"
#include "network_priority.h"
#include "nmea.h"
#include "nmea_gap.h"
#include "ntp_client.h"
#include "portal_guard.h"
#include "portal_html.h"
#include "power_cycle_trigger.h"
#include "secure_zero.h"
#include "sync_diag.h"
#include "sync_policy.h"
#include "trial_hold.h"
#include "wifi_sync.h"

// WiFiManager must get this project's bounds-checked DNSServer (lib/DNSServer),
// not the framework's, which overflows on a crafted query.
#ifndef TSYNC_OWN_DNSSERVER
#error "<DNSServer.h> did not resolve to lib/DNSServer"
#endif

#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
#include <hal/usb_serial_jtag_ll.h>
#endif

#if TSYNC_LUA_LINK
#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_rom_sys.h>
#endif

#if defined(TSYNC_MODE_CRSF) || TSYNC_LINK_AUTO_NMEA
#include <driver/gpio.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>
#endif
#if TSYNC_LINK_AUTO_NMEA
#include <driver/uart.h>
#endif

using tsync::FixStatus;
using tsync::SyncEvent;
using tsync::SyncState;
using tsync::UtcTime;

#define LOG(...) Serial.printf(__VA_ARGS__)

// ---------------------------------------------------- the image descriptor --
// "TSYNC-IMAGE 1 <board> <variant> <version>", NUL-padded to 64 bytes, right
// after the IDF's esp_app_desc_t in the app image (offset 288: the linker
// script puts .rodata_custom_desc second in the first flash data segment). A
// firmware update over the link checks an image's copy against this one's
// board and variant before it writes anything (docs/lua-link.md §7.1);
// tools/merge_bin.sh checks it in every image it publishes. setup() parses it
// (which also keeps it from --gc-sections): HELLO and UINFO report what it
// says, so there is one source for the version, board and variant.
#define TSYNC_IMAGE_DESC_TEXT \
  "TSYNC-IMAGE 1 " TSYNC_BOARD_WORD " " TSYNC_VARIANT_WORD " " TSYNC_FW_VERSION_FULL
static_assert(sizeof(TSYNC_FW_VERSION_FULL) - 1 >= 1 && sizeof(TSYNC_FW_VERSION_FULL) - 1 <= tsync::image::kMaxVersion,
              "TSYNC_FW_VERSION (with TSYNC_FW_REV): 1..32 characters");
// Each character a link field may carry (0x21..0x7E except '*'), so HELLO
// and UINFO can send it as it is (e.g. "0.2.0+1a2b3c4-dirty").
constexpr bool versionCharsOk(const char* s) {
  return *s == 0 || (*s >= 0x21 && *s <= 0x7E && *s != '*' && versionCharsOk(s + 1));
}
static_assert(versionCharsOk(TSYNC_FW_VERSION_FULL), "TSYNC_FW_VERSION (with TSYNC_FW_REV): 0x21..0x7E, no '*'");
static_assert(sizeof(TSYNC_IMAGE_DESC_TEXT) <= tsync::image::kDescLen, "the image descriptor must fit 64 bytes");
extern "C" __attribute__((section(".rodata_custom_desc"), used)) const char tsync_image_desc[tsync::image::kDescLen] =
    TSYNC_IMAGE_DESC_TEXT;

namespace {

#if TSYNC_HAVE_SECRETS || defined(TSYNC_PORTAL_PASSWORD)
// Credentials are compiled in. tools/merge_bin.sh refuses to merge an image
// that contains this string (unless --allow-secrets). Logged at boot, so it
// is always linked.
const char kPrivateBuildMarker[] = "TSYNC-PRIVATE-BUILD: Wi-Fi credentials compiled in";
#endif

// ------------------------------------------------------------------ state --
volatile bool g_clockSynced = false;   // set once NTP has set the clock
volatile uint32_t g_syncCount = 0;     // incremented on every NTP sync
volatile bool g_portalRunning = false;
volatile bool g_ledManual = false;  // setup() drives the LED itself meanwhile
volatile int32_t g_lastSyncUnix = 0;   // when NTP last set the clock
volatile uint8_t g_ntpServer = 0;      // 1..3: the server that answered last; 0 = none
volatile uint32_t g_nmeaPairs = 0;     // sentence pairs queued so far (NMEA task)
tsync::NmeaGapMeter g_nmeaGap;         // how far apart the NMEA task queues them (nmea_gap.h)
bool g_attemptGapDue = false;          // an attempt started: log its longest NMEA pause once it ends
volatile bool g_linkScanning = false;  // Wi-Fi on for a Lua-link scan

// This firmware's own descriptor (tsync_image_desc), parsed in setup().
tsync::image::Desc g_desc;
bool g_descOk = false;

// ------------------------------------------------------- saved networks --
// The portal's list and password live in NVS namespace "tsync_net" (list
// blob "nets", password "ppw", its "a password was set" marker "pwset", the
// late retry's settings "retry"; see network_manager.h); the "imported the
// old driver network" flag in "tsync" ("netmig"), so the BOOT recovery
// doesn't erase it. The Wi-Fi driver itself keeps no network in flash any more: WiFi.persistent(false)
// everywhere, and any network found there is imported once, then erased.
// A namespace that didn't open (nvs_open failed: NVS full, or not
// initialised) is retried on every use. A list unreadable at boot stays
// unavailable for that boot (the manager fails closed), but the migration
// flag and wipe() (the recovery) get another chance each time.
class PrefsNetStore : public tsync::NetStore {
 public:
  // False if either namespace didn't open (logged); they are retried later.
  bool begin() {
    const bool n = net(), f = flags();
    if (!n) LOG("[wifi] could not open NVS namespace tsync_net: saved networks unavailable for now\n");
    if (!f) LOG("[wifi] could not open NVS namespace tsync: migration flag unavailable for now\n");
    return n && f;
  }
  Read loadList(uint8_t* buf, size_t cap, size_t* len) override { return loadBlob("nets", buf, cap, len); }
  bool saveList(const uint8_t* buf, size_t len) override { return net() && net_.putBytes("nets", buf, len) == len; }
  Read loadPortalPassword(char* out, size_t cap) override {
    if (!net()) return Read::Error;
    if (!net_.isKey("ppw")) return Read::Absent;
    return net_.getString("ppw", out, cap) > 0 ? Read::Ok : Read::Error;
  }
  bool savePortalPassword(const char* pw) override { return net() && net_.putString("ppw", pw) == strlen(pw); }
  bool clearPortalPassword() override { return net() && (!net_.isKey("ppw") || net_.remove("ppw")); }
  Read loadPwMarker() override {
    if (!net()) return Read::Error;
    if (!net_.isKey("pwset")) return Read::Absent;
    return net_.getUChar("pwset", 0) == 1 ? Read::Ok : Read::Error;
  }
  bool setPwMarker() override { return net() && net_.putUChar("pwset", 1) == 1; }
  bool clearPwMarker() override { return net() && (!net_.isKey("pwset") || net_.remove("pwset")); }
  Read loadLateRetry(uint8_t* buf, size_t cap, size_t* len) override { return loadBlob("retry", buf, cap, len); }
  bool saveLateRetry(const uint8_t* buf, size_t len) override {
    return net() && net_.putBytes("retry", buf, len) == len;
  }
  // Unreadable reads as "not migrated": the import is then tried again, and
  // keeps the driver's copy until the flag can be set (migrateLegacy).
  bool migrated() override { return flags() && flags_.getBool("netmig", false); }
  bool setMigrated() override { return flags() && flags_.putBool("netmig", true) == 1; }
  bool wipe() override { return net() && net_.clear(); }  // the marker and "retry" too

 private:
  bool net() { return netOk_ || (netOk_ = net_.begin("tsync_net", false)); }
  bool flags() { return flagsOk_ || (flagsOk_ = flags_.begin("tsync", false)); }
  Read loadBlob(const char* key, uint8_t* buf, size_t cap, size_t* len) {
    if (!net()) return Read::Error;
    if (!net_.isKey(key)) return Read::Absent;
    // 0 is a read error (Preferences returns 0 for one; no blob is ever
    // stored empty), not an empty one.
    const size_t n = net_.getBytesLength(key);
    if (n == 0) return Read::Error;
    *len = n;
    if (n > cap) return Read::Ok;  // too long to be valid: the manager rejects it unread
    return net_.getBytes(key, buf, cap) == n ? Read::Ok : Read::Error;
  }

  Preferences net_, flags_;
  bool netOk_ = false, flagsOk_ = false;
};

PrefsNetStore g_netStore;
constexpr tsync::LateRetry kLateRetryDefault(TSYNC_LATE_RETRY != 0, TSYNC_LATE_RETRY_MIN, TSYNC_LATE_RETRY_CAP_S);
static_assert(kLateRetryDefault.valid(), "TSYNC_LATE_RETRY_*: out of late_retry.h's ranges");
#ifdef TSYNC_PORTAL_PASSWORD
tsync::NetworkManager g_nets(g_netStore, TSYNC_PORTAL_PASSWORD, kLateRetryDefault);
#else
tsync::NetworkManager g_nets(g_netStore, nullptr, kLateRetryDefault);
#endif

// The secrets.h networks, in file order (their priority: before the portal's).
#if TSYNC_HAVE_SECRETS && defined(TSYNC_WIFI_NETWORKS)
const tsync::NetworkRef kBuiltIn[] = TSYNC_WIFI_NETWORKS;
constexpr size_t kBuiltInCount = sizeof kBuiltIn / sizeof kBuiltIn[0];
#else
const tsync::NetworkRef* const kBuiltIn = nullptr;
constexpr size_t kBuiltInCount = 0;
#endif
// The usable ones, for the portal's page.
tsync::NetworkRef g_builtInUsable[kBuiltInCount > 0 ? kBuiltInCount : 1];
size_t g_builtInUsableCount = 0;

// The combined priority list: pointers into kBuiltIn and into a COPY of the
// portal list, so a change made meanwhile (Lua link) can't alter the networks
// of a running attempt. Rebuilt only while no attempt runs (applyNetworks).
constexpr size_t kPrioMax = tsync::kPortalMaxNetworks + kBuiltInCount;
tsync::NetworkList g_portalSnapshot;
tsync::PriorityNetwork g_prio[kPrioMax > 0 ? kPrioMax : 1];
size_t g_prioCount = 0;
bool g_netsDirty = false;  // the portal list changed since the snapshot

// The network of the current join, and the one of the last successful sync.
struct UsedNetwork {
  bool valid;
  bool fromPortal;
  int32_t rssi;
  char ssid[tsync::kSsidMaxLen + 1];
};
UsedNetwork g_joinNet;
UsedNetwork g_syncNet;

// One scan's candidates, with the access point to join for each.
struct JoinTarget {
  uint8_t network;  // into g_prio
  bool hasBssid;    // false: the scan gave none, the driver picks the access point
  uint8_t bssid[6];
  int32_t channel;
  int32_t rssi;
};
constexpr size_t kScanMax = 48;  // scan results looked at (more are ignored)
JoinTarget g_targets[kPrioMax > 0 ? kPrioMax : 1];
uint8_t g_targetCount = 0;

// Join failure detection (fed from the Wi-Fi event task).
tsync::JoinWatch g_joinWatch;
// What the schedule is doing, for the link's DIAG and the log (loop task only).
tsync::SyncDiag g_diag;

HardwareSerial& RadioSerial = Serial1;

// The Wi-Fi / NTP schedule (lib/tsync_core/wifi_sync.h); the platform side is
// EspSyncHal below.
class EspSyncHal : public tsync::SyncHal {
 public:
  uint32_t nowMs() override { return millis(); }
  bool radioOn() override;
  uint8_t scan() override;
  void join(uint8_t i) override;
  bool connected() override { return WiFi.status() == WL_CONNECTED; }
  bool joinFailed() override { return g_joinWatch.failed(); }
  bool startNtp() override;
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
    TSYNC_WIFI_JOIN_TIMEOUT_S * 1000UL,
};
static_assert(TSYNC_WIFI_JOIN_TIMEOUT_S >= 3 && TSYNC_WIFI_JOIN_TIMEOUT_S <= TSYNC_WIFI_CONNECT_TIMEOUT_S,
              "TSYNC_WIFI_JOIN_TIMEOUT_S: 3..TSYNC_WIFI_CONNECT_TIMEOUT_S");
static_assert(TSYNC_WIFI_MIN_RSSI >= -127 && TSYNC_WIFI_MIN_RSSI <= -30, "TSYNC_WIFI_MIN_RSSI: -127..-30 dBm");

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
  } else if (g_sync.radioActive() || g_linkScanning) {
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
#if TSYNC_LINK_AUTO_NMEA
// Auto mode of the link's TX pin (link_pin.h, docs/lua-link.md §1.1): the
// loop task (the link) says which UART the pin should carry, the NMEA task
// moves it between two sentence pairs.
using tsync::link::PinMode;
using tsync::link::PinSwitch;
tsync::link::AutoPin g_autoPin(TSYNC_LINK_AUTO_HOLD_S * 1000UL);

// Both UART TX signals idle high, so moving the pad from one to the other
// while both are idle makes no edge. The pad itself stays as UART0's begin()
// set it up (GPIO function, output through the matrix).
void routeLinkTx(PinMode m) {
  esp_rom_gpio_connect_out_signal(TSYNC_LINK_TX_PIN, m == PinMode::Link ? U0TXD_OUT_IDX : U1TXD_OUT_IDX,
                                  false, false);
}

// NMEA task, before it queues a pair. The previous pair (~82 ms) went out
// during the last 100 ms period; the wait only matters if the task ran late.
void applyLinkPinWish() {
  const PinSwitch s = g_autoPin.pending();
  if (s != PinSwitch::None) {
    // Still sending after a whole period (it can't be, short of a stall):
    // no switch now, the next period tries again. Never cut a byte.
    if (uart_wait_tx_done(UART_NUM_1, pdMS_TO_TICKS(TSYNC_NMEA_PERIOD_MS)) != ESP_OK) return;
    routeLinkTx(s == PinSwitch::ToLink ? PinMode::Link : PinMode::Nmea);
  }
  g_autoPin.done(s);
}
#endif

#if !defined(TSYNC_MODE_CRSF)
void nmeaTask(void*) {
  char buf[tsync::kNmeaPairMax];
  TickType_t last = xTaskGetTickCount();
  for (;;) {
#if TSYNC_LINK_AUTO_NMEA
    applyLinkPinWish();
#endif
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    const size_t n = tsync::buildNmeaPair(buf, sizeof buf, static_cast<int64_t>(tv.tv_sec),
                                          static_cast<uint32_t>(tv.tv_usec), g_clockSynced);
    if (n) RadioSerial.write(reinterpret_cast<const uint8_t*>(buf), n);
    g_nmeaPairs = g_nmeaPairs + 1;  // the pair is in the UART FIFO now (~82 ms on the wire)
    g_nmeaGap.pair(millis());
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

// ---------------------------------------------------------------- USB log --
// The USB log (Serial = HWCDC, the USB Serial/JTAG port; arduino-esp32
// 2.0.17 cores/esp32/HWCDC.cpp). Ring data goes out only from the ISR, on
// the "IN empty" interrupt; the ISR disables that interrupt whenever it finds
// the ring empty (:129), and its paths that move data or see "unplugged"
// clear the interrupt's status (:121, :135, :146). write() re-arms it only
// while the core's `connected` flag is set (:437), and when that flag is
// false it parks the line in the ring (:419-421) through isCDC_Connected(),
// which arms the interrupt once per disconnected spell (:206) and, while
// `connected` is true, returns before touching anything at all (:201-203).
// So a line can sit in the ring until the next write's flush + enable sends
// it: the bench saw lines arrive up to 89 s late, 1 ms before the next one
// (bench, 2026-12-13). Calling HWCDC::isConnected() here, as before, did
// not help (it re-arms nothing while `connected` is true).
// kickUsbLog() does what releases them, write()'s flush of the TX FIFO and
// then the enable (:436-437), when the ring has held bytes at two checks in a
// row (tsync::UsbLogKick). Register writes and the TX lock taken with the
// TX timeout, 1 ms (availableForWrite(), which reads 0 when the lock stays
// busy: at worst one kick too many); loop() only, never the NMEA task.
// (flush() is no fix: once it sees no progress for the TX timeout it
// declares the host gone and empties the ring, :507/:519-521.) Without a
// host (in the radio) isPlugged() is false and this does nothing. The kicks
// are counted and logged at most every 30 s
// (with the interrupt's enable and raw bits seen at the last kick), so the
// bench can tell whether the kick or the next line released a stuck one.
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
tsync::UsbLogKick g_usbKick;
tsync::RingFill g_usbRing;
volatile uint32_t g_usbKickBits = 0;  // at the last kick: bit 0 IN_EMPTY enabled, bit 1 its raw status
#endif

void kickUsbLog() {
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  static uint32_t last = 0, loggedAt = 0, logged = 0;
  const uint32_t now = millis();
  if (now - last < 50) return;
  last = now;
  const bool plugged = HWCDC::isPlugged();
  const bool pending = plugged && g_usbRing.pending(static_cast<uint32_t>(Serial.availableForWrite()));
  if (g_usbKick.check(plugged, pending)) {
    g_usbKickBits = ((usb_serial_jtag_ll_get_intr_ena_status() & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY) ? 1u : 0u) |
                    ((USB_SERIAL_JTAG.int_raw.val & USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY) ? 2u : 0u);
    usb_serial_jtag_ll_txfifo_flush();
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
  }
  const uint32_t kicks = g_usbKick.kicks();
  if (kicks != logged && now - loggedAt >= 30000) {
    logged = kicks;
    loggedAt = now;
    const uint32_t b = g_usbKickBits;
    LOG("[usb] log kicked %lu times so far (a line stuck in the USB TX ring for 50+ ms; at the last kick the IN-empty "
        "interrupt was %s, its status %s)\n",
        static_cast<unsigned long>(kicks), (b & 1) ? "enabled" : "disabled", (b & 2) ? "set" : "clear");
  }
#endif
}

// Before a deliberate restart: gets the USB log's last lines out. A bare
// delay(100) lost the rollback's line on the bench (it sat in the TX ring, like
// the stuck lines kickUsbLog() releases). This kicks the same way and waits
// until the ring is empty, 300 ms at most, then a moment for the last packet.
// Not HWCDC::flush(): with the TX timeout at 1 ms (setup()) it gives up after
// 1 ms without progress and empties the ring instead (above), and so it does
// whenever the core thinks the host is gone.
// No host (in the radio): nothing to wait for. Link builds only (UAPPLY and
// the trial's rollback are the restarts it serves).
#if TSYNC_LUA_LINK
void flushUsbLog() {
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  const uint32_t t0 = millis();
  while (HWCDC::isPlugged() && millis() - t0 < 300 &&
         g_usbRing.pending(static_cast<uint32_t>(Serial.availableForWrite()))) {
    usb_serial_jtag_ll_txfifo_flush();
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
    delay(5);
  }
  delay(20);
#else
  delay(300);
#endif
}
#endif

// ------------------------------------------------------------- NTP client --
// Our own NTP client (lib/tsync_core/ntp_client.h has the why, the schedule
// and the reply check). The I/O here:
//   - DNS: lwIP's dns_gethostbyname_addrtype() (IPv4), queued to lwIP's own
//     thread (its raw API is not thread-safe in this build); the result comes
//     back in that thread and is handed to loop() through g_ntpDns;
//   - UDP: one lwIP socket per attempt (the socket API is thread-safe),
//     non-blocking, polled from loop(), which runs every 2 ms while an
//     attempt waits for NTP, so a reply is read within ~2 ms of its arrival
//     (that wait counts as round trip, half of it as error at most).
// Everything else runs in loop() only.
const char* const kNtpServers[tsync::ntp::kServers] = {TSYNC_NTP_SERVER_1, TSYNC_NTP_SERVER_2, TSYNC_NTP_SERVER_3};

tsync::ntp::Session g_ntp;
int g_ntpSock = -1;

// A lookup's tag: (lookup number << 2) | server. Results of an earlier
// attempt's lookups (number below g_ntpDnsFirst) are dropped, and so is a
// result older than the one its slot holds (a late answer to a lookup that
// was already asked again): in lwIP's thread, so a stale result can't
// overwrite a fresh one before loop() reads it.
uint32_t g_ntpDnsNext = 1;
uint32_t g_ntpDnsFirst = 1;  // written by loop() and read in lwIP's thread, under g_ntpDnsMux
struct NtpDnsResult {
  uintptr_t tag;  // 0 = none yet
  bool ok;
  uint32_t addr;  // network order
};
NtpDnsResult g_ntpDns[tsync::ntp::kServers];  // written in lwIP's thread, under g_ntpDnsMux
uintptr_t g_ntpDnsSeen[tsync::ntp::kServers];  // loop(): the last tag taken
portMUX_TYPE g_ntpDnsMux = portMUX_INITIALIZER_UNLOCKED;

void ntpDnsPublish(uintptr_t tag, const ip_addr_t* a) {
  const bool ok = a != nullptr && IP_IS_V4(a) && !ip_addr_isany(a);
  NtpDnsResult& r = g_ntpDns[tag & 3];
  portENTER_CRITICAL(&g_ntpDnsMux);
  if ((tag >> 2) >= g_ntpDnsFirst && (tag >> 2) > (r.tag >> 2)) {
    r.tag = tag;
    r.ok = ok;
    r.addr = ok ? ip_2_ip4(a)->addr : 0;
  }
  portEXIT_CRITICAL(&g_ntpDnsMux);
}

void ntpDnsFound(const char*, const ip_addr_t* a, void* arg) { ntpDnsPublish(reinterpret_cast<uintptr_t>(arg), a); }

void ntpDnsStartInLwip(void* arg) {
  const uintptr_t tag = reinterpret_cast<uintptr_t>(arg);
  ip_addr_t a;
  const err_t e = dns_gethostbyname_addrtype(kNtpServers[tag & 3], &a, ntpDnsFound, arg, LWIP_DNS_ADDRTYPE_IPV4);
  if (e == ERR_OK) {
    ntpDnsPublish(tag, &a);  // cached, or an address written as one
  } else if (e != ERR_INPROGRESS) {
    ntpDnsPublish(tag, nullptr);  // no DNS server, table full, bad name
  }
}

void ntpCloseSocket() {
  if (g_ntpSock >= 0) close(g_ntpSock);
  g_ntpSock = -1;
}

bool ntpOpenSocket() {
  if (g_ntpSock >= 0) return true;
  g_ntpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (g_ntpSock < 0) return false;
  const int flags = fcntl(g_ntpSock, F_GETFL, 0);
  fcntl(g_ntpSock, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK);
  return true;
}

void ntpStart() {
  ntpCloseSocket();  // a stop that didn't run
  portENTER_CRITICAL(&g_ntpDnsMux);
  g_ntpDnsFirst = g_ntpDnsNext;
  portEXIT_CRITICAL(&g_ntpDnsMux);
  g_ntp.start(millis());
  if (!ntpOpenSocket()) LOG("[ntp] no UDP socket yet (trying again)\n");
}

void ntpStop() {
  g_ntp.stop();
  ntpCloseSocket();
}

// Sets the system clock from a reply's time at t4 (esp_timer us), with
// microseconds (the NMEA task and TIME read seconds and microseconds).
void ntpSetClock(int64_t unixUsAtT4, int64_t t4) {
  int64_t sec;
  uint32_t usec;
  tsync::ntp::splitUnixUs(unixUsAtT4 + (esp_timer_get_time() - t4), &sec, &usec);
  struct timeval tv;
  tv.tv_sec = static_cast<time_t>(sec);
  tv.tv_usec = static_cast<suseconds_t>(usec);
  settimeofday(&tv, nullptr);
  g_lastSyncUnix = static_cast<int32_t>(sec);
  g_ntpServer = tsync::keepNtpServer(g_ntpServer, g_ntp.answeredBy());
  g_clockSynced = true;
  g_syncCount = g_syncCount + 1;
}

// One pass (loop()): lookup results in, due lookups and requests out,
// replies read. Sets the clock from the first reply that checks out.
void ntpPoll() {
  if (!g_ntp.running()) return;
  if (g_sync.state() != SyncState::WaitNtp) {  // the attempt ended some other way
    ntpStop();
    return;
  }
  const uint32_t now = millis();
  for (uint8_t i = 0; i < tsync::ntp::kServers; ++i) {
    portENTER_CRITICAL(&g_ntpDnsMux);
    const NtpDnsResult r = g_ntpDns[i];
    portEXIT_CRITICAL(&g_ntpDnsMux);
    if (r.tag == g_ntpDnsSeen[i]) continue;
    g_ntpDnsSeen[i] = r.tag;
    if ((r.tag >> 2) >= g_ntpDnsFirst) g_ntp.onDns(i, r.ok, r.addr, now);
  }
  // No socket (yet): the lookups still start; a request due meanwhile
  // counts as a failed send (until 0.2.0 the lookups waited for the socket).
  const bool sock = ntpOpenSocket();
  for (int guard = 0; guard < 8; ++guard) {
    const tsync::ntp::Session::Action a = g_ntp.poll(now);
    if (a.kind == tsync::ntp::Session::Action::Kind::None) break;
    if (a.kind == tsync::ntp::Session::Action::Kind::Resolve) {
      const uintptr_t tag = (static_cast<uintptr_t>(g_ntpDnsNext++) << 2) | a.server;
      if (tcpip_callback(ntpDnsStartInLwip, reinterpret_cast<void*>(tag)) != ERR_OK) {
        g_ntp.onDns(a.server, false, 0, now);
      }
      continue;
    }
    if (!sock) {
      g_ntp.onSent(a.server, 0, static_cast<uint64_t>(esp_timer_get_time()), false);
      continue;
    }
    uint8_t pkt[tsync::ntp::kPacketLen];
    uint64_t cookie = (static_cast<uint64_t>(esp_random()) << 32) | esp_random();
    if (cookie == 0) cookie = 1;
    tsync::ntp::buildRequest(pkt, cookie);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(tsync::ntp::kPort);
    to.sin_addr.s_addr = g_ntp.address(a.server);
    const int64_t t1 = esp_timer_get_time();
    const bool sent = sendto(g_ntpSock, pkt, sizeof pkt, 0, reinterpret_cast<struct sockaddr*>(&to), sizeof to) ==
                      static_cast<int>(sizeof pkt);
    g_ntp.onSent(a.server, cookie, static_cast<uint64_t>(t1), sent);
  }
  if (!sock) return;
  for (int guard = 0; guard < 8 && g_ntp.running(); ++guard) {
    uint8_t buf[96];  // a header, room for a MAC; longer is cut (and still checked)
    struct sockaddr_in from;
    socklen_t fromLen = sizeof from;
    const int n = recvfrom(g_ntpSock, buf, sizeof buf, MSG_DONTWAIT, reinterpret_cast<struct sockaddr*>(&from),
                           &fromLen);
    const int64_t t4 = esp_timer_get_time();
    if (n < 0) break;
    int64_t unixUs = 0;
    if (g_ntp.onReply(from.sin_addr.s_addr, ntohs(from.sin_port), buf, static_cast<size_t>(n),
                      static_cast<uint64_t>(t4), millis(), &unixUs) == tsync::ntp::Check::Ok) {
      ntpSetClock(unixUs, t4);
    }
  }
}

// The servers' list for the [ntp] lines: each name, its address if DNS gave
// one in this attempt, and what it did. Built whole, so it is logged in one go.
void ntpServersText(char* out, size_t size) {
  size_t used = 0;
  out[0] = 0;
  for (uint8_t i = 0; i < tsync::ntp::kServers && used + 1 < size; ++i) {
    char addr[16] = "";
    if (g_ntp.hasAddress(i)) {
      ip4_addr_t a;
      a.addr = g_ntp.address(i);
      ip4addr_ntoa_r(&a, addr, sizeof addr);
    }
    char what[192];
    g_ntp.describe(i, what, sizeof what);
    const int w = snprintf(out + used, size - used, "%s%s%s%s: %s", i == 0 ? "" : "; ", kNtpServers[i],
                           addr[0] != 0 ? " " : "", addr, what);
    if (w < 0) break;
    used += static_cast<size_t>(w);
  }
}

// ------------------------------------------------------------------ Wi-Fi --
// The TX power cap in esp_wifi_set_max_tx_power units (0.25 dBm: 34 = 8.5 dBm).
// The IDF accepts 8..84 (2..20 dBm) and rounds down to its own steps.
constexpr int8_t kTxPowerCap = static_cast<int8_t>(TSYNC_WIFI_TX_POWER);
static_assert(TSYNC_WIFI_TX_POWER >= 8 && TSYNC_WIFI_TX_POWER <= 84,
              "TSYNC_WIFI_TX_POWER: 8..84 (0.25 dBm units, e.g. WIFI_POWER_8_5dBm = 34)");

// Re-applies the cap whenever the driver starts an interface or joins a
// network. A mode change keeps max_tx_power (the driver blobs' disassembly
// shows it persisting across esp_wifi_set_mode; not documented); the hook is
// a cheap guard against what the blobs don't document, such as a country
// change that a join may bring. Runs in the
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
// if it isn't; false if it can't be read or brought down. Checked once after
// each step that starts an interface or joins (the event hooks above re-cap in
// between; a mode change keeps the value), not polled.
bool txPowerWithinCap() {
  int8_t p = 0;
  if (esp_wifi_get_max_tx_power(&p) != ESP_OK) return false;
  if (p <= kTxPowerCap) return true;
  LOG("[wifi] TX power %d (0.25 dBm) above the cap: re-capping\n", p);
  return esp_wifi_set_max_tx_power(kTxPowerCap) == ESP_OK && esp_wifi_get_max_tx_power(&p) == ESP_OK &&
         p <= kTxPowerCap;
}

// Logs the driver's max TX power next to the cap (both in 0.25 dBm units).
void logTxPower(const char* tag) {
  int8_t p = 0;
  if (esp_wifi_get_max_tx_power(&p) == ESP_OK) {
    LOG("[%s] max TX power %d (0.25 dBm), cap %d\n", tag, p, kTxPowerCap);
  } else {
    LOG("[%s] max TX power unreadable\n", tag);
  }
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

// A station disconnect that may end a join for good, so the sync machine can
// move on without waiting for TSYNC_WIFI_JOIN_TIMEOUT_S (tsync::JoinWatch
// decides which ones count).
void onStaDisconnected(arduino_event_id_t, arduino_event_info_t info) {
  const wifi_event_sta_disconnected_t& d = info.wifi_sta_disconnected;
  g_joinWatch.onDisconnect(d.reason == WIFI_REASON_ASSOC_LEAVE, d.bssid, d.reason);
}

// Erases a network the Wi-Fi driver kept in its own flash copy (old
// firmware, or anything that wrote it despite persistent(false)); the RAM copy
// goes too. The driver is running in station mode, not connecting.
void clearDriverNetwork() {
  wifi_config_t empty;
  memset(&empty, 0, sizeof empty);
  const bool ok = esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK &&
                  esp_wifi_set_config(WIFI_IF_STA, &empty) == ESP_OK;
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  LOG(ok ? "[wifi] erased the network kept in the Wi-Fi driver's flash\n"
         : "[wifi] could not erase the network kept in the Wi-Fi driver's flash\n");
}

// The previous firmware's portal saved ONE network in the Wi-Fi driver's
// config. On the first boot of this firmware it joins the list (at the
// bottom), once; then the driver's copy is erased. Needs the driver running.
void adoptDriverNetwork() {
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK) return;
  char ssid[33];
  char pass[65];
  memcpy(ssid, conf.sta.ssid, 32);
  ssid[32] = 0;
  memcpy(pass, conf.sta.password, 64);
  pass[64] = 0;
  switch (g_nets.migrateLegacy(ssid, pass)) {
    case tsync::Migration::Imported:
      LOG("[wifi] imported the network the previous firmware saved: %s\n", ssid);
      break;
    case tsync::Migration::NotImported:
      LOG("[wifi] the network the previous firmware saved is not valid here (SSID over 31 bytes or bad "
          "password), not imported: %s\n", ssid);
      break;
    case tsync::Migration::StoreFailed:
      LOG("[wifi] could not import the previous firmware's network: kept for the next boot\n");
      tsync::secureZero(pass, sizeof pass);
      tsync::secureZero(&conf, sizeof conf);
      return;  // keep the driver's copy
    case tsync::Migration::AlreadyDone:
    case tsync::Migration::NothingToImport:
      break;
  }
  tsync::secureZero(pass, sizeof pass);
  tsync::secureZero(&conf, sizeof conf);
  if (ssid[0] != 0) clearDriverNetwork();
}

// The priority list from the current portal list (via a fresh snapshot).
void rebuildPriorityList() {
  g_portalSnapshot = g_nets.list();
  g_netsDirty = false;
  g_prioCount = tsync::buildPriorityList(g_portalSnapshot, kBuiltIn, kBuiltInCount, g_prio, kPrioMax);
  for (size_t i = 0; i < g_prioCount; ++i) {
    LOG("[wifi] network %u: %s (%s)\n", static_cast<unsigned>(i + 1), g_prio[i].ssid,
        g_prio[i].fromPortal ? "portal" : "secrets.h");
  }
}

// Builds the priority list: secrets.h's networks, then the portal's. Leaves
// the radio in station mode (not transmitting) if there is one; setup()
// switches it off on a trial boot.
void loadNetworks() {
  g_prioCount = 0;
  if (!WiFi.mode(WIFI_STA)) LOG("[wifi] could not start the Wi-Fi driver\n");
  adoptDriverNetwork();
  for (size_t i = 0; i < kBuiltInCount; ++i) {
    if (tsync::invalidBuiltIn(kBuiltIn[i])) {
      LOG("[wifi] secrets.h network skipped (SSID over 31 bytes, or password not 8-63 characters or 64 hex): "
          "%s\n", kBuiltIn[i].ssid);
    }
  }
  rebuildPriorityList();
  if (g_prioCount == 0) wifiOff();
}

// Station on at the capped power. Auto-reconnect off: a failed join stays
// failed (after the core's single retry), and the machine tries the next.
bool EspSyncHal::radioOn() {
  if (!WiFi.mode(WIFI_STA)) return false;
  WiFi.setAutoReconnect(false);
  return capTxPower(STA_STARTED_BIT) && txPowerWithinCap();  // set, then read back
}

// WIFI_SCANNING_BIT is the core's "a scan runs" mark; scanNetworks() returns
// WIFI_SCAN_RUNNING without starting anything while it is set. Only the
// done handler and scanComplete()'s timeout clear it, so a scan the core
// never saw end leaves it set: the link scan ended by its own limit, and the
// blocking scan below when its 10 s wait (WiFiScan.cpp:95) runs out, which
// returns WIFI_SCAN_FAILED with the mark still set. Every later scan would
// then "run" without starting, the sync's included (no one calls
// scanComplete() to time it out). clearStatusBits is protected: reached
// through a subclass.
struct WiFiStatusBits : WiFiGenericClass {
  static void clear(int bits) { WiFiGenericClass::clearStatusBits(bits); }
};

// Before starting a scan, when none can be running (the link scan and a sync
// attempt never overlap; the portal ends in a restart).
void clearStaleScanMark(const char* who) {
  if ((WiFi.getStatusBits() & WIFI_SCANNING_BIT) == 0) return;
  LOG("[%s] stale scan mark cleared\n", who);
  WiFiStatusBits::clear(WIFI_SCANNING_BIT);
}

// The driver's own scan-done event (WIFI_EVENT_SCAN_DONE), for the log only:
// set in the default event loop's task, read by loop(). It times every scan
// on the device, the sync attempt's blocking one and the link's async one
// (the bench found both bimodal: 3.0-7.3 s and 6.2-7.2 s, 2026-12-13), and tells
// a slow scan (late event) from a slow hand-over to the core's
// "arduino_events" task.
volatile bool g_scanEvtSeen = false;
volatile uint32_t g_scanEvtMs = 0;
volatile uint8_t g_scanEvtStatus = 0;  // 0 = success
volatile uint8_t g_scanEvtNumber = 0;  // access points found

void onScanDoneEvent(void*, esp_event_base_t, int32_t, void* data) {
  const wifi_event_sta_scan_done_t* e = static_cast<const wifi_event_sta_scan_done_t*>(data);
  g_scanEvtMs = millis();
  g_scanEvtStatus = e != nullptr ? static_cast<uint8_t>(e->status) : 0xFF;
  g_scanEvtNumber = e != nullptr ? e->number : 0;
  g_scanEvtSeen = true;
}

// Registered from setup() once the default event loop exists (the first
// WiFi.mode() creates it, in loadNetworks()), so the boot's own sync scan is
// timed too; tried again before every scan if that failed. Failure only
// costs the log detail.
void hookScanDoneEvent() {
  static bool hooked = false;
  if (hooked) return;
  hooked = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, onScanDoneEvent, nullptr,
                                               nullptr) == ESP_OK;
  if (!hooked) LOG("[wifi] could not hook the scan-done event (log detail only)\n");
}

// "driver event at N ms, status S, A APs" for the scan started at startMs.
void scanEventText(char* out, size_t n, uint32_t startMs) {
  if (!g_scanEvtSeen) {
    snprintf(out, n, "no driver event");
    return;
  }
  snprintf(out, n, "driver event at %lu ms, status %u, %u APs", static_cast<unsigned long>(g_scanEvtMs - startMs),
           static_cast<unsigned>(g_scanEvtStatus), static_cast<unsigned>(g_scanEvtNumber));
}

// One blocking scan (hidden networks not listed). If an SSID shows on several
// access points, its strongest one is joined (BSSID + channel), which also
// spares the driver a second scan.
uint8_t EspSyncHal::scan() {
  g_targetCount = 0;
  clearStaleScanMark("wifi");  // e.g. left by an earlier scan of this kind that timed out
  hookScanDoneEvent();
  g_scanEvtSeen = false;
  const uint32_t t0 = millis();
  const int16_t found = WiFi.scanNetworks(false, false);
  const unsigned long took = static_cast<unsigned long>(millis() - t0);
  char evt[64];
  scanEventText(evt, sizeof evt, t0);
  if (found < 0) {
    LOG("[wifi] scan failed after %lu ms (%s)\n", took, evt);
    WiFi.scanDelete();
    return 0;
  }
  const size_t n = static_cast<size_t>(found) < kScanMax ? static_cast<size_t>(found) : kScanMax;
  if (static_cast<size_t>(found) > n) LOG("[wifi] %d networks in range, only %u looked at\n", found, kScanMax);
  static char ssids[kScanMax][33];
  tsync::ScanEntry entries[kScanMax];
  for (size_t i = 0; i < n; ++i) {
    strlcpy(ssids[i], WiFi.SSID(i).c_str(), sizeof ssids[i]);
    entries[i].ssid = ssids[i];
    entries[i].rssi = WiFi.RSSI(i);
  }
  tsync::Candidate cand[kPrioMax > 0 ? kPrioMax : 1];
  const size_t c = tsync::selectCandidates(g_prio, g_prioCount, entries, n, TSYNC_WIFI_MIN_RSSI, cand, kPrioMax);
  for (size_t i = 0; i < c; ++i) {
    JoinTarget& t = g_targets[i];
    t.network = cand[i].network;
    const uint8_t* b = WiFi.BSSID(cand[i].scan);
    t.hasBssid = b != nullptr;
    if (t.hasBssid) {
      memcpy(t.bssid, b, 6);
    } else {
      memset(t.bssid, 0, 6);
    }
    t.channel = WiFi.channel(cand[i].scan);
    t.rssi = entries[cand[i].scan].rssi;
  }
  g_targetCount = static_cast<uint8_t>(c);
  g_diag.scanned(g_targetCount);
  WiFi.scanDelete();
  LOG("[wifi] scan: %d networks, %u known in range (at least %d dBm), %lu ms (%s)\n", found,
      static_cast<unsigned>(c), TSYNC_WIFI_MIN_RSSI, took, evt);
  return g_targetCount;
}

// How long join() waits for its own ASSOC_LEAVE to come through.
constexpr uint32_t kJoinFenceMs = 300;

// Starts joining candidate i; the sync machine polls connected()/joinFailed().
void EspSyncHal::join(uint8_t i) {
  if (i >= g_targetCount) return;
  const JoinTarget& t = g_targets[i];
  const tsync::PriorityNetwork& p = g_prio[t.network];
  if (i > 0) {
    // Leave the previous one (ASSOC_LEAVE: not a failure). Unless its end
    // was seen already, its own disconnect may still be queued in the event
    // task: wait until ours has come through behind it (or a short while, if
    // the driver had nothing to leave), so it is handled for the old join.
    const bool settled = g_joinWatch.failed();
    const uint32_t leaves = g_joinWatch.leaves();
    WiFi.disconnect(false, false);
    const uint32_t t0 = millis();
    while (!settled && g_joinWatch.leaves() == leaves && millis() - t0 < kJoinFenceMs) delay(5);
  }
  g_joinWatch.begin(t.hasBssid ? t.bssid : nullptr);
  // A copy: g_prio and g_targets may be rebuilt once the attempt is over.
  g_diag.joining(static_cast<uint8_t>(i + 1), static_cast<uint8_t>(t.network + 1), t.rssi, p.ssid);
  LOG("[wifi] trying %s (%u of %u, %ld dBm, channel %ld)\n", p.ssid, static_cast<unsigned>(i + 1),
      static_cast<unsigned>(g_targetCount), static_cast<long>(t.rssi), static_cast<long>(t.channel));
  // begin()'s return value is no use here: it returns WiFi.status(), which
  // may still be the previous candidate's WL_CONNECT_FAILED. A begin() that
  // didn't start just runs into the join timeout.
  // No BSSID from the scan: an all-zero one would be pinned (and never
  // found), so the driver chooses.
  WiFi.begin(p.ssid, p.pass, t.channel, t.hasBssid ? t.bssid : nullptr);
}

// False (the machine ends the attempt) if the power read back is above the
// cap and can't be brought down: the join may have changed it.
bool EspSyncHal::startNtp() {
  capTxPower(STA_STARTED_BIT);  // again, in case the join changed it; just logged if it fails
  if (!txPowerWithinCap()) return false;
  LOG("[wifi] connected to %s, asking NTP\n", WiFi.SSID().c_str());
  ntpStart();
  return true;
}

void EspSyncHal::radioOff() {
  ntpStop();  // before the netif goes down
  wifiOff();
}

// The reason values lib/tsync_core classifies (sync_diag.h) are ESP-IDF's.
static_assert(WIFI_REASON_MIC_FAILURE == tsync::wifi_reason::kMicFailure &&
                  WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT == tsync::wifi_reason::k4WayHandshakeTimeout &&
                  WIFI_REASON_802_1X_AUTH_FAILED == tsync::wifi_reason::k8021xAuthFailed &&
                  WIFI_REASON_BEACON_TIMEOUT == tsync::wifi_reason::kBeaconTimeout &&
                  WIFI_REASON_NO_AP_FOUND == tsync::wifi_reason::kNoApFound &&
                  WIFI_REASON_AUTH_FAIL == tsync::wifi_reason::kAuthFail &&
                  WIFI_REASON_HANDSHAKE_TIMEOUT == tsync::wifi_reason::kHandshakeTimeout,
              "wifi_err_reason_t values changed: update tsync::wifi_reason");

// For the log: how a failed join ended (the same classes as DIAG's why).
const char* joinWhyWord(uint16_t reason) { return tsync::joinFailureText(reason); }

void EspSyncHal::onEvent(SyncEvent e) {
  // The driver's reason of the disconnect that failed the join, if one
  // counted (else it timed out): read before the next join starts.
  const bool joinEnd = e == SyncEvent::JoinFailed || e == SyncEvent::NotJoined;
  const uint16_t reason = joinEnd ? g_joinWatch.failReason() : 0;
  g_diag.onEvent(e, g_sync.windows(), reason);
  switch (e) {
    case SyncEvent::AttemptStarted:
      g_nmeaGap.restart();
      g_attemptGapDue = true;
      LOG("[wifi] attempt %u/%u%s\n", g_sync.attempts(), g_sync.maxAttempts(),
          g_sync.lateWindow() ? " (late retry)" : "");
      break;
    case SyncEvent::RadioFailed:
      LOG("[wifi] TX power not within the cap: attempt ended\n");
      break;
    case SyncEvent::Connected: {  // logged by startNtp()
      const uint8_t c = g_sync.candidate();
      g_joinNet.valid = c < g_targetCount;
      if (g_joinNet.valid) {
        const tsync::PriorityNetwork& p = g_prio[g_targets[c].network];
        g_joinNet.fromPortal = p.fromPortal;
        g_joinNet.rssi = g_targets[c].rssi;
        strlcpy(g_joinNet.ssid, p.ssid, sizeof g_joinNet.ssid);
      }
      break;
    }
    case SyncEvent::NoneInRange:
      LOG("[wifi] none of the known networks in range\n");
      break;
    case SyncEvent::JoinFailed:
      LOG("[wifi] not joined (%s, reason %u), trying the next network\n", joinWhyWord(reason),
          static_cast<unsigned>(reason));
      break;
    case SyncEvent::NotJoined:
      LOG("[wifi] no known network joined (the last: %s, reason %u)\n", joinWhyWord(reason),
          static_cast<unsigned>(reason));
      break;
    case SyncEvent::WindowOver:
      LOG("[wifi] sync window over, Wi-Fi off\n");
      break;
    case SyncEvent::NtpSynced: {
      g_syncNet = g_joinNet;
      const UtcTime t = nowUtc();
      const uint8_t by = g_ntp.answeredBy();
      LOG("[ntp] UTC %04ld-%02u-%02u %02u:%02u:%02u via %s, Wi-Fi off\n", static_cast<long>(t.year), t.month,
          t.day, t.hour, t.minute, t.second, by != 0 ? kNtpServers[by - 1] : "(server unknown)");
      // Not the first request's quick answer: how long it took, and every server.
      if (g_ntp.requestsSent() > 1 || g_ntp.answeredAfterMs() > tsync::ntp::kStaggerMs) {
        char servers[640];
        ntpServersText(servers, sizeof servers);
        LOG("[ntp] answered after %lu ms: %s\n", static_cast<unsigned long>(g_ntp.answeredAfterMs()), servers);
      }
      break;
    }
    case SyncEvent::NtpTimeout: {
      char servers[640];
      ntpServersText(servers, sizeof servers);
      LOG("[ntp] timeout after %u s: %s\n", TSYNC_NTP_TIMEOUT_S, servers);
      break;
    }
    case SyncEvent::RetryScheduled:
      LOG("[wifi] failed, retry in %u s\n", TSYNC_RETRY_INTERVAL_S);
      break;
    case SyncEvent::ResyncFailed:
      LOG("[wifi] re-sync failed, next try in %u h\n", TSYNC_RESYNC_HOURS);
      break;
    case SyncEvent::GaveUp:
      if (g_sync.lateRetryDue()) {
        LOG("[wifi] giving up for now, late retry in %u min\n", static_cast<unsigned>(g_nets.lateRetry().minutes));
      } else {
        LOG("[wifi] giving up until next power-up\n");
      }
      break;
  }
}

// Gives the late retry's settings to the schedule: at boot, and after a
// change over the link (one made in the portal is followed by a restart).
void applyLateRetry() {
  const tsync::LateRetry& r = g_nets.lateRetry();
  g_sync.setLateRetry(r.on, r.minutes * 60000UL, r.capS * 1000UL);
  LOG("[wifi] late retry: %s (every %u min, %u s at most)\n", r.on ? "on" : "off", static_cast<unsigned>(r.minutes),
      static_cast<unsigned>(r.capS));
}

// --------------------------------------------------------------- Lua link --
// The link to the LUA-mode AUX port (docs/lua-link.md). Everything runs
// in the loop() task, which also runs the sync schedule and the portal and
// owns g_nets: no other task touches the list, so no mutex is needed.
#if TSYNC_LUA_LINK
static_assert(TSYNC_LINK_TX_PIN != TSYNC_LINK_RX_PIN && TSYNC_LINK_TX_PIN != TSYNC_TX_PIN &&
                  TSYNC_LINK_RX_PIN != TSYNC_TX_PIN,
              "TSYNC_LINK_TX_PIN, TSYNC_LINK_RX_PIN and TSYNC_TX_PIN must differ");
static_assert(TSYNC_LINK_TX_PIN != TSYNC_LED_PIN && TSYNC_LINK_RX_PIN != TSYNC_LED_PIN &&
                  TSYNC_LINK_TX_PIN != TSYNC_BOOT_BUTTON_PIN && TSYNC_LINK_RX_PIN != TSYNC_BOOT_BUTTON_PIN,
              "a Lua-link pin is the LED or BOOT pin");
// Strapping pins (2, 8, 9), the SPI flash (11-17) and USB (18, 19) are out.
#define TSYNC_LINK_PIN_OK(p) \
  ((p) >= 0 && (p) <= 21 && (p) != 2 && (p) != 8 && (p) != 9 && ((p) < 11 || (p) > 19))
static_assert(TSYNC_LINK_PIN_OK(TSYNC_LINK_TX_PIN) && TSYNC_LINK_PIN_OK(TSYNC_LINK_RX_PIN),
              "Lua-link pins: not a strapping (2, 8, 9), flash (11-17) or USB (18, 19) pin");

bool portalGuardHolds();  // the setup portal (below)

HardwareSerial& LinkSerial = Serial0;  // UART0, routed through the GPIO matrix
tsync::link::Handler* g_link = nullptr;  // set up in setup(), once g_builtInUsable is known

// A flash write stops every task that runs from flash, the NMEA task too,
// but the UART keeps sending what is in its FIFO. Starting right after the
// NMEA task has queued a pair (~82 ms on the wire) keeps the line busy for
// that long into the write (docs/lua-link.md §5). Waits at most one NMEA
// period (plus a margin).
void waitForNmeaPair() {
  const uint32_t seen = g_nmeaPairs;
  const uint32_t t0 = millis();
  while (g_nmeaPairs == seen && millis() - t0 < TSYNC_NMEA_PERIOD_MS + 20) delay(1);
}

// ------------------------------------------------- firmware update (§7) --
// The inactive OTA slot for tsync::update::Session, which decides everything
// (order, the head check, the hash, when to activate); this only drives
// esp_ota_*. Each esp_err_t is logged. Nothing here can make a slot bootable
// unless esp_ota_end() passed for the image written since the last begin().
class EspOtaFlash : public tsync::update::Flash {
 public:
  uint32_t capacity() override {
    const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
    return p != nullptr ? p->size : 0;
  }

  bool begin(uint32_t size) override {
    abort();  // a handle still open from an earlier session goes first
    const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
    if (p == nullptr) {
      LOG("[ota] no inactive OTA slot\n");
      return false;
    }
    // Sequential: erases nothing now; esp_ota_write() erases each sector as
    // it gets there. Refused (ESP_ERR_OTA_ROLLBACK_INVALID_STATE) while this
    // firmware is itself still on trial.
    const esp_err_t e = esp_ota_begin(p, OTA_WITH_SEQUENTIAL_WRITES, &handle_);
    if (e != ESP_OK) {
      LOG("[ota] could not open slot %s: %s\n", p->label, esp_err_to_name(e));
      return false;
    }
    part_ = p;
    open_ = true;
    written_ = 0;
    LOG("[ota] receiving %lu bytes into slot %s (Wi-Fi stays off until the update ends)\n",
        static_cast<unsigned long>(size), p->label);
    return true;
  }

  bool write(const uint8_t* data, size_t n) override {
    if (!open_) return false;
    const uint32_t w0 = millis();
    waitForNmeaPair();
    const uint32_t t0 = millis();
    const esp_err_t e = esp_ota_write(handle_, data, n);
    const uint32_t ms = millis() - t0;
    if (e != ESP_OK) {
      LOG("[ota] flash write at %lu failed after %lu ms: %s\n", static_cast<unsigned long>(written_),
          static_cast<unsigned long>(ms), esp_err_to_name(e));
      return false;  // the session ends and calls abort()
    }
    written_ += n;
    LOG("[link] flash write: %lu ms (update, %lu bytes in, %lu ms waiting for NMEA)\n", static_cast<unsigned long>(ms),
        static_cast<unsigned long>(written_), static_cast<unsigned long>(t0 - w0));
    return true;
  }

  bool finish() override {
    if (!open_) return false;
    open_ = false;  // esp_ota_end() releases the handle whatever it returns
    // Reads the whole slot back: segments, and the appended SHA-256.
    const uint32_t t0 = millis();
    const esp_err_t e = esp_ota_end(handle_);
    if (e != ESP_OK) {
      LOG("[ota] the image in slot %s failed the IDF check: %s\n", part_ != nullptr ? part_->label : "?",
          esp_err_to_name(e));
      part_ = nullptr;
      return false;
    }
    verified_ = true;
    LOG("[ota] image verified (%lu bytes, %lu ms): waiting for UAPPLY\n", static_cast<unsigned long>(written_),
        static_cast<unsigned long>(millis() - t0));
    return true;
  }

  bool activate() override {
    if (!verified_ || part_ == nullptr) {
      LOG("[ota] nothing verified to activate\n");  // Session never asks for it then: a bug
      return false;
    }
    verified_ = false;
    // Checks the image once more, then writes otadata (a flash write).
    waitForNmeaPair();
    const uint32_t t0 = millis();
    const esp_err_t e = esp_ota_set_boot_partition(part_);
    LOG("[link] flash write: %lu ms (boot slot)\n", static_cast<unsigned long>(millis() - t0));
    if (e != ESP_OK) {
      LOG("[ota] could not make slot %s the boot slot: %s; the old firmware stays\n", part_->label,
          esp_err_to_name(e));
      part_ = nullptr;
      return false;
    }
    LOG("[ota] slot %s is the boot slot: restarting into it once the reply is out\n", part_->label);
    return true;
  }

  void abort() override {
    if (open_) {
      open_ = false;
      const esp_err_t e = esp_ota_abort(handle_);
      if (e != ESP_OK) LOG("[ota] esp_ota_abort: %s\n", esp_err_to_name(e));
      LOG("[ota] update discarded (%lu bytes were in): the running firmware stays\n",
          static_cast<unsigned long>(written_));
    }
    verified_ = false;
    part_ = nullptr;
  }

 private:
  const esp_partition_t* part_ = nullptr;
  esp_ota_handle_t handle_ = 0;
  bool open_ = false;      // handle_ is open (esp_ota_begin .. esp_ota_end/abort)
  bool verified_ = false;  // esp_ota_end() passed for part_, not yet activated or dropped
  uint32_t written_ = 0;
};

EspOtaFlash g_otaFlash;

// Trial boot (docs/lua-link.md §7.4). The bootloader boots a freshly
// activated slot as "pending verify"; verifyRollbackLater() (below) stops the
// Arduino core from confirming it at once, so this firmware does: on the
// first link request past the portal check (requestSeen), or, if none comes
// within TSYNC_UPDATE_TRIAL_S, it rolls back.
bool g_trial = false;             // running a pending-verify image
bool g_trialOver = false;         // the deadline passed and the rollback didn't happen: don't retry it
uint32_t g_trialStartMs = 0;
tsync::TrialSyncHold g_trialHold;  // the boot's sync attempt waits for the confirmation (trial_hold.h)
bool g_bootConfirmed = false;     // this boot confirmed a freshly installed image (UINFO boot NEW)
bool g_confirmWifiOff = false;    // ... and Wi-Fi was off (driver stopped) while it did
bool g_bootRolledBack = false;    // an earlier update was rolled back (UINFO boot RB)
volatile bool g_restartAfterReply = false;  // UAPPLY succeeded: restart once the OK is out

// The trial's deadline is kept by loop() (trialPoll()). A new image whose
// loop() hangs without crashing would never get there, and the loop task
// isn't on the task watchdog: this one-shot timer (esp_timer task) restarts
// the ESP32 kTrialBackstopMarginMs after the deadline if the trial is still
// on. A restart alone is the rollback: the bootloader marks an image still
// PENDING_VERIFY at boot ABORTED and boots the previous one (ESP-IDF v4.4.7
// bootloader_utility.c, bootloader_utility_get_selected_boot_partition()),
// so no flash work runs in the timer task. Stopped by the confirmation, by a
// rollback that failed (loop() runs: it handles that), and by the portal
// (it has its own watchdog, and its end is a restart).
constexpr uint32_t kTrialBackstopMarginMs = 30000;
esp_timer_handle_t g_trialBackstop = nullptr;

void trialBackstopFired(void*) { esp_restart(); }

void armTrialBackstop() {
  esp_timer_create_args_t args;
  memset(&args, 0, sizeof args);
  args.callback = trialBackstopFired;
  args.dispatch_method = ESP_TIMER_TASK;
  args.name = "trial_wd";
  if (esp_timer_create(&args, &g_trialBackstop) != ESP_OK) {
    g_trialBackstop = nullptr;
    LOG("[ota] no backstop timer for the trial: only loop() keeps its deadline\n");
    return;
  }
  const uint64_t us = (TSYNC_UPDATE_TRIAL_S * 1000ULL + kTrialBackstopMarginMs) * 1000ULL;
  if (esp_timer_start_once(g_trialBackstop, us) != ESP_OK) {
    LOG("[ota] the trial's backstop timer didn't start: only loop() keeps its deadline\n");
  }
}

void stopTrialBackstop() {
  if (g_trialBackstop != nullptr) esp_timer_stop(g_trialBackstop);
}

// Marks the running image valid (an otadata write). False: it stays on trial.
bool confirmImage() {
  waitForNmeaPair();
  const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
  if (e != ESP_OK) {
    LOG("[ota] could not confirm this firmware: %s\n", esp_err_to_name(e));
    return false;
  }
  stopTrialBackstop();
  g_trial = false;
  return true;
}

void trialBegin() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (running != nullptr && esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    g_trial = true;
    g_trialStartMs = millis();
    armTrialBackstop();
    LOG("[ota] new firmware on trial: the first link request confirms it, else it rolls back in %u s; the "
        "boot's sync attempt waits for it (%u ms at most)\n",
        static_cast<unsigned>(TSYNC_UPDATE_TRIAL_S), static_cast<unsigned>(tsync::kTrialSyncHoldMs));
  }
  g_trialHold.begin(g_trial, millis());
  g_bootRolledBack = esp_ota_get_last_invalid_partition() != nullptr;
  if (g_bootRolledBack) LOG("[ota] an earlier update was rolled back (its slot is marked invalid)\n");
}

// From loop(): the trial's deadline.
void trialPoll() {
  if (!g_trial || g_trialOver || millis() - g_trialStartMs < TSYNC_UPDATE_TRIAL_S * 1000UL) return;
  g_trialOver = true;
  LOG("[ota] no link request within %u s of the update\n", static_cast<unsigned>(TSYNC_UPDATE_TRIAL_S));
  if (esp_ota_check_rollback_is_possible()) {
    LOG("[ota] rolling back to the previous firmware\n");
    flushUsbLog();  // the restart would lose the line (bench, 2026-12-13: it never came out)
    // Marks this slot invalid and restarts; returns only if that failed.
    const esp_err_t e = esp_ota_mark_app_invalid_rollback_and_reboot();
    stopTrialBackstop();
    LOG("[ota] rollback failed (%s): the previous firmware comes back at the next reset; a link request "
        "before that still confirms this one\n",
        esp_err_to_name(e));
    return;
  }
  // The IDF sees no previous firmware: the other slot has no valid otadata
  // entry (a board whose otadata was erased and only firmware.bin flashed,
  // without boot_app0.bin) or no valid image. Until 0.2.0 this branch
  // confirmed the image, so a new firmware with a dead link stayed for good.
  // Now it restarts unconfirmed, as a reset would: the bootloader marks this
  // image ABORTED and boots the first valid image it finds (ESP-IDF v4.4.7
  // bootloader_utility.c: no valid otadata and no factory app -> ota_0, then
  // every slot in turn), which is the previous firmware in ota_0 after such
  // an install, or this one again, no longer on trial. Never no firmware.
  LOG("[ota] no rollback target marked in otadata: restarting unconfirmed (the bootloader boots the first valid "
      "image)\n");
  flushUsbLog();
  esp_restart();
}

// Applies a changed portal list to the priority list, once no attempt (and
// no link scan) runs; until then STATUS says "pend". The schedule follows:
// none left parks it (no radio for nothing each period), the first one
// after none starts a sync now.
void applyNetworks() {
  if (!g_netsDirty || g_sync.radioActive() || g_linkScanning) return;
  LOG("[link] network list changed, from the next attempt on:\n");
  rebuildPriorityList();
  if (g_prioCount == 0) LOG("[link] no networks left: no sync until one is added\n");
  g_sync.networksChanged(g_prioCount > 0);
}

// One scan for the radio's tool: Wi-Fi on at the capped power (as for a
// sync), non-blocking, at most kLinkScanMaxMs, then off again.
//
// It runs the core's async scan with the core's defaults (the call the
// blocking sync scan makes, which works), but its end is decided here
// (tsync::pollScan), never by WiFi.scanComplete(): that one reports a scan
// failed 300 ms x 20 = 6 s after its start (WiFiScan.cpp:63, checked before
// the done bit, :144 vs :149), and every link scan on the bench ended so at
// 6.1 s. Not changed, on purpose (arduino-esp32 2.0.17 source):
//   - max_ms_per_chan: it sets only scan_time.active.max and the core's
//     timeout (:63, :80); a larger one lengthens every channel's dwell (more
//     radio time) just to move a timeout no longer looked at.
//   - esp_wifi_scan_start() with a zeroed config: the core's scan-done
//     handler (WiFiGeneric.cpp:1041 -> _scanDone) runs for every scan and
//     owns the result array, scanDelete() and the status bits, so a scan
//     started past the core would have two owners of that state. The
//     config's unset fields (scan_time.passive, home_chan_dwell_time, :70)
//     are the same in the blocking sync scan, which took 3.0-7.3 s on the
//     bench (bench, 2026-12-13): both kinds are slow at times, so the config is not
//     the cause; the log says whether the driver itself is slow (its own
//     event time, for every scan) before a change is worth the risk.
using tsync::kLinkScanMaxMs;  // 12 s (esp_glue.h: the bench's 6.2-7.2 s, and the clients' 15 s)
tsync::link::ScanResult g_scanResults[tsync::link::kMaxScanResults];
size_t g_scanCount = 0;
tsync::link::ScanState g_scanState = tsync::link::ScanState::None;
uint32_t g_scanStartMs = 0;

bool g_linkPortal = false;  // the radio asked for the portal (PORTAL OPEN)

// Unique SSIDs (the strongest access point of each), strongest first.
// Hidden ones are left out, and so are 32-byte SSIDs, which the list can't
// hold (31 at most).
void collectScan(int16_t found) {
  g_scanCount = 0;
  for (int16_t i = 0; i < found; ++i) {
    const String s = WiFi.SSID(i);
    if (s.length() == 0 || s.length() > tsync::kSsidMaxLen) continue;
    const int32_t rssi = WiFi.RSSI(i);
    size_t k = 0;
    while (k < g_scanCount && strcmp(g_scanResults[k].ssid, s.c_str()) != 0) ++k;
    if (k == g_scanCount) {
      if (g_scanCount < tsync::link::kMaxScanResults) {
        ++g_scanCount;
      } else {
        size_t weakest = 0;  // full: replace the weakest if this one is stronger
        for (size_t j = 1; j < g_scanCount; ++j) {
          if (g_scanResults[j].rssi < g_scanResults[weakest].rssi) weakest = j;
        }
        if (g_scanResults[weakest].rssi >= rssi) continue;
        k = weakest;
      }
    } else if (g_scanResults[k].rssi >= rssi) {
      continue;
    }
    tsync::link::ScanResult& r = g_scanResults[k];
    strlcpy(r.ssid, s.c_str(), sizeof r.ssid);
    r.rssi = rssi;
    r.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
  }
  for (size_t a = 1; a < g_scanCount; ++a) {  // insertion sort, strongest first
    const tsync::link::ScanResult x = g_scanResults[a];
    size_t b = a;
    for (; b > 0 && g_scanResults[b - 1].rssi < x.rssi; --b) g_scanResults[b] = g_scanResults[b - 1];
    g_scanResults[b] = x;
  }
}

// why: nullptr = done (found = the core's count), else why it failed.
void endLinkScan(const char* why, int16_t found, uint32_t now) {
  const bool ok = why == nullptr;
  if (ok) collectScan(found);
  WiFi.scanDelete();
  wifiOff();
  // A scan that didn't finish may still hold the core's "running" mark:
  // the next scan (this one's or the sync's) would not start.
  if (!ok) WiFiStatusBits::clear(WIFI_SCANNING_BIT);
  g_scanState = ok ? tsync::link::ScanState::Done : tsync::link::ScanState::Failed;
  g_linkScanning = false;
  const unsigned long took = static_cast<unsigned long>(now - g_scanStartMs);
  char evt[64];
  scanEventText(evt, sizeof evt, g_scanStartMs);
  if (ok) {
    LOG("[link] scan done after %lu ms (%s): %d access points, %u networks, Wi-Fi off\n", took, evt, found,
        static_cast<unsigned>(g_scanCount));
  } else {
    LOG("[link] scan failed after %lu ms: %s (%s), Wi-Fi off\n", took, why, evt);
  }
}

void pollLinkScan() {
  if (!g_linkScanning) return;
  const uint32_t now = millis();
  // The cap was checked when the scan started; a scan changes no mode.
  const int bits = WiFi.getStatusBits();  // one snapshot of both bits
  switch (tsync::pollScan((bits & WIFI_SCAN_DONE_BIT) != 0, (bits & WIFI_SCANNING_BIT) != 0, now, g_scanStartMs,
                          kLinkScanMaxMs)) {
    case tsync::ScanPoll::Running:
      return;
    case tsync::ScanPoll::Done: {
      // _scanDone() zeroed the core's start time before it set the done
      // bit, so this returns the count, not the core's 6 s timeout.
      const int16_t n = WiFi.scanComplete();
      if (n >= 0) {
        endLinkScan(nullptr, n, now);
      } else {
        endLinkScan("done, but the core reports no count", 0, now);
      }
      return;
    }
    case tsync::ScanPoll::Failed:
      endLinkScan("the core dropped it", 0, now);
      return;
    case tsync::ScanPoll::TimedOut:
      endLinkScan("no scan-done within the firmware's limit", 0, now);
      return;
  }
}

class EspLinkHost : public tsync::link::LinkHost {
 public:
  uint32_t nowMs() override { return millis(); }
  bool portalRunning() override { return g_portalRunning; }

  void status(tsync::link::Status& s) override {
    s.synced = g_clockSynced;
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    s.utc = static_cast<int32_t>(tv.tv_sec);
    s.last = g_lastSyncUnix;
    s.state = g_sync.state();
    s.wifi = g_linkScanning         ? tsync::link::WifiUse::Scan
             : g_sync.radioActive() ? tsync::link::WifiUse::Sync
                                    : tsync::link::WifiUse::Off;
    // The network in use (connected, waiting for NTP), else the last that synced.
    const UsedNetwork& n = (s.state == SyncState::WaitNtp && g_joinNet.valid) ? g_joinNet : g_syncNet;
    s.src = n.valid ? (n.fromPortal ? 'P' : 'S') : '-';
    s.rssi = n.valid ? n.rssi : 0;
    strlcpy(s.ssid, n.valid ? n.ssid : "", sizeof s.ssid);
    const uint8_t srv = g_ntpServer;
    s.ntp = (srv >= 1 && srv <= 3) ? kNtpServers[srv - 1] : nullptr;
    s.pending = g_netsDirty;
  }

  void diag(tsync::link::Diag& d) override {
    g_diag.report(d, g_sync.windows(), g_sync.windowOpen(), g_sync.maxAttempts());
  }

  // TIME: the system clock at this moment (NTP set it, then it runs on the
  // crystal), not a reading cached anywhere.
  void timeNow(tsync::link::TimeNow& t) override {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    t.synced = g_clockSynced;
    t.sec = static_cast<int64_t>(tv.tv_sec);
    t.usec = static_cast<uint32_t>(tv.tv_usec);
    t.lastSync = g_lastSyncUnix;
    t.gaveUp = !g_sync.stillTrying();  // GAVEUP, NONETS (or DONE): no attempt runs or is due, no late retry
  }

  tsync::link::ScanStart startScan() override {
    if (g_linkScanning) return tsync::link::ScanStart::Running;
    if (g_sync.windowOpen()) return tsync::link::ScanStart::Busy;
    g_scanCount = 0;
    g_scanState = tsync::link::ScanState::Failed;
    const uint32_t asked = millis();  // the reply waits for the start below (Wi-Fi on: up to ~1 s)
    // As for a sync attempt: station on, capped, and only then the scan.
    if (!WiFi.mode(WIFI_STA)) {
      wifiOff();
      return tsync::link::ScanStart::Failed;
    }
    WiFi.setAutoReconnect(false);
    if (!capTxPower(STA_STARTED_BIT) || !txPowerWithinCap()) {
      LOG("[link] scan refused: the TX power cap failed\n");
      wifiOff();
      return tsync::link::ScanStart::Failed;
    }
    hookScanDoneEvent();
    // A leftover "running" mark would make scanNetworks() answer
    // WIFI_SCAN_RUNNING without starting a scan (nothing runs now: no link
    // scan, no window).
    clearStaleScanMark("link");
    g_scanEvtSeen = false;
    const uint32_t t0 = millis();
    if (WiFi.scanNetworks(true /* async */, false /* no hidden */) != WIFI_SCAN_RUNNING) {
      wifiOff();
      return tsync::link::ScanStart::Failed;
    }
    g_linkScanning = true;
    g_scanState = tsync::link::ScanState::Running;
    g_scanStartMs = t0;
    LOG("[link] scan started (radio's request; Wi-Fi start took %lu ms)\n", static_cast<unsigned long>(t0 - asked));
    return tsync::link::ScanStart::Started;
  }
  tsync::link::ScanState scanState() override { return g_scanState; }
  size_t scanCount() override { return g_scanCount; }
  bool scanEntry(size_t i, tsync::link::ScanResult& r) override {
    if (i >= g_scanCount) return false;
    r = g_scanResults[i];
    return true;
  }

  // Opened by loop() once the OK is on the wire (runPortal() never returns
  // once WiFiManager has run: it ends in a restart).
  tsync::link::PortalOpen openPortal() override {
    if (g_linkScanning || g_sync.windowOpen()) return tsync::link::PortalOpen::Busy;
    if (!portalGuardHolds() || g_nets.portalAuth() == tsync::PortalAuth::Refuse) {
      return tsync::link::PortalOpen::Disabled;
    }
    g_linkPortal = true;
    g_portalRunning = true;  // every further request: ER PORTAL
    return tsync::link::PortalOpen::Opening;
  }

  tsync::link::SyncNow requestSync() override {
    if (g_linkScanning) return tsync::link::SyncNow::Busy;
    if (g_sync.radioActive()) return tsync::link::SyncNow::Running;
    applyNetworks();
    switch (g_sync.requestSync(g_prioCount > 0)) {
      case tsync::SyncRequest::Started:
        LOG("[link] sync now (radio's request)\n");
        return tsync::link::SyncNow::Started;
      case tsync::SyncRequest::AlreadyRunning:
        return tsync::link::SyncNow::Running;
      case tsync::SyncRequest::NoNetworks:
        break;
    }
    return tsync::link::SyncNow::NoNetworks;
  }

  void listChanged() override {
    g_netsDirty = true;
    applyNetworks();
  }

  void lateRetryChanged() override { applyLateRetry(); }

  void beforeFlashWrite() override { waitForNmeaPair(); }
  // An update's sector writes are logged by EspOtaFlash, without the wait
  // for the NMEA pair that the handler's measure includes.
  void flashWriteTook(uint32_t ms) override {
    if (g_link != nullptr && g_link->updating()) return;
    LOG("[link] flash write: %lu ms\n", static_cast<unsigned long>(ms));
  }

  bool wifiInUse() override { return g_linkScanning || g_sync.windowOpen(); }
  // The link works: a firmware on trial confirms itself. A failed confirm
  // is tried again at the next request.
  void requestSeen() override {
    g_trialHold.request(millis());  // a trial boot's sync attempt waits while the radio talks (trial_hold.h)
    if (!g_trial) return;
    const bool wifiWasOff = WiFi.getMode() == WIFI_OFF;
    if (!confirmImage()) {
      LOG("[ota] trying again at the next request\n");
      return;
    }
    g_trialHold.confirmed(millis());
    g_bootConfirmed = true;
    g_confirmWifiOff = wifiWasOff;
    LOG("[ota] the link works: new firmware %s confirmed\n", g_descOk ? g_desc.version : TSYNC_FW_VERSION_FULL);
  }
  const char* bootState() override { return g_bootConfirmed ? "NEW" : (g_bootRolledBack ? "RB" : "-"); }
  void restartAfterReply() override { g_restartAfterReply = true; }
};

EspLinkHost g_linkHost;

// UART0's TX now leads to the radio: keep the IDF console off it. ESP_LOGx
// (the Wi-Fi driver too) and esp_rom_printf would otherwise come out there.
// A panic dump still would; the radio's tool ignores it (no valid frame).
int quietVprintf(const char*, va_list) { return 0; }

// Before RadioSerial.begin(): Serial0 was constructed with TX on GPIO21, and
// moving it detaches GPIO21, which would cut UART1's NMEA output off if UART1
// already had it.
void linkBegin() {
  esp_log_level_set("*", ESP_LOG_NONE);
  esp_log_set_vprintf(quietVprintf);
  esp_rom_install_channel_putc(1, nullptr);
  // A firmware update keeps several 234-byte UDATA lines in flight.
  LinkSerial.setRxBufferSize(2048);
  LinkSerial.begin(TSYNC_LINK_BAUD, SERIAL_8N1, TSYNC_LINK_RX_PIN, TSYNC_LINK_TX_PIN);
  // Nothing wired: RX idles high instead of floating (the pad's pull-up
  // from reset, made explicit).
  gpio_pullup_en(static_cast<gpio_num_t>(TSYNC_LINK_RX_PIN));
}

#if TSYNC_LINK_AUTO_NMEA
// The NMEA task hands the pin over at its next period: 100 ms, plus a margin.
static_assert(tsync::link::kLinkPinWaitMs >= 3 * TSYNC_NMEA_PERIOD_MS, "kLinkPinWaitMs: 3 NMEA periods at least");
// Output whose hand-over came late (link_pin.h HeldOutput).
tsync::link::HeldOutput g_heldOut;

// Logs each change of the link TX pin's mode (the NMEA task makes them).
void logLinkPin() {
  static PinMode logged = PinMode::Nmea;
  static uint32_t epoch = 0;
  const PinMode m = g_autoPin.mode();
  const uint32_t e = g_autoPin.linkEpoch();
  if (m == logged && e == epoch) return;
  logged = m;
  epoch = e;
  if (m == PinMode::Link) {
    LOG("[link] GPIO%d: Lua link, %d baud (a valid request came; NMEA again after %u s without one)\n",
        TSYNC_LINK_TX_PIN, TSYNC_LINK_BAUD, static_cast<unsigned>(TSYNC_LINK_AUTO_HOLD_S));
  } else {
    LOG("[link] GPIO%d: NMEA, %d baud (no valid link request for %u s)\n", TSYNC_LINK_TX_PIN, TSYNC_NMEA_BAUD,
        static_cast<unsigned>(TSYNC_LINK_AUTO_HOLD_S));
  }
}
#endif

// Output waits for the pin (link_pin.h HeldOutput): nothing more is read.
bool linkOutputHeld() {
#if TSYNC_LINK_AUTO_NMEA
  return g_heldOut.held();
#else
  return false;
#endif
}

#if TSYNC_LINK_AUTO_NMEA
// The pin is the link's: the lone LF and the settle wait if this is the
// first output since the switch, then the output (TIME rebuilt if it waited).
void linkSendReady(size_t n, bool waitedForPin) {
  bool waited = false;
  if (g_autoPin.needsNewline()) {
    LinkSerial.write('\n');
    g_autoPin.newlineSent();
    logLinkPin();
    delay(tsync::link::kLinkSettleMs);
    // One more right before the reply: a monochrome radio's 32-byte ring
    // that wrapped meanwhile may have lost the first one.
    LinkSerial.write('\n');
    waited = true;
  }
  if (waited || waitedForPin) {
    // TIME tells the clock as it is when the reply goes out.
    const size_t m = g_link->refreshTime();
    if (m > 0) n = m;
  }
  LinkSerial.write(reinterpret_cast<const uint8_t*>(g_link->reply()), n);
}

// From linkPoll(): held output goes out once the pin is ready. True while it
// is still held. *sent: it went out at this call.
bool flushHeldOutput(bool* sent) {
  *sent = false;
  if (!g_heldOut.held()) return false;
  const uint32_t now = millis();
  if (g_autoPin.linkReady()) {
    const size_t n = g_heldOut.size();
    const uint32_t ms = g_heldOut.heldMs(now);
    g_heldOut.clear();
    linkSendReady(n, true);
    *sent = true;
    LOG("[link] the held reply went out %lu ms after the request (the pin hand-over came late)\n",
        static_cast<unsigned long>(ms + tsync::link::kLinkPinWaitMs));
    return false;
  }
  if (g_heldOut.stale(now)) {
    g_heldOut.clear();
    g_link->replyDropped();  // the request's queued copies may answer it now
    LOG("[link] GPIO%d still not handed over after %u s: held reply dropped\n", TSYNC_LINK_TX_PIN,
        static_cast<unsigned>(tsync::link::kLinkHeldMaxMs / 1000));
    return false;
  }
  return true;
}
#endif

// Sends what feed() returned (a reply or a piece of one). In auto mode only a
// valid request may take the pin from the NMEA stream: anything else that
// would be answered (ER CRC/FORMAT/VERSION to a damaged line, a "+" line)
// gets no answer while the pin carries NMEA, so bytes from a radio in GPS
// mode can never move the pin. The first output after a switch is a lone LF
// (it ends whatever NMEA fragment the radio holds), then, at least
// kLinkSettleMs later, one more LF and the reply. A hand-over that doesn't
// come within kLinkPinWaitMs leaves the output held, not dropped (until
// 2026-12-13 it was dropped, once on the bench): linkPoll() sends it once the pin is ready.
void linkSend(size_t n) {
#if TSYNC_LINK_AUTO_NMEA
  if (!g_autoPin.admit(g_link->lastLine() == tsync::link::LineKind::Request, millis())) return;
  bool waitedForPin = false;
  if (!g_autoPin.linkReady()) {
    waitedForPin = true;
    const uint32_t t0 = millis();
    while (!g_autoPin.linkReady() && millis() - t0 < tsync::link::kLinkPinWaitMs) delay(1);
    if (!g_autoPin.linkReady()) {
      g_heldOut.hold(n, millis());
      g_link->replyHeld();  // its request's re-sends, queued meanwhile, get no reply of their own
      LOG("[link] GPIO%d not handed over by the NMEA task within %u ms: reply held until it is\n",
          TSYNC_LINK_TX_PIN, static_cast<unsigned>(tsync::link::kLinkPinWaitMs));
      return;
    }
  }
  linkSendReady(n, waitedForPin);
#else
  LinkSerial.write(reinterpret_cast<const uint8_t*>(g_link->reply()), n);
#endif
}

// Reads what has arrived and answers complete requests (bounded per call).
// A poll that comes more than kStallMs after the previous one was held up
// (a sync attempt's blocking scan: 3-7.3 s on the bench, 2026-12-13): the
// handler is told before it reads what queued up meanwhile, so a paced
// reply's next piece, a half-read line and the replay cache survive the
// stall, and a client's re-sends queued behind one request get one answer.
// The first poll counts from millis() 0: setup() is the first stall (the
// UART receives from linkBegin() on).
tsync::link::StallWatch g_linkStall;

void linkPoll() {
  if (g_link == nullptr) return;
#if TSYNC_LINK_AUTO_NMEA
  // Output still waiting for the pin: nothing more is read (it would replace
  // reply()), and the partial-line timer waits too (nothing was read). The
  // stall clock stopped when the output was held (below) and isn't read
  // until it is out: the poll that sends it tells the handler about the
  // whole hold ONCE (resumed() moves the reply's stamps on by it). Told at
  // every poll, each with the whole gap so far, the replay cache and a paced
  // reply's piece stamp went seconds into the future: a re-send of a held
  // ADD missed the cache, the rest of a held paced reply was dropped
  // (test_lua_link test_held_reply_is_one_stall).
  bool heldSent = false;
  if (flushHeldOutput(&heldSent)) return;
#else
  const bool heldSent = false;
#endif
  // What arrived during a hold is a backlog even if the hold was too short
  // to be a stall: resumed() (gap 0) tells the handler, so a held reply's
  // request never carries over to a later backlog (Handler::replyHeld()).
  const uint32_t gap = g_linkStall.begin(millis());
  if (gap > 0 || heldSent) g_link->resumed(gap, static_cast<size_t>(LinkSerial.available()));
  // After UAPPLY's OK nothing more is read: loop() restarts next.
  for (int budget = 512; budget > 0 && !g_restartAfterReply && LinkSerial.available() > 0; --budget) {
    const size_t n = g_link->feed(static_cast<uint8_t>(LinkSerial.read()));
    if (n > 0) linkSend(n);
    if (linkOutputHeld()) {
      g_linkStall.end(millis());  // the hold starts: the reply's stamps were taken before it
      return;
    }
  }
  g_link->idle();  // a half-received line (maybe a password) goes after 1 s of silence
#if TSYNC_LINK_AUTO_NMEA
  // No valid request for the hold time: the pin goes back to NMEA once the
  // last reply is out (the NMEA task moves it at its next period). The reply
  // window goes back to 0 too: the next client to take the pin may be one
  // that wants whole replies and never sends RXWIN (docs/lua-link.md §3.1).
  if (g_autoPin.holdExpired(millis())) {
    LinkSerial.flush();
    g_autoPin.wantNmea();
    g_link->resetWindow();
  }
  logLinkPin();
#endif
  g_linkStall.end(millis());
}

bool updating() { return g_link != nullptr && g_link->updating(); }
#endif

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
enum class BootRequest : uint8_t { None, Portal, WipeThenPortal };

// Returns what the user asked for at power-up:
//   - BOOT pressed (held 100 ms) during the first TSYNC_BOOT_BUTTON_WINDOW_MS
//     and released: the portal (not waited for after a software reset: the
//     firmware's own restarts, tsync::bootButtonWindow);
//   - that press kept held until TSYNC_BOOT_WIPE_HOLD_MS after it began: wipe
//     the portal password and networks, then the portal (recovery). The LED
//     is on while held, so you can see the press counts;
//   - TSYNC_PORTAL_POWER_CYCLES quick power cycles in a row (see
//     tsync::beginBoot): the portal (never a wipe).
// BOOT is only read here, after the boot: GPIO9 is a strapping pin, and held
// AT power-up (or at any reset, e.g. a brownout during the hold) it enters
// the ROM bootloader instead. A brownout LOOP caused by Wi-Fi current can't
// open the portal: the caller ends the quick window right after this
// function, before the first RF activity, so only boots that end before
// Wi-Fi starts add up. The NMEA/CRSF output already runs in its own task, so
// waiting here is fine.
BootRequest portalRequested(tsync::BootStore& store) {
  const tsync::PowerCycleTrigger trig(TSYNC_PORTAL_POWER_CYCLES);
  const esp_reset_reason_t why = esp_reset_reason();
  const tsync::ResetKind kind = tsync::resetKindFromEspReason(why);
  const tsync::BootPlan plan = tsync::beginBoot(store, trig, kind);
  const bool cycles = plan.openPortal;
  // No window after the firmware's own restarts (UAPPLY, a rollback, the
  // portal's end): 3 s sooner on the link (power_cycle_trigger.h).
  const bool window = !cycles && tsync::bootButtonWindow(kind);

  tsync::BootGesture::Result gesture = tsync::BootGesture::Result::NoPress;
  if (window) {
    g_ledManual = true;
    pinMode(TSYNC_BOOT_BUTTON_PIN, INPUT_PULLUP);
    tsync::BootGesture g(millis(), TSYNC_BOOT_BUTTON_WINDOW_MS, 100, 50, TSYNC_BOOT_WIPE_HOLD_MS);
    for (;;) {
      const uint32_t now = millis();
      gesture = g.update(digitalRead(TSYNC_BOOT_BUTTON_PIN) == LOW, now);
      if (gesture != tsync::BootGesture::Result::Waiting) break;
#if TSYNC_LED_PIN >= 0
      // flicker: "press BOOT now for the portal"; steady: "held: keep holding
      // for the reset, or let go for the portal"
      ledWrite(g.held() || (now / 60) % 2);
#endif
      delay(10);
    }
#if TSYNC_LED_PIN >= 0
    ledWrite(false);
#endif
    g_ledManual = false;
  }
  const bool button = gesture == tsync::BootGesture::Result::Portal;
  const bool wipe = gesture == tsync::BootGesture::Result::Wipe;
  LOG("[boot] reset reason %d, quick power-ups: %u/%u, button: %s\n", static_cast<int>(why),
      cycles ? trig.threshold() : plan.countToStore, trig.threshold(),
      wipe ? "held (reset)" : (button ? "pressed" : (window || cycles ? "no" : "not waited for (software reset)")));
  if (wipe) return BootRequest::WipeThenPortal;
  return (button || cycles) ? BootRequest::Portal : BootRequest::None;
}

// The recovery: portal password and portal networks erased (secrets.h ones
// stay), then the portal opens for first setup.
void recoveryWipe() {
  const tsync::NetResult r = g_nets.wipe();
  if (r == tsync::NetResult::Ok) {
    LOG("[portal] BOOT held: setup password and saved networks erased; first setup next (open access point)\n");
  } else {
    LOG("[portal] BOOT held, but erasing failed (%s): portal disabled\n", tsync::describe(r));
  }
#if TSYNC_LED_PIN >= 0
  g_ledManual = true;
  for (int i = 0; i < 10; ++i) {  // 1 s of fast flashing: "done, let go"
    ledWrite(i % 2 == 0);
    delay(100);
  }
  ledWrite(false);
  g_ledManual = false;
#endif
}

// WiFiManager registers its firmware upload (/update, /u), /erase, /restart
// and /info pages on every portal start, whatever the menu shows. They are
// unauthenticated (anyone on the access point), the reboots skip our
// cleanup, and /info shows MACs and the chip ID. Its /wifisave would store
// and join a network without our checks (and apply a static IP), so ours
// replaces it. WiFiManager's names aren't constexpr, so this runs at portal
// start and fails closed: no portal if the guard list doesn't cover
// WiFiManager's routes, if its save route isn't the one we replace, if one of
// our routes is one of its own, or if WiFiManager isn't the audited version
// (re-read WiFiManager::setupHTTPServer before changing
// kAuditedWifiManagerVersion).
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
  if (strcmp(R_wifisave, tsync::kRouteSave) != 0) {
    LOG("[portal] WiFiManager saves on %s, not %s: portal disabled\n", R_wifisave, tsync::kRouteSave);
    return false;
  }
  for (const char* route : {R_root, R_wifi, R_wifinoscan, R_info, R_param, R_paramsave, R_restart, R_exit, R_close,
                            R_erase, R_status, R_update, R_updatedone}) {
    if (strcmp(route, tsync::kRouteNetworks) == 0 || strcmp(route, tsync::kRouteRetry) == 0) {
      LOG("[portal] WiFiManager already has %s: portal disabled\n", route);
      return false;
    }
  }
  return true;
}

// WiFiManager must use our copy of its strings (the status line blanked), and
// that copy must come from the audited version: re-copy it when the version
// changes (include/tsync_wm_strings_en.h).
#ifndef TSYNC_WM_STRINGS_FROM
#error "WiFiManager uses its own strings: WM_STRINGS_FILE must name tsync_wm_strings_en.h (platformio.ini)"
#else
static_assert(tsync::sameText(TSYNC_WM_STRINGS_FROM, tsync::kAuditedWifiManagerVersion),
              "include/tsync_wm_strings_en.h is not copied from the audited WiFiManager version");
#endif

// Our own routes never reopen a blocked one.
static_assert(!tsync::isBlockedPortalRoute(tsync::kRouteNetworks) && !tsync::isBlockedPortalRoute(tsync::kRouteSave) &&
                  !tsync::isBlockedPortalRoute(tsync::kRouteRetry),
              "an own portal route is on the blocked list");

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
constexpr uint32_t kPortalJoinMs = 20000;  // a save's test join

// The hard limit is checked by runPortal()'s loop, between calls to
// WiFiManager's process(). One request can hold process() far longer: the
// WebServer waits up to 5 s for EACH piece of a POST body (no total), so a
// client trickling a large body keeps the access point up indefinitely. This
// one-shot timer runs outside the loop task and ends the portal regardless,
// kPortalWatchdogMarginMs after the hard limit (room for a normal close,
// which restarts anyway). Armed only once the portal is about to start
// (runPortal() never returns after that), stopped on the way out.
constexpr uint32_t kPortalWatchdogMarginMs = 30000;
esp_timer_handle_t g_portalWatchdog = nullptr;

void portalWatchdogFired(void*) {
  esp_wifi_stop();  // radio off first (the restart would stop it too)
  esp_restart();
}

bool armPortalWatchdog() {
  if (g_portalWatchdog == nullptr) {
    esp_timer_create_args_t args;
    memset(&args, 0, sizeof args);
    args.callback = portalWatchdogFired;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "portal_wd";
    if (esp_timer_create(&args, &g_portalWatchdog) != ESP_OK) {
      g_portalWatchdog = nullptr;
      return false;
    }
  }
  const uint64_t us = (static_cast<uint64_t>(kPortalHardLimitMs) + kPortalWatchdogMarginMs) * 1000ULL;
  return esp_timer_start_once(g_portalWatchdog, us) == ESP_OK;
}

void stopPortalWatchdog() {
  if (g_portalWatchdog != nullptr) esp_timer_stop(g_portalWatchdog);
}

// A save the web handler accepted (checked), joined by the portal loop.
struct PendingSave {
  bool pending;
  char ssid[tsync::kSsidMaxLen + 1];
  char pass[tsync::kPassMaxLen + 1];
  char portalPw[tsync::kPortalPwMax + 1];
};
PendingSave g_pending;

void forgetPending() { memset(&g_pending, 0, sizeof g_pending); }

// Copies a form field already checked for length (and for no NUL inside).
void copyArg(char* dst, size_t cap, const String& v) {
  const size_t n = v.length() < cap ? v.length() : cap - 1;
  memcpy(dst, v.c_str(), n);
  dst[n] = 0;
}

// A page in WiFiManager's look around one of our bodies (already escaped).
void sendPage(WiFiManager& wm, int code, const char* title, const std::string& body) {
  String page = FPSTR(HTTP_HEAD_START);
  page.replace(FPSTR(T_v), title);
  page += FPSTR(HTTP_SCRIPT);
  page += FPSTR(HTTP_STYLE);
  String headEnd = FPSTR(HTTP_HEAD_END);
  headEnd.replace(FPSTR(T_c), "");
  page += headEnd;
  page += body.c_str();
  page += FPSTR(HTTP_END);
  wm.server->sendHeader("Cache-Control", "no-store");
  wm.server->send(code, FPSTR(HTTP_HEAD_CT), page);
}

// WiFiManager's web server port (its default; never changed here).
constexpr uint16_t kPortalHttpPort = 80;

// A POST that changes something must name the portal itself in its Host
// header (the access point's IP, as WiFiManager's captive-portal redirect
// sends the phone to): a page from another origin, e.g. a name that a
// rebinding DNS points at this address, can't submit forms here. (The
// WebServer keeps the last Host it saw when a request has none; a browser
// always sends one, and a hand-made request from someone on the access point
// gains nothing by leaving it out.)
bool portalHostOk(WiFiManager& wm, const char* what) {
  const String host = wm.server->hostHeader();
  const String ip = WiFi.softAPIP().toString();
  if (tsync::portalHostAllowed(host.c_str(), host.length(), ip.c_str(), kPortalHttpPort)) return true;
  LOG("[portal] %s refused: Host is not the portal's address\n", what);
  const std::string msg =
      "Refused: open this page from the portal's own address, http://" + std::string(ip.c_str()) + "/";
  sendPage(wm, 403, "Refused", tsync::renderResultBody(msg.c_str()));
  return false;
}

// WiFiManager with the Back button on its own pages (Configure WiFi; the
// others it adds it to are replaced or blocked here). It has no setter for
// it, only the protected flag. The iOS/iPadOS captive sign-in window has no
// browser Back button: without this, Configure WiFi is a dead end there.
class PortalManager : public WiFiManager {
 public:
  PortalManager() { _showBack = true; }
};

// The menu's "custom" slot sits right after Configure WiFi, so its first line is a hint for that button:
// WiFiManager scans before it sends /wifi (blocking, ~3-10 s with many networks around; cached for a while), and
// the page stays blank meanwhile.
const char kMenuCustom[] =
    "<p style='margin-top:4px;font-size:.85em'>Configure WiFi first scans for networks: give it a few seconds (up to "
    "~10 s with many networks around).</p>"
    "<form action='/tsync/networks' method='get'><button>Saved networks</button></form><br/>\n"
    "<form action='/tsync/retry' method='get'><button>Late retry</button></form><br/>\n"
    "<p style='font-size:.85em'>Firmware " TSYNC_FW_VERSION_FULL " (" TSYNC_BOARD_WORD ")</p>\n";

// POST /wifisave, in place of WiFiManager's: checks everything (SSID,
// password, room in the list, the setup password on first setup) BEFORE
// anything happens; only a request that passes is joined, and only a
// successful join is stored. The static IP / DNS fields are never read.
void handleSave(WiFiManager& wm) {
  WebServer& s = *wm.server;
  if (s.method() != HTTP_POST) {
    sendPage(wm, 405, "Not saved", tsync::renderResultBody("Use the Configure WiFi page to save a network."));
    return;
  }
  if (!portalHostOk(wm, "save")) return;
  if (g_pending.pending) {
    sendPage(wm, 409, "Busy", tsync::renderResultBody("A network is being tried already."));
    return;
  }
  const String ssid = s.arg("s");
  const String pass = s.arg("p");
  const String pw1 = s.arg("tpa");
  const String pw2 = s.arg("tpb");
  const tsync::NetResult r = g_nets.checkSave(ssid.c_str(), ssid.length(), pass.c_str(), pass.length(), pw1.c_str(),
                                              pw1.length(), pw2.c_str(), pw2.length());
  if (r != tsync::NetResult::Ok) {
    const char* why = tsync::portalResultText(r, g_nets.listLocked(),
                                              g_nets.portalAuth() == tsync::PortalAuth::OpenFirstSetup);
    LOG("[portal] save refused: %s\n", why);
    sendPage(wm, 400, "Not saved", tsync::renderResultBody(why));
    return;
  }
  forgetPending();
  copyArg(g_pending.ssid, sizeof g_pending.ssid, ssid);
  copyArg(g_pending.pass, sizeof g_pending.pass, pass);
  if (g_nets.portalAuth() == tsync::PortalAuth::OpenFirstSetup) {
    copyArg(g_pending.portalPw, sizeof g_pending.portalPw, pw1);
  }
  g_pending.pending = true;
  LOG("[portal] trying to join %s\n", g_pending.ssid);
  sendPage(wm, 200, "Joining", tsync::renderJoiningBody(g_pending.ssid));
}

// GET: the saved networks. POST: Up / Down / Forget / Forget all. Only on an
// access point with a password: on an open first-setup one, nothing is
// listed or changed.
void handleNetworks(WiFiManager& wm) {
  WebServer& s = *wm.server;
  const bool editable = g_nets.portalAuth() != tsync::PortalAuth::OpenFirstSetup;
  if (s.method() == HTTP_GET) {
    sendPage(wm, 200, "Saved networks",
             tsync::renderNetworksBody(g_nets.list(), g_builtInUsable, g_builtInUsableCount, editable,
                                       g_nets.listLocked()));
    return;
  }
  if (s.method() != HTTP_POST) {
    sendPage(wm, 405, "Saved networks", tsync::renderResultBody("Not allowed."));
    return;
  }
  if (!portalHostOk(wm, "network change")) return;
  if (!editable) {
    sendPage(wm, 403, "Saved networks", tsync::renderResultBody("Set a setup password first (save a network)."));
    return;
  }
  const String a = s.arg("a");
  const String i = s.arg("i");
  const String h = s.arg("h");
  const tsync::NetAction act = tsync::parseNetAction(a.c_str(), a.length(), i.c_str(), i.length());
  // The SSID (hex in the form: any bytes survive the browser) must match the
  // entry exactly; one that doesn't decode never does.
  char ssid[tsync::kSsidMaxLen + 1];
  const char* name = tsync::decodeSsidHex(h.c_str(), h.length(), ssid, sizeof ssid) ? ssid : nullptr;
  tsync::NetResult r = tsync::NetResult::NoSuchNetwork;
  switch (act.kind) {
    case tsync::NetAction::Kind::Up:
      r = g_nets.moveUp(act.index, name);
      break;
    case tsync::NetAction::Kind::Down:
      r = g_nets.moveDown(act.index, name);
      break;
    case tsync::NetAction::Kind::Forget:
      r = g_nets.forget(act.index, name);
      break;
    case tsync::NetAction::Kind::ForgetAll:
      r = g_nets.forgetAll();
      break;
    case tsync::NetAction::Kind::Invalid:
      break;
  }
  const char* text = tsync::portalResultText(r, g_nets.listLocked());
  LOG("[portal] %s %s: %s\n", a.c_str(), act.kind == tsync::NetAction::Kind::ForgetAll ? "" : ssid, text);
  sendPage(wm, r == tsync::NetResult::Ok ? 200 : 400, "Saved networks", tsync::renderResultBody(text));
}

// GET: the late retry's settings. POST: saves them (used after the restart
// that ends the portal). Read-only on an open first-setup access point, as
// the networks page.
void handleRetry(WiFiManager& wm) {
  WebServer& s = *wm.server;
  const bool editable = g_nets.portalAuth() != tsync::PortalAuth::OpenFirstSetup;
  if (s.method() == HTTP_GET) {
    sendPage(wm, 200, "Late retry", tsync::renderRetryBody(g_nets.lateRetry(), editable));
    return;
  }
  if (s.method() != HTTP_POST) {
    sendPage(wm, 405, "Late retry", tsync::renderRetryResultBody("Not allowed."));
    return;
  }
  if (!portalHostOk(wm, "late retry change")) return;
  if (!editable) {
    sendPage(wm, 403, "Late retry", tsync::renderRetryResultBody("Set a setup password first (save a network)."));
    return;
  }
  const String on = s.arg("on");
  const String min = s.arg("min");
  const String cap = s.arg("cap");
  tsync::LateRetry next;
  const tsync::RetryForm form = tsync::parseRetryForm(on.c_str(), on.length(), min.c_str(), min.length(),
                                                      cap.c_str(), cap.length(), next);
  bool ok = false;
  const char* text = tsync::retryFormText(form);
  if (form == tsync::RetryForm::Ok) {
    const tsync::NetResult r = g_nets.setLateRetry(next);
    ok = r == tsync::NetResult::Ok || r == tsync::NetResult::Unchanged;
    text = tsync::retryResultText(r);
  }
  LOG("[portal] late retry: %s\n", text);
  sendPage(wm, ok ? 200 : 400, "Late retry", tsync::renderRetryResultBody(text));
}

// Runs inside WiFiManager::setupHTTPServer, after it creates the web server
// and BEFORE it registers its own pages. The ESP32 WebServer hands a request
// to the first handler whose method and exact path match, so these win:
// first the 404s for the blocked routes (no upload function, so an upload
// POSTed to /u is read and dropped, never passed to Update), then ours.
void blockPortalRoutes(WiFiManager& wm) {
  for (const char* route : tsync::kBlockedPortalRoutes) {
    wm.server->on(route, HTTP_ANY, [&wm]() {
      LOG("[portal] refused %s\n", wm.server->uri().c_str());
      wm.server->send(404, "text/plain", "Not found");
    });
  }
}

void addOwnRoutes(WiFiManager& wm) {
  wm.server->on(tsync::kRouteSave, HTTP_ANY, [&wm]() { handleSave(wm); });
  wm.server->on(tsync::kRouteNetworks, HTTP_ANY, [&wm]() { handleNetworks(wm); });
  wm.server->on(tsync::kRouteRetry, HTTP_ANY, [&wm]() { handleRetry(wm); });
}

// Logs the networks the next boots will use (SSIDs only). Anyone who knows
// the setup password could have changed them: check this after a session.
void logSavedNetworks() {
  const tsync::NetworkList& l = g_nets.list();
  LOG("[portal] saved networks, in order (%u of %u):\n", static_cast<unsigned>(l.size()),
      static_cast<unsigned>(tsync::kPortalMaxNetworks));
  for (size_t i = 0; i < l.size(); ++i) LOG("[portal]   %u. %s\n", static_cast<unsigned>(i + 1), l.at(i).ssid);
}

// The way out when the TX power cap can't be kept: radio off and restart at
// once. WiFiManager's own shutdown would keep the AP up for another second
// and then reconnect the station. Nothing from this session is stored unless
// its test join succeeded.
[[noreturn]] void abortPortal(const char* why) {
  LOG("[portal] %s: radio off, restarting\n", why);
  forgetPending();
  wifiOff();
  delay(200);  // let the log line out
  esp_restart();
}

// Joins the pending network (the access point stays up), and stores it, with
// the setup password on first setup, only if that worked. True if stored.
bool joinPending(uint32_t opened) {
  // The driver must not keep this in its own flash copy: the list is ours.
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (!WiFi.enableSTA(true) || !capTxPower(STA_STARTED_BIT | AP_STARTED_BIT) || !txPowerWithinCap()) {
    abortPortal("the TX power cap failed");
  }
  WiFi.begin(g_pending.ssid, g_pending.pass[0] ? g_pending.pass : nullptr);
  const uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < kPortalJoinMs && millis() - opened < kPortalHardLimitMs) {
    delay(50);
  }
  // Once after the join, which may have brought a country change.
  if (!txPowerWithinCap()) abortPortal("TX power above the cap");
  bool stored = false;
  if (WiFi.status() == WL_CONNECTED) {
    const bool firstSetup = g_nets.portalAuth() == tsync::PortalAuth::OpenFirstSetup;
    const tsync::NetResult r = g_nets.commitSave(g_pending.ssid, g_pending.pass, g_pending.portalPw);
    stored = r == tsync::NetResult::Added || r == tsync::NetResult::Updated;
    if (firstSetup && r == tsync::NetResult::Unchanged) {
      LOG("[portal] joined %s, but it is saved already and first setup only adds networks: nothing changed\n",
          g_pending.ssid);
    } else {
      LOG("[portal] joined %s: %s\n", g_pending.ssid, tsync::describe(r));
    }
    if (stored && firstSetup) LOG("[portal] setup password set: the access point needs it from now on\n");
  } else {
    LOG("[portal] could not join %s: nothing saved\n", g_pending.ssid);
  }
  forgetPending();
  if (!stored) {
    // Leave, and drop the attempt from the driver's RAM copy (the Wi-Fi page
    // shows that SSID), then back to a quiet access point.
    WiFi.disconnect(false, true);
    WiFi.enableSTA(false);
  }
  return stored;
}

// Returns only if the portal never started (the guard refused, the setup
// password is unusable, the TX power cap or the watchdog timer failed).
// Once WiFiManager has run, it ends in a reboot (see the end).
void runPortal() {
  if (!portalGuardHolds()) return;
  const tsync::PortalAuth auth = g_nets.portalAuth();
  if (auth == tsync::PortalAuth::Refuse) {
    LOG("[portal] the stored setup password is unreadable, invalid or lost: portal disabled (reset: hold BOOT for "
        "%u s within %u s of power-up)\n",
        TSYNC_BOOT_WIPE_HOLD_MS / 1000, TSYNC_BOOT_BUTTON_WINDOW_MS / 1000);
    return;
  }
  g_portalRunning = true;
  LOG("[portal] AP \"%s\" (%s), closes after %u s without activity, %u s at most\n", TSYNC_PORTAL_SSID,
      auth == tsync::PortalAuth::Compiled ? "password compiled in"
      : auth == tsync::PortalAuth::Stored ? "password set in the portal"
                                          : "OPEN: first setup, saving a network sets the password",
      TSYNC_PORTAL_TIMEOUT_S, 2 * TSYNC_PORTAL_TIMEOUT_S);
  PortalManager wm;
  // Its destructor would otherwise switch WiFi.persistent back on.
  wm.setRestorePersistent(false);
  // Start the radio at low power as a station first (it doesn't transmit
  // until it scans or joins), and only then add the AP, which beacons from
  // its start: so the AP never starts at the default ~20 dBm. Cap again once
  // it runs; the event hooks (hookTxPowerCap) re-cap on every later start or
  // join, inside WiFiManager too. No portal at full power: if the cap fails
  // now, give up before the AP starts.
  if (!WiFi.mode(WIFI_STA) || !capTxPower(STA_STARTED_BIT)) {
    LOG("[portal] not opened: the TX power cap failed\n");
    wifiOff();
    g_portalRunning = false;
    return;
  }
  // First boot of this firmware: imports (and erases) the network the old
  // firmware left in the driver. WiFiManager's Wi-Fi form puts the driver's
  // current SSID into the SSID field's placeholder, UNESCAPED
  // (WiFiManager::handleWifi, {v} in HTTP_FORM_WIFI). It is empty from here
  // on: the driver keeps no network (persistent(false), this erase, and a
  // failed test join is dropped with disconnect(false, true)). Only if the
  // import failed (kept for the next boot) does that former network's name
  // show there, as saved through the old firmware's portal.
  adoptDriverNetwork();
  if (!WiFi.mode(WIFI_AP_STA) || !capTxPower(STA_STARTED_BIT | AP_STARTED_BIT)) {
    LOG("[portal] not opened: the TX power cap failed\n");
    wifiOff();
    g_portalRunning = false;
    return;
  }
  // A failed join must not keep retrying (and hopping channels) under the AP.
  WiFi.setAutoReconnect(false);
  forgetPending();
  wm.setConfigPortalTimeout(TSYNC_PORTAL_TIMEOUT_S);
  wm.setConfigPortalBlocking(false);
  wm.setTitle("TimeSync setup");
  // Wi-Fi setup, our own pages (saved networks, late retry), Exit; no
  // upload/erase buttons on the info page. Hiding is cosmetic:
  // blockPortalRoutes() makes those pages unreachable.
  const char* menu[] = {"wifi", "custom", "exit"};
  wm.setMenu(menu, sizeof menu / sizeof menu[0]);
  wm.setCustomMenuHTML(kMenuCustom);
  wm.setShowInfoUpdate(false);
  wm.setShowInfoErase(false);
  // First setup: the setup-password fields on the Wi-Fi form (custom HTML
  // only; our handleSave reads them, WiFiManager's parameter code ignores it).
  WiFiManagerParameter firstSetupFields(tsync::kFirstSetupFieldsHtml);
  if (auth == tsync::PortalAuth::OpenFirstSetup) wm.addParameter(&firstSetupFields);
  wm.setWebServerCallback([&wm]() {
    blockPortalRoutes(wm);
    addOwnRoutes(wm);
  });
  if (!armPortalWatchdog()) {
    LOG("[portal] not opened: no watchdog timer\n");
    wifiOff();
    g_portalRunning = false;
    return;
  }
#if TSYNC_LUA_LINK
  stopTrialBackstop();  // the portal's own watchdog and its restart (which ends a trial) take over
#endif
  wm.startConfigPortal(TSYNC_PORTAL_SSID, g_nets.apPassword());  // nullptr = open (first setup only)
  // Non-blocking, startConfigPortal() returns false even on success.
  if (!wm.getConfigPortalActive()) LOG("[portal] could not start the access point\n");
  if (wm.getConfigPortalActive() && !(capTxPower(AP_STARTED_BIT) && txPowerWithinCap())) {
    abortPortal("the TX power cap failed");
  }
  if (wm.getConfigPortalActive()) logTxPower("portal");
  bool saved = false;
  const uint32_t opened = millis();
  while (wm.getConfigPortalActive()) {
    const uint32_t now = millis();
    // WiFiManager's timeout restarts with every page load, so a client that
    // keeps loading pages would keep the portal open forever.
    if (now - opened >= kPortalHardLimitMs) {
      LOG("[portal] open for %u s: closing\n", 2 * TSYNC_PORTAL_TIMEOUT_S);
      break;
    }
    // Serves the pages; its own save never runs (handleSave replaces it), so
    // it never reports a join itself.
    wm.process();
#if TSYNC_LUA_LINK
    linkPoll();  // every request gets ER PORTAL
#endif
    if (g_pending.pending && joinPending(opened)) {
      saved = true;
      break;
    }
    kickUsbLog();
    delay(10);
  }
  // WiFiManager's exits (timeout, Exit button) have already shut the portal
  // down; a second shutdown would call into its web server, already reset to
  // null. Our hard limit and a successful save leave it running here.
  if (wm.getConfigPortalActive()) wm.stopConfigPortal();
  if (!saved) LOG("[portal] no network saved in this session\n");
  logSavedNetworks();
  // Reboot rather than return: the next boot starts from a clean Wi-Fi state
  // (nothing a visitor typed, no static IP, the new list loaded), and a
  // software reset doesn't count as a quick power-up
  // (tsync::countsAsPowerUp), so it simply syncs. g_portalRunning stays set
  // until then: CRSF stays silent.
  LOG("[portal] closed, restarting\n");
  stopPortalWatchdog();  // the restart is next anyway
  delay(200);            // let the log line out
  esp_restart();
}

// The radio runs only during a sync attempt, a link scan or the portal. A
// disconnect handled late (after wifiOff()) can still make the core's
// one-off retry (WiFiGeneric.cpp "first_connect") call WiFi.begin(), which
// switches the station back on: switch it off again.
void radioGuard() {
#if TSYNC_LUA_LINK
  const bool update = updating();  // Wi-Fi stays off for a whole update session
#else
  const bool update = false;
#endif
  if (!update && (g_sync.radioActive() || g_linkScanning || g_portalRunning)) return;
  if (WiFi.getMode() == WIFI_OFF) return;
  LOG("[wifi] radio on outside an attempt: off\n");
  wifiOff();
}

// The NMEA task's pauses (nmea_gap.h): each one long enough for the radio's
// GPS port to see ~200 ms of silence, and each attempt's longest.
void logNmeaGaps() {
#if !defined(TSYNC_MODE_CRSF)
  static uint32_t quietSeen = 0;
  const uint32_t q = g_nmeaGap.quietCount();
  if (q != quietSeen) {
    const uint32_t more = q - quietSeen - 1;
    quietSeen = q;
    const uint32_t gap = g_nmeaGap.quietLast();
#if TSYNC_LUA_LINK
    const bool update = updating();
#else
    const bool update = false;
#endif
    LOG("[nmea] two pairs %lu ms apart: the GPS line was idle ~%lu ms (EdgeTX switches its baud after ~200 "
        "ms)%s%s\n",
        static_cast<unsigned long>(gap), static_cast<unsigned long>(gap - tsync::kNmeaPairAirMs),
        g_sync.radioActive() ? ", during a sync attempt"
        : g_linkScanning     ? ", during a link scan"
        : update             ? ", during an update"
                             : "",
        more > 0 ? " (and earlier ones not logged)" : "");
  }
  if (g_attemptGapDue && !g_sync.radioActive()) {
    g_attemptGapDue = false;
    LOG("[nmea] longest pause between two pairs during the attempt: %lu ms (100 = none; over %lu: the GPS line "
        "idled ~200 ms)\n",
        static_cast<unsigned long>(g_nmeaGap.longest()), static_cast<unsigned long>(tsync::kNmeaQuietGapMs));
  }
#endif
}

#if TSYNC_LUA_LINK
// Whether the sync schedule must wait this pass: on a trial boot until the
// confirming request is answered (trial_hold.h), and while a reply is held
// for the link's pin (it goes out first, not after a 7 s scan).
bool syncHeld() {
  static bool was = false;
  const uint32_t now = millis();
  const bool hold = g_trialHold.holding(now);
  if (was && !hold) {
    if (g_trialHold.expired()) {
      LOG("[ota] no link request within %u ms of the boot: the sync attempt starts; the confirmation comes "
          "later\n",
          static_cast<unsigned>(tsync::kTrialSyncHoldMs));
    } else {
      LOG("[ota] confirmed with Wi-Fi %s; the radio's follow-up answered (%lu ms): the sync attempt starts\n",
          g_confirmWifiOff ? "off" : "on",
          static_cast<unsigned long>(g_trialHold.sinceConfirm(now)));
    }
  }
  was = hold;
  return hold || linkOutputHeld();
}
#endif

}  // namespace

#if TSYNC_LUA_LINK
// The Arduino core confirms a pending-verify image at boot unless this says
// otherwise; here the link confirms it (trialBegin, requestSeen). Link builds
// only: the CRSF build can't be updated over the link, and an image of it
// must never roll back by itself.
extern "C" bool verifyRollbackLater() { return true; }
#endif

void setup() {
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  // A 2 KB TX ring (the core's default is 256 B; begin() keeps one set
  // before it). With the 1 ms TX timeout below, a write that finds the ring
  // full gives up after ONE pass without progress (`tries` = 1, :440/:459/
  // :465), also with a terminal open and reading: the host takes 64 B per
  // IN packet, which is never there microseconds later, so the rest of the
  // line evicts its own unsent start (flushTXBuffer). With 256 B that chopped
  // every line longer than ~320 B (the `[ntp] answered after` lines with
  // their send times reach ~670 B) and any burst of lines; 2 KB holds the
  // longest line and a boot's burst while the host drains it.
  Serial.setTxBufferSize(2048);
#endif
  Serial.begin(115200);
  // The USB log must never block for long. With a host attached but not
  // reading (a computer with the port closed), HWCDC::write() (arduino-esp32
  // 2.0.17 cores/esp32/HWCDC.cpp:411-480) waits for ring space while the
  // core thinks the host is there: with the default timeout (100 ms) it
  // would stall a task 100 ms per line. Timeout 0 was worse: write()'s
  // no-progress counter starts at 0 and wraps (`tries--`, :440/:459/:465;
  // xRingbufferSend() of 0 bytes succeeds at once), so the first line
  // that didn't fit the 256-byte ring blocked loop() FOREVER, and with it
  // the Lua link, the sync and the portal (bench, 2026-12-13: no link answer
  // once ~256 bytes had been logged into the closed port, loop() parked;
  // the mechanism is in v0.1.0 too). With 1 ms, one write that finds no room waits about
  // 1-2 ms (the lock: 1 tick, delay(1)), then marks the host gone
  // (`connected` false), and every later write drops the oldest bytes
  // without waiting until the host reads again (the core's IN-empty
  // interrupt sets `connected` again). Taking the TX lock now waits up to
  // 1 tick (1 ms) too. Writers: loop() (almost all lines, WiFiManager's
  // too), the CRSF task's two baud lines (between frames, never inside
  // crsfSend()); the NMEA task and the LED task write nothing, no ISR or
  // lwIP callback logs. So no timing-critical section can be held up by
  // more than ~2 ms, once per spell without a reading host. Lines written
  // while no host reads are lost (oldest first), as before. (A line the
  // core parks without sending: kickUsbLog().)
  Serial.setTxTimeoutMs(1);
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
#if TSYNC_LUA_LINK
  linkBegin();  // first: it moves UART0 off GPIO21 (see there)
#endif
  RadioSerial.begin(TSYNC_NMEA_BAUD, SERIAL_8N1, -1, TSYNC_TX_PIN);
#if TSYNC_LINK_AUTO_NMEA
  // From power-up until the first valid link request, the link's TX pin
  // carries the NMEA stream too (a radio port set to GPS locks on to it).
  routeLinkTx(PinMode::Nmea);
#endif
  // Above the Wi-Fi task (docs/lua-link.md §5, "Wi-Fi and the NMEA task"):
  // its CPU-bound work at a join's start held a priority-3 NMEA task off for
  // 300+ ms (bench, 2026-12-13), longer than EdgeTX waits before it switches its
  // GPS baud rate. The task runs ~1 ms per 100 ms period.
  static_assert(TSYNC_NMEA_TASK_PRIORITY >= 1 && TSYNC_NMEA_TASK_PRIORITY < configMAX_PRIORITIES,
                "TSYNC_NMEA_TASK_PRIORITY: 1..configMAX_PRIORITIES-1");
  xTaskCreate(nmeaTask, "nmea", 3072, nullptr, TSYNC_NMEA_TASK_PRIORITY, nullptr);
#endif

#if TSYNC_LED_PIN >= 0
  xTaskCreate(ledTask, "led", 2048, nullptr, 1, nullptr);
#endif
  hookTxPowerCap();  // before anything starts the radio
  WiFi.onEvent(onStaDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  // The Wi-Fi driver keeps no network in flash: the list is ours (NVS).
  WiFi.persistent(false);

  g_netStore.begin();  // logs a namespace that didn't open
  bool unavailable = false;
  switch (g_nets.load(&unavailable)) {
    case tsync::NetBlobStatus::Ok:
      break;
    case tsync::NetBlobStatus::UnknownVersion:
      LOG("[wifi] saved network list has an unknown (newer) format: not used, and kept until Forget all or a "
          "wipe\n");
      break;
    case tsync::NetBlobStatus::Corrupt:
      LOG("[wifi] saved network list is corrupt: ignored\n");
      break;
  }
  if (unavailable) LOG("[wifi] saved networks or setup password unreadable\n");
  for (size_t i = 0; i < kBuiltInCount; ++i) {
    if (kBuiltIn[i].ssid != nullptr && kBuiltIn[i].ssid[0] != 0 && !tsync::invalidBuiltIn(kBuiltIn[i])) {
      g_builtInUsable[g_builtInUsableCount++] = kBuiltIn[i];
    }
  }
  g_descOk = tsync::image::parseDesc(reinterpret_cast<const uint8_t*>(tsync_image_desc), sizeof tsync_image_desc,
                                     g_desc);
#if TSYNC_LUA_LINK
  trialBegin();
  // HELLO/UINFO say what the descriptor says. Unparsable (a build bug): the
  // compiled-in words, and no updates.
  static tsync::link::LinkInfo info = {TSYNC_FW_VERSION_FULL, TSYNC_BOARD_WORD, TSYNC_VARIANT_WORD};
  if (g_descOk) info = {g_desc.version, g_desc.board, g_desc.variant};
  static tsync::link::Handler link(g_linkHost, g_nets, g_builtInUsable, g_builtInUsableCount, info,
                                   g_descOk ? &g_otaFlash : nullptr);
  g_link = &link;
#endif

  Preferences prefs;
  prefs.begin("tsync", false);
  PrefsBootStore store(prefs);
  const BootRequest req = portalRequested(store);
  tsync::endQuickWindow(store);  // from here on, this boot is no longer "quick"
  prefs.end();

  LOG("\n[tsync] mode %s, TX pin %d\n",
#if defined(TSYNC_MODE_CRSF)
      "CRSF (experimental)",
#else
      "NMEA",
#endif
      TSYNC_TX_PIN);
  if (g_descOk) {
    LOG("[tsync] firmware %s, board %s, variant %s\n", g_desc.version, g_desc.board, g_desc.variant);
  } else {
    LOG("[tsync] the image descriptor is unreadable (a build bug): no updates over the link\n");
  }
#if TSYNC_HAVE_SECRETS || defined(TSYNC_PORTAL_PASSWORD)
  LOG("[tsync] %s\n", kPrivateBuildMarker);
#endif
#if TSYNC_LUA_LINK
  LOG("[tsync] Lua link on UART0: RX %d, TX %d, %d baud\n", TSYNC_LINK_RX_PIN, TSYNC_LINK_TX_PIN, TSYNC_LINK_BAUD);
#endif
#if TSYNC_LINK_AUTO_NMEA
  LOG("[link] GPIO%d: NMEA, %d baud, until the first valid link request (auto mode)\n", TSYNC_LINK_TX_PIN,
      TSYNC_NMEA_BAUD);
#endif

  if (req == BootRequest::WipeThenPortal) recoveryWipe();
  if (req != BootRequest::None) runPortal();  // reboots once the portal has run

  loadNetworks();
  hookScanDoneEvent();  // the default event loop exists now: the boot's sync scan is timed too
#if TSYNC_LUA_LINK
  // A trial boot holds its sync attempt until the link confirms the image
  // (trial_hold.h): Wi-Fi off now, so the confirmation's flash write runs
  // with the driver stopped. Left in station mode by loadNetworks() (bench,
  // 2026-12-13), it was started but idle at 5 of 6 confirmations, and
  // radioGuard() switched it off only after them ("radio on outside an
  // attempt" on every trial boot); the attempt starts it again either way.
  if (g_trial && WiFi.getMode() != WIFI_OFF) wifiOff();
#endif
  if (g_prioCount == 0) LOG("[wifi] no networks configured: add include/secrets.h or use the portal\n");
  applyLateRetry();
  g_sync.begin(g_prioCount > 0);
}

void loop() {
#if TSYNC_LUA_LINK
  linkPoll();
  if (g_restartAfterReply && !linkOutputHeld()) {
    LinkSerial.flush();  // UAPPLY's OK first
    LOG("[ota] restarting into the new firmware\n");
    wifiOff();      // off already (an update session keeps it off); belt and braces
    flushUsbLog();  // the line out before the restart
    esp_restart();
  }
  trialPoll();
  if (g_linkPortal && !linkOutputHeld()) {
    LinkSerial.flush();  // the OK first
    LOG("[link] setup portal (radio's request)\n");
    wifiOff();
    runPortal();  // ends in a restart, or returns if it couldn't start
    g_linkPortal = false;
    g_portalRunning = false;
  }
  pollLinkScan();
  applyNetworks();
  // While the link's scan has Wi-Fi, the schedule waits (a scan is only
  // started while no window is open, so this only delays a periodic re-sync
  // or a late retry), and so it does during a firmware update (UBEGIN needs
  // Wi-Fi off; no window opens until the session ends).
  // On a trial boot it also waits for the confirmation, and while a reply is
  // held for the link's pin (syncHeld()).
  if (!g_linkScanning && !updating() && !syncHeld()) {
    ntpPoll();
    g_sync.step();
  }
  // An attempt that just ended applies a waiting list change now, before
  // the next pass's linkPoll() could answer STATUS with DONE and pend = 1.
  applyNetworks();
  radioGuard();
  logNmeaGaps();
  kickUsbLog();
  // An update streams ~40 lines a second: answer them quickly. While NTP
  // is asked, a reply is read within ~2 ms (its time is corrected for that).
  delay(updating() || g_ntp.running() ? 2 : 20);
#else
  ntpPoll();
  g_sync.step();
  radioGuard();
  logNmeaGaps();
  kickUsbLog();
  delay(g_ntp.running() ? 2 : 20);
#endif
}
