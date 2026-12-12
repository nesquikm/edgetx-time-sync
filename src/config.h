// Build-time configuration. Every value can be overridden with a -D flag in
// platformio.ini (build_flags) or in include/secrets.h.
#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#define TSYNC_HAVE_SECRETS 1
#else
#define TSYNC_HAVE_SECRETS 0
#endif

// ---------------------------------------------------------------- pins ----
// GPIO21 is labelled TX / D6 on both supported boards (UART0 TX pin, which
// also carries the ROM boot log at power-up; the radio ignores that noise).
#ifndef TSYNC_TX_PIN
#define TSYNC_TX_PIN 21
#endif

// Status LED. SuperMini: blue LED on GPIO8, active low. XIAO ESP32C3 has no
// user LED (-1 = none); you may wire one and set the pin here.
#ifndef TSYNC_LED_PIN
#if defined(TSYNC_BOARD_SUPERMINI_ESP32C3)
#define TSYNC_LED_PIN 8
#else
#define TSYNC_LED_PIN -1
#endif
#endif
#ifndef TSYNC_LED_ACTIVE_LOW
#define TSYNC_LED_ACTIVE_LOW 1
#endif

// BOOT button (GPIO9, active low on both boards). PRESSING it during the
// first seconds after power-up opens the Wi-Fi setup portal (bench use).
// Don't hold it while powering up: GPIO9 is a strapping pin, and low at reset
// starts the ROM bootloader instead of this firmware.
#ifndef TSYNC_BOOT_BUTTON_PIN
#define TSYNC_BOOT_BUTTON_PIN 9
#endif
#ifndef TSYNC_BOOT_BUTTON_WINDOW_MS
#define TSYNC_BOOT_BUTTON_WINDOW_MS 3000
#endif

// ----------------------------------------------------------- NMEA output ----
// EdgeTX starts its GPS port at 9600 baud and auto-detects from there.
#ifndef TSYNC_NMEA_BAUD
#define TSYNC_NMEA_BAUD 9600
#endif
// 10 Hz. EdgeTX v2.12 gpsWakeup() switches the GPS port to the next baud
// rate whenever it has seen no byte for ~200 ms, locked or not; during
// auto-detection it also wants GGA frames less than 500 ms apart. So a 1 Hz
// stream is NOT enough: the line must never be silent for 200 ms. One
// GGA+RMC pair is 79 bytes = ~82 ms at 9600 8N1, leaving ~18 ms of silence
// per 100 ms period. A rare long stall (a few hundred ms, e.g. a flash erase
// during an NVS write at boot) could still exceed 200 ms; EdgeTX then cycles
// through its baud rates and re-locks after roughly 10 s (simulated in
// test/test_edgetx_timing), long before its first rtcAdjust check at 60 s.
#ifndef TSYNC_NMEA_PERIOD_MS
#define TSYNC_NMEA_PERIOD_MS 100
#endif

// ----------------------------------------------------------- CRSF output ----
// The UART must match the model's external module baud rate. The firmware
// starts at TSYNC_CRSF_BAUD and, while no valid frame arrives for
// TSYNC_CRSF_BAUD_SWITCH_MS, alternates with TSYNC_CRSF_BAUD_ALT (0 = don't).
// On the TX16S MK3 the EdgeTX default is 115200 (SPORT_MAX_BAUDRATE is not
// defined for this target); docs/crsf-bay.md recommends 400k.
#ifndef TSYNC_CRSF_BAUD
#define TSYNC_CRSF_BAUD 400000
#endif
#ifndef TSYNC_CRSF_BAUD_ALT
#define TSYNC_CRSF_BAUD_ALT 115200
#endif
#ifndef TSYNC_CRSF_BAUD_SWITCH_MS
#define TSYNC_CRSF_BAUD_SWITCH_MS 1000
#endif
// Must stay below EdgeTX's MODULE_ALIVE_TIMEOUT (500 ms, pulses/crossfire.cpp):
// a module silent for longer is declared dead, and on its return the radio
// re-sends the model ID.
#ifndef TSYNC_CRSF_PERIOD_MS
#define TSYNC_CRSF_PERIOD_MS 250
#endif

// ---------------------------------------------------------------- Wi-Fi ----
// Transmit power, in arduino-esp32 wifi_power_t units (0.25 dBm, 8..84;
// re-applied after every Wi-Fi start and join). 8.5 dBm keeps the
// 2.4 GHz noise near the ELRS module low and the current peaks small.
#ifndef TSYNC_WIFI_TX_POWER
#define TSYNC_WIFI_TX_POWER WIFI_POWER_8_5dBm
#endif
#ifndef TSYNC_WIFI_CONNECT_TIMEOUT_S
#define TSYNC_WIFI_CONNECT_TIMEOUT_S 25
#endif
// lwIP SNTP waits 15 s (plus a random 0-5 s start delay) before moving on to
// the next server, so 30 s gives the second server a chance.
#ifndef TSYNC_NTP_TIMEOUT_S
#define TSYNC_NTP_TIMEOUT_S 30
#endif
// If a sync attempt fails, try again this much later, at most this often.
#ifndef TSYNC_RETRY_INTERVAL_S
#define TSYNC_RETRY_INTERVAL_S 30
#endif
#ifndef TSYNC_MAX_ATTEMPTS
#define TSYNC_MAX_ATTEMPTS 2
#endif
// Hard limit: Wi-Fi is forced off this many seconds after a sync window opens
// (start-up, ~3 s after power-up; or a periodic re-sync), whatever it is
// doing. With the defaults the ESP32 is radio-silent no later than ~3
// minutes after it powers up (3 s + 150 s, plus up to ~10 s if a blocking
// scan or join call is still running at the deadline). The setup portal, which only opens
// on request, is separate (TSYNC_PORTAL_TIMEOUT_S).
#ifndef TSYNC_WIFI_WINDOW_S
#define TSYNC_WIFI_WINDOW_S 150
#endif
// Re-sync every N hours while powered (0 = never; the ESP32's own clock
// drifts far less than a second per hour, so one sync per power-up is plenty).
// WARNING: a re-sync switches Wi-Fi on at an arbitrary moment, maybe mid-flight.
#ifndef TSYNC_RESYNC_HOURS
#define TSYNC_RESYNC_HOURS 0
#endif
static_assert(TSYNC_RESYNC_HOURS >= 0 && TSYNC_RESYNC_HOURS <= 500, "TSYNC_RESYNC_HOURS: 0..500");

#ifndef TSYNC_NTP_SERVER_1
#define TSYNC_NTP_SERVER_1 "pool.ntp.org"
#endif
#ifndef TSYNC_NTP_SERVER_2
#define TSYNC_NTP_SERVER_2 "time.google.com"
#endif
#ifndef TSYNC_NTP_SERVER_3
#define TSYNC_NTP_SERVER_3 "time.cloudflare.com"
#endif

// --------------------------------------------------------- setup portal ----
#ifndef TSYNC_PORTAL_SSID
#define TSYNC_PORTAL_SSID "TX16S-TimeSync"
#endif
// Optional WPA2 password for the setup access point, 8-63 characters
// (WiFiManager refuses others; main.cpp checks at compile time), normally set
// in include/secrets.h. Recommended: undefined means an OPEN AP. It only runs
// on demand (BOOT button, or TSYNC_PORTAL_POWER_CYCLES quick power-ups, which
// can also happen by accident), closes after TSYNC_PORTAL_TIMEOUT_S without
// activity, and the ESP32 then restarts. While it runs, an open AP exposes
// WiFiManager's web pages and the DNS server to anyone in range, with no
// authentication. Mitigations: the upload, erase, restart and info pages are
// blocked (portal_guard.h); the DNS server is our bounds-checked one
// (lib/DNSServer); the restart drops any static IP/DNS set through the form.
// Still possible: saving a network whose NTP answer (or a fake one) then sets
// the radio's clock. A network someone else saves during YOUR portal session
// stays saved once the ESP32 has joined it, replacing yours, and can feed a
// false time at every later power-up: check the saved network on the USB log
// after each session ("[portal] saved network, used from the next boot").
// Also possible: seeing the saved SSID (not its password) on the Wi-Fi page,
// and any flaw in the unaudited web server or Wi-Fi stack. So set a password
// if you build yourself, and keep portal sessions short.
// #define TSYNC_PORTAL_PASSWORD "..."
// The portal closes this long after the last page load, and at the latest
// twice this long after it opened (a client that keeps loading pages can't
// hold it open). 10..3600.
#ifndef TSYNC_PORTAL_TIMEOUT_S
#define TSYNC_PORTAL_TIMEOUT_S 300
#endif
// Number of quick power cycles that opens the portal. A boot is "quick" if
// it ends before Wi-Fi starts, i.e. within the BOOT-button window above.
// In CRSF mode the bay power follows the model, so quick model switches count.
#ifndef TSYNC_PORTAL_POWER_CYCLES
#define TSYNC_PORTAL_POWER_CYCLES 3
#endif
