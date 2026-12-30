# edgetx-time-sync

**An ESP32-C3 that gets the time from NTP over Wi-Fi and makes an EdgeTX radio set its real-time clock.** It
plugs into a serial (AUX) port and poses as a GPS receiver, or answers a small Lua script, or sits in the module bay
and poses as a CRSF module. EdgeTX then corrects its own clock, exactly as it would from a real GPS.

> ⚠️ **Project status: early, tested in one radio.** It works in a RadioMaster TX16S MK3 (EdgeTX 2.12.6, a XIAO
> ESP32-C3 on UART5 in GPS mode, 2026-12-14): EdgeTX set its clock from it, and the radio tool works. Everything else
> (other radios, the LUA-only route, the CRSF bay, the SuperMini) is designed from the EdgeTX source code and
> datasheets, unit-tested, built by CI and bench-tested over USB, but not yet tried in a radio. Pin orders come from
> silkscreens and forum reports and must be measured ([procedure](docs/electrical.md#2-measure-before-you-plug-in)).
> Reports from people who try it are very welcome ([what is still untested](https://github.com/nesquikm/edgetx-time-sync/issues/2)).

<img src="docs/photos/tx16s-mk3-xiao-on-uart5.jpg" width="640" alt="A XIAO ESP32-C3 on its pigtail, plugged into the UART5 header of an open TX16S MK3">

*A XIAO ESP32-C3 on a 4-wire pigtail, plugged into the UART5 header of an open TX16S MK3: the first test inside a
radio, 2026-12-14. How to build it: [installing it in a TX16S MK3](docs/install-tx16s-mk3.md).*

## What to expect

EdgeTX decides when its clock gets corrected, not this device. The rules below are the same on every route and in
every EdgeTX version from 2.12.6 on:

- **Right to within 20 s, not to the second.** EdgeTX corrects the clock only when it is **more than 20 s off**,
  counted in whole seconds, too fast or too slow. **21 s is the smallest offset it fixes.** A clock that is 20 s off
  or less is left alone, however long you wait. Once corrected, it is right to within about 1 s; it is corrected
  again only after it drifts more than 20 s.
- **Nothing in the first minute after power-on, then at most once a minute.** Expect the right time **1–2 minutes
  after power-on** on the GPS port route, a few minutes on the LUA-only route
  ([why](docs/lua-only-route.md#when-the-clock-gets-corrected)), and about 2 minutes with the clock-sync model
  selected on the CRSF bay route.
- **Adjust RTC must be ON**, and it is off by default. EdgeTX adds your *Time zone* setting to the UTC it receives.
  It does no daylight saving: change the time zone yourself.
- **Not at 00:00 or 23:59 UTC.** EdgeTX skips those two minutes.
- **No message, no sound.** EdgeTX does not tell you when it corrects the clock. On the AUX-port routes the radio
  tool's *Test* (*Test clock* on monochrome radios) shows the difference ([radio-tools.md](docs/radio-tools.md)).
  The CRSF bay route has no radio tool: check the clock by hand.
- **To test it,** set the radio clock a minute or more wrong, then power-cycle and wait 2–3 minutes on the GPS port
  route, a few minutes on the LUA-only route; on the CRSF bay route, select the clock-sync model for about 2
  minutes. Setting it a few seconds wrong tests nothing: EdgeTX leaves it alone.

All of this is EdgeTX's `rtcAdjust()`: `RTC_ADJUST_TRESHOLD` 20 s (the comparison is `diff > 20`) and
`RTC_ADJUST_PERIOD` 60 s. It is the same code in [v2.12.6](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/rtc.cpp#L450-L495)
(also the `2.12` branch and the 2.12.7 backport branch), v3.0.0-rc1, the `3.0` branch and
[`main`](https://github.com/EdgeTX/edgetx/blob/29673f6cd09825fce5222fd304079a5e7b3bbd7f/radio/src/rtc.cpp#L446-L491)
at `29673f6` (✅ read 2026-12-16). EdgeTX 3.0's drift learning ([below](#why)) changes how well the clock keeps
time between corrections, not these rules.

## Why

Radio real-time clocks drift. One TX16S MK3 owner measured **+289 ppm ≈ +25 s per day** with the radio powered off
([EdgeTX #7759](https://github.com/EdgeTX/edgetx/issues/7759)). The clock stamps your flight logs and is shown in the top bar. EdgeTX 2.12 has no network
time, but it **can** set its clock from a GPS, or from a GPS-time telemetry sensor. So we give it one that knows the
time from the internet.

EdgeTX 3.0 learns the clock's drift by itself ([PR #7763](https://github.com/EdgeTX/edgetx/pull/7763)). It is not in
2.12.x, and 3.0 is only a release candidate (v3.0.0-rc1) so far. 3.0 learns from this device's corrections too, but
only on a radio that drifts **less than 200 ppm** (`RTC_CALIB_MAX_PPM`), and not from a correction that comes less
than a day after the previous one (`RTC_CALIB_MIN_ELAPSED`). It still sets the clock every time. The +289 ppm radio
from #7759 is over that limit, so 3.0 would learn nothing from it; this device keeps such a radio right anyway (🟡
from reading the v3.0.0-rc1 `rtc.cpp`, untested). Every route (GPS port, LUA-only, CRSF bay) feeds 3.0 the same corrections, through the same `rtcAdjust()`: see
[which route](docs/install.md#gps-port-or-lua-only-which-one).

## How it works

```
 Wi-Fi ──► ESP32-C3 ──NTP──► UTC ──┬─► NMEA $GPGGA + $GPRMC, 10×/s, 9600 baud ──► AUX port in GPS mode
                                    ├─► time reply to a Lua script, 115200 baud ──► AUX port in LUA mode
                                    └─► CRSF GPS-time frame ──────────────────────► module bay (CRSF)
                                                       EdgeTX: "Adjust RTC" ──► rtcAdjust() ──► clock set
```

1. At power-up the ESP32 joins a known Wi-Fi network at **8.5 dBm** transmit power, asks NTP for the time, and
   **switches Wi-Fi off**. That normally takes a few seconds. If it fails, it tries once more and then leaves Wi-Fi off
   until the next power-up, unless you switch the [late retry](docs/wifi-setup.md#late-retry) on.
2. From then on it hands the radio UTC from its own clock: as an NMEA GPS (status `V` until it has synced, then `A`;
   GGA always carries fix quality 0, so the radio never shows a fake position), as an answer to a Lua script, or as
   a CRSF frame.
3. EdgeTX, with *Adjust RTC* on, calls `rtcAdjust()`. That function checks at most once a minute and only corrects
   the clock if it is **more than 20 s off**. It adds your *Time zone* setting.

## Will it work on my radio?

The short answer, on stock EdgeTX 2.12. The full table, with where the port is and how to power the ESP32:
**[docs/radios.md](docs/radios.md)**.

| Route | Radios |
|---|---|
| **GPS port** (simplest) | RadioMaster TX16S MK3, TX16S MK1/MK2, TX15, GX15; Jumper T16, T18, T15 (F429); FrSky X10/X10S; HelloRadioSky V16; Fatfish F16; Senduwing H17 |
| **LUA-only** | all of the above, plus RadioMaster Boxer, Pocket, Zorro, GX12, TX12 MK2, GX10; Jumper T15 H7, Bumblebee; HelloRadioSky V12, V14; FrSky X9E, X12S (its built-in GPS takes the GPS port). ❓ MT12, V15 |
| **CRSF bay** (experimental, EdgeTX ≥ 2.12.1) | almost every radio with an external module bay that runs 2.12.1 or later; the only option on radios without a usable AUX port (e.g. Jumper T14, T20, FrSky X10 Express, iFlight Commando 14) |
| **None** | iFlight Commando 8 (no clock in EdgeTX); RadioMaster T8 family, T8L, and TX12 MK1 (stock builds); the STM32F2 radios whose last EdgeTX is 2.11 (QX7, X9 Lite, X-Lite, Jumper T12, T-Lite v1, T-Pro v1, BetaFPV LiteRadio 3 Pro), and the T-Lite v2 (STM32F4, no AUX port, no 2.12 build) |

Many entries rest on the EdgeTX source alone: where the port physically is, and what power it offers, is still ❓ for
several radios. Check your radio's notes.

## The routes

| | **GPS port** | **LUA-only** | **CRSF bay** (experimental) |
|---|---|---|---|
| How | The ESP32 streams NMEA into an AUX port in **GPS** mode | A background Lua script asks the ESP32 for the time over an AUX port in **LUA** mode | The ESP32 sits in the external module bay and sends a CRSF GPS-time frame |
| Radio needs | a free GPS port (11 radios) | an AUX port and EdgeTX 2.12 | an external bay and EdgeTX **2.12.1** or later |
| Wiring | 4 wires: GND, power, RX, TX (2 resistors) | the same 4 wires | bay: VBAT via a 0.5 A polyfuse and a 5 V buck, GND, S.Port (1 resistor) |
| Radio setup | the port = GPS, *Adjust RTC* ON | the port = LUA, *Adjust RTC* ON, a Global Function, and a *Date* sensor **in each model** | a dedicated "Clock sync" model with the internal RF module off, *Adjust RTC* ON, a *Date* sensor |
| Works in | every model | every model that has the sensor | only the clock-sync model |
| Radio tool | switch the port to LUA while you use it | yes, on the same port | no (no Lua link) |
| Firmware | NMEA build | NMEA build | CRSF build |
| Details | [install.md](docs/install.md) | [lua-only-route.md](docs/lua-only-route.md) | [crsf-bay.md](docs/crsf-bay.md) |

**One cable serves both AUX routes.** The ESP32 sends NMEA on its GPIO6 until a Lua script talks to it, and answers
the script from then on. So the same 4 wires work with the port set to **GPS** (recommended where offered: the clock
syncs in every model, nothing else to set up) or to **LUA** (the radio tool, setup, firmware updates, and the LUA-only
route). Radios with two AUX ports can also use [two connectors](docs/install-tx16s-mk3.md#alternative-two-connectors):
NMEA on one, the Lua link on the other.

**RadioMaster TX16S MK3:** one connector on **UART5 (AUX1)**, no diode, as long as you keep AUX1's *Port power* ON
(it is OFF on a fresh radio setup: switch it on once). Prefer UART5 over USART3: AUX2 disappears in Bluetooth builds
(and, from EdgeTX 3.0, `KCX_BTAUDIO` builds). Step by step:
[install-tx16s-mk3.md](docs/install-tx16s-mk3.md).

## Quick start

1. **Look up your radio** in [radios.md](docs/radios.md): the route, the port, and how to power the ESP32.
2. **Get the parts** ([bill of materials](#bill-of-materials)).
3. **Flash the ESP32** with a [release](docs/firmware.md#download-a-release): `merged-<env>.bin` at 0x0 for a first
   install, from Espressif's [browser flasher](https://espressif.github.io/esptool-js/). `<env>` is `xiao_esp32c3` or
   `supermini_esp32c3` (GPS port and LUA-only routes), or the same with `_crsf` (CRSF bay route). Details, building,
   options: [firmware.md](docs/firmware.md).
4. **Set up Wi-Fi**: the setup portal never opens by itself. Unplug and replug the ESP32's USB, then **press BOOT
   within 3 s** and let go (or, once it is wired with the Lua link, use the radio tool's *Open setup portal*): the
   ESP32 opens the access point **`TimeSync-Setup`**; join it with a phone and add your networks. Add your phone's
   hotspot too. Details: [opening the portal](docs/wifi-setup.md#opening-the-portal), [wifi-setup.md](docs/wifi-setup.md).
5. **Bench test** it on USB with a 3.3 V USB-UART adapter or a Flipper Zero ([below](#bench-test-before-installing-flipper-zero)).
6. **Wire and install** it: [install.md](docs/install.md) for any radio, [install-tx16s-mk3.md](docs/install-tx16s-mk3.md)
   for the worked example (TX16S MK3: one connector on UART5/AUX1, no diode), [crsf-bay.md](docs/crsf-bay.md) for
   the bay. **Measure every pin first.**
7. **Radio settings**: *Adjust RTC* **ON** and your *Time zone* (SYS → Radio Settings → GPS on colour radios, the
   GPS section of the radio setup page on monochrome ones), and the port's mode (SYS → Hardware). The LUA-only route also needs its script and a sensor per model.
8. **Test**: set the radio clock 1 minute wrong, reboot the radio, and wait 2–3 minutes. Or use the radio tool's
   *Test*. EdgeTX leaves a clock that is 20 s off or less alone, so a few seconds wrong tests nothing
   ([what to expect](#what-to-expect)).

![One connector to an AUX port](docs/wiring-one-connector.svg)

## Bill of materials

| Part | Notes |
|---|---|
| **Seeed XIAO ESP32C3** *or* **ESP32-C3 SuperMini** | XIAO: well documented, 1 A LDO behind a 500 mA polyfuse, external U.FL antenna (included): **attach the U.FL antenna before the first USB power-up, flashing included**. SuperMini: tiny and cheap with a PCB antenna. **Get one with the ME6211 regulator** (about 500 mA, typical), not a 200 mA XC6206 clone. Community lore for telling them apart: a 5-pin chip marked `65..` is the ME6211, a 3-pin one marked `662x` (often `662K`; the last character varies) the XC6206. |
| **A cable for your radio's port** | Per radio ([radios.md](docs/radios.md)). E.g. a JST-GH 1.25 mm 4-pin pigtail for the TX16S MK3's UART5 header. Wire colours are arbitrary: map them with a meter. |
| **Two 1 kΩ resistors** (any small ones: ¼ W through-hole or 0805) | **Required**, one in each signal wire, at the ESP32 end under heat-shrink (one for the CRSF bay route). They current-limit wiring mistakes and power mismatches ([why](docs/electrical.md#12-why-each-signal-wire-has-a-resistor)). |
| *(only if the ESP32 can be unpowered while the radio is on)* a **small-signal Schottky diode**: BAT43, BAT85 or 1N5711 (DO-35), or a plain BAT54 (SOT-23; not BAT54A/C/S) | In the radio-TX wire, band towards the radio. A power Schottky (1N5817, SS14) is too slow at 115200 baud ([when and why](docs/electrical.md#13-when-the-radio-tx-line-needs-a-schottky-diode)). |
| *(some radios, and the bay)* **5 V buck converter**, ≥ 0.5 A | For a 3.3 V-only port, a port with no power pin, a pack-voltage pin, or the module bay. Its input rating depends on what feeds it: 24 V or more for the bay ([power options](docs/electrical.md#14-where-the-esp32-gets-its-power), [bay buck](docs/crsf-bay.md#wiring)). |
| *(the bay only)* a **resettable polyfuse**, ~0.5 A hold, 24 V or more | In the bay's VBAT lead, before the buck: a short in the bay is otherwise fed straight from the pack ([why](docs/crsf-bay.md#wiring)). |
| 22–47 µF / ≥ 10 V capacitor (optional, last resort) | Across 5V/GND at the ESP32, only if you see brownout resets. Use an **aluminium electrolytic** (or polymer) and **mind its polarity**. **Never a solid tantalum** on a hot-switched rail. A ceramic only with about 1 Ω in series. Keep it small ([electrical §1.5](docs/electrical.md#15-the-esp32-boards-power-path-regulator-current)). |
| Heat-shrink, **Kapton tape**, double-sided **foam tape**, a small zip tie | Mounting and insulation. No 3D printing needed. |
| Multimeter and a 10 kΩ resistor | **Required.** You must identify the pins ([procedure](docs/electrical.md#2-measure-before-you-plug-in)). |

## The radio tools

With the port in **LUA** mode, the **TimeSync** tool (*SYS → Apps*; *Tools* in EdgeTX 3.x and on monochrome radios)
shows the sync status and the network in use, runs a sync test that compares the radio's clock with the ESP32's,
syncs now, edits the saved networks, opens the setup portal, and installs a new ESP32 firmware from the SD card. The
colour tool fits every colour screen (all five sizes are tested in simulation; ✅ on a radio: the 800×480 TX16S MK3,
2026-12-14). On the LUA-only route it checks that
route's settings and can set the radio's clock on the spot. A smaller monochrome tool (128×64 and 212×64) shows the
status, compares the clocks, syncs now, reorders or forgets networks, opens the portal and checks the LUA-only setup;
it has no text entry and no firmware update (🟡 simulated only). One zip, one folder: the tool picks the colour or the
monochrome version itself. Details and installing the scripts: [radio-tools.md](docs/radio-tools.md). The protocol:
[lua-link.md](docs/lua-link.md).

## Bench test before installing (Flipper Zero)

Test everything on the desk first: the ESP32 on its own USB, and a **Flipper Zero** (*GPIO → USB-UART Bridge*) or any
**3.3 V** USB-UART adapter as the radio's stand-in. Signal wires and one common GND only, never a 5 V or 3.3 V pin.
`tools/check_nmea.py` checks the NMEA output, `tools/lua_link.py` drives every command of the Lua link, and
`tools/send_nmea.py` plays a fake GPS into the radio before the ESP32 goes in. The full procedure and the PASS list:
**[bench-test.md](docs/bench-test.md)**.

## What the EdgeTX source taught us

All at tag v2.12.6:

| Behaviour | Consequence for this design | Source |
|---|---|---|
| The GPS port exists only on targets that compile `INTERNAL_GPS`: 12, of which 11 have it free (the X12S's goes to its built-in GPS) | Radios without one use the LUA-only or the CRSF route | [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp) lines 526–528, [radios.md](docs/radios.md) |
| The GPS port starts at 9600 baud and auto-detects. It **switches to the next baud rate whenever ~200 ms pass without a byte**, locked or not, and it only locks onto NMEA after 2 s of GGA frames arriving less than 0.5 s apart | We send a **GGA+RMC pair every 100 ms** (10 Hz, 79 bytes ≈ 82 ms of line time) from a dedicated task, so the line is never silent for long. A 1 Hz stream would keep losing the baud rate | [`gps.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps.cpp) `gpsWakeup`, `autodetectProtocol` |
| Only **GGA** counts as a valid frame for the lock. **RMC** with status `A` triggers `rtcAdjust()` | Always GGA first, then RMC | [`gps_nmea.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps_nmea.cpp) |
| NMEA has a **2-digit year**; EdgeTX adds 2000 | An ESP32 that hasn't synced reads 1970, which would become **2070**. We send status `V` until NTP has synced and the year is 2024–2099 | `gps_nmea.cpp`, `rtc.cpp` |
| A Lua script can feed a *Date* sensor with `setTelemetryValue(..., UNIT_DATETIME)`, and that sensor calls `rtcAdjust()` too | The LUA-only route, on stock firmware | [`api_general.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/lua/api_general.cpp) lines 2071–2109, [`telemetry_sensors.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/telemetry_sensors.cpp) lines 139–158 |
| Monochrome radios read an AUX port through a **32-byte** buffer, colour radios 512 | Short replies for monochrome radios ([lua-link.md](docs/lua-link.md)) | [`aux_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/aux_ports.cpp) lines 32–37 |
| `rtcAdjust()` does nothing in the **first ~60 s** after the radio boots, then checks at most **once per 60 s** (every check uses up the minute, even one that changes nothing), and only corrects errors **> 20 s** (whole seconds, either way). Unchanged in 3.0.0-rc1 and `main` | The clock is right (to within 20 s) about 1–2 minutes after power-on ([what to expect](#what-to-expect)) | [`rtc.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/rtc.cpp#L450-L495) lines 450–495 |
| It skips the minutes **00:00 and 23:59** (UTC) but still uses up its 60 s window | We send `V` during those two minutes | `rtc.cpp` |
| *Adjust RTC* is **off by default** | Every install has to switch it on once | [`edgetx.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/edgetx.cpp) line 330 |
| The checksum must be **uppercase** hex | Uppercase it is | `gps_nmea.cpp` |
| A CLI `set rtc` is only offered on USB, not on the AUX ports | That's why we pose as a GPS | `gui_common.cpp` `isSerialModeAvailable` |

## Limitations

- After a sync the radio clock can still be **up to 20 s off**: EdgeTX only corrects errors over 20 s (21 s and up;
  [what to expect](#what-to-expect)). For second-exact time, use the CLI `set rtc` over USB.
- **Nothing happens in the first ~60 s** after the radio boots. After that the radio checks once a minute. The
  LUA-only route can take a few minutes after power-on ([why](docs/lua-only-route.md#when-the-clock-gets-corrected)).
- No Wi-Fi known at the field and no phone hotspot means no sync. A hotspot switched on after the two power-up
  attempts (over after about a minute when no network is in range, est. from the code) is too late, unless you use *Sync now*, power-cycle, or have the
  [late retry](docs/wifi-setup.md#late-retry) on.
- The radio keeps whole seconds only, and the sentence takes ~0.1 s to arrive, so even a fresh correction lands
  up to about 1 s behind. That is irrelevant next to the 20 s threshold.
- Time zone and DST are the radio's settings, not ours.
- With the defaults Wi-Fi may be active during the first **~3 minutes** after the ESP32 powers up (two attempts; the
  window opens ~3 s after power-up, then the hard limit `TSYNC_WIFI_WINDOW_S` = 150 s, plus up to ~10 s for a
  blocking scan to return). Wait about 3 minutes after power-on before flying, or set `TSYNC_MAX_ATTEMPTS` to 1
  (about 1 minute worst case, ≤ ~75 s: the ~3 s start delay, Wi-Fi's start (≤ 1 s), a scan of up to ~10 s (6.8–7.8 s
  measured; the Arduino core waits 10 s at most), at most 30 s of joins
  however many networks are known, and the 30 s NTP timeout). The setup portal, which only runs when you ask for
  it, is separate.
- The **[late retry](docs/wifi-setup.md#late-retry)** (off by default) goes on after those 3 minutes: if the power-up
  sync failed, one more attempt every 30 minutes (adjustable) until the first sync. A retry can switch Wi-Fi on in
  flight; a small telemetry loss is possible.
- At most **5 networks** in the portal (a full list refuses new ones), and up to 3 of the known networks in range get
  a full 10 s join per attempt (30 s budget).
- NMEA years run 2000–2099. This build (Arduino-ESP32 2.x) uses a 32-bit `time_t`, so **any** build of it stops
  working in January 2038 (it fails safe: the year guard sends status V and the radio is left alone). Rebuild with a
  newer core before then.
- The **LUA-only route** needs a *Date* sensor in each model, and pauses while any Lua tool is open.
- The **CRSF bay route** is **experimental** ([docs/crsf-bay.md](docs/crsf-bay.md)), works only in its own model,
  and has no Lua link.
- With the Lua link, **Scan** and **Sync now** switch Wi-Fi on whenever you press them (capped power, a few
  seconds): not in flight. Passwords typed in the colour tool are visible on screen (EdgeTX has no password field),
  and networks added from the radio are stored without a test join.
- Lua link changes made while a sync attempt runs take effect at the next attempt (`pend` in the status).
- A firmware update from the radio takes ~4 minutes on a colour radio (the radio's serial FIFO, not the baud rate,
  is the limit: [docs/lua-link.md §7.6](docs/lua-link.md#76-why-not-faster)) and is 🟡 bench-tested on an ESP32-C3, not yet in a radio. It can't
  repair a firmware whose Lua link works but that misbehaves otherwise: that needs USB.

## Troubleshooting

| Symptom | Check |
|---|---|
| Radio shows no GPS data at all | The port's mode = GPS; the ESP32's TX (GPIO6 on one connector, GPIO21 on two) goes to the port's **RX**; 9600 baud is automatic; the ESP32 has power (LED, USB log). After the tool was open, NMEA resumes about 90 s after its last request |
| GPS data present but the clock never changes | *Adjust RTC* is ON; wait > 2 min; the clock must be > 20 s off; the USB log must show an NTP time |
| LUA-only route: the clock never changes | A firmware newer than v0.1.0 (the script needs its `TIME` command); *Adjust RTC* ON; the port = LUA; the Global Function's switch ON and not disabled in this model; a *Date* sensor in **this** model; no tool open; wait a few minutes ([details](docs/lua-only-route.md)). The tool checks all of these: *What to check* (colour) or *Setup check* (monochrome) |
| Clock off by whole hours | The radio's **Time zone** setting |
| ESP32 resets in a loop (brownout in the log) | A weak 5 V: lower `TSYNC_WIFI_TX_POWER`, add the 22–47 µF electrolytic capacitor, check the regulator (XC6206 clones), or give it a separate supply ([power](docs/electrical.md#14-where-the-esp32-gets-its-power)) |
| Never connects | The SSID/password; it must be 2.4 GHz (the ESP32-C3 has no 5 GHz) and not hidden. The USB log shows the scan (`known in range`) and each network tried in order. `none of the known networks in range`: too weak (below `TSYNC_WIFI_MIN_RSSI`) or not there. Antenna inside the shell: try the XIAO's external antenna |
| Joins the "wrong" network | Networks are tried in priority order, not by signal: `secrets.h` in file order, then the portal's (order on *Saved networks*, Up/Down) |
| Portal says "The list is full" | Five networks saved: forget one on *Saved networks* first |
| Forgot the portal password | Bench only: BOOT within 3 s of power-up, held 10 s ([details](docs/wifi-setup.md#forgot-the-portal-password)); erases the portal's networks too and resets the late retry |
| `[portal] the stored setup password is unreadable, invalid or lost: portal disabled` | Flash damage or an old/odd value: do the BOOT 10 s reset |
| `saved network list has an unknown (newer) format` | Written by a newer firmware: kept, but not used; *Forget all* (or the BOOT reset) clears it |
| Can't open the portal in the radio | The radio tool's *Open setup portal*. The power-toggle trick needs a port with *Port power*, and the diode if the radio's TX is wired to the ESP32; toggle OFF→ON 3×, each OFF ≥ 2 s and each ON ≥ 1 s but under 2 s; measure that the 5 V really switches; SuperMini: try each OFF for 5 s; otherwise use BOOT on the bench ([wifi-setup.md](docs/wifi-setup.md#opening-the-portal)) |
| Radio tool: "No answer from the ESP32" | The tool's *What to check* page; the port = **LUA** (and no other port in LUA mode); the ESP32 has power; the wiring: ESP32 GPIO6 → 1 kΩ → the port's **RX** (not CS: swap the two if unsure), the port's **TX** → 1 kΩ (→ diode, band towards the radio) → GPIO20 (diode test: [electrical §1.11](docs/electrical.md#111-testing-the-diode-and-the-back-feed)); not a CRSF build; `lua_link.py` on the bench (bench test (c)) |
| Radio tool: "Garbled reply" (monochrome: *Garbled reply, 3 tries* or *Garbled reply: check the wiring*; colour: *Something answers, but garbled*) | The ESP32 answers, but its replies arrive damaged (three times in a row, or a reply that doesn't read as one): try again; if it stays, the same wiring checks as for *No answer*, and the port's baud rate (115200) |
| Radio tool: "The Wi-Fi setup portal is open" | The setup portal is running (power trick, BOOT or the tool's button); the tool reconnects after the ESP32 restarts (≤ 10 min) |
| Radio tool *Test*: "refused the login: wrong password?" | The access point rejected the handshake (Wi-Fi driver reasons 14, 23, 202): add the network again with the right password |
| Radio tool *Test*: "didn't finish the login in time: weak signal, or a wrong password?" | The handshake timed out (driver reasons 15, 204): a weak signal does that with the right password too (reason 15 at −66 dBm on the bench). Move the ESP32 or the access point closer; if it repeats at a good signal, add the network again with the right password. (v0.1.0 said "wrong password?" for these as well) |
| Radio tool: "No reply yet" (… busy) | Normal for up to ~11 s while a sync attempt starts (after *Sync now*, power-up, adding the first network, 30 s after a failed attempt, and at a late retry if you switched it on): the tool asks again by itself. A change (*Up*, *Forget* ...) that got "No reply yet ... may still do it" may have been done: check the list before repeating it |
| Radio tool *Test*: the difference stays over 20 s | *Adjust RTC* ON (the tool warns when the saved settings say OFF); on one connector switch the port back to GPS and wait 2–3 minutes; on two connectors the GPS port = GPS and its RX wire from GPIO21; EdgeTX checks at most once a minute and not in the first minute after power-on |
| Radio tool: "Wi-Fi is busy" | A sync attempt or a scan is running: try again when the status shows Wi-Fi off. *Add from scan* ("waiting to scan") and *Update* ("retrying") wait by themselves |
| Update: the file is greyed out | Its reason is shown: use `firmware-<env>.bin` for **your** board (not `merged-*.bin` or `update-*.bin`, which are for USB, not a CRSF build); a too-big or damaged file needs a fresh copy |
| Flashed over USB, but the old firmware still runs (the tool or the USB log shows the old version, or NMEA instead of CRSF) | An app image (`firmware-*.bin`) written at 0x10000: after an odd number of successful (confirmed) updates over the Lua link the boot selection points at the second app slot (0x150000), so the old firmware keeps booting and esptool still reports success. Flash `update-<env>.bin` at **0xe000** (keeps the settings) or `merged-<env>.bin` at **0x0** (erases them): both reset the boot selection |
| Flashed over USB, and now the board doesn't boot (the USB log shows only the ROM repeating `invalid header: 0x00000001`; the SuperMini's blue LED stays dark) | `update-*.bin` written at 0x0 overwrites the bootloader. Nothing is damaged: flash `merged-<env>.bin` at **0x0** (BOOT-button dance if the flasher doesn't connect); that erases the settings. `update-*.bin` belongs at **0xe000** |
| Saved networks and the portal password gone after a USB flash | `merged-*.bin` at 0x0 erases the settings area: set them up again in the portal (an open first setup). Next time update with `update-<env>.bin` at **0xe000**, `pio run -t upload` or over the Lua link |
| Update: "too old to update from the radio" | The ESP32 runs firmware from before link updates: flash it over USB once (`update-<env>.bin` at 0xe000 keeps its settings) |
| Update: "rolled back" | The new firmware crashed or was reset before the tool confirmed it (or, seen later on the Update page, nothing used the link within 5 min of the restart, or the radio went off first): the old one runs again. Retry with the tool kept open; if it rolls back again, check that firmware on the bench (`lua_link.py update`, USB log) |
| Update: "No answer after the restart" | Keep the tool open a little longer; otherwise power-cycle the radio: you then get the old firmware back (rollback) or, if it had been confirmed, the new one |
| Update: *The firmware file is damaged*, *The ESP32's check of the new firmware failed* or *Writing the ESP32's flash failed* (link errors `ER HASH` / `VERIFY` / `FLASH`) | A damaged copy (copy the file again) or a flash write error; the old firmware stays in any case |
| GPS never locks although the USB log shows NMEA going out | Power-cycle the radio, or set the port (SYS → Hardware) to **OFF** and back to **GPS**, which restarts EdgeTX's protocol detection. Rare: noise on the line at the wrong baud rate (e.g. the ESP32's boot log) can make EdgeTX's auto-detection settle on the u-blox binary protocol, which it keeps until the port is set again or the radio restarts (it falls back on its own only if NMEA had already locked since the radio booted). It never sets a wrong time that way, it just gets none |
| CRSF bay route: the *Date* sensor stops updating | Reselect the model (or restart the radio): a reply the radio received cut short can leave EdgeTX waiting for the rest of a frame ([docs/crsf-bay.md](docs/crsf-bay.md#limits-that-make-this-the-second-choice)) |
| Board does nothing after plugging in USB with BOOT pressed | It's in the ROM bootloader (that's how flashing works). Unplug, plug in, *then* press BOOT within 3 s for the portal (and hold it 10 s only for the reset) |

## Documentation

| Page | What it covers |
|---|---|
| [docs/radios.md](docs/radios.md) | Every EdgeTX radio: which routes work, where the port is, how to power the ESP32 |
| [docs/install.md](docs/install.md) | Installing it in any radio, step by step |
| [docs/install-tx16s-mk3.md](docs/install-tx16s-mk3.md) | The worked example: TX16S MK3, one or two connectors |
| [docs/lua-only-route.md](docs/lua-only-route.md) | The LUA-only route: setup, the *Date* sensor, when the clock gets corrected |
| [docs/crsf-bay.md](docs/crsf-bay.md) | The CRSF bay route (experimental) |
| [docs/electrical.md](docs/electrical.md) | Why the wiring is what it is; the measuring procedure; the MK3's sourced facts |
| [docs/firmware.md](docs/firmware.md) | Release images, building, flashing, options |
| [docs/wifi-setup.md](docs/wifi-setup.md) | The setup portal, the network list, security |
| [docs/radio-tools.md](docs/radio-tools.md) | The radio's Lua tools and firmware updates from the SD card |
| [docs/bench-test.md](docs/bench-test.md) | Testing on the desk before installing |
| [docs/lua-link.md](docs/lua-link.md) | The Lua link protocol (specification) |
| [CHANGELOG.md](CHANGELOG.md) | What changed in each release |

## Repository layout

```
lib/tsync_core/   pure C++: NMEA builder, CRSF frame + CRC8 + baud hunt, calendar maths, sync policy,
                  Lua link line codec + command handler, firmware update session + image check + SHA-256,
                  Wi-Fi/NTP schedule + its diagnosis (DIAG), NTP client, network list + priority + portal password (network_manager),
                  portal pages, BOOT gesture, power-cycle trigger, captive DNS parser (no Arduino)
lib/DNSServer/    our bounds-checked DNSServer, used by WiFiManager instead of the framework's
src/              Arduino firmware (Wi-Fi, NTP, portal, output task, Lua link glue)
radio/            the radio's Lua scripts for the SD card (SCRIPTS/TOOLS/TimeSync: main.lua launcher,
                  color.lua colour UI, link.lua protocol, selftest.lua Test + What to check, update.lua
                  firmware update, mono*.lua monochrome tool; SCRIPTS/FUNCTIONS/tsync.lua LUA-only clock)
test/             Unity tests, run natively: pio test -e native (includes a timing model of the
                  radio's GPS auto-baud and rtcAdjust); test/vectors: the Lua link's shared test
                  vectors, also run by test/lua (run.sh: host Lua 5.3, LUA_32BITS, mocked EdgeTX API)
                  and test/python (python3 -m unittest discover -s test/python); test/hw: the bench
                  helpers (esp32_emu.cpp, an ESP32 emulator on a pseudo-terminal; lbench.lua, the update
                  driver; the screen mock and EdgeTX shim); test/edgetx: tsync.lua and the update driver
                  inside EdgeTX's own test build (run.sh, bridge.sh)
tools/            check_nmea.py bench checker, send_nmea.py fake GPS, lua_link.py Lua-link client (also
                  updates the firmware, runs the sync test), merge_bin.sh (merged, update + app images),
                  package_release.sh (the release set), fw_version.py (git commit into the version),
                  lua_bench.py (the radio's real Lua tool and update against an ESP32 or the emulator),
                  check_dns_override.sh, check_cxx11.sh, check_wm_strings.py
.github/          CI (ci.yml), tagged releases (release.yml, release-notes.md), Dependabot
                  (dependabot.yml: the workflows' pinned actions)
docs/             the pages above, the wiring drawings (wiring-*.svg) and photos of the build (photos/)
```

How the build makes sure WiFiManager uses `lib/DNSServer`: [firmware.md](docs/firmware.md#checking-the-dns-override);
and its own strings with the status line blanked: [firmware.md](docs/firmware.md#wifimanagers-strings).

## Credits and references

- [EdgeTX](https://github.com/EdgeTX/edgetx), source read at tag
  [v2.12.6](https://github.com/EdgeTX/edgetx/tree/v2.12.6): `gps.cpp`, `gps_nmea.cpp`, `rtc.cpp`,
  `telemetry/crossfire.cpp`, `telemetry/telemetry_sensors.cpp`, `lua/api_general.cpp`, `pulses/crossfire.cpp`,
  `boards/generic_stm32/aux_ports.cpp` and every `targets/*` folder.
- EdgeTX issues/PRs: [#7759](https://github.com/EdgeTX/edgetx/issues/7759) (MK3 drift),
  [#7090](https://github.com/EdgeTX/edgetx/issues/7090) (JST-GH headers),
  [#7854](https://github.com/EdgeTX/edgetx/issues/7854) /
  [#7855](https://github.com/EdgeTX/edgetx/pull/7855) (AUX2 power),
  [#7056](https://github.com/EdgeTX/edgetx/pull/7056) (USART3 mod),
  [#7317](https://github.com/EdgeTX/edgetx/pull/7317) (CRSF GPS time),
  [#7763](https://github.com/EdgeTX/edgetx/pull/7763) (3.0 drift learning); per-radio sources in
  [radios.md](docs/radios.md).
- [Taxom/tx16smk3-rtc-tools](https://github.com/Taxom/tx16smk3-rtc-tools): syncing the MK3 clock over USB.
- [delhatch/ESP32_to_Primex](https://github.com/delhatch/ESP32_to_Primex): the same NTP→NMEA idea for wall clocks.
- [tzapu/WiFiManager](https://github.com/tzapu/WiFiManager) for the setup portal.
- Calendar algorithms after Howard Hinnant's [date algorithms](http://howardhinnant.github.io/date_algorithms.html).

Not affiliated with any radio maker or EdgeTX. MIT licence: see [LICENSE](LICENSE). Except
`include/tsync_wm_strings_en.h`: a copy of WiFiManager's strings, under WiFiManager's MIT licence (its notice is in the file).
