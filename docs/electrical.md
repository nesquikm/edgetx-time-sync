# Electrical design and compatibility check

This page explains why the wiring in the README is what it is. Every claim is labelled:

- ✅ **verified**: checked against a primary source (datasheet, schematic, EdgeTX source at tag `v2.12.6`), which is linked.
- 🟡 **inferred**: follows from the sources, or was seen in a photo, but has not been measured on a radio.
- ❓ **unknown**: no source found. **Measure it yourself.**

> ⚠️ **Nothing in this project has been tested on a radio yet.** Before anything plugs into the radio, check every
> pin with a multimeter, using [the procedure below](#measure-before-you-plug-in).

---

## 1. Primary route: internal AUX header, ESP32 poses as an NMEA GPS

### 1.1 What the radio offers

| Fact | Status | Source |
|---|---|---|
| AUX1 is `UART5`: TX = PB6, RX = PB5. Its power switch is GPIO PB7, driven by the port's *Port power* setting (that it switches the header's 5V pin: 🟡 measure) | ✅ | [`targets/tx16smk3/hal.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/hal.h) (`AUX_SERIAL_*`, `AUX_SERIAL_PWR_GPIO`) |
| AUX2 is `USART3`: TX = PB10, RX = PB11. Its 5 V is switched by PC13. It exists because `BLUETOOTH` is off by default | ✅ source, 🟡 that release binaries use the defaults | same file, `AUX2_SERIAL_*`; [`CMakeLists.txt`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/CMakeLists.txt) |
| Both are on JST-GH headers on the mainboard | 🟡 an EdgeTX developer says so | [EdgeTX #7090](https://github.com/EdgeTX/edgetx/issues/7090): *"USART3 and UART5, both on JST GH headers on the mainboard"* |
| JST-GH means a 1.25 mm pitch | 🟡 by the GH spec; the header on a radio has not been calipered | JST GH series |
| Mainboard `TX16S-MK3_V1.4.4`: 4-pin header silkscreened `UART5` with **GND, 5V, RX, TX** | 🟡 read from the silkscreen of one V1.4.4 board; other revisions may differ | — |
| 5-pin `USART3` header: [PR #7056](https://github.com/EdgeTX/edgetx/pull/7056) lists the signals as GND, 5V, RX, TX, CS (a signal mapping, not necessarily the physical order); one board's silkscreen reads 5V, RX, TX, GND, CS | ❓ **unclear: measure** | PR #7056 |
| The header labels `RX` and `TX` are from the **radio's** point of view (`RX` = PB5 = the radio listens) | 🟡 the usual convention, matching the firmware names | — |
| Current available from the header's 5 V | ❓ **not published anywhere we could find** | — |
| In `BLUETOOTH` builds the AUX2/BT connector had **no 5 V** (a module "has to be powered externally"); the same report says the AUX1 power toggle works | ✅ reported | [EdgeTX #7854](https://github.com/EdgeTX/edgetx/issues/7854), fixed by [PR #7855](https://github.com/EdgeTX/edgetx/pull/7855) (in 2.12.6) |

### 1.2 Wiring

```
 TX16S MK3 mainboard                       ESP32-C3 board (XIAO or SuperMini)
 UART5 header (JST-GH 4-pin, 1.25 mm)
 ┌──────────┐
 │ GND  ●───┼──────────────────────────────── GND
 │ 5V   ●───┼────►|────────┬───────────────── 5V  (VBUS pad)
 │          │  Schottky    │
 │          │  (optional,  ═╪═ 47 µF (optional)
 │          │  see 1.5)    │
 │          │             GND
 │ RX   ●◄──┼──────────────────────────────── GPIO21  (TX / D6)
 │ TX   ●   │  not connected
 └──────────┘
```

Only three wires are needed. The radio's TX stays unconnected because the firmware never listens to the radio.

### 1.3 Logic levels (both directions)

| Check | Value | Status / source |
|---|---|---|
| ESP32-C3 output high, V<sub>OH</sub> min | 0.8 × VDD = **2.64 V** at 3.3 V | ✅ [ESP32-C3 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c3_datasheet_en.pdf) Table 5-4 |
| STM32H750 input high, V<sub>IH</sub> min | 0.7 × VDD = **2.31 V** (CMOS spec) | ✅ [STM32H750VB datasheet DS12556](https://www.st.com/resource/en/datasheet/stm32h750vb.pdf) Table 48 |
| ⇒ ESP32 TX → radio RX | 2.64 V > 2.31 V, so a **direct connection is valid**. No level shifter is needed | ✅ from the two rows above |
| PB5, PB6, PB10, PB11, PA9 | FT (5 V tolerant) at the MCU, but only up to min(VDD + 4 V, 6 V), i.e. ~4 V with the radio off. And the radio may have parts between MCU and header: **EdgeTX itself warns "Do not exceed 3.3V on TX/RX pins!"** under every serial port. Treat the header as **3.3 V only**; this design never drives more | ✅ DS12556 Tables 7, 9; [`hw_serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/colorlcd/radio/hw_serial.cpp) `STR_TTL_WARNING` |
| ESP32-C3 GPIOs | **not** 5 V tolerant (V<sub>IH</sub> max = VDD + 0.3 V) | ✅ ESP32-C3 datasheet Table 5-4 |
| Radio TX → ESP32 | not wired. If you wire it anyway (e.g. for your own experiments), the STM32 drives 3.3 V, which is safe for the ESP32. But it idles high, so while the header's 5 V is switched off it back-powers the ESP32 through its input protection diode: that can keep the ESP32 half-alive and **defeats the power-cycle portal trick**. Another reason to leave it unconnected | 🟡 assumes the header TX is an unbuffered MCU pin |

**Never** connect the header's **5V** pin to an ESP32 GPIO. Swapping the 5V and RX wires is the one mistake that
can kill the ESP32. That is why you measure first.

### 1.4 Power: supply, regulator, current

| Item | Value | Status / source |
|---|---|---|
| ESP32-C3 supply | 3.0–3.6 V; the supply must deliver at least 0.5 A | ✅ datasheet Table 5-2 |
| ESP32-C3 Wi-Fi TX peak | **335 mA** (802.11b, 1 Mbps, 21 dBm). RX about 84 mA | ✅ datasheet Table 5-7 |
| XIAO ESP32C3 power path | 5V pad (= USB VBUS) → 500 mA polyfuse F1 → diode D1 (MSK4005) → TI **TLV75733P** LDO (1 A part; Seeed's schematic notes "700mA") | ✅ [XIAO ESP32C3 schematic v1.3](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf), [TI TLV757P](https://www.ti.com/product/TLV757P) |
| ESP32-C3 SuperMini power path | 5V pin (= USB VBUS) → BAT60J Schottky → **ME6211C33** LDO | ✅ [vendor page + schematic](https://www.nologo.tech/en/product/esp32/esp32c3SuperMini/esp32C3SuperMini.html) |
| ME6211C33 output current | about 500 mA (SOT23-5) | 🟡 ME6211 datasheet (Microne), read from a distributor copy |
| SuperMini clones with an **XC6206** | **200 mA** max: too weak for Wi-Fi peaks. Avoid them | 🟡 XC6206 datasheet (Torex), read from a distributor copy. Marking codes (`662K` on a 3-pin XC6206, `65..` on a 5-pin ME6211) are community knowledge |
| Radio header 5 V budget | ❓ unknown | — |

The firmware keeps the power demand low on purpose:
- Wi-Fi transmit power is capped at **8.5 dBm** (`WIFI_POWER_8_5dBm`) instead of about 20 dBm. The 335 mA datasheet
  peak is for 21 dBm; at 8.5 dBm the peak current is lower (🟡 no datasheet figure at that level).
- **Wi-Fi is switched off** as soon as NTP has answered, normally a few seconds after power-up. After that the ESP32
  only runs a UART. The chip draws 23–28 mA at 160 MHz with the radio off (✅ datasheet Table 5-8, modem-sleep);
  allow about 25–35 mA for the whole board (🟡).
- With no known network it makes a second attempt 30 s later, then gives up and stays Wi-Fi-off until the next
  power-up. A hard limit (`TSYNC_WIFI_WINDOW_S`, 150 s) forces Wi-Fi off whatever it is doing, so with the defaults
  **all Wi-Fi activity ends within about 2.5 minutes of the ESP32 powering up** (plus a few seconds for a blocking
  scan to return). The setup portal, which only opens on request, is separate.

The optional capacitor across 5V/GND at the ESP32 board (47 µF or less, last resort) smooths Wi-Fi current steps if
the header's supply turns out to be weak (symptom: the ESP32 resets in a loop, with "brownout" in the USB log).
Don't go bigger: it sits on a power switch that the radio toggles (PB7/PC13), so a large capacitor means a large
inrush current, repeated three times by the portal trick. With the Schottky fitted and USB plugged in, it also sits
on USB VBUS, where USB allows only 10 µF at attach. A brownout reset loop caused by Wi-Fi does **not** open the setup
portal: the power-cycle counter is cleared before Wi-Fi first starts.

### 1.5 Back-feeding: never USB and the radio at the same time

✅ On **both** boards the 5V pad is wired straight to the USB-C **VBUS**:
- XIAO ESP32C3: pad `5V` = net `VUSB`. Seeed: *"5V – This is 5v out from the USB port"*; to use it as an input
  *"you must have some sort of diode … between your external power source and this pin"*.
  [Wiki](https://wiki.seeedstudio.com/XIAO_ESP32C3_Getting_Started/), [schematic](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf).
- SuperMini: the 5V pin is VBUS, upstream of its BAT60J diode. The vendor says *"when connecting external power
  supply, USB cannot be connected … USB and external power supply can only choose one"*.
  [Vendor page](https://www.nologo.tech/en/product/esp32/esp32c3SuperMini/esp32C3SuperMini.html).

So if you plug a USB cable into the ESP32 while it is wired to the radio, your computer's 5 V and the radio's 5 V are
shorted together through the cable. Either:
1. **Unplug the ESP32 from the radio header before connecting USB** (simplest; do this on the bench), or
2. Fit a **Schottky diode** (e.g. 1N5817, SS14, BAT60) in the 5V wire, **anode at the radio, cathode at the ESP32**,
   as drawn above. After this diode and the board's own (XIAO: polyfuse + MSK4005; SuperMini: BAT60J) the LDO
   input is roughly 4.1–4.3 V at Wi-Fi peak current if the header gives a full 5.0 V (🟡 the header voltage and the
   on-board drops are not specified; even ~3.8 V would still clear the TLV757P's ≤ 475 mV dropout at 1 A, while
   the ME6211 has about 260 mV at 200 mA). It works, but don't add anything else in series. The diode stops USB
   from feeding the radio's 5 V rail. It does **not** stop the radio from feeding the computer's VBUS. In practice the
   radio side sits a diode drop *below* the USB's 5 V, so the computer supplies the board, but this is 🟡 not a
   guarantee. Prefer option 1 whenever you can.

### 1.6 Ground

GND of the header and GND of the ESP32 board must be connected. The signal has no other return path. Use the GND
pin of the same header, not a random screw.

### 1.7 RF: Wi-Fi next to an ExpressLRS 2.4 GHz module

There is no primary source quantifying desense between an ESP32 and an ELRS module inches away. These are
engineering precautions (🟡), not measured results:
- Wi-Fi is on only around power-up: a successful sync takes seconds; with no known network the defaults make one
  more attempt after 30 s, and a hard 150 s limit forces Wi-Fi off, so all Wi-Fi activity is over within about
  **2.5 minutes** of power-up. (Enabling
  `TSYNC_RESYNC_HOURS` breaks this promise: a re-sync can happen mid-flight.)
- TX power is capped at 8.5 dBm by default (`TSYNC_WIFI_TX_POWER`).
- Mount the ESP32 board's **antenna away from** the internal RF module, its coax leads and the antennas at the top of
  the radio. A grip pocket at the side or bottom of the back shell works. Keep the antenna (the PCB antenna end of
  a SuperMini, or the XIAO's flexible U.FL antenna) **clear of the metal gimbal frames and of the battery**.
- To be extra safe, **power the radio on and wait about 3 minutes before you fly**. Or set `TSYNC_MAX_ATTEMPTS`
  to 1, which limits Wi-Fi to roughly the first minute (scan, join and NTP timeouts included).

### 1.8 Header 5 V switching (useful, and needed for the setup-portal trick)

✅ In EdgeTX the port's power pin is driven by the *Power* setting of that serial port (`AUX_SERIAL_PWR_GPIO` PB7 for
AUX1, `AUX2_SERIAL_PWR_GPIO` PC13 for AUX2) through
[`boards/generic_stm32/aux_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/aux_ports.cpp).
In the colour UI that is the **Port power** toggle next to the port's mode (shown only for ports that have a power
pin: [`hw_serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/colorlcd/radio/hw_serial.cpp)).
A user reports the AUX1 power toggle works ([#7854](https://github.com/EdgeTX/edgetx/issues/7854)). 🟡 That the
header's 5V pin follows it has not been measured by us. Check it (below).

---

## 2. Secondary route: back module bay, ESP32 poses as an external CRSF module (experimental)

See [crsf-bay.md](crsf-bay.md) for the full description. The electrical facts:

| Fact | Status | Source |
|---|---|---|
| Bay signal used by CRSF: S.Port = **PA9** (USART1), single-wire half-duplex (RX pin undefined) | ✅ | `hal.h` `TELEMETRY_TX_GPIO` PA9, `TELEMETRY_RX_GPIO` `GPIO_UNDEF` |
| The signal on the bay pin is **inverted** (idle low), like S.Port. EdgeTX asks for "normal" polarity for CRSF, but on STM32H7 the S.Port helper turns the USART's own pin inversion **on** in that case | ✅ source | [`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp) `crsfSerialParams`, [`hal/module_port.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/hal/module_port.cpp) `set_inverted`, [`boards/generic_stm32/module_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/module_ports.cpp) `_sport_set_inverted` |
| In one-wire mode EdgeTX enables the MCU's internal **pull-down** on that pin, consistent with an idle-low line | ✅ source | [`stm32_usart_driver.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_usart_driver.cpp) |
| A board-level inverter or buffer between PA9 and the bay connector | ❓ none in the firmware's pin definitions; confirm with a scope | — |
| PA9 is 5 V tolerant (FT_u) | ✅ | DS12556 Table 7 |
| Whether the bay pin has a series resistor, a buffer or ESD parts between PA9 and the connector | ❓ | — |
| Bay power: the radio battery, **2S = 6.6–8.4 V**, switched by PD4 | ✅ PD4 in `hal.h`; 🟡 the voltage is the radio's 2S pack | — |
| Bay pin order | ❓ **measure**; don't trust a generic JR-bay drawing | — |

So: a **5 V buck converter** from VBAT to the ESP32's 5V pad, GND to GND, and the ESP32 GPIO21 to S.Port **through a
1 kΩ series resistor**. The resistor limits the current if both ends ever drive the line at once. CRSF frames at
400 kbaud last 2.5 µs per bit, which a 1 kΩ resistor with ~100 pF of line capacitance (τ ≈ 0.1 µs) passes easily.
The firmware runs its pin inverted with a weak pull-down while listening, matching the radio's idle-low line.
The same USB back-feed warning applies: the buck's output lands on the ESP32's USB VBUS.

---

## Measure before you plug in

You need a multimeter. **Measure and map everything before you solder anything to the ESP32.**

The riskiest moment is the radio powered with its case open: the battery is in, and the back cover (which carries
the internal RF module and its antenna coax) is lifted. Rest the cover next to the radio without straining the
coax, select a model with the **internal RF module off**, keep metal tools away from the board, and don't probe the
live 1.25 mm header directly (a slipped probe can short the switched 5 V to its neighbour). Instead **plug in a
JST-GH pigtail and measure at its loose wire ends**, which you have stripped, spread apart and kept from touching
each other.

1. **Find GND.** **Battery out** (continuity/beep mode must never be used on a powered board). Beep each pigtail wire
   against a known ground: the GND pin of the radio's battery connector, the GND pin of the USB-C socket, or a large
   ground pad. (The USB-C shell is not always tied to GND.) One wire should beep steadily: that's GND. A short
   "chirp" on another wire is a capacitor charging, not a short.
2. **Find 5V.** Battery in, radio on, voltage mode. In *SYS → Hardware*, set the port (**AUX1** for UART5) to **GPS**
   and switch its **Port power** ON. Measure each remaining wire against GND: one reads about 5 V. Set *Port power*
   OFF: it should drop well below that (an unloaded, switched-off rail may float at 1–2 V instead of 0 V). This also
   confirms the power switching that the setup-portal trick relies on.
3. **Find TX vs RX** with the meter alone. With the port in GPS mode, the radio's **TX** pin is a push-pull UART
   output that idles **high, about 3.3 V**. The radio's **RX** pin is an input with no pull in the MCU, so it reads
   floating (anything, often drifting) unless the board adds a pull resistor. The silkscreen should agree. Identify
   all four wires this way before connecting anything. The two swaps that cause damage are the header's **5V onto
   the ESP32's GPIO** (kills the ESP32) and the ESP32's **5V pad onto the header TX** (the board's input capacitors
   and LDO then load a push-pull STM32 pin, which is rated for only ±20 mA; DS12556 Table 10). If you are still
   unsure, don't guess: compare with the silkscreen under a magnifier.
4. **Pigtail wire colours mean nothing.** Write down which colour is GND, 5V, RX and TX on *your* pigtail.
5. **Then solder** per §1.2 (battery out), and before the first power-up check that the ESP32's 5V and GND are not shorted
   (no steady beep between them).
