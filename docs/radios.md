# Will it work on my radio?

This page lists every radio that EdgeTX builds firmware for, and says which of the three routes can set its clock.
Nothing here has been tested on a radio yet. The verdicts come from reading the EdgeTX source, makers' manuals and
community reports.

Labels:
- ✅ **verified**: read in the EdgeTX source, a datasheet or the maker's manual.
- 🟡 **community report or inferred**: a forum post, a review, a photo, or a conclusion drawn from verified facts.
- ❓ **unknown**: no source found. **Measure it yourself.**

Citations like `targets/horus/hal.h:713-715` are files in EdgeTX's `radio/src/` at tag
[v2.12.6](https://github.com/EdgeTX/edgetx/tree/v2.12.6) unless marked *main* (the 3.0 development branch at commit
`aeed03f`). Web sources were checked 2026-12-13.

## The three routes, in one paragraph each

- **GPS port route.** The ESP32 poses as an NMEA GPS on a serial (AUX) port set to **GPS**. EdgeTX offers the GPS
  mode only on targets that compile `INTERNAL_GPS` (`gui/gui_common.cpp:526-528`, `serial.cpp:248-252`), and only
  5 target CMake files do (`targets/horus/CMakeLists.txt:169-172`, `targets/tx16smk3/CMakeLists.txt:11`,
  `targets/tx15/CMakeLists.txt:12`, `targets/gx15/CMakeLists.txt:10`, `targets/h17/CMakeLists.txt:11`). That gives
  12 targets; on the X12S the GPS port is its built-in GPS (`storage/storage_common.cpp:103-106` sets AUX2 to GPS),
  so **11 radios** have a free GPS port on stock firmware ✅. It works in every model.
- **LUA-only route.** A small background Lua script asks the ESP32 for the time over a port set to **LUA** and feeds
  it to the radio's clock. It needs an AUX port, Lua and a real-time clock, all of which stock firmware has on many
  more radios. It needs a *Date* sensor in each model. See [lua-only-route.md](lua-only-route.md).
- **CRSF bay route** (experimental). The ESP32 sits in the external module bay and poses as a CRSF module that sends
  only the time. It needs **EdgeTX 2.12.1 or later**
  ([PR #7317](https://github.com/EdgeTX/edgetx/pull/7317), milestone 2.12.1 ✅) and an external bay. No case
  opening. See [crsf-bay.md](crsf-bay.md).

Some facts hold for every radio:
- **Treat every AUX pin as 3.3 V logic.** The colour UI prints *"Warning: Do not exceed 3.3V on TX/RX pins!"* under
  each non-USB port (`gui/colorlcd/radio/hw_serial.cpp:68` ✅). The one known exception is the battery-bay port of
  the 2014 Taranis X9D family, which uses RS-232 polarity ([below](#frsky)).
- **"Port power"** (a 5 V switch that EdgeTX drives) exists only on these ports ✅ (`targets/*/hal.h`
  `AUX_SERIAL_PWR_GPIO` / `AUX2_SERIAL_PWR_GPIO`):
  - AUX1 on TX16S MK3, TX15, GX15, H17, TX16S, F16, V16, GX10, T15 H7, V15;
  - AUX2 on TX16S MK3, TX15, GX15, H17, TX16S, T16.
  That a GPIO switches the connector's 5 V pin is 🟡 on every radio: measure it. Every other AUX connector has either
  an unswitched supply, a 3.3 V pad, or no power pin at all.
- **Monochrome radios read their AUX port through a 32-byte buffer**, colour radios through 512 bytes
  (`boards/generic_stm32/aux_ports.cpp:32-37` ✅; no taranis target defines `SDRAM`). The ESP32 keeps its replies
  short for them ([electrical.md §1.10](electrical.md#110-monochrome-radios-the-32-byte-receive-buffer)).
- **Release builds have Bluetooth off**, except where the target forces it on: X10/X10S, X10 Express and X12S
  (`targets/horus/CMakeLists.txt:55,145,153` ✅). `tools/build-common.sh` never passes `BLUETOOTH` ✅. A Bluetooth
  build takes an AUX port away on most radios (noted per radio below).
- **The clock is corrected only when it is more than 20 s off (21 s is the smallest offset fixed), at most once a
  minute, never in the first 60 s after power-on** (`rtc.cpp:450-495` ✅; unchanged in 3.0.0-rc1 and main at
  `29673f6`, `rtc.cpp:446-491` ✅ 2026-12-16). That holds for all three routes. See
  [what to expect](../README.md#what-to-expect).
- **Without a backup cell the clock is lost at every power-off.** EdgeTX reads the cell as *RTC Batt* in the
  hardware screen (`gui/colorlcd/radio/radio_hardware.cpp:140`, `gui/common/stdlcd/radio_hardware.cpp:489-491` ✅).
  Then this project sets the clock again a minute or two after each power-on.

## Summary

Columns: what works on **stock EdgeTX 2.12.6** (release build). "fw" means the firmware side is there and the
physical port still has to be found or measured. "custom" means a patched EdgeTX build would be needed; this project
does not cover that.

| Radio | GPS port | LUA-only | CRSF bay | How to power the ESP32 | Confidence |
|---|---|---|---|---|---|
| **RadioMaster** | | | | | |
| [TX16S MK3](#tx16s-mk3) | ✅ | ✅ fw | ✅ JR | header 5 V, switched | high (source) |
| [TX16S MK1 / MK2](#tx16s-mk1--mk2-and-eachine-tx16s) (and Eachine TX16S) | ✅ external ports | ✅ fw | ✅ JR | port 5 V, switched | high (source), pin order ❓ |
| [TX15](#tx15) | ✅ | ✅ fw | ✅ JR | header 5 V, switched | high (source) |
| [GX15](#gx15) | ✅ | ✅ fw | ✅ JR | switched 5 V in firmware; connector ❓ | medium |
| [GX10](#gx10) | custom | ✅ fw | ✅ nano | switched in firmware; connector ❓ | medium |
| [Boxer](#boxer) | custom | ✅ fw | ✅ JR | header 5 V, not switchable 🟡 | medium |
| [TX12 MK2](#tx12-mk2) | custom | ✅ fw | ✅ JR | ❓ | medium |
| [Pocket](#pocket) | custom | ✅ fw | ✅ nano | ❓ | medium |
| [Zorro](#zorro) | custom | ✅ fw | ✅ nano | maybe 3.3 V only ❓ | medium-low |
| [GX12](#gx12) | custom | ✅ fw | ✅ nano | ❓ | medium |
| [MT12](#mt12) | custom | ❓ unproven | ✅ nano | port "+" 5 V, not switchable 🟡 | low |
| [TX12 MK1](#tx12-mk1-t8-t8l) | — | — | self-built 2.12 only ❓ | — | high |
| [T8 / T8 Pro / T8 Lite, T8L](#tx12-mk1-t8-t8l) | — | — | — | — | high |
| **Jumper** | | | | | |
| [T16 / T16 Plus / T16 Pro Hall](#t16-family) | ✅ | ✅ fw | ✅ JR | **separate supply** (3.3 V pad) | medium-high |
| [T18 / T18 Lite / T18 Pro](#t18-family) | ✅ | ✅ fw | ✅ JR | **separate supply** (3.3 V pad) | medium |
| [T15 (F429)](#t15-f429) | ✅ | ✅ fw | ✅ JR | **separate supply** (3.3 V pad) | medium |
| [T15 H7](#t15-h7) | custom | ✅ fw | ✅ JR | switched in firmware; connector ❓ | high (source) |
| [Bumblebee](#bumblebee) | custom | ✅ fw | ✅ nano | ❓ | medium |
| [T15 Pro, T18 H7, T22](#jumper-radios-with-the-crsf-bay-route-only) | — | — | ✅ JR | bay | high (source) |
| [T14, T12 MAX, T-Pro S, T20 V2, T20, T-Pro V2](#jumper-radios-with-the-crsf-bay-route-only) | — | — | ✅ | bay | high (source) |
| [T12 / T12 Plus / T12 Pro Hall, T-Lite, T-Pro v1](#radios-that-cannot-be-done) | — | — | — | — | high |
| **HelloRadioSky** | | | | | |
| [V16](#v16) | ✅ | ✅ fw | ✅ JR | switched in firmware; connector ❓ | medium |
| [V14 / V14 LCD](#v14--v14-lcd) | custom | ✅ fw | ✅ JR | ❓ | high (source) |
| [V12](#v12) | custom | ✅ fw | ✅ | **separate supply** (no power pin) | high (source + maker) |
| [V15](#v15) | custom | ❓ | ✅ | EXT port 5 V, switched | medium |
| **Others** | | | | | |
| [Fatfish F16](#fatfish-f16) | ✅ | ✅ fw | ✅ JR | switched in firmware; connector ❓ | medium |
| [Senduwing H17](#senduwing-h17) | ✅ | ✅ fw | ❓ | switched in firmware; hardware ❓ | low |
| [iFlight Commando 14](#iflight-commando-14) | — | — | ✅ small bay | bay | high |
| [iFlight Commando 8](#radios-that-cannot-be-done) | — | — | — | — | high |
| [BetaFPV LiteRadio 3 Pro](#radios-that-cannot-be-done) | — | — | — | — | high |
| [BetaFPV NexRadio 14](#betafpv-nexradio-14) (EdgeTX 3.0 only) | — | — | ✅ nano (3.0) | bay | medium |
| **FrSky** | | | | | |
| [Horus X10 / X10S](#horus-x10--x10s) | ✅ | ✅ fw | ✅ JR | **buck from the pack** (3.3 V pad) | medium |
| [Horus X12S](#horus-x12s) | built-in GPS | ✅ fw (AUX1) | ✅ JR | **buck from the 9.6 V NiMH pack** | medium |
| [X10 Express, X9D+ 2019, X7 ACCESS](#frsky-radios-with-the-crsf-bay-route-only) | — | — | ✅ JR | bay | high (source) |
| [Taranis X9E / X9E Hall](#taranis-x9e--x9e-hall) | custom | ✅ fw | ✅ JR | ❓ | high (source), location ❓ |
| [Taranis X9D / X9D+ (2014)](#taranis-x9d--x9d-2014) | — | ❓ (EdgeTX 2.11 only) | — | buck from VMAIN (pack) | high |
| [QX7, X9 Lite, X-Lite](#radios-that-cannot-be-done) | — | — | — | — | high |
| **FlySky** | | | | | |
| [NV14, EL18, PL18, PL18EV, PL18U, NB4+, ST16, PA01](#flysky) | — | — | ✅ in principle | bay | medium-low |

The **LUA-only** route is proven in EdgeTX 2.12.6's own test build for the X10 and the Boxer (simulated, not on
hardware; `test/edgetx/run.sh`). Its code path is the same on every target (`lua/api_general.cpp:2071-2109` →
`telemetry/telemetry_sensors.cpp:139-158` → `rtc.cpp:458-495` ✅). So "✅ fw" means: the firmware can do it, and
what is left is the wiring.

On radios that have both, prefer the **GPS port route**: it needs no per-model setup. With one 4-wire cable the same
port serves the GPS route and, switched to LUA for a while, the radio's tool ([README](../README.md#the-routes)).

## RadioMaster

### TX16S MK3

The worked example of this project: [install-tx16s-mk3.md](install-tx16s-mk3.md). ✅ Tested (2026-12-14, EdgeTX
2.12.6): a XIAO ESP32-C3 on one connector on UART5; EdgeTX set its clock from it in GPS mode, and the radio tool
works in LUA mode. The LUA-only route, two connectors and the bay are untested.

- **Ports:** two internal JST-GH headers on the mainboard ([EdgeTX #7090](https://github.com/EdgeTX/edgetx/issues/7090#issuecomment-3890450586),
  an EdgeTX developer 🟡; ✅ seen on a V1.4.4 board, right of the SD-card slot). AUX1 = UART5 (TX PB6, RX PB5, power PB7); AUX2 = USART3 (TX PB10, RX PB11, power PC13)
  (`targets/tx16smk3/hal.h:555-580` ✅). No external serial port (MK3 manual 1.8 drawing,
  [PDF](https://cdn.shopify.com/s/files/1/0701/8066/7584/files/TX16SMK3_manual_1.8.pdf?v=1789608956) 🟡).
- **Power:** 5 V on both headers, each switched by its *Port power* setting (✅ firmware; ✅ AUX1's pin powers the ESP32 with it ON; 🟡 that the
  pins switch off with it, and AUX2's pin).
- **Caveat:** a Bluetooth build removes AUX2 (`targets/tx16smk3/CMakeLists.txt:37-41` ✅), and so does the new
  `KCX_BTAUDIO` option on main (main `targets/tx16smk3/CMakeLists.txt:38-44`). Use AUX1 for a one-connector
  install.
- **Drift:** one unit measured +289 ppm, about +25 s a day ([EdgeTX #7759](https://github.com/EdgeTX/edgetx/issues/7759) 🟡).
- **Bay:** JR ("External JR Bay", manual ✅). Default external CRSF baud 115200 (see [crsf-bay.md](crsf-bay.md)).

### TX16S MK1 / MK2, and Eachine TX16S

Target `tx16s` (the same firmware for MK1, MK2, the Max editions and the Eachine rebadge,
[edgetx.org/supportedradios](https://edgetx.org/supportedradios/) 🟡).

- **Ports, no case opening:** two **external UART ports on the bottom edge**, below the battery bay. The MK2 manual
  drawing labels them "UART port / SD slot / USB-C Charging port / UART port"
  ([TX16S MKII manual 2.0](https://cdn.shopify.com/s/files/1/0701/8066/7584/files/TX16SMKII_2.0.pdf?v=1770617496) ✅).
  MK1: "two 'external UART' ports on the bottom" ([oscarliang review](https://oscarliang.com/radiomaster-tx16s) 🟡).
  Left = AUX1, right = AUX2
  ([HeadTracker TX16S page](https://headtracker.gitbook.io/head-tracker/getting-started/wiring/option-2-wired/serial-bus-sbus/radio-master-tx16s-setup) 🟡).
- **Pins:** the ports carry GND, 5V, RX and TX (HeadTracker 🟡). That is a list of signals, **not the pin order**.
  **Connector type and pin order: ❓ unknown. Measure before you plug anything in**
  ([procedure](electrical.md#2-measure-before-you-plug-in)).
- **Firmware:** AUX1 = USART3 (PB10/PB11), power PA15; AUX2 = USART6 (PG14/PG9), power PB0
  (`targets/horus/hal.h:702-739` ✅). GPS mode on either port.
- **Power:** 5 V, switched by *Port power* (✅ firmware;
  [PR #1848](https://github.com/EdgeTX/edgetx/pull/1848) was tested on a TX16S MkII 🟡). Current limit ❓.
- **Inside the MK2:** AUX2 also reaches an internal 4-pin connector (J2) with 5 V, and "the RX and TX markings on the
  board are incorrectly labeled on the Mk2. They are swapped"
  ([HeadTracker MK2 page](https://headtracker.gitbook.io/head-tracker/getting-started/wiring/option-3-bridged/radio-master-tx16s-mk2) 🟡).
  The same page says the internal AUX1 header has 3.3 V that "cannot supply a lot of current". Use the external
  ports.
- **Caveats:** a Bluetooth build removes AUX2 (`targets/horus/CMakeLists.txt:101-103` ✅). Screen 480×272.
- **Bay:** JR ("JR compatible", MK2 manual ✅). RTC cell CR1220 (MK2 manual drawing ✅).

### TX15

- **Ports:** inside, three connectors silkscreened UART3, UART4 and UART5. UART5 = AUX1, UART3 = AUX2, UART4 =
  gimbals ([EdgeTX #6569](https://github.com/EdgeTX/edgetx/issues/6569), maintainer 🟡). **Leave UART4 alone:** it
  belongs to the gimbals, and its power is always on (same issue, a user 🟡). Connector type ❓.
- **Firmware:** the same pins and power switches as the MK3: AUX1 = UART5 PB6/PB5, power PB7; AUX2 = USART3, power
  PC13 (`targets/tx15/hal.h:495-519` ✅). So the MK3 install probably carries over (🟡), but measure.
- **Reports:** a Beitian BE-220 GPS on AUX1 in GPS mode works
  ([EdgeTX #6988](https://github.com/EdgeTX/edgetx/issues/6988) 🟡).
- **Caveat:** the TX15 manual V1.5 says "EdgeTX (requires version 3.0.0 or later)"
  ([PDF](https://cdn.shopify.com/s/files/1/0701/8066/7584/files/TX15_manual_V1.5_bee3e99d-7e1e-4d5b-bbe6-d559712e03cd.pdf) ✅).
  Check this project on 3.0 there. Screen 480×320.
- **Bay:** JR (manual ✅).

### GX15

- **Firmware:** AUX1 = UART5 PB6/PB5, power PB7; AUX2 = USART3, power PC13 (`targets/gx15/hal.h:531-555` ✅). GPS mode
  compiled in. No Bluetooth option. Screen 480×320.
- **Ports: ❓ where they are is not documented anywhere we found.**
- **Bay:** JR on both GX15 and GX15 MAX (`targets/gx15/CMakeLists.txt:7` ✅;
  [firstquadcopter comparison](https://www.firstquadcopter.com/news/radiomaster-gx15-elrs-series-gx15-vs-gx15-max-compared/) 🟡).

### GX10

- **Firmware:** one port, AUX1 = USART3 PB10/PB11, power PE6, switched (`targets/gx10/hal.h:508-519` ✅). **No GPS
  mode**, so the LUA-only route. Screen 320×240.
- **Port: ❓ location unknown.**
- **Caveat:** main's Companion board file `boards/hw_defs/gx10.json` lacks the AUX keys, so Companion 3.0 may not
  show AUX1 (🟡). The radio firmware is unaffected.
- **Bay:** nano ([PR #8021](https://github.com/EdgeTX/edgetx/pull/8021) ✅;
  [oscarliang](https://oscarliang.com/radiomaster-gx10/) 🟡: two 18650 cells in series, EdgeTX 2.12.0 or later).

### Boxer

- **Port:** an internal connector silkscreened **"BLE"** is AUX1
  ([EdgeTX #3604](https://github.com/EdgeTX/edgetx/issues/3604), maintainer 🟡). Connector type ❓.
- **Power:** the header carries **5 V that EdgeTX cannot switch** (a user routed "5V, RX and GND" from it,
  [EdgeTX #7644](https://github.com/EdgeTX/edgetx/issues/7644) 🟡). Whether it is live with the radio off ❓:
  measure. The power-toggle portal trick does not exist here; use the tool's Portal button.
- **Caveat:** "our serial lines are left floating" (maintainer, #7644). An unterminated cable on AUX1 froze one
  radio. Never leave a loose wire on the AUX RX pin.
- **Firmware:** AUX1 = USART3 PB10/PB11 if Bluetooth is off (`targets/taranis/CMakeLists.txt:303-305` ✅). The
  LUA-only route was proven in EdgeTX's test build for this radio (simulated).
- **Bay:** JR (Boxer manual A1.9 ✅).

### TX12 MK2

- **Firmware:** AUX1 = USART3 PB10/PB11 if Bluetooth is off (`targets/taranis/CMakeLists.txt:264-266` ✅). No power
  switch. 512 KB flash.
- **Port: ❓** internal, location and connector not documented.
- **Bay:** JR ([TX12 MKII manual A2.0](https://cdn.shopify.com/s/files/1/0701/8066/7584/files/TX12MKII_A2.0.pdf?v=1770617495) ✅).

### Pocket

- **Port:** an "aux 1" port on the motherboard ([EdgeTX #6249](https://github.com/EdgeTX/edgetx/issues/6249) 🟡;
  [eleccelerator review](https://eleccelerator.com/review-radiomaster-pocket-rc-transmitter/) 🟡). Pin order,
  connector and whether it has 5 V: ❓.
- **Firmware:** AUX1 = USART3 PB10/PB11 if Bluetooth is off (`targets/taranis/CMakeLists.txt:354-356` ✅). 512 KB
  flash.
- **Caveat:** that an ESP32-C3 SuperMini fits inside is **not established** (one user added "a Supermini" for
  Bluetooth, [EdgeTX #6625](https://github.com/EdgeTX/edgetx/issues/6625), without saying where it sits).
- **Bay:** nano (manual ✅).

### Zorro

- **Port:** "the AUX port is located inside the handset... as solder pads"
  ([EdgeTX #5936](https://github.com/EdgeTX/edgetx/issues/5936), maintainer 🟡). A forum snippet says there is only a
  small 3.3 V pad (❓ unverified). Plan a **separate supply** unless you find 5 V. Opening it means many ribbon
  cables ([oscarliang](https://oscarliang.com/radiomaster-zorro) 🟡).
- **Firmware:** AUX1 = USART3 PB10/PB11 if Bluetooth is off (`targets/taranis/CMakeLists.txt:339-341` ✅). 512 KB
  flash.
- **Bay:** nano (manual ✅). Bay pin order: "probably" signal rightmost, GND next, then VBAT (#5936, explicitly
  unsure ❓).

### GX12

- **Port:** "an open uart inside the radio" ([EdgeTX #6491](https://github.com/EdgeTX/edgetx/issues/6491) 🟡).
  Connector and pin order ❓. The two "DIY Port"s on the bottom are RP-SMA antenna ports, not serial (manual 🟡).
- **Firmware:** AUX1 = USART3 on **PD8/PD9**, shared with Bluetooth, used only if Bluetooth is off
  (`targets/taranis/hal.h:2399-2408`, `CMakeLists.txt:320-322` ✅). A maintainer test build with GPS mode exists; it
  was reported not working (#6491).
- **Bay:** nano (manual ✅).

### MT12

- **Port:** an **external 3-pin "AUX Port"** (S, +, −) on the side
  ([MT12 manual A1.4](https://cdn.shopify.com/s/files/1/0701/8066/7584/files/MT12_A1.4.pdf?v=1770617495) ✅).
  "'+' has 5V permanently" ([discussion #5311](https://github.com/EdgeTX/edgetx/discussions/5311) 🟡).
- **Caveat: ❓ unproven.** There is one signal pin, and nobody has got serial data through it in either direction
  (#5311). The LUA-only route needs both directions. The S pin may not reach the UART at all.
- **Firmware:** AUX1 = USART3 PB10/PB11; Bluetooth is forced off (`targets/taranis/CMakeLists.txt:278, 286-288` ✅).
- **Bay:** nano (manual ✅).

### TX12 MK1, T8, T8L

- **TX12 MK1:** no AUX port (USART3 is the internal module, `targets/taranis/hal.h:2226-2230` ✅). No official
  EdgeTX 2.12 build. The target is still in the 2.12.6 source, so a self-built 2.12.x might run the CRSF route ❓.
- **T8, T8 Pro, T8 Lite:** no AUX, no external bay (`targets/taranis/CMakeLists.txt:360` ✅), and no EdgeTX after
  2.11 ([PR #8011](https://github.com/EdgeTX/edgetx/pull/8011)). **Cannot be done.**
- **T8L:** ships with custom firmware, not EdgeTX (T8L manual 🟡). **Cannot be done.**

## Jumper

### T16 family

T16, T16 Plus and T16 Pro Hall (target `t16`).

- **Ports:** AUX1 = debug pads silkscreened **GND / 3.3V / TX / RX**; AUX2 = the unpopulated Bluetooth-module
  footprint, with pads AUX2_EN, VDD, GND, AUX2_RX and AUX2_TX (board photos in
  [PR #1915](https://github.com/EdgeTX/edgetx/pull/1915) ✅ photo).
- **Power: the AUX1 pad is 3.3 V, not 5 V.** Give the ESP32 a **separate supply**: an ESP32-C3 draws up to 335 mA
  in Wi-Fi peaks, and the pad's current budget is ❓. Never put that 3.3 V on the ESP32's 5V pad and expect it to
  run. AUX2's *Port power* GPIO (PB0, `targets/horus/hal.h:737-738`) probably drives the module's EN pad, not VDD
  (🟡 from the PR layout image). VDD's voltage ❓.
- **Caveat:** whether the "TX" pad is the radio's TX ❓: measure. A Bluetooth build removes AUX2
  (`targets/horus/CMakeLists.txt:85-87` ✅).
- **Bay:** JR ([oscarliang T16 Pro](https://oscarliang.com/jumper-t16-pro/) 🟡). RTC cell CR1220 (PR #1915 photo 🟡).

### T18 family

T18, T18 Lite and T18 Pro (target `t18`).

- **Ports:** AUX1 pads silkscreened GND / 3.3V / TX / RX (PR #1915 photo ✅); AUX2 in the firmware if Bluetooth is
  off (`targets/horus/CMakeLists.txt:138-140` ✅).
- **Power: 3.3 V pad, separate ESP32 supply.** Neither port has a *Port power* GPIO; on the T18, PB0 is a power
  switch line instead (`targets/horus/hal.h:609-612` ✅).
- **Bay:** JR ([oscarliang T18](https://oscarliang.com/jumper-t18/) 🟡).

### T15 (F429)

- **Port:** an unpopulated 4-pad UART3 header below the MCU; **"3.3V on VCC"**
  ([EdgeTX #5554](https://github.com/EdgeTX/edgetx/issues/5554), maintainer 🟡). Separate ESP32 supply.
- **Firmware:** AUX1 = USART3 if Bluetooth is off (`targets/horus/CMakeLists.txt:67-72` ✅). AUX2 is "reserved for
  serial gimbal" (`:73-74`). Screen 480×320.
- **Bay:** JR (oscarliang T15 review 🟡).

### T15 H7

- **Firmware:** AUX1 = UART4 PH13/PH14, power PC13, switched (`targets/t15h7/hal.h:437-448` ✅). No GPS mode. Added
  in 2.12.5 ([PR #7849](https://github.com/EdgeTX/edgetx/pull/7849)).
- **Port: ❓ location unknown.**
- **Bay:** JR (STD in the firmware ✅).

### Bumblebee

- **Firmware:** AUX1 = USART3 PB10/PB11 (`targets/taranis/CMakeLists.txt:164` ✅). No GPS mode.
- **Port: ❓ location unknown.**
- **Bay:** "External NANO interface" ([Jumper](https://www.jumper-rc.com/transmitters/bumblebee/) 🟡).

### Jumper radios with the CRSF bay route only

No AUX port in the firmware ✅:
- **T15 Pro, T18 H7, T22:** JR bay.
- **T14, T12 MAX:** JR bay. One T14 owner reports the clock going back to 2000-01-01 at every battery swap
  ([discussion #7299](https://github.com/EdgeTX/edgetx/discussions/7299) 🟡).
- **T-Pro S, T20 V2, T20 v1, T-Pro V2:** nano or lite bay. The T20's bay power is 7.4 V through an XT30
  ([oscarliang T20](https://oscarliang.com/jumper-t20/) 🟡): use a buck, never feed it to the ESP32's 5V pad.

## HelloRadioSky

### V16

- **Firmware:** AUX1 = **USART6** PG14/PG9, power PA15 (`targets/horus/hal.h:688-700` ✅). GPS mode. No AUX2. A
  Bluetooth build removes AUX1 (`targets/horus/CMakeLists.txt:128-130` ✅).
- **Port: ❓ location unknown.**
- **Bay:** JR ([V16 manual](https://manuals.plus/helloradio/v16-remote-controller-manual.pdf) ✅). The bay has
  software-controlled inverters (`targets/horus/hal.h:744-746` ✅).

### V14 / V14 LCD

- **Firmware:** AUX1 = USART3 PB10/PB11 if Bluetooth is off (`targets/taranis/CMakeLists.txt:412-414, 429-431` ✅).
- **Port: ❓ location unknown.**
- **Bay:** JR ([oscarliang V14 Max](https://oscarliang.com/helloradio-v14-max/) 🟡).

### V12

- **Port:** an internal 3-pin header, **GND / TXD / RXD, no power pin**; the maker says it is "not designed as a
  user-facing I/O port" and suggests power "e.g. from nearby 3.3 V" (HelloRadioSky's comment on
  [PR #7761](https://github.com/EdgeTX/edgetx/pull/7761) 🟡). Give the ESP32 a **separate supply**.
- **Firmware:** AUX1 = UART4 PH13/PH14, "no switchable power rail" (`targets/hrs/v12/hal.h:523-529` ✅). Screen
  320×240.

### V15

- **Ports:** the EXT port carries **only AUX1's TX** (PJ8) plus a protected +5 V (about 1 A trip) switched by AUX1's
  *Port power* PD7 ([HelloRadioSky docs](https://docs.helloradiosky.com/) 🟡; `targets/hrs/v15/hal.h:435-449` ✅).
  The LUA-only route needs both directions, so not through EXT. AUX2 = UART7 (PB4/PA8, no power) exists in the
  firmware, location ❓.
- **Note:** the V15 has its own built-in ESP32-C3 on UART5 (`targets/hrs/v15/hal.h`), which EdgeTX uses for other
  things.

## Others

### Fatfish F16

- **Firmware:** AUX1 = USART3 PB10/PB11, power PA15 (`targets/horus/hal.h:713-715` ✅). GPS mode. No AUX2.
- **Port: ❓** location and voltage unknown.
- **Bay:** JR ([F16 manual](https://cdn.shopify.com/s/files/1/3002/8962/files/F16_Radio_User_Manual_V1.0.pdf) ✅).

### Senduwing H17

- **Firmware:** pin-identical to the MK3: AUX1 = UART5 PB6/PB5, power PB7; AUX2 = USART3 PB10/PB11, power PC13
  (`targets/h17/hal.h:432-457` ✅). AUX2 is always compiled in (`targets/h17/CMakeLists.txt:70` ✅). GPS mode.
- **Hardware: ❓** nothing public found (no manual, no product page, 2026-12-13).

### iFlight Commando 14

No AUX port ✅. A small bay that offers only CRSF and Ghost (`gui/gui_common.cpp:1009-1020` ✅), which suits the CRSF
route.

### BetaFPV NexRadio 14

New on main (EdgeTX 3.0), not in 2.12 (main `fw.json:3`). No AUX port, nano bay
([PR #8057](https://github.com/EdgeTX/edgetx/pull/8057)). CRSF route on 3.0 only.

## FrSky

### Horus X10 / X10S

- **Port:** internal 4-pad header **P2**, near the bottom edge by the SD slot, next to the SWD header P1. From a
  community mod drawing: pad 1 = radio RX, pad 2 = radio TX, pad 3 = VCC 3.3 V, pad 4 = GND
  ([OpenTX wiki, Externalaccessmod](https://github.com/opentx/opentx/wiki/Externalaccessmod) 🟡). Probably plain
  non-inverted 3.3 V logic (🟡 inferred): the radio's TX should idle at about 3.3 V. Measure it.
- **Power: the pad is 3.3 V**, so feed the ESP32 from the battery through a **buck converter** (the pack is a 2S
  Li-ion, [oscarliang](https://oscarliang.com/frsky-horus-x10s/) 🟡).
- **Firmware:** AUX1 = USART3 PB10/PB11 (`targets/horus/hal.h:701-712` ✅), GPS mode. Bluetooth is forced on and
  uses USART6 (`targets/horus/CMakeLists.txt:145` ✅), so there is one AUX port.
- **Bay:** JR. ExpressLRS says the X10S "cannot reliably run 400K baud" without a mod
  ([ExpressLRS](https://www.expresslrs.org/quick-start/transmitters/tx-prep/) ✅): use 115k.

### Horus X12S

- **AUX2 is wired to the built-in GPS** and EdgeTX forces it to GPS at every settings load
  (`storage/storage_common.cpp:103-106` ✅). So the radio already sets its clock from its own GPS outdoors. The GPS
  port route has no free port.
- **AUX1 = internal header P13**, silkscreened **GND, VMAIN, TX, RX** (OpenTX wiki photo 🟡). Use it for the
  LUA-only route.
- **Power: VMAIN is the pack voltage, and the X12S pack is 9.6 V NiMH** (retail listings, e.g.
  [getfpv](https://www.getfpv.com/frsky-horus-x12s-radio-space-gray.html) 🟡), about 11–11.5 V fresh off the
  charger (🟡 generic NiMH). Use a buck rated for **12 V input or more, ideally 16 V or more**. Never connect VMAIN
  to the ESP32.
- **Caveat:** "the P13 and the x10 equivalent was never that functional"
  ([OpenTX #8073](https://github.com/opentx/opentx/issues/8073) 🟡, vague).
- **Bay:** JR; use 115k (ExpressLRS, as for the X10S).

### Taranis X9E / X9E Hall

- **Firmware:** AUX1 = USART3 (`targets/taranis/CMakeLists.txt:35` ✅). Bluetooth uses USART6, so they coexist.
- **Port: ❓** where USART3 lands and at what level is unknown. The manual's panel drawing shows no such port (🟡
  search summary of the manual).
- **3.0:** the X9E Hall has no prebuilt firmware on main (dropped from `fw.json`); a self-build is still possible.
- **Bay:** JR.

### Taranis X9D / X9D+ (2014)

- **EdgeTX 2.11 is the last release for these STM32F2 radios**
  ([EdgeTX notice](https://hackmd.io/@edgetx/B12oQyQKye) ✅). So no CRSF route (it needs 2.12.1).
- **Port:** an external JST-PH 2 mm 4-pin port in the battery bay: GND, VMAIN ("battery voltage, software
  switched"), UART_T, UART_R. It uses **RS-232 polarity**: logic 0 = 3.3 V, logic 1 = 0 V, idle 0 V
  ([OpenTX wiki, Taranis IO ports](https://github.com/opentx/opentx/wiki/Taranis-IO-ports) 🟡). Both directions
  are inverted, and this firmware does not invert its link: not supported. VMAIN is the pack voltage: a buck, never
  the ESP32's 5V pad.
- **LUA-only route on 2.11: ❓ untested.** The same Lua and sensor code exists at v2.11.9
  (`lua/api_general.cpp:1999-2019`, `telemetry/telemetry_sensors.cpp:139-152` @v2.11.9, checked 2026-12-13).

### FrSky radios with the CRSF bay route only

No AUX port in the firmware ✅. All have a JR bay.
- **X10 Express / X10S Express:** `AUX_SERIAL OFF` (`targets/horus/CMakeLists.txt:52-56` ✅).
- **X9D+ 2019 / SE 2019:** USART3 is the Bluetooth module (`targets/taranis/hal.h:2398` ✅). The battery-bay port
  pinout "does not apply to 2019 version" (OpenTX wiki 🟡).
- **X7 ACCESS / X7S ACCESS:** no AUX. The S.Port inverter is fixed hardware. Start at 115k.

## FlySky

No FlySky radio has an AUX port in the firmware ✅ (`targets/pl18/CMakeLists.txt`, `targets/st16`, `targets/pa01`;
the `AUX_SERIAL_*` lines in `targets/pl18/hal.h:577-595` are unused legacy macros on the bay's own pins). So only the
CRSF route, and only "in principle": nobody has checked the bay levels on these radios.
- **NV14, EL18:** EdgeTX warns the bay may not supply enough power for some modules
  ([supported radios](https://edgetx.org/supportedradios/) ✅). Screen 320×480 portrait.
- **PL18, PL18EV:** EdgeTX needs hardware mods, and **the RTC backup battery is not fitted from the factory** (an
  MS-621 can be added; [EdgeTX PL18 mods](https://edgetx.org/edgetx/latest/mods/flysky-pl18/) ✅). Without it the
  clock is lost at every power-off.
- **PL18U:** bay pinout and RTC cell ❓.
- **NB4+:** "limited support", hardware mods required, internal RF not supported (supported radios ✅).
- **ST16:** no JR or nano bay; a 5-pin "Stealth I/O" connector (PPM/TX, RX, VCC, GND, S.port). "Only the balanced
  charging port supports power supply to the external RF module" (ST16 manual 🟡). The S.Port is a single wire
  (`targets/st16/hal.h:284-286` ✅).
- **PA01:** small bay; its internal ELRS module must be off for the CRSF route.

## Radios that cannot be done

On stock firmware, none of the three routes works on these:
- **No real-time clock in EdgeTX:** iFlight **Commando 8** (`USE_RTC_CLOCK NO`, `targets/taranis/CMakeLists.txt:379` ✅).
- **No AUX port and no external bay:** RadioMaster **T8 / T8 Pro / T8 Lite** (also stuck at 2.11).
- **Not EdgeTX:** RadioMaster **T8L**.
- **No AUX port and no EdgeTX 2.12.1+** (STM32F2 radios, 2.11 is the last release ✅): FrSky **QX7 / QX7S**,
  **X9 Lite / Lite S**, **X-Lite / S / Pro**; Jumper **T12 / T12 Plus / T12 Pro Hall**, **T-Lite v1**,
  **T-Pro v1**; BetaFPV **LiteRadio 3 Pro**. The **T-Lite v2** is an STM32F407 (`TLITEF4`,
  `targets/taranis/CMakeLists.txt:225-230`), but with no AUX port either and no 2.12 release build (not in
  `.github/workflows/build_fw.yml` @v2.12.6 ✅): the same verdict.
- **No official 2.12 build:** RadioMaster **TX12 MK1** (a self-built 2.12 might do the CRSF route ❓).
- **Only through a 2.11-era port with RS-232 polarity:** FrSky **X9D / X9D+ (2014)** (❓ above).

## What changes in EdgeTX 3.0

From the main branch at `aeed03f` (2026-12-11):
- **GPS mode** still exists only on the same 12 targets, 11 with a free GPS port (main `targets/*/CMakeLists.txt`).
- **New radio:** BetaFPV NexRadio 14 (CRSF route only). **Dropped builds:** X9E Hall, T-Lite F4.
- **TX16S MK3:** the new `KCX_BTAUDIO` option removes AUX2, like Bluetooth (main
  `targets/tx16smk3/CMakeLists.txt:38-44`). Release builds keep AUX2.
- **Clock drift learning:** each clock set now feeds a drift trim, within limits (main `rtc.cpp:496-505, 641-669`;
  [PR #7763](https://github.com/EdgeTX/edgetx/pull/7763)). See the [README](../README.md#why).
- **Lua:** `serialGetLuaPort()` tells a script which port is in LUA mode (main `lua/api_general.cpp:2574-2600`), and
  `model.setSensor()` can create a sensor without discovery (main `lua/api_model.cpp:1912`).
- **CRSF:** the frame parser skips one byte on a bad frame instead of dropping the rest (main
  `pulses/crossfire.cpp:243-286`). The time path itself is unchanged.
- **TX15:** its manual already asks for 3.0 (above).
