# Firmware: images, building, flashing, options

How to get the firmware onto the ESP32, and what you can change. Wi-Fi setup: [wifi-setup.md](wifi-setup.md).
Updates from the radio's SD card: [radio-tools.md](radio-tools.md#updating-the-firmware-from-the-radio).

## Download a release

[GitHub Releases](https://github.com/nesquikm/edgetx-time-sync/releases) has every tagged version, built by CI from the tagged commit (never on someone's
own machine). ⚠️ They are **early releases, tested in one radio so far** (see the [project status](../README.md)); please report
results. The tool and the USB log show such a build's version with its commit, e.g. `0.2.0+1a2b3c4`. Builds of
every push to `main` are only in the CI run's artifacts; only tagged releases are published.

| File | Use it for |
|---|---|
| `merged-<env>.bin` | First install over USB (or to erase everything), all four builds: flash it at **0x0** ([browser flasher](#without-a-toolchain-browser-flasher) or `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin`). **Erases the saved networks and the portal password** |
| `update-<env>.bin` | Update over USB, keeping the settings, all four builds: flash it at **0xe000** (`esptool.py --chip esp32c3 write_flash 0xe000 update-<env>.bin`). **Never at 0x0** (see below) |
| `firmware-<env>.bin` | NMEA builds only: [update from the radio](radio-tools.md#updating-the-firmware-from-the-radio), copied to `/SCRIPTS/TOOLS/TimeSync/update/` on the SD card, then *SYS → Apps → TimeSync → Update firmware*. Not for USB |
| `TimeSync-lua-<version>.zip` | The radio's scripts: unzip onto the SD card's root ([what is in it](radio-tools.md#install-the-scripts)) |
| `SHA256SUMS` | `shasum -a 256 -c SHA256SUMS` (macOS) or `sha256sum -c SHA256SUMS` (Linux): every line `OK` |

`<env>`: `xiao_esp32c3` or `supermini_esp32c3` (the NMEA builds: GPS port and LUA-only routes, Lua link), `xiao_esp32c3_crsf` or
`supermini_esp32c3_crsf` (the [CRSF route](crsf-bay.md)). The board must match: a XIAO image never goes onto a
SuperMini, nor the other way round. A release has a merged and an update image for all four, but app images
(`firmware-<env>.bin`) only for the two NMEA builds: the CRSF builds have no link, and the NMEA firmware refuses a
CRSF image.

Over USB:
- **First install (or to erase everything): `merged-<env>.bin` at 0x0, which erases saved networks and the portal
  password.** It is one image from 0x0 to the end of the app, and its gap after the partition table covers the
  settings area (NVS, 0x9000–0xDFFF) with blank flash: the portal's saved networks, the portal password and the
  Wi-Fi driver's stored credentials are gone. The next portal is an open first setup again (set a new portal
  password); add your networks again (a release image has no `secrets.h` networks). ✅ A release's
  `merged-xiao_esp32c3.bin` on a new XIAO (2026-12-14): it boots with no networks, BOOT opens the portal, and after
  a network is saved it syncs. 🟡 That it erases networks saved before, and that the update image keeps them, is
  checked offline only (`test/python/test_merge_bin.py`).
- **Update over USB, keeping settings: `update-<env>.bin` at 0xe000.** It holds the boot selection (`boot_app0`, at
  0xe000) and the app (at 0x10000) and starts after the settings area, so the saved networks and the portal password
  stay. It resets the boot selection, so the new firmware boots even after updates over the Lua link have moved the
  running firmware to the second app slot. A bare app image (`firmware-<env>.bin`) written at 0x10000 can "do
  nothing" for that reason ([troubleshooting](../README.md#troubleshooting)).

`pio run -t upload` and an [update over the Lua link](radio-tools.md#updating-the-firmware-from-the-radio) keep the settings too.

> ⚠️ **`update-<env>.bin` goes at 0xe000, never at 0x0.** Written at 0x0 it overwrites the bootloader and the board
> stops booting (the USB log shows only the chip's ROM repeating `invalid header: 0x00000001`; the SuperMini's blue
> LED stays dark), although the flasher reports success. Nothing is damaged: flash `merged-<env>.bin` at **0x0**
> (BOOT-button dance if the flasher doesn't connect) and it boots again, with the settings erased as above.

## Build and flash with PlatformIO

**XIAO: attach the U.FL antenna before the first USB power-up, flashing included** (the Wi-Fi transmitter must not
run into an open connector).

```sh
git clone https://github.com/nesquikm/edgetx-time-sync && cd edgetx-time-sync
pipx install platformio==6.2.0    # the version CI uses (or in a venv: python3 -m venv .venv && .venv/bin/pip install
                                  # platformio==6.2.0); or the VS Code PlatformIO extension
pio test -e native                # unit tests, run on your computer (needs clang or gcc with ASan/UBSan; not MSVC)
pio run -e xiao_esp32c3 -t upload        # Seeed XIAO ESP32C3
pio run -e supermini_esp32c3 -t upload   # ESP32-C3 SuperMini
pio device monitor                # USB log at 115200: Wi-Fi, NTP, the UTC time
```

If the upload doesn't start: hold **BOOT**, tap **RESET**, release **BOOT**, then upload again. `-t upload` writes the
bootloader, the partition table and `boot_app0` (at 0xe000) along with the app, each on its own, so like
`update-<env>.bin` it works on a board that was updated over the Lua link, and it leaves the settings area (saved
networks, portal password) alone.

## Without a toolchain (browser flasher)

1. Get the image for your board: `merged-<env>.bin` (e.g. `merged-supermini_esp32c3.bin`) for a first install, or
   `update-<env>.bin` to update a board and keep its settings ([which one](#download-a-release)). Take them from a
   [release](#download-a-release), from the GitHub Actions run of the commit you want (artifact *firmware*, which also
   holds the `firmware-<env>.bin` app images for [updates from the radio](radio-tools.md#updating-the-firmware-from-the-radio)), or
   build them yourself with `tools/merge_bin.sh <env>`. It refuses to run while a `secrets.h` exists in `include/`,
   `src/` or `lib/`, or if the firmware was built with credentials some other way (e.g. a `TSYNC_PORTAL_PASSWORD`
   `-D` flag), because the image would then contain them in plain text; move the file away first, or pass
   `--allow-secrets` for an image that only you will flash (`tools/merge_bin.sh --allow-secrets <env>`, which writes
   `merged-<env>-PRIVATE.bin`, `update-<env>-PRIVATE.bin` and `firmware-<env>-PRIVATE.bin`). The CI artifact only holds the NMEA builds
   (`xiao_esp32c3`, `supermini_esp32c3`); a [release](#download-a-release) has merged and update images for all four.
   For the [CRSF route](crsf-bay.md), take a release's images or build them yourself:
   `tools/merge_bin.sh xiao_esp32c3_crsf` or `tools/merge_bin.sh supermini_esp32c3_crsf` (it also writes a
   `firmware-*_crsf.bin` app image: that one isn't for USB, flash the merged or the update image).
2. Open Espressif's web flasher **https://espressif.github.io/esptool-js/** in Chrome or Edge. Connect the board
   (BOOT-button dance if needed). Flash the merged file at address **0x0** (erases the settings), or the update file
   at address **0xe000** (keeps them; **never at 0x0**).
3. Or from a terminal: `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin`, or to update keeping the
   settings `esptool.py --chip esp32c3 write_flash 0xe000 update-<env>.bin` (esptool v5 spells them
   `esptool --chip esp32c3 write-flash 0x0 merged-<env>.bin` and
   `esptool --chip esp32c3 write-flash 0xe000 update-<env>.bin`).

A locally built image is fine for flashing your own board. Maintainers: release images come from CI only; never
attach a locally built `.bin` to a GitHub release, because it embeds paths from the machine that built it and its
local build time. The release procedure, and how to recover from a failed release run, is in
[RELEASING.md](../RELEASING.md).

## Options

The main ones; all of them are in [`src/config.h`](../src/config.h) (also the NMEA and link baud rates, the NMEA task's
priority, the CRSF settings, the portal's SSID and the BOOT-button window), overridable with `-D` flags in
`platformio.ini`:

| Option | Default | Meaning |
|---|---|---|
| `TSYNC_WIFI_TX_POWER` | `WIFI_POWER_8_5dBm` | Wi-Fi TX power. Lower = less RF near the ELRS module and smaller current peaks |
| `TSYNC_MAX_ATTEMPTS` / `TSYNC_RETRY_INTERVAL_S` | 2 / 30 | Sync attempts per power-up, and the pause between them. A late retry (below) comes on top, with one attempt |
| `TSYNC_WIFI_WINDOW_S` | 150 | Hard limit: Wi-Fi is forced off this long after start-up (~3 s after power-up) or after a re-sync starts. A late retry has its own, `TSYNC_LATE_RETRY_CAP_S` |
| `TSYNC_RESYNC_HOURS` | 0 (never) | Periodic re-sync while powered. ⚠️ Switches Wi-Fi on at random moments, possibly mid-flight |
| `TSYNC_LATE_RETRY` | 0 (off) | Late retry: 1 = after the power-up attempts gave up, one more every `TSYNC_LATE_RETRY_MIN` minutes until the first sync. ⚠️ A retry can switch Wi-Fi on in flight; a small telemetry loss is possible. This and the next two are only the defaults: the [setup portal](wifi-setup.md#late-retry) and the Lua link change them without a rebuild |
| `TSYNC_LATE_RETRY_MIN` | 30 | Minutes from giving up to the next late retry (5..240) |
| `TSYNC_LATE_RETRY_CAP_S` | 90 | Hard cap: Wi-Fi is forced off this long after a late retry starts (30..150), plus up to ~10 s for a scan still running |
| `TSYNC_NMEA_PERIOD_MS` | 100 | Sentence pair interval. The line must never be silent for ~200 ms ([why](../README.md#what-the-edgetx-source-taught-us)); a pair takes ~82 ms |
| `TSYNC_TX_PIN` | 21 | NMEA output pin of the two-connector install (and the CRSF builds' bay pin) |
| `TSYNC_LED_PIN` | 8 on SuperMini, none on XIAO | Status LED (the XIAO has no user LED) |
| `TSYNC_NTP_SERVER_1..3` | time.cloudflare.com, time.google.com, pool.ntp.org | NTP servers, all looked up at once; the first asked at once, the second from 1.333 s and the third from 2.667 s, then one request every 0.667 s (each address at most every 2 s) until one answers ([how](lua-link.md#5-firmware-behaviour); pool.ntp.org was first in v0.1.0) |
| `TSYNC_NTP_TIMEOUT_S` | 30 | How long a connected attempt waits for an NTP answer (10..120) |
| `TSYNC_WIFI_JOIN_TIMEOUT_S` / `TSYNC_WIFI_CONNECT_TIMEOUT_S` | 10 / 30 | Time to join one network, and all networks of one attempt together (after the scan) |
| `TSYNC_WIFI_MIN_RSSI` | −85 | Networks heard weaker than this (dBm) are skipped; −127 = no limit. With the TX power cap, the access point hears us ~11 dB weaker than we hear it |
| `TSYNC_PORTAL_TIMEOUT_S` | 300 | The setup portal closes this long after the last page load, and at the latest twice this long after it opened (10..3600) |
| `TSYNC_PORTAL_POWER_CYCLES` | 3 | Quick power-ups in a row that open the setup portal ([how](wifi-setup.md#opening-the-portal)) |
| `TSYNC_PORTAL_PASSWORD` | (set in the portal) | WPA2 password for the portal, 8–63 characters, compiled in. Without it, the first portal session sets one |
| `TSYNC_BOOT_WIPE_HOLD_MS` | 10000 | How long BOOT must be held for the portal-password reset |
| `TSYNC_LUA_LINK` | 1 (0 in CRSF builds) | The Lua link (the radio tools and the LUA-only route). 0 compiles it out (such an image is marked `NOLINK`, and the radio won't install it over the link: it would lose the link) |
| `TSYNC_LINK_AUTO_NMEA` / `TSYNC_LINK_AUTO_HOLD_S` | 1 (0 in CRSF builds) / 90 | One-connector auto mode: the link's TX pin (GPIO6) carries NMEA from power-up until a valid link request, and again after this many seconds without one (66..3600) ([details](lua-link.md#11-auto-mode-nmea-on-the-links-tx-pin-until-a-link-client-talks)) |
| `TSYNC_LINK_RX_PIN` / `TSYNC_LINK_TX_PIN` | 20 / 6 | Lua link pins (UART0 through the GPIO matrix; [electrical.md §1.9](electrical.md#19-pins-on-the-esp32) explains the choice) |
| `TSYNC_FW_VERSION` | "0.3.0" | Reported to the radio's tool and stamped into the image descriptor (plus "+<commit>" when built from git, and "-dirty" if the work tree had uncommitted changes). A release tag `vX.Y.Z` must equal it |
| `TSYNC_UPDATE_TRIAL_S` | 300 | A firmware installed over the Lua link rolls back unless a link request confirms it within this many seconds (60..3600) |

**Status LED (SuperMini):** flicker for 3 s after power-up = "press BOOT now for the portal" (skipped when quick
power-ups open the portal, and after a software restart: an update's `UAPPLY` or the portal's end); steady while BOOT is held, then a second of fast flashing = portal password and networks
erased; fast blink = connecting / NTP, or a scan for the radio's tool; slow blink = setup portal; a short blip every 3 s =
synced; a double blip every 3 s = not synced (no network, gave up, waiting for a [late retry](wifi-setup.md#late-retry), or the 30 s pause before the second attempt).

**Power:** Wi-Fi is on only for the few seconds a sync takes, then off (after a failed power-up sync, with the late
retry on, again for each retry). The ESP32 can't deep-sleep afterwards,
because the radio needs the steady NMEA stream to keep its GPS port locked and to re-check its clock every minute.
With the radio off, the ESP32 should be unpowered anyway (🟡 to be confirmed by the "radio off" and "off but
charging" measurements of [the measuring procedure](electrical.md#2-measure-before-you-plug-in)).

## Checking the DNS override

`lib/DNSServer` has the same name, class and API as the arduino-esp32 framework's DNSServer library, and
PlatformIO's library finder looks in the project's `lib/` before the framework's libraries, so WiFiManager's
`#include <DNSServer.h>` resolves to it. `pio run -v -e <env> -t compiledb` prints the dependency graph, with
`DNSServer @ 1.0.0` from `lib/DNSServer` under WiFiManager (it also writes a git-ignored `compile_commands.json`; a
plain `pio run -v` fails at the image step with this platform version). Three checks keep it that way:
`src/main.cpp` fails to compile if `<DNSServer.h>` is any other header; after a build,
`tools/check_dns_override.sh <env>...` fails if any build dependency file mentions the framework's DNSServer, if
WiFiManager wasn't compiled against `lib/DNSServer/src/DNSServer.h`, or if the firmware contains any `DNSServer::`
function that `lib/DNSServer` doesn't declare (it reads `.pio/build`, or `$PLATFORMIO_BUILD_DIR` if set); and CI runs that script for all four environments. The parser itself is
`lib/tsync_core/src/captive_dns.*`, unit-tested and fuzzed under AddressSanitizer/UBSan in `test/test_dns`.

## WiFiManager's strings

WiFiManager ends the portal pages it draws itself (the menu, *Configure WiFi*) with a status line about the network
the Wi-Fi driver holds. This firmware keeps its own network list and the driver holds none, so the line always
read *No AP set*. `platformio.ini` sets WiFiManager's `WM_STRINGS_FILE` to `include/tsync_wm_strings_en.h`: a copy
of the pinned version's `wm_strings_en.h` with that line's three variants (`HTTP_STATUS_ON`, `HTTP_STATUS_OFF`,
`HTTP_STATUS_NONE`) empty; its header says why. When the WiFiManager pin changes, the copy must be made again:
`src/main.cpp` fails to compile if WiFiManager doesn't use the copy or the copy names a version other than the
audited one, and after a build `tools/check_wm_strings.py --firmware <env>...` fails if the copy differs from any
WiFiManager in `.pio/libdeps` in any other line, isn't from the pinned version, or if a built image still contains
a status line or lacks WiFiManager's menu. CI runs it for all four environments. After editing the copy, build from
clean (`pio run -t clean`): PlatformIO's dependency scanner doesn't follow the `WM_STRINGS_FILE` macro, so an
incremental build keeps the old strings and skips the version check.
