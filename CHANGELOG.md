# Changelog

What changed between releases. Every release's files and how to install them are on its
[release page](https://github.com/nesquikm/edgetx-time-sync/releases).

## 0.3.0

Changes since v0.2.3: an optional late retry, for when the sync after power-up failed. It is **off by default**; without
it the ESP32 behaves as before. 🟡 Tested in software only, not yet on hardware.

### Firmware

- **Late retry.** After the attempts at power-up gave up, the ESP32 can try again by itself every 5 to 240 minutes (30
  by default) until the first successful sync, one attempt at a time, each with a hard cap of 30 to 150 seconds (90 by
  default) after which Wi-Fi is forced off (plus up to ~10 s for a scan still running). **A retry can switch Wi-Fi on
  in flight; a small telemetry loss is possible.** The settings survive a restart; *Wipe* and the BOOT 10 s reset set
  them back to the defaults.
- The setup portal has a **Late retry** page for these settings.
- The setup portal's menu shows the firmware version and the board, as the radio tool does.
- Lua link: `RETRY` reads them, `RETRYSET` changes them. `TIME` says "still trying" while a late retry is scheduled,
  so the LUA-only route's script keeps asking every 20 s and needs no change. `DIAG` counts one attempt at most for a
  late retry.
- Build options `TSYNC_LATE_RETRY`, `TSYNC_LATE_RETRY_MIN` and `TSYNC_LATE_RETRY_CAP_S` set the defaults.

### Radio scripts

- Both tools have a **Late retry** page and say on *Status* when one is on after the ESP32 gave up. With an older
  firmware the page says to update it.
- The colour tool says what each button on its first page does, and which ones switch Wi-Fi on. The buttons are in a
  new order, with *Wipe* last. The *Networks* page explains the order and the two ways to add a network.
- The monochrome tool has a **Help** page that explains its menu, and its menu shows the position (`1/8`).
- **An update of the scripts now takes effect by itself.** The files in the Lua zip carry the release's date. Before,
  they were all dated 1980, and EdgeTX, which compares dates, could go on running its compiled copies (`*.luac`) of the
  old scripts. If a tool still looks old after an update, delete the `*.luac` files.

### Tools

- `tools/lua_link.py`: `retry` and `retry-set on|off [--every MIN] [--cap S]`.
- `tools/lua_bench.py screens`: `late` and `mono-late` run the *Late retry* pages; the emulator keeps the settings.

### Documentation

- What the late retry does and its risk; "Wi-Fi is off after about 3 minutes" now says that it holds with the defaults.

## 0.2.3

Changes since v0.2.2: the radio tool's Test page no longer shows false errors on the recommended TX16S MK3 install.
The firmware is unchanged apart from its version number; updating it is optional.

### Radio scripts

- On a radio with GPS mode (the TX16S MK3) and one connector on the GPS port route, switched to LUA for the tool,
  the Test page showed, in red, that no Global Function runs `tsync` and that the model has no *Date* sensor: both
  are needed only on the LUA-only route. With a LUA port, no GPS port and GPS mode on the radio, the page now leads
  with the one-connector route in the normal colour (set the port back to GPS after this tool; nothing else is
  needed) and shows those two in grey as *only needed for the LUA-only route*. *Adjust RTC* OFF is still a warning,
  on every route. On a radio without GPS mode they stay errors, as before.
- *What to check* says the same first and no longer marks those two items ✗ on such a radio; the monochrome tool's
  *Setup check* shows them as `--` instead of `!!`, and its *Test clock* names both routes.

### Documentation

- Radio tools: when the LUA-only route's checks are errors and when they are only notes.

## 0.2.2

Changes since v0.2.1: three small changes in the setup portal, found on an iPad. The radio scripts are unchanged.

### Firmware

- Every setup-portal page you reach from the menu, except *Exit*, has a **Back** button to the menu: *Saved
  networks* (both with and without a setup password), *Configure WiFi* and the *Trying to join* page had none. The
  sign-in window that iPhones and iPads open for the portal has no browser Back button, so they were dead ends there.
- The setup portal's menu and *Configure WiFi* pages no longer end in a misleading **No AP set** (a WiFiManager status
  line about a network this firmware never keeps in the Wi-Fi driver).
- The menu says that *Configure WiFi* scans for networks first, so its page can take a few seconds (up to ~10 s with
  many networks around) to appear.

### Documentation

- Wi-Fi setup: the Back button on every portal page, and why.

## 0.2.1

Changes since v0.2.0: small fixes and corrections, no new features. The radio scripts are unchanged; updating the
firmware is optional.

### Firmware

- The Wi-Fi transmit power cap is checked once after each step that can change it (Wi-Fi's start, the access
  point's start, a join) instead of every 250 ms, and the setup portal logs the driver's max TX power at start.
- The setup portal's DNS server always releases its socket buffer when it stops, also after a start that failed.
- The build pins the Arduino core (2.0.17) and esptool (4.5.1) exactly; the pin by itself doesn't change the build.

### Host tools

- `lua_link.py` into a closed pipe (`status | true`, `monitor | head`) exits with 141 and no traceback (it said
  "Exception ignored ... BrokenPipeError" and exited 120, or 1 while printing).
- `lua_link.py monitor` into a pipe or file writes each line at once instead of in blocks.
- `lua_link.py update`: a Ctrl-C while aborting a refused install no longer prints the trial advice (nothing was on
  trial).
- `tools/check_dns_override.sh` matches the project's own `lib/DNSServer` header exactly, and reads Windows paths.

### Documentation

- CRSF bay: a joined, cut-short reply can pass the 8-bit CRC (about 1 in 256) and carry a wrong time; what limits
  it is spelled out (it used to say a wrong time never happens). New: a **0.5 A polyfuse in the bay's VBAT lead**.
- Electrical: **GND and 5V swapped** at the connector added to the swaps that cause damage; the XC6802 charge-current
  formula now cites its datasheet page.
- First power-up: Wi-Fi runs from ~3 s to ~13 s after power-up (it said ~3–10 s); start the meter's MIN-hold
  right after switching the power on and keep it for about 30 s.

## 0.2.0

Changes since v0.1.0 (2026-12-13). Firmware, radio scripts and documentation; tested on the bench (ESP32-C3 on USB,
a Flipper Zero as the radio's port, an ESP32 emulator, EdgeTX v2.12.6's own simulator builds), not yet in a radio.

**Update both**: the firmware (over USB, or from a colour radio with the tool) and the radio's scripts (the zip).
The new tool works with v0.1.0 firmware and says what that firmware can't do; `tsync.lua` and the monochrome tool
need this firmware.

### Radios and routes

- **Not just the TX16S MK3 any more.** The project is now *edgetx-time-sync*, and the docs cover every EdgeTX radio:
  [radios.md](docs/radios.md) says which route works where, where the port is and how to power the ESP32;
  [install.md](docs/install.md) is the general install, [install-tx16s-mk3.md](docs/install-tx16s-mk3.md) the
  worked example.
- **The LUA-only route**, for radios with no GPS mode (Boxer, Pocket, Zorro, GX12, TX12 MK2 and others): a background
  script, `SCRIPTS/FUNCTIONS/tsync.lua`, asks the ESP32 for the time over an AUX port in LUA mode and sets the radio's
  clock through a *Date* sensor ([lua-only-route.md](docs/lua-only-route.md)).
- **One connector serves both AUX routes (auto mode).** The ESP32 sends NMEA on its link pin (GPIO6) from power-up
  until a Lua script talks to it, answers the script from then on, and goes back to NMEA 90 s after the last request
  (`TSYNC_LINK_AUTO_HOLD_S`). The same 4 wires work with the port in GPS or LUA mode.
- **TX16S MK3: one connector on UART5 (AUX1), no diode**, is now the recommended install; USART3 (AUX2) is only the
  second connector of the two-connector alternative (it disappears in Bluetooth builds).

### Firmware

- **New link commands:** `TIME` (the ESP32's clock, read as the reply goes out, for `tsync.lua` and the tool's clock
  test) and
  `RXWIN` (replies paced in pieces for radios whose serial receive buffer holds 31 bytes) (§4 of
  [lua-link.md](docs/lua-link.md)).
- **Its own NTP client.** All three servers are looked up at once and first asked 1.333 s apart, then one
  request goes out every 0.667 s (each address at most every 2 s, ntpd's rate-limit guard time, also when two names
  share an address), and the first valid reply read within 1 s sets the clock (corrected for the round trip). lwIP's SNTP client, used
  before, waited a random 0–5 s and then 15 s per server: one lost reply cost 15 s, two the whole 30 s attempt.
  Server order: `time.cloudflare.com`, `time.google.com`, `pool.ntp.org` (`pool.ntp.org` was first). `STATUS` names
  the server that really answered (v0.1.0 could name another), and the USB log says what each server did when an
  answer was slow or none came, with when each request went out. A reply from an address two server names share is
  credited to the name whose request it answers (it was also counted as a bad reply against the other name).
- **The Wi-Fi setup access point is now `TimeSync-Setup`** (v0.1.0: `TX16S-TimeSync`).
- **Firmware updates over the link:** a new firmware's first boot waits for the radio's confirming request before
  it starts Wi-Fi (2 s at most), with Wi-Fi off, so the confirmation's flash write never meets a join; the tool's
  first `HELLO` after the restart goes 0.2 s after `UAPPLY`'s `OK`. The USB log line says whether Wi-Fi was off.
- **Link robustness:** a reply whose pin hand-over is slow is held, not dropped; a backlog of identical requests
  queued during a silence (a sync attempt's scan, ~7 s; the boot, 3+ s at power-up) gets one reply, and copies of a
  held reply's request get none of their own; link scans may take up to 12 s (the Arduino core's 6 s limit reported
  every scan on the bench as failed).
- **Faster after a software restart:** after `UAPPLY`, a rollback or the portal's end the ESP32 skips the 3 s
  BOOT-button window (nobody can time a press to those), so the first link reply after an update comes ~3 s sooner.
  Power-up, the RESET button and crashes still wait for it.
- **A list change after a give-up syncs at once:** adding or changing a network once the ESP32 has given up for this
  power-up (`GAVEUP`) opens a new sync window, as it already did for the first network added to an empty list.
- **Trial boot backstops:** a new firmware whose `loop()` hangs without crashing is still rolled back (a timer
  restarts the ESP32 30 s after the 5-minute deadline). On a board where the IDF sees nothing to roll back to (its
  otadata was erased and only `firmware.bin` flashed), the unconfirmed firmware now restarts at the deadline, so the
  bootloader falls back to the previous image in `ota_0`; v0.1.0 confirmed it, and a firmware with a dead link stayed.
- A `UDATA` answered `ER ARGS` no longer keeps an update session alive (only a well-formed chunk does, as
  [lua-link.md](docs/lua-link.md) §7.2 says). The NTP lookups start even while the UDP socket can't be opened yet,
  and a late DNS answer from an earlier lookup can no longer overwrite a newer one.
- **DIAG wording:** a join whose handshake timed out (Wi-Fi driver reasons 15 and 204) now reads "didn't finish the
  login in time: weak signal, or a wrong password?" in the tool and "handshake timed out" in the USB log; only a
  refused handshake (14, 23, 202) says "wrong password?" (before, all five did).
- **The NMEA task runs above the Wi-Fi task** (priority 24, was 3), so a join can't hold the stream off long enough
  for EdgeTX to switch its GPS baud rate; the USB log reports each attempt's longest NMEA pause.
- The USB log no longer leaves a line stuck in the ESP32 until the next one.
- **Fixed: with the ESP32 on a computer's USB and its serial port closed, the firmware could stop for good** (Lua
  link, sync, setup portal, until the port was opened again, which resets it): once about 256 bytes of log had piled
  up with nobody reading, the next log line waited forever. A line now waits at most ~2 ms, then the log drops its
  oldest lines until the computer reads again; the USB TX ring is 2 KB (was 256 B), so a long line isn't cut while
  a terminal reads. The mechanism is in v0.1.0 too (not reproduced there). Not in a
  radio: there the USB port has no host.

### Radio tool

- **Monochrome radios get a tool too** (`mono.lua` and its pages): status, sync now, the clock test, networks,
  the setup portal and a setup check. Firmware updates stay on colour radios.
- **Colour screens of every size**, not just 800 × 480, and AUX ports other than AUX2.
- **Patience:** a request without a reply counts as "busy" for 15 s before the tool says *No answer*; the copy it
  re-sends into a silence is not one of its 3 tries; a reply that arrives damaged three times says *Garbled reply*,
  not *No answer*.
- **The auto mode's lone LF is not a reply.** All the clients (`mono.lua`, `link.lua`, `tsync.lua`,
  `tools/lua_link.py`) wait up to 200 ms after it for the reply instead of re-sending: the monochrome tool opened at
  power-up took it for damaged bytes and re-sent `RXWIN` into the firmware's 100 ms settle wait, and the two replies
  overran its 31-byte buffer (bench, 10 of 16 power-ups; one try lost, no wrong data).
- *Test* and *What to check* cover the LUA-only route (the Global Function, the *Date* sensor, *Adjust RTC*) and say
  when the firmware is too old for it. They look for the *Date* sensor in every slot the radio has (75 on STM32H7
  radios such as the TX16S MK3, 60 on the other colour radios), not just the first 60.

### Documentation

- The Quick start says how to open the setup portal (it never opens by itself: BOOT within 3 s of plugging in USB,
  or the tool's *Open setup portal*).
- The optional power Schottky in the 5V wire "for plugging USB in while wired" is gone from the parts list and the
  install guides: it doesn't stop the ESP32's TX driving an unpowered radio. The rule is simply never USB while wired.
- The TX16S MK3 needs AUX1's *Port power* switched ON once (it is off on a fresh radio setup); 12 EdgeTX targets
  compile GPS mode, 11 of them with a free GPS port (the X12S's goes to its built-in GPS); the Wi-Fi-on worst case
  with one attempt is ~75 s (a scan can take up to 10 s).

### Tools and tests

- `tools/lua_bench.py` runs the radio's real Lua tool and update against an ESP32 or `test/hw/esp32_emu.cpp`;
  `test/edgetx/` runs `tsync.lua` and the update inside EdgeTX's own test build.
- `tools/lua_link.py` speaks `TIME` and `RXWIN`, and counts its re-sends the way the radio tool does.
- Releases list their changes here: `tools/package_release.sh` refuses a version without a section in this file.

## 0.1.0

The first release (2026-12-13), as *tx16s-mk3-time-sync*: the GPS port route for the RadioMaster TX16S MK3 (NMEA on
UART5/AUX1, the optional Lua link on AUX2), the experimental CRSF bay route, the Wi-Fi setup portal
(`TX16S-TimeSync`), the colour radio tool and firmware updates from the radio over the Lua link.
