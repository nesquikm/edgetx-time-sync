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
// NMEA output. GPIO21 is labelled TX / D6 on both supported boards (UART0 TX
// pin, which also carries the ROM boot log at power-up; the radio ignores
// that noise). It always carries NMEA (a second connector's GPS port); the
// one-connector install takes the same stream from the link's TX pin
// (GPIO6) in auto mode, below.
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
// Keeping that press held for TSYNC_BOOT_WIPE_HOLD_MS (from when it began)
// first erases the portal password and the portal's saved networks
// (recovery; the LED stays on while held, then flashes fast). Don't hold it
// while powering up: GPIO9 is a strapping pin, and low at reset starts the
// ROM bootloader instead of this firmware. The firmware only reads BOOT
// after it has booted.
#ifndef TSYNC_BOOT_BUTTON_PIN
#define TSYNC_BOOT_BUTTON_PIN 9
#endif
#ifndef TSYNC_BOOT_BUTTON_WINDOW_MS
#define TSYNC_BOOT_BUTTON_WINDOW_MS 3000
#endif
#ifndef TSYNC_BOOT_WIPE_HOLD_MS
#define TSYNC_BOOT_WIPE_HOLD_MS 10000
#endif

// ------------------------------------------------------------ Lua link ----
// Serial link to the radio's AUX port in EdgeTX mode LUA (115200 8N1), so
// the radio's TimeSync tool can show the status and edit the networks, and
// the LUA-only route's script can read the time (docs/lua-link.md). One
// connector on one AUX port carries it: in auto mode (below) its TX pin
// sends NMEA until a valid request arrives, so the same port works in GPS
// mode too. Which AUX port is up to the install (docs/radios.md). Besides
// the auto mode's NMEA it only ever answers valid requests, and RX has a
// pull-up. 0 = compiled out. Not available in the CRSF build (the module
// bay has no second UART).
#ifndef TSYNC_LUA_LINK
#if defined(TSYNC_MODE_CRSF)
#define TSYNC_LUA_LINK 0
#else
#define TSYNC_LUA_LINK 1
#endif
#endif
#if TSYNC_LUA_LINK && defined(TSYNC_MODE_CRSF)
#error "TSYNC_LUA_LINK needs the NMEA build: the CRSF bay route has no AUX port link (docs/lua-link.md)"
#endif
// UART0 through the GPIO matrix (docs/install.md §3, docs/electrical.md §1):
// TX -> 1 kOhm -> the port's RX, the port's TX -> 1 kOhm -> RX, GND, and the
// port's 5V where it has one (never its CS). GPIO20 (XIAO D7) is UART0's own
// RX pin, with a pull-up from reset. Only where the ESP32 can be unpowered
// while the radio is on (a separate supply, or a second connector's switched
// power) a small-signal Schottky (cathode to the radio) goes in the RX wire:
// it lets the radio only pull GPIO20 low, so its idle-high TX can't
// back-power the ESP32 (the 1 kOhm limits the current should the diode ever
// be bridged or reversed). GPIO6 (XIAO
// D4, MTCK) is the only free pin on both boards with a weak pull-up from reset
// release, so the radio's RX sees an idle-high line through boot; not a
// strapping pin, no boot-time glitch beyond ~5 ns, and the built-in USB-JTAG
// never drives it.
// (The pull-up holds while EFUSE_DIS_PAD_JTAG is 0, the default; burnt to 1,
// GPIO6 floats until the firmware takes it.)
#ifndef TSYNC_LINK_RX_PIN
#define TSYNC_LINK_RX_PIN 20
#endif
#ifndef TSYNC_LINK_TX_PIN
#define TSYNC_LINK_TX_PIN 6
#endif
#ifndef TSYNC_LINK_BAUD
#define TSYNC_LINK_BAUD 115200
#endif
// Auto mode of the link's TX pin (docs/lua-link.md §1.1), so ONE 4-wire
// pigtail works whether the radio's port is set to GPS or to LUA: from
// power-up until the first valid link request, and again once no valid
// request has come for TSYNC_LINK_AUTO_HOLD_S, the link's TX pin ALSO carries
// the NMEA stream (the same UART1 signal as TSYNC_TX_PIN, which keeps it in
// any case). A valid request (TS1 frame, right CRC) moves the pin to the link
// at TSYNC_LINK_BAUD. 1 = on (default with the link), 0 = the pin only ever
// carries link replies.
#ifndef TSYNC_LINK_AUTO_NMEA
#define TSYNC_LINK_AUTO_NMEA TSYNC_LUA_LINK
#endif
#if TSYNC_LINK_AUTO_NMEA && !TSYNC_LUA_LINK
#error "TSYNC_LINK_AUTO_NMEA needs the Lua link (TSYNC_LUA_LINK 1)"
#endif
// Longer than the radio's background time script polls (every ~65 s), so a
// radio in LUA mode keeps the link; short enough that a port switched to GPS
// gets its NMEA back within a minute and a half. 66..3600.
#ifndef TSYNC_LINK_AUTO_HOLD_S
#define TSYNC_LINK_AUTO_HOLD_S 90
#endif
static_assert(TSYNC_LINK_AUTO_HOLD_S >= 66 && TSYNC_LINK_AUTO_HOLD_S <= 3600, "TSYNC_LINK_AUTO_HOLD_S: 66..3600");
// ------------------------------------------------- version and the image ----
// Reported over the Lua link (HELLO, UINFO) and stamped into the app image's
// descriptor (docs/lua-link.md §7.1). Bump on a release.
#ifndef TSYNC_FW_VERSION
#define TSYNC_FW_VERSION "0.3.0"
#endif
// The full version: plus "+<commit>" when the build defines TSYNC_FW_REV
// (set by tools/fw_version.py from git: the 7-digit short hash, followed by
// "-dirty" when the work tree had uncommitted changes, e.g.
// "0.2.0+1a2b3c4-dirty"; a build without git just has the semver). At most
// 32 characters of 0x21..0x7E except '*' (a link field and the image
// descriptor's version; main.cpp checks the length).
#ifdef TSYNC_FW_REV
#define TSYNC_FW_VERSION_FULL TSYNC_FW_VERSION "+" TSYNC_FW_REV
#else
#define TSYNC_FW_VERSION_FULL TSYNC_FW_VERSION
#endif
// The board and build variant the image is for: a firmware update over the
// link only installs an image whose descriptor says the same.
#if defined(TSYNC_BOARD_XIAO_ESP32C3)
#define TSYNC_BOARD_WORD "XIAO"
#elif defined(TSYNC_BOARD_SUPERMINI_ESP32C3)
#define TSYNC_BOARD_WORD "SUPERMINI"
#else
#define TSYNC_BOARD_WORD "OTHER"
#endif
// NOLINK: an NMEA build without the Lua link (TSYNC_LUA_LINK 0), which a
// link build must not install: it could neither confirm itself nor be
// updated again (and the Arduino core confirms it at once).
#if defined(TSYNC_MODE_CRSF)
#define TSYNC_VARIANT_WORD "CRSF"
#elif !TSYNC_LUA_LINK
#define TSYNC_VARIANT_WORD "NOLINK"
#else
#define TSYNC_VARIANT_WORD "NMEA"
#endif
// A firmware installed over the link boots on trial: it confirms itself with
// the first link request it answers (proof that the link works), and rolls
// back to the previous firmware if none comes within this many seconds
// (docs/lua-link.md §7.4). Long enough for the radio's tool to reconnect
// after the restart, short enough that a firmware with a dead link doesn't
// run for long. 60..3600.
#ifndef TSYNC_UPDATE_TRIAL_S
#define TSYNC_UPDATE_TRIAL_S 300
#endif
static_assert(TSYNC_UPDATE_TRIAL_S >= 60 && TSYNC_UPDATE_TRIAL_S <= 3600, "TSYNC_UPDATE_TRIAL_S: 60..3600");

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
// The NMEA task's FreeRTOS priority: above the Wi-Fi task (23 in ESP-IDF
// 4.4), so the Wi-Fi driver's CPU-bound work at a join's start (it held the
// loop 0.32-0.38 s on the bench, and a task of priority 3 more than 300 ms
// once: bench, 2026-12-13) can't hold the stream off past EdgeTX's ~200 ms.
// The task runs ~1 ms per period. A flash write still stops it (cache off):
// see docs/lua-link.md §5. 3 = the priority before 0.2.0.
#ifndef TSYNC_NMEA_TASK_PRIORITY
#define TSYNC_NMEA_TASK_PRIORITY 24
#endif

// ----------------------------------------------------------- CRSF output ----
// The UART must match the model's external module baud rate. The firmware
// starts at TSYNC_CRSF_BAUD and, while no valid frame arrives for
// TSYNC_CRSF_BAUD_SWITCH_MS, alternates with TSYNC_CRSF_BAUD_ALT (0 = don't).
// EdgeTX's default baud rate: 115200 where SPORT_MAX_BAUDRATE is undefined or
// below 400000 (every STM32H7 radio, the TX16S MK3 among them); 400000 on
// every other radio. docs/crsf-bay.md recommends 400k.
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
// Networks are tried in priority order (README): those from secrets.h, in
// file order, then the portal's, in their portal order. One scan per
// attempt; each known network it saw gets up to TSYNC_WIFI_JOIN_TIMEOUT_S
// (less if it fails for sure, e.g. a wrong password), all of them together
// up to TSYNC_WIFI_CONNECT_TIMEOUT_S after the scan. 10 s per network: a WPA2
// join plus DHCP normally takes 1-5 s (phone hotspots are the slow end), and
// the driver gives up on a missing handshake after a few seconds, so 10 s
// lets a slow network through without spending long on a dead one. 30 s
// total = three networks in full.
#ifndef TSYNC_WIFI_JOIN_TIMEOUT_S
#define TSYNC_WIFI_JOIN_TIMEOUT_S 10
#endif
#ifndef TSYNC_WIFI_CONNECT_TIMEOUT_S
#define TSYNC_WIFI_CONNECT_TIMEOUT_S 30
#endif
// Networks the scan hears weaker than this (dBm) are skipped. The TX power
// cap (8.5 dBm) makes the uplink the weak direction: an access point sending
// at ~20 dBm that we hear at -85 dBm hears us around -96 dBm, at the edge of
// a typical access point's 1 Mbit/s sensitivity, so a weaker one would just
// burn a join timeout. -127 = no limit.
#ifndef TSYNC_WIFI_MIN_RSSI
#define TSYNC_WIFI_MIN_RSSI -85
#endif
// How long a connected attempt waits for an NTP answer. The firmware's own
// client (lib/tsync_core/ntp_client.h) asks server 1 at once, server 2 from
// 1.333 s and server 3 from 2.667 s, one request every 0.667 s from then on
// (each address at most every 2 s), so a lost exchange costs ~0.7-1.3 s; a
// normal sync answers within a round trip of the join. 30 s
// also covers DNS lookups that fail and are retried (lwIP gives up on one
// after ~7 s). 10..120.
#ifndef TSYNC_NTP_TIMEOUT_S
#define TSYNC_NTP_TIMEOUT_S 30
#endif
static_assert(TSYNC_NTP_TIMEOUT_S >= 10 && TSYNC_NTP_TIMEOUT_S <= 120, "TSYNC_NTP_TIMEOUT_S: 10..120");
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
// scan is still running at the deadline: 6.8-7.8 s measured on the bench,
// and the Arduino core waits 10 s for it at most). The setup
// portal, which only opens on request, is separate (TSYNC_PORTAL_TIMEOUT_S).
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
// Late retry: after the power-up window gave up, one more attempt every
// TSYNC_LATE_RETRY_MIN minutes until the first sync, each with Wi-Fi forced
// off after TSYNC_LATE_RETRY_CAP_S seconds (instead of TSYNC_WIFI_WINDOW_S;
// the same up to ~10 s more for a blocking scan). These are only the
// defaults: the setup portal and the Lua link (RETRYSET) change the stored
// settings, a reset (WIPE, BOOT held) returns to these.
// WARNING: a retry can switch Wi-Fi on in flight; a small telemetry loss is
// possible. Off by default.
#ifndef TSYNC_LATE_RETRY
#define TSYNC_LATE_RETRY 0
#endif
#ifndef TSYNC_LATE_RETRY_MIN
#define TSYNC_LATE_RETRY_MIN 30
#endif
#ifndef TSYNC_LATE_RETRY_CAP_S
#define TSYNC_LATE_RETRY_CAP_S 90
#endif
static_assert(TSYNC_LATE_RETRY == 0 || TSYNC_LATE_RETRY == 1, "TSYNC_LATE_RETRY: 0 or 1");
static_assert(TSYNC_LATE_RETRY_MIN >= 5 && TSYNC_LATE_RETRY_MIN <= 240, "TSYNC_LATE_RETRY_MIN: 5..240");
static_assert(TSYNC_LATE_RETRY_CAP_S >= 30 && TSYNC_LATE_RETRY_CAP_S <= 150, "TSYNC_LATE_RETRY_CAP_S: 30..150");

// The NTP servers, in the order they are first asked (1.333 s apart; all
// three are looked up at once). Anycast services first (one address,
// answered by a nearby site), the pool last. IPv4; a name or an address.
// Before 0.2.0 the order was pool.ntp.org, time.google.com,
// time.cloudflare.com, asked one at a time by lwIP's SNTP client.
#ifndef TSYNC_NTP_SERVER_1
#define TSYNC_NTP_SERVER_1 "time.cloudflare.com"
#endif
#ifndef TSYNC_NTP_SERVER_2
#define TSYNC_NTP_SERVER_2 "time.google.com"
#endif
#ifndef TSYNC_NTP_SERVER_3
#define TSYNC_NTP_SERVER_3 "pool.ntp.org"
#endif

// --------------------------------------------------------- setup portal ----
#ifndef TSYNC_PORTAL_SSID
#define TSYNC_PORTAL_SSID "TimeSync-Setup"
#endif
// The setup access point always gets a WPA2 password after first setup:
//   - TSYNC_PORTAL_PASSWORD (8-63 characters, normally in include/secrets.h;
//     main.cpp checks at compile time) if defined: always used, and it can't
//     be changed from the portal;
//   - otherwise the one chosen in the portal on first setup, kept in NVS. On
//     first setup (no password yet, or after the BOOT recovery) the access
//     point is OPEN for that session, and saving a network there requires
//     choosing the password too. From then on the access point is never open
//     again. A stored password that is unreadable or invalid keeps the
//     portal shut (recovery: BOOT held 10 s).
// Like the networks, it is stored unencrypted in flash: anyone holding the
// ESP32 can read it. It is not compiled in, so it never marks the image as
// private (tools/merge_bin.sh).
// While the portal runs, anyone in range who knows the password (anyone at
// all during an open first setup) can reach WiFiManager's web pages and the
// DNS server. Mitigations: the upload, erase, restart and info pages are
// blocked (portal_guard.h); the DNS server is our bounds-checked one
// (lib/DNSServer); WiFiManager's own save is replaced by ours, which never
// applies the static IP/DNS fields; the ESP32 restarts after the portal.
// Still possible for such a visitor: adding a network (it goes to the bottom
// of the portal list, and the whole portal list is tried after the secrets.h
// networks, so it is used only when none of those is in range or joinable),
// reordering or forgetting the portal networks, and seeing their SSIDs (never
// the passwords). Keep portal sessions short.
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
