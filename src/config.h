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

// BOOT button (GPIO9, active low on both boards). Holding it during the first
// seconds after power-up opens the Wi-Fi setup portal (bench use).
#ifndef TSYNC_BOOT_BUTTON_PIN
#define TSYNC_BOOT_BUTTON_PIN 9
#endif

// ----------------------------------------------------------- NMEA output ----
// EdgeTX starts its GPS port at 9600 baud and auto-detects from there.
#ifndef TSYNC_NMEA_BAUD
#define TSYNC_NMEA_BAUD 9600
#endif
// 5 Hz. EdgeTX v2.12 changes the GPS port baud rate after ~200 ms without
// any byte and drops its NMEA lock after 500 ms without a GGA, so a 1 Hz
// stream is NOT enough. One GGA+RMC pair is ~90 bytes = ~94 ms at 9600.
#ifndef TSYNC_NMEA_PERIOD_MS
#define TSYNC_NMEA_PERIOD_MS 200
#endif

// ----------------------------------------------------------- CRSF output ----
#ifndef TSYNC_CRSF_BAUD
#define TSYNC_CRSF_BAUD 400000  // EdgeTX default for an external CRSF module
#endif
#ifndef TSYNC_CRSF_PERIOD_MS
#define TSYNC_CRSF_PERIOD_MS 500
#endif

// ---------------------------------------------------------------- Wi-Fi ----
// Transmit power, in arduino-esp32 wifi_power_t units. 8.5 dBm keeps the
// 2.4 GHz noise near the ELRS module low and the current peaks small.
#ifndef TSYNC_WIFI_TX_POWER
#define TSYNC_WIFI_TX_POWER WIFI_POWER_8_5dBm
#endif
#ifndef TSYNC_WIFI_CONNECT_TIMEOUT_S
#define TSYNC_WIFI_CONNECT_TIMEOUT_S 25
#endif
#ifndef TSYNC_NTP_TIMEOUT_S
#define TSYNC_NTP_TIMEOUT_S 15
#endif
// If a sync attempt fails, try again this much later, at most this often.
#ifndef TSYNC_RETRY_INTERVAL_S
#define TSYNC_RETRY_INTERVAL_S 600
#endif
#ifndef TSYNC_MAX_ATTEMPTS
#define TSYNC_MAX_ATTEMPTS 3
#endif
// Re-sync every N hours while powered (0 = never; the ESP32's own clock
// drifts far less than a second per hour, so one sync per power-up is plenty).
#ifndef TSYNC_RESYNC_HOURS
#define TSYNC_RESYNC_HOURS 0
#endif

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
// Optional WPA2 password for the setup access point (8+ chars), normally set
// in include/secrets.h. Leave undefined for an open AP (it only runs on
// demand and closes after TSYNC_PORTAL_TIMEOUT_S).
// #define TSYNC_PORTAL_PASSWORD "..."
#ifndef TSYNC_PORTAL_TIMEOUT_S
#define TSYNC_PORTAL_TIMEOUT_S 300
#endif
// Number of quick power cycles that opens the portal, and how long a boot
// must last to count as "not quick".
#ifndef TSYNC_PORTAL_POWER_CYCLES
#define TSYNC_PORTAL_POWER_CYCLES 3
#endif
#ifndef TSYNC_QUICK_BOOT_WINDOW_MS
#define TSYNC_QUICK_BOOT_WINDOW_MS 4000
#endif
