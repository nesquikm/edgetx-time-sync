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
- The spare header **USART3** (AUX2) works the same way. Its reported pin orders conflict, so measure it.

| | Verified | Inferred / unknown: **measure** |
|---|---|---|
| UART5 = AUX1, TX PB6 / RX PB5, power-switch GPIO PB7 | ✅ EdgeTX source | that PB7 really switches the header's 5V pin: 🟡 measure |
| USART3 = AUX2, TX PB10 / RX PB11, power-switch GPIO PC13 | ✅ EdgeTX source | that PC13 really switches the header's 5V pin: 🟡 measure |
| UART5 silkscreen `GND, 5V, RX, TX` | | 🟡 reported on V1.4.4 boards |
| USART3 pin order | | ❓ two sources disagree |
| Connector JST-GH, 1.25 mm pitch | | 🟡 named by an EdgeTX dev, not calipered |
| Header 5 V current budget | | ❓ unknown |
| Header 5 V really follows the port's *Port power* setting | | 🟡 measure (needed for the portal trick) |
| Header 5 V is off while the radio is off (also while it charges on USB-C) | | 🟡 measure |

## Radio settings (EdgeTX 2.12, colour UI)

1. **SYS → Hardware**, *Serial port* section: set **AUX1** to **`GPS`** and switch its **Port power** toggle **ON**
   (it is off on a fresh EdgeTX setup; per the EdgeTX source it switches the header's 5 V, which you confirm with the
   meter). Use AUX2 if you wired USART3. The warning under the port
   ("Warning: Do not exceed 3.3V on TX/RX pins!") is satisfied: the ESP32 drives 3.3 V.
2. **SYS → Radio Settings → GPS** sub-page (the *Radio Settings* tab, also the *Radio Settings* tile of the quick
   menu; the GPS sub-page's header then reads *Radio Setup / GPS*):
   - **Time zone**: your offset from UTC. The ESP32 always sends UTC; the radio applies this offset. EdgeTX has no
     automatic daylight-saving switching, so change it yourself twice a year if your region uses DST.
   - **Adjust RTC: ON**.
3. Power-cycle the radio. After about 1–2 minutes the clock is right (within 20 s).

To test it: set the radio clock deliberately 1 minute wrong, reboot the radio, and wait 2 minutes.

## Firmware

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

If the upload doesn't start: hold **BOOT**, tap **RESET**, release **BOOT**, then upload again.

### Without a toolchain (browser flasher)

1. Get `merged-<env>.bin` (e.g. `merged-supermini_esp32c3.bin`) from the GitHub Actions run of the commit you want (artifact *firmware*), or build it
   yourself with `tools/merge_bin.sh <env>`. It refuses to run while a `secrets.h` exists in `include/`, `src/` or
   `lib/`, or if the firmware was built with credentials some other way (e.g. a `TSYNC_PORTAL_PASSWORD` `-D` flag),
   because the image would then contain them in plain text; move the file away first, or pass `--allow-secrets` for
   an image that only you will flash (`tools/merge_bin.sh --allow-secrets <env>`, which writes
   `merged-<env>-PRIVATE.bin`). The CI artifact only holds the NMEA builds (`xiao_esp32c3`,
   `supermini_esp32c3`). For the [CRSF route](docs/crsf-bay.md), build the image yourself:
   `tools/merge_bin.sh xiao_esp32c3_crsf` or `tools/merge_bin.sh supermini_esp32c3_crsf`.
2. Open Espressif's web flasher **https://espressif.github.io/esptool-js/** in Chrome or Edge. Connect the board
   (BOOT-button dance if needed). Flash the merged file at address **0x0**.
3. Or from a terminal: `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin` (esptool v5 spells it
   `esptool --chip esp32c3 write-flash 0x0 merged-<env>.bin`).

A locally built image is fine for flashing your own board. Maintainers: release images come from CI only; never
attach a locally built `.bin` to a GitHub release, because it embeds paths from the machine that built it.

### Wi-Fi setup: no credentials in the repo

Pick either option, or both:

**A. Setup portal (no recompiling).** The ESP32 opens a Wi-Fi access point **`TX16S-TimeSync`**, which closes after
5 minutes without use, and after 10 minutes in any case. Connect to it with a phone, choose *Configure WiFi*, pick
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
one first. Nothing is ever pushed out to make room.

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

The portal only opens on one of those two triggers, but the second one can happen **by accident**: any three quick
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
the ESP32 out, or reflashing it with a full erase.

**Upgrading from a firmware whose portal kept one network:** on the first boot, that network is moved into the new
list (once) and erased from the Wi-Fi driver's own storage. The first portal session after the upgrade is a first
setup (open, asks for the portal password), unless one is compiled in.

**B. Compile-time list.** Copy `include/secrets.example.h` to `include/secrets.h` (git-ignored), fill in your
networks **in priority order** and flash. Tip: **add your phone's hotspot** last. Then "hotspot on, radio on" syncs
the clock anywhere.

Both lists are used, as one priority list (above). Networks must be **2.4 GHz** and **visible**: the firmware only
joins networks it finds in a scan, so a hidden SSID won't work. The SSID can be at most **31 characters**, although
Wi-Fi allows 32, and a password must be empty (open network), 8–63 characters, or 64 hex digits; a `secrets.h` entry
that breaks this is skipped (the USB log says so).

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

**Status LED (SuperMini):** flicker for 3 s after power-up = "press BOOT now for the portal" (skipped when quick
power-ups open the portal); steady while BOOT is held, then a second of fast flashing = portal password and networks
erased; fast blink = connecting / NTP; slow blink = setup portal; a short blip every 3 s =
synced; a double blip every 3 s = not synced (no network, gave up, or the 30 s pause before the second attempt).

**Power:** Wi-Fi is on only for the few seconds a sync takes, then off. The ESP32 can't deep-sleep afterwards,
because the radio needs the steady NMEA stream to keep its GPS port locked and to re-check its clock every minute.
With the radio off, the ESP32 should be unpowered anyway (🟡 to be confirmed by the "radio off" and "off but
charging" measurements in [install step 3](#installing-it-in-the-radio)).

### Bench test before installing

The USB log shows Wi-Fi, NTP and the UTC time. To check exactly what the radio will see, wire GPIO21 → RX of any
3.3 V USB-UART adapter, GND → GND (adapter TX and VCC unconnected, ESP32 on its own USB), then:

```sh
pip install pyserial
python3 tools/check_nmea.py /dev/ttyUSB0      # Linux; on macOS e.g. /dev/cu.usbserial-XXXX
# checks checksums, order, gaps, UTC, the 2070 trap; fails if no status A is seen in --seconds (default 180)
# and warns if A comes before any V (start it before powering the ESP32, so it sees V first)
```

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
- The back-bay CRSF route is **experimental** ([docs/crsf-bay.md](docs/crsf-bay.md)).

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
| `[portal] the stored setup password is unreadable or invalid: portal disabled` | Flash damage or an old/odd value: do the BOOT 10 s reset |
| Can't open the portal in the radio | Toggle *Port power* OFF→ON 3×, each OFF ≥ 2 s and each ON ≥ 1 s but under 2 s; measure that the header 5 V really switches; make sure the radio's TX is **not** wired to the ESP32 (it would keep the ESP32 powered); otherwise use BOOT on the bench |
| GPS never locks although the USB log shows NMEA going out | Power-cycle the radio, or set the AUX port (SYS → Hardware) to **OFF** and back to **GPS**, which restarts EdgeTX's protocol detection. Rare: noise on the line at the wrong baud rate (e.g. the ESP32's boot log) can make EdgeTX's auto-detection settle on the u-blox binary protocol, which it keeps until the port is set again or the radio restarts (it falls back on its own only if NMEA had already locked since the radio booted). It never sets a wrong time that way, it just gets none |
| CRSF bay route: the *Date* sensor stops updating | Reselect the model (or restart the radio): a reply the radio received cut short can leave EdgeTX waiting for the rest of a frame ([docs/crsf-bay.md](docs/crsf-bay.md#limits-that-make-this-the-second-choice)) |
| Board does nothing after plugging in USB with BOOT pressed | It's in the ROM bootloader (that's how flashing works). Unplug, plug in, *then* press BOOT within 3 s for the portal (and hold it 10 s only for the reset) |

## Repository layout

```
lib/tsync_core/   pure C++: NMEA builder, CRSF frame + CRC8 + baud hunt, calendar maths, sync policy,
                  Wi-Fi/NTP schedule, network list + priority + portal password (network_manager),
                  portal pages, BOOT gesture, power-cycle trigger, captive DNS parser (no Arduino)
lib/DNSServer/    our bounds-checked DNSServer, used by WiFiManager instead of the framework's
src/              Arduino firmware (Wi-Fi, NTP, portal, output task)
test/             Unity tests, run natively: pio test -e native (includes a timing model of the
                  radio's GPS auto-baud and rtcAdjust)
tools/            check_nmea.py bench checker, merge_bin.sh, check_dns_override.sh, check_cxx11.sh
docs/             electrical.md, crsf-bay.md, schematic.svg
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
