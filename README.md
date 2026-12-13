# tx16s-mk3-time-sync

**An ESP32 that gets the time from NTP over Wi-Fi and sets the clock of a RadioMaster TX16S MK3 running EdgeTX
2.12.x.** It sits inside the radio, plugs into a spare internal serial header and pretends to be a GPS receiver.
EdgeTX then corrects its own real-time clock, exactly as it would from a real GPS.

> ⚠️ **Project status: designed from the EdgeTX source code and datasheets, unit-tested, builds for both
> boards. It has NOT yet been tested inside a radio.** Pin orders come from the silkscreen reported on V1.4.4
> boards and must be measured.
> See [docs/electrical.md](docs/electrical.md#measure-before-you-plug-in). Reports from people who try it are very
> welcome.

## Why

The TX16S MK3's real-time clock drifts. One owner measured **+289 ppm ≈ +25 s per day** with the radio powered off
([EdgeTX #7759](https://github.com/EdgeTX/edgetx/issues/7759)). The clock stamps your flight logs and is shown in
the top bar. EdgeTX 2.12 has no network time, but it **can** set its clock from a GPS. So we give it a "GPS" that
knows the time from the internet.

EdgeTX v3.0 adds automatic drift learning ([PR #7763](https://github.com/EdgeTX/edgetx/pull/7763)). It is not in 2.12.x,
and 3.0 is only out as a release candidate (v3.0.0-rc1) so far. Syncs from this device go through the same
`rtcAdjust()` → `rtcSetTime()` path, so 3.0 can learn from them, but only on a radio that drifts **less than
200 ppm**. 3.0 still sets the clock on every correction, but it doesn't learn from one that implies more ("clock
assumed moved on purpose", `RTC_CALIB_MAX_PPM`), or that comes less than a day after the previous one
(`RTC_CALIB_MIN_ELAPSED`). The +289 ppm radio from #7759 is over that cap, so 3.0 would learn nothing from it; this
device keeps such a radio right anyway (🟡 from reading the v3.0.0-rc1 `rtc.cpp`, untested).

## How it works

```
 Wi-Fi ──► ESP32-C3 ──NTP──► UTC ──► NMEA $GPGGA + $GPRMC, 10×/s, 9600 baud ──► radio AUX port (mode: GPS)
                                                                         EdgeTX: "Adjust RTC" ──► RTC set
```

1. At power-up the ESP32 starts sending NMEA straight away: GGA with **fix quality 0**, so the radio never shows a
   fake position, and RMC with status **V** (invalid).
2. It joins a known Wi-Fi network at **8.5 dBm** transmit power and asks NTP for the time. It then **switches Wi-Fi
   off**. That normally takes a few seconds.
3. From then on, RMC carries status **A** and the current UTC time from the ESP32's own clock.
4. EdgeTX, with *Adjust RTC* on, calls `rtcAdjust()` on each valid RMC. That function checks at most once a minute
   and only corrects the clock if it is **more than 20 s off**. It adds your *Time zone* setting.

**Optional: manage it from the radio.** With three more wires to the radio's AUX2 header, the **TimeSync** Lua tool
(*SYS → Apps*; *Tools* in EdgeTX 3.x) shows the sync status and the network in use, edits the saved networks (add
from a scan or by name, reorder, forget), sets or clears the portal password, opens the setup portal, syncs now, wipes
the settings, or installs a new ESP32 firmware from the SD card
([details](#optional-manage-it-from-the-radio-lua-link)). Without those wires everything works as described here.

### Things the EdgeTX source taught us (v2.12.6)

| Behaviour | Consequence for this design | Source |
|---|---|---|
| The GPS port starts at 9600 baud and auto-detects. It **switches to the next baud rate whenever ~200 ms pass without a byte**, locked or not, and it only locks onto NMEA after 2 s of GGA frames arriving less than 0.5 s apart | We send a **GGA+RMC pair every 100 ms** (10 Hz, 79 bytes ≈ 82 ms of line time) from a dedicated task, so the line is never silent for long. A 1 Hz stream would keep losing the baud rate | [`gps.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps.cpp) `gpsWakeup`, `autodetectProtocol` |
| Only **GGA** counts as a valid frame for the lock. **RMC** with status `A` triggers `rtcAdjust()` | Always GGA first, then RMC | [`gps_nmea.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps_nmea.cpp) |
| NMEA has a **2-digit year**; EdgeTX adds 2000 | An ESP32 that hasn't synced reads 1970, which would become **2070**. We send status `V` until NTP has synced and the year is 2024–2099 | `gps_nmea.cpp`, `rtc.cpp` |
| `rtcAdjust()` does nothing in the **first ~60 s** after the radio boots, then checks at most **once per 60 s**, and only corrects errors **> 20 s** | The clock is right (to within 20 s) about 1–2 minutes after power-on | [`rtc.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/rtc.cpp) `rtcAdjust` |
| It skips the minutes **00:00 and 23:59** (UTC) but still uses up its 60 s window | We send `V` during those two minutes | `rtc.cpp` |
| The checksum must be **uppercase** hex | Uppercase it is | `gps_nmea.cpp` |
| A CLI `set rtc` is only offered on USB, not on the AUX ports | That's why we pose as a GPS | [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp) `isSerialModeAvailable` |

## Bill of materials

| Part | Notes |
|---|---|
| **Seeed XIAO ESP32C3** *or* **ESP32-C3 SuperMini** | XIAO: well documented, 1 A LDO behind a 500 mA polyfuse, external U.FL antenna (included): **attach the U.FL antenna before the first USB power-up, flashing included**. SuperMini: tiny and cheap with a PCB antenna. **Get one with the ME6211 regulator** (about 500 mA, typical), not a 200 mA XC6206 clone. Community lore for telling them apart: a 5-pin chip marked `65..` is the ME6211, a 3-pin one marked `662x` (often `662K`; the last character varies) the XC6206. |
| **JST-GH 1.25 mm 4-pin pigtail** (single-ended, "GHR" cable housing) | For the radio's UART5 header. Wire colours are arbitrary: map them with a meter. |
| **1 kΩ resistor** (any small one: ¼ W through-hole or 0805) | **Required, one per ESP32**, whichever route you build (two if you build one of each). It goes in series with GPIO21, soldered at the ESP32 end under heat-shrink. It current-limits wiring mistakes. See [electrical §1.3](docs/electrical.md#13-logic-levels-both-directions). |
| *(Lua link only)* a **JST-GH 5-pin pigtail** (the AUX2 header has five pins: GND, 5V, RX, TX, CS), **two more 1 kΩ** resistors and a **small-signal Schottky diode**: BAT43, BAT85 or 1N5711 (DO-35), or a plain BAT54 (SOT-23; not BAT54A/C/S) | For the optional AUX2 link. The diode is **required** there, and must be a small-signal type: it stops the radio's TX from powering the ESP32 while AUX1 is off, and a power Schottky (1N5817, SS14) is too slow at 115200 baud. One 1 kΩ goes in each signal wire; the one in front of the diode limits the current if the diode is ever bridged or fitted backwards. See [electrical §3.4](docs/electrical.md#34-back-feeding-through-the-radios-tx-and-why-a-diode). |
| Schottky diode, e.g. 1N5817 / SS14 (optional) | Lets you plug USB into the ESP32 without back-feeding the radio. See [electrical §1.5](docs/electrical.md#15-back-feeding-never-usb-and-the-radio-at-the-same-time). |
| 22–47 µF / ≥ 10 V capacitor (optional, last resort) | Across 5V/GND at the ESP32, only if you see brownout resets. Use an **aluminium electrolytic** (or polymer) and **mind its polarity**: its series resistance damps the ringing that a hard-switched supply at the end of a long wire can cause. **Never a solid tantalum** on this hot-switched rail (an inrush surge can make it fail short: ✅ KYOCERA AVX, [electrical §1.4](docs/electrical.md#14-power-supply-regulator-current)). A ceramic only with about 1 Ω in series (🟡 [electrical §1.4](docs/electrical.md#14-power-supply-regulator-current)). Keep it small: it sits on a GPIO-switched rail. With the diode fitted it also lands on USB VBUS when USB is plugged in, which expects at most 10 µF: one more reason to unplug the ESP32 from the radio before plugging in USB. |
| Heat-shrink, **Kapton tape**, double-sided **foam tape**, a small zip tie | Mounting and insulation. No 3D printing needed. |
| Multimeter | **Required.** You must identify the pins. |
| *(back-bay route only)* 5 V buck converter | Plus the 1 kΩ resistor above. See [docs/crsf-bay.md](docs/crsf-bay.md). |

## Wiring

![Wiring schematic](docs/schematic.svg)

```
 TX16S MK3 UART5 header (AUX1)            ESP32-C3 (XIAO or SuperMini)
 silkscreen order reported on V1.4.4 boards — MEASURE YOURS

   GND  ─────────────────────────────────  GND
   5V   ──────►|──────────────────────────  5V   (diode optional, see below)
   RX   ◄──────────────────────[ 1 kΩ ]──  GPIO21  (labelled TX, or D6 on the XIAO)
   TX       (leave unconnected)                    resistor at the ESP32 end, under heat-shrink
```

- The labels on the header are from the **radio's** point of view: the ESP32 **TX** goes to the header **RX**.
- 3.3 V logic into the STM32 is fine: ESP32 V<sub>OH</sub> ≥ 2.64 V against STM32 V<sub>IH</sub> ≥ 2.31 V.
  Treat the header as **3.3 V only**; under each non-USB serial port EdgeTX itself warns *"Warning: Do not exceed
  3.3V on TX/RX pins!"*. Details and sources: [docs/electrical.md](docs/electrical.md).
- The **1 kΩ series resistor** costs nothing at 9600 baud and limits the current if a wire ends up in the wrong
  place, or if one side is powered and the other is not
  ([electrical §1.3](docs/electrical.md#13-logic-levels-both-directions)).
- **The ESP32's 5V pad is wired straight to its USB VBUS.** Never plug USB into the ESP32 while it is connected to the
  radio, unless you fitted the Schottky diode.
- **AUX1 needs no wire back from the radio**: GPS mode only listens. Leave the header's **TX** unconnected: it idles
  high and would back-power the ESP32 whenever AUX1's power is off, which breaks the power-toggle portal trick
  ([electrical §1.3](docs/electrical.md#13-logic-levels-both-directions)).
- NMEA goes to **AUX1**; AUX2 is kept for the optional Lua link (below).

### Optional: the Lua link on AUX2

![Lua link wiring](docs/schematic-lua-link.svg)

```
 TX16S MK3 AUX2 header (USART3)            ESP32-C3 (the same board, powered from AUX1)
 5-pin JST-GH; pin order: two sources disagree — MEASURE YOURS

   GND  ─────────────────────────────────  GND
   5V       NOT CONNECTED (cut short, insulate)
   CS       NOT CONNECTED (cut short, insulate)
   RX   ◄──────────────────────[ 1 kΩ ]──  GPIO6   (XIAO D4, SuperMini 6)
   TX   ──────────────[ 1 kΩ ]──────|◄───  GPIO20  (XIAO D7, SuperMini 20/RX)
                 1 kΩ, then a small-signal Schottky (BAT43 / BAT85 / 1N5711 / BAT54),
                 band towards the radio
```

- **Never AUX2's 5V**: the ESP32 already has its power from AUX1. The fifth pin, **CS**, stays unconnected too.
- **The diode is required.** The radio's TX idles at 3.3 V even while AUX1's power (and so the ESP32) is off. Wired
  directly, or through a resistor, it would keep the ESP32 half-powered through GPIO20 (≈ 0.3–3 mA through
  10 kΩ–1 kΩ, tens of mA through a plain wire), and the power-toggle trick would stop counting power-ups. Through the
  diode the radio can only pull GPIO20 low; the ESP32's own pull-up makes the high level, and at most 0.5 µA (BAT43,
  1N5711) or 2 µA (BAT85, BAT54) leaks back at 25 °C, a few µA at 50 °C. A small-signal type is needed: its ~7 pF
  lets the line rise in ~0.6 µs, 7 % of a 115200-baud bit, where a 1N5817 (125 pF) would take most of one.
- **The 1 kΩ in front of the diode** is the seat belt: should the diode ever be bridged or fitted backwards, it keeps
  the back-feed to ~2.7 mA instead of tens of mA from the radio's pin. It lifts the low level by at most 0.16 V
  (worst case ≤ 0.66 V with a 1N5711, ≤ 0.58 V with a BAT43, against the ESP32's 0.825 V limit). Numbers and
  sources: [electrical §3](docs/electrical.md#3-optional-lua-link-on-aux2).
- All three parts go at the ESP32 end, under heat-shrink. **Test the diode** with the meter before the heat-shrink
  goes on ([electrical §3.6](docs/electrical.md#36-the-portal-trick-and-measuring-it)).
- Without these wires the firmware behaves exactly as before: GPIO20 has a pull-up, and the ESP32 never sends on
  GPIO6 unless asked by a valid request.

| | Verified | Inferred / unknown: **measure** |
|---|---|---|
| UART5 = AUX1, TX PB6 / RX PB5, power-switch GPIO PB7 | ✅ EdgeTX source | that PB7 really switches the header's 5V pin: 🟡 measure |
| USART3 = AUX2, TX PB10 / RX PB11, power-switch GPIO PC13 | ✅ EdgeTX source | that PC13 really switches the header's 5V pin: 🟡 measure |
| UART5 silkscreen `GND, 5V, RX, TX` | | 🟡 reported on V1.4.4 boards |
| AUX2 TX idles high in LUA mode, whatever its *Port power* says | ✅ EdgeTX source (UART pins, no pulls) | |
| USART3 header: 5 pins, GND, 5V, RX, TX, CS ([PR #7056](https://github.com/EdgeTX/edgetx/pull/7056)) | | ❓ pin order: two sources disagree; CS is probably the Bluetooth enable line PE6 (🟡) |
| Connector JST-GH, 1.25 mm pitch | | 🟡 named by an EdgeTX dev, not calipered |
| Header 5 V current budget | | ❓ unknown |
| Header 5 V really follows the port's *Port power* setting | | 🟡 measure (needed for the portal trick) |
| Header 5 V is off while the radio is off (also while it charges on USB-C) | | 🟡 measure |

## Radio settings (EdgeTX 2.12, colour UI)

1. **SYS → Hardware**, *Serial port* section: set **AUX1** to **`GPS`** and switch its **Port power** toggle **ON**
   (it is off on a fresh EdgeTX setup; per the EdgeTX source it switches the header's 5 V, which you confirm with the
   meter). The warning under the port
   ("Warning: Do not exceed 3.3V on TX/RX pins!") is satisfied: the ESP32 drives 3.3 V.
2. **SYS → Radio Settings → GPS** sub-page (the *Radio Settings* tab, also the *Radio Settings* tile of the quick
   menu; the GPS sub-page's header then reads *Radio Setup / GPS*):
   - **Time zone**: your offset from UTC. The ESP32 always sends UTC; the radio applies this offset. EdgeTX has no
     automatic daylight-saving switching, so change it yourself twice a year if your region uses DST.
   - **Adjust RTC: ON**.
3. Power-cycle the radio. After about 1–2 minutes the clock is right (within 20 s).
4. *(Lua link only)* **SYS → Hardware**: set **AUX2** to **`LUA`** and leave its *Port power* **OFF** (nothing uses
   it). Only one port can be in LUA mode. Copy `radio/SCRIPTS/TOOLS/TimeSync/` to the SD card as
   `/SCRIPTS/TOOLS/TimeSync/` (all its files: `main.lua`, `link.lua`, `selftest.lua`, `update.lua`), or unzip a
   release's `TimeSync-lua-<version>.zip` onto the SD card's root.

To test it: set the radio clock deliberately 1 minute wrong, reboot the radio, and wait 2 minutes. With the Lua link,
the tool's **Test** does the same while you watch (below).

## Firmware

Ready-made images and the radio's tool: [download a release](#download-a-release). Or build them yourself (below).

### Download a release

[GitHub Releases](../../releases) has every tagged version, built by CI from the tagged commit (never on someone's
own machine). ⚠️ They are **pre-releases, untested on hardware** (see the project status at the top); please report
results. The tool and the USB log show such a build's version with its commit, e.g. `0.1.0+1a2b3c4`. Builds of
every push to `main` are only in the CI run's artifacts; only tagged releases are published.

| File | Use it for |
|---|---|
| `merged-<env>.bin` | First install over USB (or to erase everything), all four builds: flash it at **0x0** ([browser flasher](#without-a-toolchain-browser-flasher) or `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin`). **Erases the saved networks and the portal password** |
| `update-<env>.bin` | Update over USB, keeping the settings, all four builds: flash it at **0xe000** (`esptool.py --chip esp32c3 write_flash 0xe000 update-<env>.bin`). **Never at 0x0** (see below) |
| `firmware-<env>.bin` | NMEA builds only: [update from the radio](#updating-the-firmware-from-the-radio), copied to `/SCRIPTS/TOOLS/TimeSync/update/` on the SD card, then *SYS → Apps → TimeSync → Update firmware*. Not for USB |
| `TimeSync-lua-<version>.zip` | The radio's tool: unzip onto the SD card's root (`SCRIPTS/TOOLS/TimeSync/*.lua` and an empty `update/` folder) |
| `SHA256SUMS` | `shasum -a 256 -c SHA256SUMS` (macOS) or `sha256sum -c SHA256SUMS` (Linux): every line `OK` |

`<env>`: `xiao_esp32c3` or `supermini_esp32c3` (GPS on AUX1, Lua link on AUX2), `xiao_esp32c3_crsf` or
`supermini_esp32c3_crsf` (the [CRSF route](docs/crsf-bay.md)). The board must match: a XIAO image never goes onto a
SuperMini, nor the other way round. A release has a merged and an update image for all four, but app images
(`firmware-<env>.bin`) only for the two NMEA builds: the CRSF builds have no link, and the NMEA firmware refuses a
CRSF image.

Over USB:
- **First install (or to erase everything): `merged-<env>.bin` at 0x0, which erases saved networks and the portal
  password.** It is one image from 0x0 to the end of the app, and its gap after the partition table covers the
  settings area (NVS, 0x9000–0xDFFF) with blank flash: the portal's saved networks, the portal password and the
  Wi-Fi driver's stored credentials are gone. The next portal is an open first setup again (set a new portal
  password); add your networks again (a release image has no `secrets.h` networks).
- **Update over USB, keeping settings: `update-<env>.bin` at 0xe000.** It holds the boot selection (`boot_app0`, at
  0xe000) and the app (at 0x10000) and starts after the settings area, so the saved networks and the portal password
  stay. It resets the boot selection, so the new firmware boots even after updates over the Lua link have moved the
  running firmware to the second app slot. A bare app image (`firmware-<env>.bin`) written at 0x10000 can "do
  nothing" for that reason ([troubleshooting](#troubleshooting)).

`pio run -t upload` and an [update over the Lua link](#updating-the-firmware-from-the-radio) keep the settings too.

> ⚠️ **`update-<env>.bin` goes at 0xe000, never at 0x0.** Written at 0x0 it overwrites the bootloader and the board
> stops booting (the USB log shows only the chip's ROM repeating `invalid header: 0x00000001`; the SuperMini's blue
> LED stays dark), although the flasher reports success. Nothing is damaged: flash `merged-<env>.bin` at **0x0**
> (BOOT-button dance if the flasher doesn't connect) and it boots again, with the settings erased as above.

### Build and flash with PlatformIO

**XIAO: attach the U.FL antenna before the first USB power-up, flashing included** (the Wi-Fi transmitter must not
run into an open connector).

```sh
pip install platformio            # or use the VS Code PlatformIO extension
pio test -e native                # unit tests, run on your computer
pio run -e xiao_esp32c3 -t upload        # Seeed XIAO ESP32C3
pio run -e supermini_esp32c3 -t upload   # ESP32-C3 SuperMini
pio device monitor                # USB log at 115200: Wi-Fi, NTP, the UTC time
```

If the upload doesn't start: hold **BOOT**, tap **RESET**, release **BOOT**, then upload again. `-t upload` writes the
bootloader, the partition table and `boot_app0` (at 0xe000) along with the app, each on its own, so like
`update-<env>.bin` it works on a board that was updated over the Lua link, and it leaves the settings area (saved
networks, portal password) alone.

### Without a toolchain (browser flasher)

1. Get the image for your board: `merged-<env>.bin` (e.g. `merged-supermini_esp32c3.bin`) for a first install, or
   `update-<env>.bin` to update a board and keep its settings ([which one](#download-a-release)). Take them from a
   [release](#download-a-release), from the GitHub Actions run of the commit you want (artifact *firmware*, which also
   holds the `firmware-<env>.bin` app images for [updates from the radio](#updating-the-firmware-from-the-radio)), or
   build them yourself with `tools/merge_bin.sh <env>`. It refuses to run while a `secrets.h` exists in `include/`,
   `src/` or `lib/`, or if the firmware was built with credentials some other way (e.g. a `TSYNC_PORTAL_PASSWORD`
   `-D` flag), because the image would then contain them in plain text; move the file away first, or pass
   `--allow-secrets` for an image that only you will flash (`tools/merge_bin.sh --allow-secrets <env>`, which writes
   `merged-<env>-PRIVATE.bin` and `update-<env>-PRIVATE.bin`). The CI artifact only holds the NMEA builds
   (`xiao_esp32c3`, `supermini_esp32c3`); a [release](#download-a-release) has merged and update images for all four.
   For the [CRSF route](docs/crsf-bay.md), take a release's images or build them yourself:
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
[RELEASING.md](RELEASING.md).

### Wi-Fi setup: no credentials in the repo

Pick either option, or both (and with the [Lua link](#optional-manage-it-from-the-radio-lua-link) wired, the
radio's TimeSync tool edits the same portal list):

**A. Setup portal (no recompiling).** The ESP32 opens a Wi-Fi access point **`TX16S-TimeSync`**, which closes after
5 minutes without use, and after 10 minutes in any case (a client that stalls a request can delay that by at most 30 s more: a watchdog then
switches Wi-Fi off and restarts). Connect to it with a phone, choose *Configure WiFi*, pick
your network and enter its password. The portal keeps **up to 5 networks** in the ESP32's flash. When the portal
closes (timeout, *Exit* or a successful save), the ESP32 **restarts**, then syncs as after any power-up (the restart
doesn't count towards the three quick power-ups).

**First setup sets the portal's password** (🟡 untested on hardware). The very first time (and after a
[reset](#forgot-the-portal-password)) the access point is **open**, and the Wi-Fi form has two extra fields: a
password for the access point itself, 8–63 printable ASCII characters, typed twice. Saving a network there requires
it. From then on the access point always asks for that password (WPA2); it is never open again. Images from the
browser flasher can't carry a password, which is why it's set this way. If you build yourself you can compile one
in instead: `#define TSYNC_PORTAL_PASSWORD "..."` (8–63 characters; the build fails otherwise) in
`include/secrets.h` (see option B). It is then always used, the first-setup fields never appear, and it can't be
changed from the portal. The networks and the portal password are stored **unencrypted** in the ESP32's flash, as
before: anyone who has the ESP32 in hand can read them. A password set in the portal is not compiled in, so it never
makes an image private (`tools/merge_bin.sh`).

**Saving a network.** The ESP32 first checks the input (and that there is room), then tries to join the network for
up to 20 s while the access point stays up. Only a successful join saves it; a failed one saves nothing, and the
portal keeps running: try again. Saving a network that is already in the list changes its password and keeps its
place. A **new network goes to the bottom** of the list. When the list is full (5), a new one is **refused**: forget
one first. Nothing is ever pushed out to make room. During an open first setup the portal only adds: a network
already in the list is not changed (and with a full list nothing can be saved there; set the portal password or
forget a network with the TimeSync tool, or use the BOOT reset).

**Saved networks page** (menu button *Saved networks*): first, read-only, the networks built in from `secrets.h`
(tried first); below them the portal's networks in priority order, each with **Up**, **Down** and **Forget**, plus
*Forget all*. It shows
names (SSIDs) only, never passwords. On an open first-setup access point it shows only how many there are, and
changes nothing.

**Which network is used.** All known networks form one priority list: **the `secrets.h` networks first**, in file
order, **then the portal's networks** in their portal order. So a network that someone else saved on your portal is only used when none of yours
from `secrets.h` is in range. At each sync the ESP32 scans once and tries, **top to bottom**, every known network the
scan saw (signal strength doesn't change the order; networks weaker than −85 dBm, `TSYNC_WIFI_MIN_RSSI`, are
skipped). Each gets up to 10 s (less if it fails for sure, e.g. a wrong password), all of them together up to 30 s;
the first one that connects is used. A name that is in both lists with the **same** password is tried once, at its
`secrets.h` place; with a **different** password it is tried at both places, the `secrets.h` password first (so a
password you changed in the portal still works when `secrets.h` has the old one). If several access points share a
name, the strongest is joined. Example: home first, phone hotspot second. At home the ESP32 joins home, even when
the hotspot is stronger; away from home it falls through to the hotspot.

> **Who can change the networks, and what remains.** While the portal runs, anyone in Wi-Fi range who knows the
> portal password (anyone at all, during an open first setup) can reach WiFiManager's web pages and its DNS server.
> What this firmware does about that:
> - WiFiManager's firmware-upload (OTA), erase, restart and info pages are blocked (they answer 404), and its own
>   save is replaced by ours: checked first, stored only after a successful join, static IP and DNS fields ignored;
> - WiFiManager's DNS server is replaced by this project's own, which checks every packet's bounds
>   (`lib/DNSServer`; the stock arduino-esp32 one overflows a heap buffer on a single crafted packet);
> - every network name shown on our pages is HTML-escaped, and every change is a POST that names the entry by
>   position **and** name;
> - the ESP32 restarts after the portal, so nothing a visitor typed stays active.
>
> What remains: **a visitor who knows the portal password can add a network**. It lands at the bottom of the
> portal's list, and the whole portal list comes after the built-in `secrets.h` networks, so it is only tried when
> none of the networks above it (yours in `secrets.h`, then the portal's) can be joined. If the ESP32 joins it, it takes its time from it, so a fake NTP
> answer there would set a **wrong radio clock** (at the radio's next once-a-minute check, if it is more than 20 s
> off). The same visitor can also reorder or forget the portal's networks, and see their names (never their
> passwords). During an **open first setup** the first person to save a network also chooses the portal password,
> and you would then need the [reset](#forgot-the-portal-password). So do the first setup right away, keep portal
> sessions short, and after each one check the USB log: it lists `[portal] saved networks, in order` as the portal
> closes, and `[wifi] network 1: <SSID> (portal)` etc. at every boot. The web server and Wi-Fi stack underneath are
> third-party code that this project has not audited line by line: a flaw there would be reachable by anyone in
> range while the portal runs.

To open the portal:
- on the bench: plug in USB, then **press the BOOT button within 3 seconds** (the SuperMini's LED flickers during that
  window) and let go. Don't hold BOOT *while* plugging in: that starts the ESP32's ROM bootloader instead of this
  firmware.
- inside the closed radio: **toggle the AUX port's *Port power* OFF → ON three times in a row** (SYS → Hardware).
  Leave each OFF for **at least 2 s** (so the ESP32 really loses power), and each ON for **at least 1 s** (so the
  ESP32 gets to save the count) but switch back OFF **within 2 s** (before the ESP32 starts Wi-Fi, ~3 s); the third
  ON opens the portal. A reset loop caused by Wi-Fi (brownout)
  or a crash never opens it. Three quick presses of the board's RESET (EN) button count too: the ESP32-C3 reports
  them as power-ups. 🟡 Untested on a radio: the USB log prints the reset reason and the count if it
  doesn't trigger. This relies on the header's 5 V following that switch, so check it once with a meter.
- with the [Lua link](#optional-manage-it-from-the-radio-lua-link) wired: the TimeSync tool's **Open setup portal**
  button. The wire is physical access, like the two triggers above, so this makes the power trick unnecessary.

The portal only opens on one of those triggers, but the power trick can happen **by accident**: any three quick
power-ups in a row count, e.g. switching the radio on and off quickly three times (🟡 depends on how fast the header
5 V follows the radio's power, not measured), or, with the CRSF build, three quick model switches (the bay power
follows the external module). The portal then runs until 5 minutes after the last page load (10 minutes at most). A
2.4 GHz access point next to your ELRS module at the field would be a bad idea: don't flick the power on and off
before a flight.

#### Forgot the portal password?

Only physical access resets it (🟡 untested on hardware); there is no remote reset. On the bench: plug in USB, press
**BOOT within 3 s** and **keep it held for 10 s** from the moment you pressed it. On the SuperMini the LED stays on
while you hold, then flashes fast for a second: let go. That erases the portal password **and the portal's saved
networks** (the `secrets.h` ones stay; a compiled-in `TSYNC_PORTAL_PASSWORD` stays too, as it is in the firmware) and
opens the portal for first setup, open, at once. Let go before 10 s and it's just the normal portal. The power-cycle
trigger never erases anything. As above, BOOT only counts *after* the ESP32 has started: held at power-up (or at any
reset, e.g. a brownout while you hold it) it starts the ROM bootloader instead. Inside the radio this means taking
the ESP32 out, or reflashing it over USB with `merged-<env>.bin` at 0x0, which erases all the settings
([which image](#download-a-release)).

**Upgrading from a firmware whose portal kept one network:** upgrade with `pio run -t upload` or with
`update-<env>.bin` at 0xe000 (that firmware has no Lua link to update over). Both keep the settings area, so on the
first boot that network is moved into the new list (once) and erased from the Wi-Fi driver's own storage. A
`merged-<env>.bin` at 0x0 erases it along with everything else: add it again in the portal. Either way the first
portal session after the upgrade is a first setup (open, asks for the portal password), unless one is compiled in.

**B. Compile-time list.** Copy `include/secrets.example.h` to `include/secrets.h` (git-ignored), fill in your
networks **in priority order** and flash. Tip: **add your phone's hotspot** last. Then "hotspot on, radio on" syncs
the clock anywhere.

Both lists are used, as one priority list (above). Networks must be **2.4 GHz** and **visible**: the firmware only
joins networks it finds in a scan, so a hidden SSID won't work. The SSID can be at most **31 characters**, although
Wi-Fi allows 32, and a password must be empty (open network), 8–63 characters, or 64 hex digits; a `secrets.h` entry
that breaks this is skipped (the USB log says so).

### Optional: manage it from the radio (Lua link)

With the [AUX2 wiring](#optional-the-lua-link-on-aux2) and the [radio settings](#radio-settings-edgetx-212-colour-ui)
(AUX2 = LUA, the tool on the SD card), open **SYS → Apps → TimeSync** (EdgeTX 2.12.6 or later, colour screen):

- **Status**: synced or not, the ESP32's UTC time and the last sync, the network in use (and whether it came from
  `secrets.h` or the portal) with its signal, the NTP server that answered, Wi-Fi on/off, the portal-password state.
- **Sync now**: opens a sync window at once, as at power-up.
- **Test**: syncs now and narrates it: scanning, joining *network* (its place in your priority list, its signal),
  waiting for NTP, then *synced*, or *failed* with the reason and what to do (none of your networks heard, the
  network refused the login: wrong password?, no NTP answer, ...). Then it compares the clocks: the radio's clock is
  local time, so the tool reads your *Time zone* (plus *Adjust RTC* and the AUX1/AUX2 modes) from the radio's saved
  settings (`/RADIO/radio.yml`; EdgeTX 2.12 has no Lua call for it) and shows the difference in seconds (±2 s).
  Up to 20 s is fine: EdgeTX leaves its clock alone. More, and EdgeTX corrects it at its next once-a-minute check
  from the GPS on AUX1; the tool keeps watching for about two minutes and says when that happened, which proves
  the AUX1 wire. (To prove it on purpose, set the radio's time a minute or more wrong first.) The link (AUX2) and the
  NMEA (AUX1) are separate wires, so the ESP32 keeps sending NMEA during the test.
- **What to check**: a short checklist for when the ESP32 doesn't answer (it opens by itself the first time): AUX2 =
  LUA, AUX1 = GPS with *Port power* ON, the wiring, an NMEA (not CRSF/NOLINK) build, the bench test. Settings a
  script can see are marked (from the saved settings; on EdgeTX 3.0 also which port is in LUA mode). The tool keeps
  asking meanwhile and says when it finds the ESP32.
- **Networks**: the whole priority list. `secrets.h` entries are shown greyed (read-only); portal entries have
  *Up*, *Down* and *Forget*. *Add from scan* (the ESP32 scans, you pick a name, type its password) or *Add by name*.
  Unlike the portal, a network added here is **not test-joined** first (it may be out of range): it is just stored,
  and tried at the next sync.
- **Portal password**: set (typed twice) or clear. ⚠️ After a clear, the next portal is an **open first setup**.
- **Open setup portal**, and **Wipe** (portal list and portal password, as the BOOT 10 s reset), each with a
  confirmation.
- **Update firmware**: installs a `firmware-<env>.bin` from the SD card
  ([below](#updating-the-firmware-from-the-radio)).

⚠️ EdgeTX has no password field: **what you type is visible on the radio's screen** (the tool says so). Passwords
travel the wire as hex and are never sent back, shown in a list or written to the log. EdgeTX drops trailing spaces
and its keyboard has no `^`, `` ` ``, `|` or `~`: set such passwords in the portal.

**SCAN and Sync now switch Wi-Fi on** (at the same capped power, for a few seconds): only when you ask, and never
in flight. While the setup portal runs, the tool says the portal is open until the ESP32 restarts. The protocol, the
firmware rules (rate limit, flash-write pacing, repeats) and a host-side client are in
[docs/lua-link.md](docs/lua-link.md).

### Updating the firmware from the radio

With the Lua link wired, the radio can install a new firmware from its SD card: no USB, no opening the radio. 🟡
Not tried on hardware yet.

1. Get **`firmware-<env>.bin`** for your board: `firmware-xiao_esp32c3.bin` or `firmware-supermini_esp32c3.bin`,
   from a [release](#download-a-release) (recommended), the GitHub Actions run of the commit you want (artifact
   *firmware*), or build it with `tools/merge_bin.sh <env>` (it writes it next to `merged-<env>.bin`, with the same
   secrets refusals). **Not** `merged-*.bin` or `update-*.bin`: those are for USB.
2. Copy it to the SD card into **`/SCRIPTS/TOOLS/TimeSync/update/`** (create the folder; not `/FIRMWARE`, which is
   the radio's own). Update the tool's Lua files from the same release or commit too.
3. *SYS → Apps → TimeSync → **Update firmware***. The tool lists the files there with what they are; a file for the
   other board, a CRSF build, a merged image, an `update-*.bin` or a damaged header is greyed out with the reason.
   Pick one: it shows the installed and the new version (the same version asks whether to reinstall) and the expected
   time.
4. Wait **about 4 minutes** (~935 KB at ~4.1 KB/s, 🟡 modelled): a bar, the speed and the time left. *Cancel* stops
   it at any point before the switch; the old firmware stays.
5. The ESP32 checks the image (the SHA-256 of what it received, the image's own checks), switches, restarts, and the
   tool shows **"Updated: old → new"**. **Keep the radio on and the tool open until then**: the new firmware is on
   trial until the tool talks to it (below).

What protects you:
- **Nothing changes until the whole image arrived and passed every check**: a cancel, a closed tool (the ESP32 drops
  the half-received image after 15 s), a lost line, a damaged file or power loss mid-transfer leave the old firmware
  running. A file for the wrong board (XIAO vs SuperMini) or variant (NMEA vs CRSF) is refused after its first
  352 bytes, before anything is written.
- **Rollback**: a newly installed firmware must prove that its Lua link works (the tool's first request after the
  restart does that). If it doesn't within 5 minutes (`TSYNC_UPDATE_TRIAL_S`), or the ESP32 is reset before that,
  the bootloader starts the previous firmware again: the tool says it was rolled back if that happens while it
  waits; otherwise the Update page says so later, with the old version running. So switching the radio off right
  after an update also brings the old firmware back: harmless, update again.
- A firmware whose link works but that is broken in some other way stays installed: recovery is USB flashing
  (`update-<env>.bin` at 0xe000, which keeps the settings), with the radio open as for the first install.
- During the update Wi-Fi is off (the tool waits until a running sync is over) and the NMEA output keeps going; a
  rare slow flash erase can make the radio's GPS port re-lock (~10 s), never a wrong time.
- Firmware from before this feature (the first published one, which reports no version over USB) can't be updated
  this way: the tool says *"too old"*; flash it over USB once (`update-<env>.bin` at 0xe000 keeps its settings). The
  CRSF builds have no Lua link, so no updates from the radio either.

Protocol details: [docs/lua-link.md §7](docs/lua-link.md#7-firmware-update-over-the-link). From a computer (bench):
`tools/lua_link.py <port> update firmware-<env>.bin`.

### Options

All in [`src/config.h`](src/config.h), overridable with `-D` flags in `platformio.ini`:

| Option | Default | Meaning |
|---|---|---|
| `TSYNC_WIFI_TX_POWER` | `WIFI_POWER_8_5dBm` | Wi-Fi TX power. Lower = less RF near the ELRS module and smaller current peaks |
| `TSYNC_MAX_ATTEMPTS` / `TSYNC_RETRY_INTERVAL_S` | 2 / 30 | Sync attempts per power-up, and the pause between them |
| `TSYNC_WIFI_WINDOW_S` | 150 | Hard limit: Wi-Fi is forced off this long after start-up (~3 s after power-up) or after a re-sync starts |
| `TSYNC_RESYNC_HOURS` | 0 (never) | Periodic re-sync while powered. ⚠️ Switches Wi-Fi on at random moments, possibly mid-flight |
| `TSYNC_NMEA_PERIOD_MS` | 100 | Sentence pair interval. The line must never be silent for ~200 ms (see above); a pair takes ~82 ms |
| `TSYNC_TX_PIN` | 21 | UART output pin |
| `TSYNC_LED_PIN` | 8 on SuperMini, none on XIAO | Status LED (the XIAO has no user LED) |
| `TSYNC_NTP_SERVER_1..3` | pool.ntp.org, time.google.com, time.cloudflare.com | NTP servers |
| `TSYNC_WIFI_JOIN_TIMEOUT_S` / `TSYNC_WIFI_CONNECT_TIMEOUT_S` | 10 / 30 | Time to join one network, and all networks of one attempt together (after the scan) |
| `TSYNC_WIFI_MIN_RSSI` | −85 | Networks heard weaker than this (dBm) are skipped; −127 = no limit. With the TX power cap, the access point hears us ~11 dB weaker than we hear it |
| `TSYNC_PORTAL_PASSWORD` | (set in the portal) | WPA2 password for the portal, 8–63 characters, compiled in. Without it, the first portal session sets one |
| `TSYNC_BOOT_WIPE_HOLD_MS` | 10000 | How long BOOT must be held for the portal-password reset |
| `TSYNC_LUA_LINK` | 1 (0 in CRSF builds) | The optional Lua link on AUX2. 0 compiles it out (such an image is marked `NOLINK`, and the radio won't install it over the link: it would lose the link) |
| `TSYNC_LINK_RX_PIN` / `TSYNC_LINK_TX_PIN` | 20 / 6 | Lua link pins (UART0 through the GPIO matrix; [electrical §3.2](docs/electrical.md#32-pins-on-the-esp32) explains the choice) |
| `TSYNC_FW_VERSION` | "0.1.0" | Reported to the radio's tool and stamped into the image descriptor (plus "+<commit>" when built from git, and "-dirty" if the work tree had uncommitted changes). A release tag `vX.Y.Z` must equal it |
| `TSYNC_UPDATE_TRIAL_S` | 300 | A firmware installed over the Lua link rolls back unless a link request confirms it within this many seconds (60..3600) |

**Status LED (SuperMini):** flicker for 3 s after power-up = "press BOOT now for the portal" (skipped when quick
power-ups open the portal); steady while BOOT is held, then a second of fast flashing = portal password and networks
erased; fast blink = connecting / NTP, or a scan for the radio's tool; slow blink = setup portal; a short blip every 3 s =
synced; a double blip every 3 s = not synced (no network, gave up, or the 30 s pause before the second attempt).

**Power:** Wi-Fi is on only for the few seconds a sync takes, then off. The ESP32 can't deep-sleep afterwards,
because the radio needs the steady NMEA stream to keep its GPS port locked and to re-check its clock every minute.
With the radio off, the ESP32 should be unpowered anyway (🟡 to be confirmed by the "radio off" and "off but
charging" measurements in [install step 3](#installing-it-in-the-radio)).

### Bench test before installing (Flipper Zero)

Test everything on the desk first: the ESP32 on its own USB, and a **Flipper Zero** (stock firmware, *GPIO → USB-UART
Bridge*) or any **3.3 V** USB-UART adapter as the radio's stand-in. Flipper channel **"13,14"**: pin **13 = TX**,
pin **14 = RX**, GND on pins 8/11/18. Set the bridge's baud rate to a **fixed** value, never *Host*. Both
devices use 3.3 V logic: treat the Flipper's GPIO pins as 3.3 V only, inputs included.

> ⚠️ **Never connect** the Flipper's 3.3 V or 5 V pins, nor the radio header's 5V, to anything in these setups.
> Signal wires and **one common GND** only. The ESP32 is powered by its own USB; the Flipper by its own USB.

One Flipper bridges **one UART at a time**: run (b) and (c) one after the other (re-wire, change the baud), or use a
second adapter for one of them.

**(a) USB log.** Plug the ESP32 into the computer and open its USB serial port at 115200 (e.g.
`pio device monitor`). Expected: `[tsync] mode NMEA, TX pin 21`, `[tsync] Lua link on UART0: RX 20, TX 6, 115200
baud`, the networks in priority order, the scan, then `[ntp] UTC <date time>, Wi-Fi off`. No passwords
appear in it.

**(b) The AUX1 output (NMEA).** ESP32 **GPIO21 → 1 kΩ → Flipper pin 14 (RX)**, GND ↔ GND. Bridge at a **fixed 9600**.
Start the checker *before* powering the ESP32, so it sees status V first:

```sh
pip install pyserial
python3 tools/check_nmea.py /dev/cu.usbmodemflip_XXXX1    # any 3.3 V USB-UART adapter works the same
# checks checksums, order, gaps, UTC, the 2070 trap; fails if no status A is seen in --seconds (default 180)
# and warns if A comes before any V (start it before powering the ESP32, so it sees V first)
```

**(c) The Lua link.** With the link's own parts already soldered at the ESP32 (1 kΩ at GPIO6; the Schottky at
GPIO20 with its 1 kΩ, [wiring](#optional-the-lua-link-on-aux2)): **GPIO6 → 1 kΩ → Flipper pin 14 (RX)**, **Flipper
pin 13 (TX) → 1 kΩ → Schottky → GPIO20**, GND ↔ GND. Bridge at a **fixed 115200**. Then exercise every command
the radio's tool uses:

```sh
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 hello
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 status
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 list
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 scan
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 add "Bench test"       # asks for the password twice
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 up "Bench test"
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 forget "Bench test"
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 sync --wait
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 test --compare-clock   # sync now, narrated; Δ to this computer
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 diag                   # why the last attempt failed
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 portal --yes           # then join TX16S-TimeSync; close it
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 update firmware-xiao_esp32c3.bin   # about 3 minutes; see below
python3 tools/lua_link.py --self-test                                         # no hardware: the shared vectors
```

`-v` prints every line on the wire (passwords replaced by `<hidden>`, also in lines an adapter echoes back; in a line
that doesn't parse every run of hex digits is masked). `raw` refuses `ADD`/`PPWSET` with a password: use `add` /
`ppw-set`, which ask for it. Watch the USB log meanwhile:
`[link] flash write: N ms` after each change (the longest is also in `status` as `flash`; tens of ms is normal,
over ~280 ms would make the radio's GPS port re-lock).

**(d) The radio tool without a radio: EdgeTX Companion's simulator.** Companion's **TX16S MK3** simulator (800×480)
runs Lua tools with real serial ports: its **Tools → Serial Ports** menu maps the simulated AUX1/AUX2 to host serial
devices (✅ EdgeTX source: `companion/src/simulation/hostserialconnector.cpp`, `simulatormainwindow.ui`;
`targets/simu/opentxsimulator.cpp` installs the host driver on both AUX ports). The standalone SDL simulator has
only a null serial driver: use Companion's. Copy `radio/SCRIPTS/` into the simulator's SD folder (profile *SD
Structure path*), set **AUX2 = LUA** in the simulated *SYS → Hardware*, map **AUX2** to the adapter wired as in (c),
and open *SYS → Apps → TimeSync*. (🟡 Not tried yet; `serialSetPower` doesn't exist in the simulator, and the tool
doesn't use it.)

**(e) Install day, radio side first: a fake GPS from the computer.** Before the ESP32 goes in, check the radio's
half of the NMEA route with a scripted GPS whose time is **30 s off**: with the case open and the AUX1 pigtail
mapped (install step 3), **Flipper pin 13 (TX) → 1 kΩ → the header's RX** (UART5 RX), GND ↔ GND, nothing on 5V or
the header's TX. Bridge at a **fixed 9600**. Radio: AUX1 = GPS, *Adjust RTC* ON, then reboot it and run:

```sh
python3 tools/send_nmea.py /dev/cu.usbmodemflip_XXXX1 --offset 30   # GGA+RMC at 10 Hz, 9600 8N1, 5 s of V first
```

Within ~2 minutes of the reboot the radio's clock jumps **30 s ahead** of the computer's UTC (plus your time zone).
Stop with Ctrl-C (it stops after 300 s anyway) and set the clock back, or let the ESP32 fix it later. This proves
the header pin, the port settings and *Adjust RTC* before anything is soldered. (`--self-test` checks its output
against `check_nmea.py`.)

**(f) PASS list.** Install only when all of these hold:

- [ ] (a) USB log: `[ntp] UTC …, Wi-Fi off` with the right UTC time; no password in the log.
- [ ] (b) `check_nmea.py` exits 0: status V first, then A with the computer's UTC (±5 s), no gap over 200 ms.
- [ ] (c) `lua_link.py` `hello` shows the firmware version; `status` shows `synced`; `list` matches the USB log's
      priority list; `scan` finds your networks; `add`/`up`/`forget` work and the USB log shows `[link] flash
      write` under ~100 ms; `sync --wait` ends in `DONE`; `test --compare-clock` ends in `synced` with a clock
      difference of a second or two; `diag` after a wrong password (add a network with a wrong one) says
      `wrong password?`; `portal --yes` opens `TX16S-TimeSync` and the ESP32
      restarts when it closes.
- [ ] (c) `update` with the image of the running version (it asks "reinstall?") ends in `updated` with the USB log
      showing `[ota] the link works: new firmware … confirmed`; then once more with the link wires pulled right
      after the restart: after 5 minutes the log shows the rollback and `hello` reports the previous version.
- [ ] (c) With the link wires **unplugged** the NMEA output in (b) is unchanged (run (b) again).
- [ ] (d) *(optional)* The TimeSync tool in the simulator shows the same status and list.
- [ ] (e) The radio clock moves 30 s with `send_nmea.py`.
- [ ] Before the heat-shrink goes on: the diode test of
      [electrical §3.6](docs/electrical.md#36-the-portal-trick-and-measuring-it) reads ~0.15–0.45 V one way, OL the
      other.
- [ ] Later, in the radio (install step 5): with AUX1 *Port power* OFF and AUX2 = LUA, plugging in the AUX2 pigtail
      moves the ESP32's 3V3 by less than ~50 mV, i.e. the Lua link's diode blocks the back-feed.

## Installing it in the radio

> ⚠️ **Safety.** Take the **battery out** before opening the radio, and keep it out while soldering. Work on an ESD
> mat or touch grounded metal first. Opening the radio may affect your warranty. You do this at your own risk.
> LiPo/Li-ion packs can burn: never let a loose wire touch battery leads.

1. **Bench test** the flashed ESP32 on USB **only** (above). XIAO: its U.FL antenna must already be attached before
   the first USB power-up, flashing included.
2. **Open the radio.** Remove the battery and the back-shell screws, then lift the back cover **slowly**. The internal
   RF module is reported to sit on the back cover (check yours), and its antenna coax leads must not be pulled: rest
   the cover beside the radio. The UART5/USART3 headers are reported on the mainboard near the SD-card slot.
3. **Measure and map first** ([procedure](docs/electrical.md#measure-before-you-plug-in)). Plug a JST-GH pigtail into
   the header (it is keyed; never force it) and measure at its loose ends, landed in a screw terminal or taped apart
   so they can't touch: which **colour** is GND, 5V, RX and TX on *your* pigtail, and does 5V follow *Port power*?
   **Accept 4.75–5.25 V on the 5V wire.** Anything outside that range, especially above 5.5 V or near the battery
   voltage (7–8 V): **STOP, don't connect the ESP32** (the XIAO's regulator input is rated 5.5 V, 6 V absolute
   maximum; the SuperMini's ME6211 6.5 V absolute maximum; below 4.75 V suggests the wrong pin or a loaded rail).
   Also measure with the radio **off**, and off but **charging on USB-C**: 5V should then be near 0 V. Write it all
   down. Finish with *Port power* **OFF**, then the battery back out.
   *Lua link:* map the **AUX2** header the same way with a **5-pin** pigtail (AUX2 set to **LUA**; its *Port power*
   ON only while you find its 5V wire, which then stays unconnected). Its fifth pin, **CS**, looks like a floating
   RX on the meter: use the silkscreen, or wire one of the two as RX and swap if the tool gets no answer (the 1 kΩ
   makes a wrong guess harmless); [electrical, step 6](docs/electrical.md#measure-before-you-plug-in).
4. **Solder the pigtail to the ESP32**, battery out, pigtail unplugged from the radio:
   - use the pigtail's own thin wires (typically 28 AWG) or 26–30 AWG silicone wire, kept short but with enough slack
     to reach the mounting spot;
   - iron around 330–350 °C with leaded solder (a bit hotter for lead-free); pre-tin the pads and the wire ends, then
     join them in one quick touch;
   - mapped GND → **GND**, 5V → **5V**, RX → **1 kΩ resistor → GPIO21** (labelled TX, or D6 on the XIAO);
   - the 1 kΩ resistor goes at the **ESP32 end**: one lead cut short and soldered straight to the GPIO21 pad, the RX
     wire to its other lead; put heat-shrink over the whole resistor and both joints;
   - the optional Schottky diode goes in the 5V wire with its **band (cathode) towards the ESP32**; put heat-shrink
     over the whole diode body, not just the joints;
   - heat-shrink every joint; cut the pigtail's TX wire short and insulate its end;
   - *Lua link (second pigtail):* GND → **GND**; RX → **1 kΩ → GPIO6** (XIAO D4); TX → **1 kΩ → Schottky → GPIO20**
     (XIAO D7), the diode's **band (cathode) towards the pigtail**, its other lead cut short at the GPIO20 pad, the
     1 kΩ between the diode and the TX wire; **5V and CS: cut short and insulated, never connected**; all three parts
     at the ESP32 end. **Before the heat-shrink goes on, test the diode** in the meter's diode mode, red probe on the
     GPIO20 pad, black on the diode–resistor joint: ~0.15–0.45 V, and OL with the probes swapped (0 V both ways =
     bridged, OL both ways = open, a reading only when swapped = reversed: fix it;
     [electrical §3.6](docs/electrical.md#36-the-portal-trick-and-measuring-it)). Then heat-shrink them;
   - check again with the meter: no short between 5V and GND, and each pigtail pin reaches the right pad.
5. **First power-up with the case still open.** XIAO: its U.FL antenna stays attached (step 1). With the radio
   **off** (battery in, *Port power* still OFF from step 3), plug in the JST-GH plug the right way round, and lay the
   ESP32 on an insulating surface (not on the board). Power the radio on, switch *Port power* ON and watch: the
   SuperMini's LED flickers, then blinks fast; nothing gets warm; after about 2 minutes the radio clock is corrected
   (set it 1 minute wrong first to see it). While Wi-Fi is on (SuperMini: the LED blinks fast; XIAO, which has no
   LED: in the first ~3–10 s after *Port power* ON; Wi-Fi is usually off after that), measure the ESP32's 5V against
   GND at the solder joint on the wire side, or with a clip lead, never with a bare probe tip on the pad (on the XIAO
   the 5V pad sits next to GND): it should stay at about **4.5 V or more** (**≥ ~4.2 V** with the Schottky fitted,
   one diode drop below the header); lower is an early warning of brownouts. A meter shows only the average: use its
   MIN-hold if it has one, or a scope. The real test is no brownout resets over a few power-ups. Anything odd:
   *Port power* OFF and investigate before going further.
   *Lua link:* set AUX2 = **LUA** (the check proves nothing in any other mode) and AUX1 *Port power* **OFF**. With the
   AUX2 pigtail still unplugged, measure the ESP32's **5V** pad and **3V3** pin against GND and note them (they
   needn't be 0 V); then plug in the AUX2 pigtail: 3V3 should move by **less than ~50 mV**. A bigger rise (~1 V or
   more: reversed or bridged diode) means **AUX1 *Port power* ON or the radio off at once**, unplug, and fix it
   before closing up ([electrical §3.6](docs/electrical.md#36-the-portal-trick-and-measuring-it)). Then AUX1
   *Port power* ON, open *SYS → Apps → TimeSync*: it shows the status within a few seconds.
6. **Mount the board** in an empty grip pocket of the back cover:
   - put a layer of **Kapton tape** on the board's underside (and over any exposed pads). XIAO: cover its **BAT+/BAT−
     pads** on the underside: they are live (up to ~4.2 V from the on-board charger) whenever the board is powered,
     and a battery must never be connected there: its charge current (about 370 mA) plus Wi-Fi peaks would exceed the
     board's 500 mA fuse ([electrical §1.4](docs/electrical.md#14-power-supply-regulator-current));
   - stick it down with **double-sided foam tape**;
   - keep the **antenna end** (SuperMini PCB antenna, or the XIAO's flexible antenna) away from the internal RF
     module, its coax leads, the gimbals' metal and the battery;
   - add **strain relief**: tape the pigtail to the shell, or loop a small zip tie through an existing feature, so the
     header connector carries no load;
   - check that no wire crosses a gimbal's travel or gets pinched by the shell or the screw posts.
7. **Close the radio** (battery out) and check that the shell closes without force.
8. Set the **radio settings** above. Power on, wait 2 minutes, check the clock.

## Limitations

- After a sync the radio clock can still be **up to 20 s off**: EdgeTX only corrects errors over 20 s. For
  second-exact time, use the CLI `set rtc` over USB.
- **Nothing happens in the first ~60 s** after the radio boots. After that the radio checks once a minute.
- No Wi-Fi known at the field and no phone hotspot means no sync.
- The radio keeps whole seconds only, and the sentence takes ~0.1 s to arrive, so even a fresh correction lands
  up to about 1 s behind. That is irrelevant next to the 20 s threshold.
- Time zone and DST are the radio's settings, not ours.
- With the defaults Wi-Fi may be active during the first **~3 minutes** after the ESP32 powers up (two attempts; the
  window opens ~3 s after power-up, then the hard limit `TSYNC_WIFI_WINDOW_S` = 150 s, plus up to ~4 s for a
  blocking scan to return). Wait about 3 minutes after power-on before flying, or set `TSYNC_MAX_ATTEMPTS` to 1
  (about 1 minute worst case, ≤ ~70 s: the ~3 s start delay, a scan of up to ~4 s, at most 30 s of joins
  however many networks are known, and the 30 s NTP timeout). The setup portal, which only runs when you ask for
  it, is separate.
- At most **5 networks** in the portal (a full list refuses new ones), and up to 3 of the known networks in range get
  a full 10 s join per attempt (30 s budget).
- NMEA years run 2000–2099. This build (Arduino-ESP32 2.x) uses a 32-bit `time_t`, so **any** build of it stops
  working in January 2038 (it fails safe: the year guard sends status V and the radio is left alone). Rebuild with a
  newer core before then.
- The back-bay CRSF route is **experimental** ([docs/crsf-bay.md](docs/crsf-bay.md)), and has no Lua link.
- With the Lua link, **Scan** and **Sync now** switch Wi-Fi on whenever you press them (capped power, a few
  seconds): not in flight. Passwords typed in the tool are visible on screen (EdgeTX has no password field), and networks
  added from the radio are stored without a test join.
- Lua link changes made while a sync attempt runs take effect at the next attempt (`pend` in the status).
- A firmware update from the radio takes ~4 minutes (the radio's serial FIFO, not the baud rate, is the limit:
  [docs/lua-link.md §7.6](docs/lua-link.md#76-why-not-faster)) and is 🟡 untested on hardware. It can't repair a
  firmware whose Lua link works but that misbehaves otherwise: that needs USB.

## Troubleshooting

| Symptom | Check |
|---|---|
| Radio shows no GPS data at all | AUX port mode = GPS; the RX/TX pins (did the ESP32 TX go to the header **RX**?); 9600 baud is automatic; the ESP32 has power (LED, USB log) |
| GPS data present but the clock never changes | *Adjust RTC* is ON; wait > 2 min; the clock must be > 20 s off; the USB log must show an NTP time |
| Clock off by whole hours | The radio's **Time zone** setting |
| ESP32 resets in a loop (brownout in the log) | A weak 5 V: lower `TSYNC_WIFI_TX_POWER`, add the 22–47 µF electrolytic capacitor, check the regulator (XC6206 clones) |
| Never connects | The SSID/password; it must be 2.4 GHz (the ESP32-C3 has no 5 GHz) and not hidden. The USB log shows the scan (`known in range`) and each network tried in order. `none of the known networks in range`: too weak (below `TSYNC_WIFI_MIN_RSSI`) or not there. Antenna inside the shell: try the XIAO's external antenna |
| Joins the "wrong" network | Networks are tried in priority order, not by signal: `secrets.h` in file order, then the portal's (order on *Saved networks*, Up/Down) |
| Portal says "The list is full" | Five networks saved: forget one on *Saved networks* first |
| Forgot the portal password | Bench only: BOOT within 3 s of power-up, held 10 s ([details](#forgot-the-portal-password)); erases the portal's networks too |
| `[portal] the stored setup password is unreadable, invalid or lost: portal disabled` | Flash damage or an old/odd value: do the BOOT 10 s reset |
| `saved network list has an unknown (newer) format` | Written by a newer firmware: kept, but not used; *Forget all* (or the BOOT reset) clears it |
| Can't open the portal in the radio | With the Lua link: the TimeSync tool's *Open setup portal*. Otherwise toggle *Port power* OFF→ON 3×, each OFF ≥ 2 s and each ON ≥ 1 s but under 2 s; measure that the header 5 V really switches; make sure AUX1's TX is **not** wired to the ESP32, and that AUX2's TX reaches it only through the Schottky (either would keep the ESP32 powered: with AUX1 power off and AUX2 = LUA, plugging in the AUX2 pigtail must not lift its 3V3); SuperMini: try each OFF for 5 s; otherwise use BOOT on the bench |
| TimeSync tool: "No answer from the ESP32" | The tool's *What to check* page; AUX2 = **LUA** (and no other port in LUA mode); AUX1 powered (the ESP32 runs from it); the wiring: ESP32 GPIO6 → AUX2 **RX** (not CS: swap the two if unsure), AUX2 **TX** → 1 kΩ → diode → GPIO20, diode band towards the radio (diode test: [electrical §3.6](docs/electrical.md#36-the-portal-trick-and-measuring-it)); not a CRSF build; `lua_link.py` on the bench (bench test (c)) |
| TimeSync tool: "The Wi-Fi setup portal is open" | The setup portal is running (power trick, BOOT or the tool's button); the tool reconnects after the ESP32 restarts (≤ 10 min) |
| TimeSync *Test*: "refused the login: wrong password?" | The access point rejected the handshake (Wi-Fi driver reasons 14, 15, 23, 202, 204): add the network again with the right password. A very weak signal can look the same: check the signal shown while joining |
| TimeSync *Test*: the difference stays over 20 s | *Adjust RTC* ON (the tool warns when the saved settings say OFF); AUX1 = GPS; the ESP32 GPIO21 → 1 kΩ → AUX1 **RX** wire; EdgeTX checks at most once a minute and not in the first minute after power-on, so give it 2 minutes |
| TimeSync tool: "Wi-Fi is busy" | A sync attempt or a scan is running: try again when the status shows Wi-Fi off |
| Update: the file is greyed out | Its reason is shown: use `firmware-<env>.bin` for **your** board (not `merged-*.bin` or `update-*.bin`, which are for USB, not a CRSF build); a too-big or damaged file needs a fresh copy |
| Flashed over USB, but the old firmware still runs (the tool or the USB log shows the old version, or NMEA instead of CRSF) | An app image (`firmware-*.bin`) written at 0x10000: after an odd number of successful (confirmed) updates over the Lua link the boot selection points at the second app slot (0x150000), so the old firmware keeps booting and esptool still reports success. Flash `update-<env>.bin` at **0xe000** (keeps the settings) or `merged-<env>.bin` at **0x0** (erases them): both reset the boot selection |
| Flashed over USB, and now the board doesn't boot (the USB log shows only the ROM repeating `invalid header: 0x00000001`; the SuperMini's blue LED stays dark) | `update-*.bin` written at 0x0 overwrites the bootloader. Nothing is damaged: flash `merged-<env>.bin` at **0x0** (BOOT-button dance if the flasher doesn't connect); that erases the settings. `update-*.bin` belongs at **0xe000** |
| Saved networks and the portal password gone after a USB flash | `merged-*.bin` at 0x0 erases the settings area: set them up again in the portal (an open first setup). Next time update with `update-<env>.bin` at **0xe000**, `pio run -t upload` or over the Lua link |
| Update: "too old to update from the radio" | The ESP32 runs firmware from before link updates: flash it over USB once (`update-<env>.bin` at 0xe000 keeps its settings) |
| Update: "rolled back" | The new firmware crashed or was reset before the tool confirmed it (or, seen later on the Update page, nothing used the link within 5 min of the restart, or the radio went off first): the old one runs again. Retry with the tool kept open; if it rolls back again, check that firmware on the bench (`lua_link.py update`, USB log) |
| Update: "No answer after the restart" | Keep the tool open a little longer; otherwise power-cycle the radio: you then get the old firmware back (rollback) or, if it had been confirmed, the new one |
| Update: ER HASH / VERIFY / FLASH | A damaged copy (copy the file again) or a flash write error; the old firmware stays in any case |
| GPS never locks although the USB log shows NMEA going out | Power-cycle the radio, or set the AUX port (SYS → Hardware) to **OFF** and back to **GPS**, which restarts EdgeTX's protocol detection. Rare: noise on the line at the wrong baud rate (e.g. the ESP32's boot log) can make EdgeTX's auto-detection settle on the u-blox binary protocol, which it keeps until the port is set again or the radio restarts (it falls back on its own only if NMEA had already locked since the radio booted). It never sets a wrong time that way, it just gets none |
| CRSF bay route: the *Date* sensor stops updating | Reselect the model (or restart the radio): a reply the radio received cut short can leave EdgeTX waiting for the rest of a frame ([docs/crsf-bay.md](docs/crsf-bay.md#limits-that-make-this-the-second-choice)) |
| Board does nothing after plugging in USB with BOOT pressed | It's in the ROM bootloader (that's how flashing works). Unplug, plug in, *then* press BOOT within 3 s for the portal (and hold it 10 s only for the reset) |

## Repository layout

```
lib/tsync_core/   pure C++: NMEA builder, CRSF frame + CRC8 + baud hunt, calendar maths, sync policy,
                  Lua link line codec + command handler, firmware update session + image check + SHA-256,
                  Wi-Fi/NTP schedule + its diagnosis (DIAG), network list + priority + portal password (network_manager),
                  portal pages, BOOT gesture, power-cycle trigger, captive DNS parser (no Arduino)
lib/DNSServer/    our bounds-checked DNSServer, used by WiFiManager instead of the framework's
src/              Arduino firmware (Wi-Fi, NTP, portal, output task, Lua link glue)
radio/            the TimeSync Lua tool for the radio's SD card (SCRIPTS/TOOLS/TimeSync: main.lua UI,
                  link.lua protocol, selftest.lua Test + What to check, update.lua firmware update)
test/             Unity tests, run natively: pio test -e native (includes a timing model of the
                  radio's GPS auto-baud and rtcAdjust); test/vectors: the Lua link's shared test
                  vectors, also run by test/lua (run.sh: host Lua 5.3, LUA_32BITS, mocked EdgeTX API)
                  and test/python (python3 -m unittest discover -s test/python)
tools/            check_nmea.py bench checker, send_nmea.py fake GPS, lua_link.py Lua-link client (also
                  updates the firmware, runs the sync test), merge_bin.sh (merged, update + app images),
                  package_release.sh (the release set), fw_version.py (git commit into the version),
                  check_dns_override.sh, check_cxx11.sh
.github/          CI (ci.yml), tagged pre-releases (release.yml, release-notes.md)
docs/             electrical.md, lua-link.md (protocol), crsf-bay.md, schematic.svg,
                  schematic-lua-link.svg
```

### Checking the DNS override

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

## Credits and references

- [EdgeTX](https://github.com/EdgeTX/edgetx), source read at tag
  [v2.12.6](https://github.com/EdgeTX/edgetx/tree/v2.12.6): `gps.cpp`, `gps_nmea.cpp`, `rtc.cpp`,
  `telemetry/crossfire.cpp`, `pulses/crossfire.cpp`, `targets/tx16smk3/hal.h`.
- EdgeTX issues/PRs: [#7759](https://github.com/EdgeTX/edgetx/issues/7759) (MK3 drift),
  [#7090](https://github.com/EdgeTX/edgetx/issues/7090) (JST-GH headers),
  [#7854](https://github.com/EdgeTX/edgetx/issues/7854) /
  [#7855](https://github.com/EdgeTX/edgetx/pull/7855) (AUX2 power),
  [#7056](https://github.com/EdgeTX/edgetx/pull/7056) (USART3 mod),
  [#7317](https://github.com/EdgeTX/edgetx/pull/7317) (CRSF GPS time),
  [#7763](https://github.com/EdgeTX/edgetx/pull/7763) (3.0 drift learning).
- [Taxom/tx16smk3-rtc-tools](https://github.com/Taxom/tx16smk3-rtc-tools): syncing the MK3 clock over USB.
- [delhatch/ESP32_to_Primex](https://github.com/delhatch/ESP32_to_Primex): the same NTP→NMEA idea for wall clocks.
- [tzapu/WiFiManager](https://github.com/tzapu/WiFiManager) for the setup portal.
- Calendar algorithms after Howard Hinnant's [date algorithms](http://howardhinnant.github.io/date_algorithms.html).

Not affiliated with RadioMaster or EdgeTX. MIT licence: see [LICENSE](LICENSE).
