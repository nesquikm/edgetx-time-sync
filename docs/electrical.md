# Electrical design and compatibility check

This page explains why the wiring in the README is what it is. Every claim is labelled:

- ✅ **verified**: checked against a primary source (datasheet, schematic, EdgeTX source at tag `v2.12.6`), which is
  linked.
- 🟡 **inferred**: follows from the sources, or was seen in a photo, but has not been measured on a radio.
- ❓ **unknown**: no source found. **Measure it yourself.**

STM32H750 table numbers refer to datasheet DS12556 **Rev 8** (January 2026), section 6 "Electrical characteristics
(rev Y)". For silicon revision V the same data is in section 7 (Tables 107, 108, 145 and 146 instead of 9, 10, 48
and 49); the values cited here are identical in both. Table 7 (pin definitions) is common to both.

> ⚠️ **Nothing in this project has been tested on a radio yet.** Before anything plugs into the radio, check every
> pin with a multimeter, using [the procedure below](#measure-before-you-plug-in).

---

## 1. Primary route: internal AUX header, ESP32 poses as an NMEA GPS

### 1.1 What the radio offers

| Fact | Status | Source |
|---|---|---|
| AUX1 is `UART5`: TX = PB6, RX = PB5. Its power switch is GPIO PB7, driven by the port's *Port power* setting (that it switches the header's 5V pin: 🟡 measure) | ✅ | [`targets/tx16smk3/hal.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/hal.h) (`AUX_SERIAL_*`, `AUX_SERIAL_PWR_GPIO`) |
| AUX2 is `USART3`: TX = PB10, RX = PB11. Its power switch is GPIO PC13 (that it switches the header's 5V pin: 🟡 measure). It exists because `BLUETOOTH` is off by default, and the release builds keep the default: they pass only `-DPCB=TX16SMK3` | ✅ | same file, `AUX2_SERIAL_*`; [`CMakeLists.txt`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/CMakeLists.txt); [`tools/build-common.sh`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/tools/build-common.sh) lines 143–144, [`build_fw.yml`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/.github/workflows/build_fw.yml) lines 106 and 139 (tag builds, no extra options) |
| Both are on JST-GH headers on the mainboard | 🟡 an EdgeTX developer (a member of the EdgeTX GitHub organisation) says so | [EdgeTX #7090](https://github.com/EdgeTX/edgetx/issues/7090#issuecomment-3890450586): *"USART3 and UART5, both on JST GH headers on the mainboard"* |
| JST-GH means a 1.25 mm pitch | 🟡 by the GH spec; the header on a radio has not been calipered | JST GH series |
| Mainboard `TX16S-MK3_V1.4.4`: 4-pin header silkscreened `UART5` with **GND, 5V, RX, TX** | 🟡 silkscreen reported on V1.4.4 boards; other revisions may differ | — |
| 5-pin `USART3` header: [PR #7056](https://github.com/EdgeTX/edgetx/pull/7056) lists the signals as GND, 5V, RX, TX, CS (a signal mapping, not necessarily the physical order); a reported board silkscreen reads 5V, RX, TX, GND, CS. CS is probably the Bluetooth module's enable line, which `BLUETOOTH` builds put on PE6; this build leaves PE6 unused | ❓ pin order **unclear: measure**; 🟡 CS = PE6 | PR #7056; `hal.h` (`BT_EN_GPIO`) |
| The header labels `RX` and `TX` are from the **radio's** point of view (`RX` = PB5 = the radio listens) | 🟡 the usual convention, matching the firmware names | — |
| Current available from the header's 5 V | ❓ **not published anywhere we could find** | — |
| In `BLUETOOTH` builds the AUX2/BT connector had **no 5 V** (a module "has to be powered externally") | ✅ fixed by [PR #7855](https://github.com/EdgeTX/edgetx/pull/7855) (in 2.12.5 and later) | [EdgeTX #7854](https://github.com/EdgeTX/edgetx/issues/7854) |
| The AUX1 power toggle works | 🟡 one user's report | [EdgeTX #7854](https://github.com/EdgeTX/edgetx/issues/7854) |

### 1.2 Wiring

```
 TX16S MK3 mainboard                       ESP32-C3 board (XIAO or SuperMini)
 UART5 header (JST-GH 4-pin, 1.25 mm)
 ┌──────────┐
 │ GND  ●───┼──────────────────────────────── GND
 │ 5V   ●───┼────►|────────┬───────────────── 5V  (VBUS pad)
 │          │  Schottky    │
 │          │  (optional,  ═╪═ 22–47 µF electrolytic (optional, + to 5V)
 │          │  see 1.5)    │
 │          │             GND
 │ RX   ●◄──┼─────────────────────────[ 1 kΩ ]─ GPIO21  (TX / D6)
 │ TX   ●   │  not connected            resistor at the ESP32 end,
 └──────────┘                           under heat-shrink
```

Only three wires are needed. The radio's TX stays unconnected because the firmware never listens to the radio.
The RX wire carries a **1 kΩ series resistor**, soldered straight to the GPIO21 pad and covered with heat-shrink
(why: §1.3).

### 1.3 Logic levels (both directions)

| Check | Value | Status / source |
|---|---|---|
| ESP32-C3 output high, V<sub>OH</sub> min | 0.8 × VDD = **2.64 V** at 3.3 V | ✅ [ESP32-C3 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c3_datasheet_en.pdf) v2.5, Table 5-4 |
| STM32H750 input high, V<sub>IH</sub> min | 0.7 × VDD = **2.31 V** (CMOS spec) | ✅ [STM32H750VB datasheet DS12556](https://www.st.com/resource/en/datasheet/stm32h750vb.pdf) Table 48 |
| ⇒ ESP32 TX → radio RX | 2.64 V > 2.31 V, so a **direct connection is valid**. No level shifter is needed | ✅ from the two rows above |
| PB5, PB6, PB10, PB11, PA9 | 5 V tolerant at the MCU (PB5 is FT, PB6/PB10/PB11 are FT_f, PA9 is FT_u), but only up to Min(Min(VDD, VDDA, VDD33USB, VBAT) + 4 V, 6 V). With the radio off that leaves about 3.6–4 V: the Table 9 formula with VDD = 0 gives 4 V, and Table 48 note 5 (V<sub>IN</sub> < Max(VDDXXX) + 3.6 V, the condition of the FT leakage spec) gives 3.6 V. Neither is specified with the MCU unpowered: Table 9 note 1 requires all supplies to be connected, and Table 10 note 3 only rules out positive injection below the specified maximum. While a pull-up or pull-down is enabled, Table 9 note 4 caps FT pins at 4 V, and an FT_u pin at MIN(VDD, VDDA, VDD33USB) + 0.3 V ≈ 3.6 V (Table 48 note 6): that is PA9, whose pull-down EdgeTX enables (§2). And the radio may have parts between MCU and header: **EdgeTX itself warns "Warning: Do not exceed 3.3V on TX/RX pins!"** under each non-USB serial port. Treat the header as **3.3 V only**; this design never drives more | ✅ DS12556 Tables 7, 9, 10, 48; [`hw_serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/colorlcd/radio/hw_serial.cpp) `STR_TTL_WARNING` |
| ESP32-C3 GPIOs | **not** 5 V tolerant (V<sub>IH</sub> max = VDD + 0.3 V) | ✅ ESP32-C3 datasheet v2.5, Table 5-4 |
| Radio TX → ESP32 | **not wired on AUX1**: GPS mode needs no return wire. The STM32 drives 3.3 V, which is safe for the ESP32, but it idles high, so while the header's 5 V is switched off it back-powers the ESP32 through its input protection: that can keep the ESP32 half-alive and **defeats the power-cycle portal trick**. The optional Lua link on AUX2 does wire a radio TX to the ESP32, through a 1 kΩ and a Schottky diode that blocks exactly this ([§3.4](#34-back-feeding-through-the-radios-tx-and-why-a-diode)) | 🟡 assumes the header TX is an unbuffered MCU pin |

**The 1 kΩ series resistor in the RX wire.** Fit it at the ESP32 end (soldered to the GPIO21 pad, under
heat-shrink), so that it protects whatever wire ends up on that pad. It limits the current in each of these cases:
- **A 5V/RX mix-up** that puts the header's 5V on GPIO21. The current through the ESP32's input protection diode is
  then at most about (5 − 3.6) V / 1 kΩ ≈ **1.4 mA** with the ESP32 powered, and below ~4.4 mA
  ((5 − 0.6) V / 1 kΩ) with it unpowered, instead of whatever the 5 V rail can deliver.
- **The ESP32 powered while the radio is off**, e.g. on USB with the Schottky fitted: GPIO21 idles at 3.3 V and
  would otherwise drive an unpowered PB5, and any protection parts between PB5 and the header, with no limit.
  (3.3 V is within the FT limit that the Table 9 formula gives even with VDD at 0 V, but that table assumes
  powered supplies, note 1: 🟡.)
- **Back-powering**: a radio pin that drives or pulls the line high while the ESP32 is unpowered (for example the
  radio's TX wired there by mistake) feeds the ESP32's 3.3 V rail through the same protection diode. The resistor
  keeps that to about 2–3 mA.

At 9600 baud it costs nothing. A bit lasts 104 µs. PB5 is an FT pin with at most ±250 nA input leakage (0.25 mV
across 1 kΩ) and about 5 pF pin capacitance (✅ DS12556 Tables 7 and 48); with a few tens of pF of wire, the RC
time constant is a few tens of ns. (🟡 Espressif publishes no injection-current limit for ESP32-C3 GPIOs; a few mA
through the protection diode is the usual rule of thumb, not a datasheet figure.)

**Never** connect the header's **5V** pin to an ESP32 GPIO. With the resistor fitted, a 5V/RX swap is
current-limited and the ESP32 should survive it (🟡), but don't rely on that: measure first.

### 1.4 Power: supply, regulator, current

| Item | Value | Status / source |
|---|---|---|
| ESP32-C3 supply | 3.0–3.6 V; the supply must deliver at least 0.5 A | ✅ ESP32-C3 datasheet v2.5, Table 5-2 |
| ESP32-C3 Wi-Fi TX peak | **335 mA** (802.11b, 1 Mbps, 21 dBm). RX about 84 mA | ✅ ESP32-C3 datasheet v2.5, Table 5-7 |
| XIAO ESP32C3 power path | 5V pad (= USB VBUS) → 500 mA polyfuse F1 (net `USB_FUSED_5V`) → diode D1 (MSK4005) → TI **TLV75733P** LDO (rated 1 A output current; Seeed's schematic labels the 3V3 rail "700mA"). A load switch Q1 (LP0404N3T5G) also lets a battery on VBAT feed the LDO | ✅ [XIAO ESP32C3 schematic v1.3](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf), [TI TLV757P datasheet](https://www.ti.com/lit/ds/symlink/tlv757p.pdf) SBVS322C §5.3 |
| XIAO: the 5V pad also feeds the Li-ion **charger** U1 (XC6802 per the drawing; ETA4054 per the rev 1.1 note in its revision history; VIN = `USB_FUSED_5V`), whose output is the `VBAT` net on the underside **BAT+/BAT− pads** (`BAT0`/`GND0` in the schematic) | ✅ schematic v1.3 p. 3 (revision history p. 2). So: **never connect a battery** to BAT+/BAT− in the radio: R22 = 2.7 kΩ sets the charge current to about 370 mA (XC6802: I<sub>BAT</sub> = 1000 / R<sub>SEN</sub>, ✅ Torex XC6802 datasheet; 🟡 if the board carries the ETA4054 instead), and 370 mA of charging plus the 335 mA Wi-Fi peak is more than the 500 mA fuse. And **cover those pads with Kapton**: with the board powered they are live, up to ~4.2 V (🟡 the charger's float voltage, not measured with no battery) | same schematic |
| ESP32-C3 SuperMini power path | 5V pin (= USB VBUS) → BAT60J Schottky → **ME6211C33** LDO | ✅ [vendor page + schematic](https://www.nologo.tech/en/product/esp32/esp32c3SuperMini/esp32C3SuperMini.html) |
| ME6211C33 output current | about 500 mA, a **typical** figure (SOT23-5, V<sub>IN</sub> = V<sub>OUT</sub> + 1 V); input 6.5 V absolute maximum | 🟡 ME6211 datasheet (Microne), read from a distributor copy |
| SuperMini clones with an **XC6206** | rated **200 mA** (the guaranteed maximum output current of the 3.3 V version): too weak for Wi-Fi peaks. Avoid them | 🟡 XC6206 datasheet (Torex), read from a distributor copy. Marking codes (`662x`, often `662K`, on a 3-pin XC6206, where the last character varies; `65..` on a 5-pin ME6211) are community knowledge |
| Radio header 5 V budget | ❓ unknown | — |

The firmware keeps the power demand low on purpose:
- Wi-Fi transmit power is capped at **8.5 dBm** (`WIFI_POWER_8_5dBm`) instead of about 20 dBm. The 335 mA datasheet
  peak is for 21 dBm; at 8.5 dBm the peak current is lower (🟡 no datasheet figure at that level).
- **Wi-Fi is switched off** as soon as NTP has answered, normally a few seconds after power-up. After that the ESP32
  only runs a UART. The chip draws 23–28 mA at 160 MHz with Wi-Fi clock-gated (✅ ESP32-C3 datasheet v2.5, Table 5-8, modem-sleep);
  it can be higher during flash access (footnote 3 of the same table quotes 10 mA for SPI 2-line flash); allow
  about 25–45 mA for the whole board (🟡).
- If the first attempt fails (no join within 30 s, or no NTP answer within 30 s), it makes a second attempt 30 s
  after that failure, then gives up and stays Wi-Fi-off until the next power-up. A hard limit
  (`TSYNC_WIFI_WINDOW_S`, 150 s) forces Wi-Fi off whatever it is doing, and the window opens about 3 s after
  power-up, so with the defaults **all Wi-Fi activity ends within about 3 minutes of the ESP32 powering up**
  (3 s + 150 s, plus up to ~4 s for a blocking scan to return). The setup portal, which only opens on request, is
  separate.

The optional capacitor across 5V/GND at the ESP32 board (22–47 µF, last resort) smooths Wi-Fi current steps if the
header's supply turns out to be weak (symptom: the ESP32 resets in a loop, with "brownout" in the USB log).
- **Type: an aluminium electrolytic** (a polymer one also works), 10 V or more, **polarity marked: + to 5V**. Why
  not a ceramic: the board's own input capacitors are small ceramics, and *adding* a large low-loss ceramic at the end
  of a ~10 cm wire behind a supply that is switched on hard (*Port power*, three times in a row for the portal
  trick) forms an underdamped LC circuit that can ring to twice the supply voltage or more (AN88 measured 57.2 V
  from a 24 V step, 2.38×: ✅ Table 1); the TLV757P on the XIAO is rated 6.0 V absolute maximum (✅ SBVS322C §5.1). An electrolytic's
  series resistance damps that ringing: in AN88 a 47 µF / 35 V aluminium electrolytic (0.44 Ω ESR), added
  across a 22 µF ceramic, kept the peak to 25 V from 24 V (✅ Table 3, trace Ch1; Linear Technology Application Note 88, "Ceramic Input Capacitors Can Cause
  Overvoltage Transients", an88f, March 2001, now hosted by
  [Analog Devices](https://www.analog.com/media/en/technical-documentation/application-notes/an88f.pdf); 🟡 not
  measured on this wiring).
- **Never a solid tantalum**: on a rail that is switched on hard, the inrush surge can make one fail short (✅
  KYOCERA AVX technical paper ["Voltage Derating Rules for Solid Tantalum and Niobium Capacitors"](https://www.kyocera-avx.com/docs/techinfo/Tantalum-NiobiumCapacitors/voltaged.pdf):
  high surge currents in low impedance applications "can result in a hard short"). AN88's trace R3 does damp
  with a tantalum (a 22 µF AVX TPS, Table 3); that is one specific series, not a licence for a generic solid
  tantalum on a hot-switched rail.
- **A ceramic only with about 1 Ω in series**, for the same damping reason.
- If you have a scope, look at the 5V pad the first time you switch *Port power* ON.

Don't go bigger: it sits on a power switch that the radio toggles (PB7/PC13), so a large capacitor means a large
inrush current, repeated three times by the portal trick. With the Schottky fitted and USB plugged in, it also sits
on USB VBUS, and USB expects at most 10 µF on VBUS at attach without inrush limiting (USB 2.0 §7.2.4.1): one more
reason to unplug the ESP32 from the radio before connecting USB (§1.5, option 1). A brownout reset loop caused by
Wi-Fi does **not** open the setup portal: the power-cycle counter is cleared before Wi-Fi first starts.
A brownout reset *before* that point (in the first ~3 s, e.g. capacitor inrush on a weak rail) does count as a
power-up, like a power-on reset.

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
2. Fit a **Schottky diode** (e.g. 1N5817 or SS14) in the 5V wire, **anode at the radio, cathode at the ESP32**, as drawn
   above. After this diode and the board's own (XIAO: polyfuse + MSK4005; SuperMini: BAT60J) the LDO input is roughly
   3.9–4.3 V at Wi-Fi peak current if the header gives a full 5.0 V: 5 V minus two diode drops of about 0.3–0.5 V each
   at a few hundred mA, minus ~0.1 V across the XIAO's polyfuse (🟡 the header voltage and the drops at the actual
   current are not measured; even ~3.8 V would still clear the TLV757P's ≤ 475 mV dropout at 1 A, while the ME6211 has
   about 260 mV typical at 200 mA, roughly 0.45 V by extrapolation at the 335 mA peak, so a SuperMini at ~3.8 V would
   be right at the edge, with about 50 mV of headroom: 3.8 − 0.45 = 3.35 V against its 3.3 V output). It works, but don't add
   anything else in series. The diode stops USB from feeding the radio's 5 V rail. It does **not** stop the radio
   from feeding the computer's VBUS. In practice the radio side sits a diode drop *below* the USB's 5 V, so the
   computer supplies the board, but this is 🟡 not a guarantee. Prefer option 1 whenever you can.

### 1.6 Ground

GND of the header and GND of the ESP32 board must be connected. The signal has no other return path. Use the GND
pin of the same header, not a random screw.

### 1.7 RF: Wi-Fi next to an ExpressLRS 2.4 GHz module

There is no primary source quantifying desense between an ESP32 and an ELRS module inches away. These are
engineering precautions (🟡), not measured results:
- Wi-Fi is on only around power-up: a successful sync takes seconds; if the first attempt fails the defaults make
  one more attempt 30 s after it fails, and a hard 150 s limit forces Wi-Fi off, so all Wi-Fi activity is over
  within about **3 minutes** of power-up. (Enabling
  `TSYNC_RESYNC_HOURS` breaks this promise: a re-sync can happen mid-flight.)
- TX power is capped at 8.5 dBm by default (`TSYNC_WIFI_TX_POWER`).
- Mount the ESP32 board's **antenna away from** the internal RF module, its coax leads and the antennas at the top of
  the radio. A grip pocket at the side or bottom of the back shell works. Keep the antenna (the PCB antenna end of
  a SuperMini, or the XIAO's flexible U.FL antenna) **clear of the metal gimbal frames and of the battery**.
- To be extra safe, **power the radio on and wait about 3 minutes before you fly**. Or set `TSYNC_MAX_ATTEMPTS`
  to 1, which limits Wi-Fi to roughly the first minute (≤ ~70 s: the ~3 s start delay, a scan of up to ~4 s,
  at most 30 s of joins however many networks are known, and the 30 s NTP timeout).

### 1.8 Header 5 V switching (useful, and needed for the setup-portal trick)

✅ In EdgeTX the port's power pin is driven by the *Port power* setting of that serial port
(`AUX_SERIAL_PWR_GPIO` PB7 for AUX1, `AUX2_SERIAL_PWR_GPIO` PC13 for AUX2) through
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
| PA9 is 5 V tolerant (FT_u) only with its internal pulls off; EdgeTX enables the pull-down (row above), so keep it to about 3.6 V (MIN(VDD, VDDA, VDD33USB) + 0.3 V). Its leakage is up to ±350 nA | ✅ | DS12556 Table 7 (LQFP100 pin 68, FT_u); Table 48, FT_u leakage and note 6 |
| Whether the bay pin has a series resistor, a buffer or ESD parts between PA9 and the connector | ❓ | — |
| Bay power: the radio battery, **2S = 6.6–8.4 V**, switched by PD4 | ✅ PD4 in `hal.h`; 🟡 the voltage is the radio's 2S pack | — |
| Bay pin order | ❓ **measure**; don't trust a generic JR-bay drawing | — |

So: a **5 V buck converter** from VBAT to the ESP32's 5V pad, GND to GND, and the ESP32 GPIO21 to S.Port **through a
1 kΩ series resistor** (the same part and position as on the AUX route, §1.3). The resistor limits the current if
both ends ever drive the line at once. CRSF at 400 kbaud has 2.5 µs per bit (8.7 µs at 115200), which a 1 kΩ
resistor with ~100 pF of line capacitance (τ ≈ 0.1 µs) passes easily.
The firmware runs its pin inverted with a weak pull-down while listening, matching the radio's idle-low line.
The same USB back-feed warning applies: the buck's output lands on the ESP32's USB VBUS.

---

## 3. Optional Lua link on AUX2

A second, optional connection lets the radio's **TimeSync** Lua tool show the status and manage the networks
([lua-link.md](lua-link.md)). It goes to the **AUX2** header (USART3) in addition to the AUX1 wiring of §1, and it
has **three wires: GND and the two signals. Never the AUX2 header's 5V**: the ESP32 is powered from AUX1 only.

### 3.1 What the radio offers

| Fact | Status | Source |
|---|---|---|
| AUX2 = USART3, TX **PB10**, RX **PB11**, power switch PC13; compiled into the MK3 release build (Bluetooth off) | ✅ | `targets/tx16smk3/hal.h`, `targets/tx16smk3/CMakeLists.txt`, `boards/generic_stm32/aux_ports.cpp` |
| AUX2 may be set to **LUA** while AUX1 is GPS; only one port can be in LUA mode | ✅ | `gui/gui_common.cpp` `isSerialModeAvailable`, `serial.cpp` |
| LUA mode starts at **115200 8N1** by default (`LUA_DEFAULT_BAUDRATE`); a script could change it with `setSerialBaudrate()`, and the TimeSync tool never does | ✅ | `serial.cpp` `serialSetupPort()`, `boards/rm-h750/board.h` (the MK3 sets `BOARD rm-h750`), `lua/api_general.cpp` |
| The AUX2 receive buffer is a **512-byte ring** filled by circular DMA, whether or not a script reads it. Nothing detects an overrun: the DMA write position simply laps the read position, so more than 511 unread bytes are lost (the ring is empty when the read and write positions are equal, so it holds at most 511) | ✅ | [`aux_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/aux_ports.cpp) lines 32–36 (512 with `SDRAM`, which the MK3 sets: `targets/tx16smk3/CMakeLists.txt`); `stm32_usart_driver.cpp` line 347 (`LL_DMA_MODE_CIRCULAR`); `stm32_serial_driver.cpp` `stm32_serial_get_byte()`, lines 421–451 (write index = length − DMA count) |
| In UART mode both pins are alternate-function pins with the MCU's pull-up/pull-down **off**, so the radio's TX is push-pull and **idles high (~3.3 V)** and its RX floats | ✅ | `serial.cpp` (`ETX_Dir_TX_RX`), `stm32_gpio.cpp` `gpio_init_af()` |
| The radio's TX idles high **whatever AUX2's *Port power* says** (that switch only drives the header's 5V pin), i.e. also while AUX1's power, and so the ESP32, is off | 🟡 follows from the rows above | — |
| PB10/PB11 are **FT_f** pins; positive injection is "not possible" on them (no clamp to VDD) | ✅ | DS12556 Rev 8 Table 7, Table 10 note 3 |
| The AUX2 header has **five** pins: GND, 5V, RX, TX and CS (§1.1); CS stays unconnected, like 5V | ✅ signal list; 🟡 CS = PE6 | PR #7056, `hal.h` |
| AUX2 pin order | ❓ two sources disagree: **measure** (same procedure as AUX1, [below](#measure-before-you-plug-in), step 6) | — |

### 3.2 Pins on the ESP32

**RX = GPIO20, TX = GPIO6**, both on UART0 through the GPIO matrix (`TSYNC_LINK_RX_PIN` / `TSYNC_LINK_TX_PIN`).

| Requirement | GPIO20 (RX) | GPIO6 (TX) | Source |
|---|---|---|---|
| Broken out on both boards | XIAO **D7**, SuperMini **20** (often "RX") | XIAO **D4**, SuperMini **6** | ✅ board pinouts |
| Not a strapping pin (2, 8, 9) | ✅ | ✅ | ESP32-C3 datasheet v2.5 Table 3-1 |
| Not GPIO21 (the NMEA line), not the LED (8), BOOT (9), flash (11–17) or USB (18, 19) | ✅ | ✅ | `static_assert`s in `src/main.cpp` |
| State from reset release until the firmware starts | input **with weak pull-up** ("IE, WPU") | input with weak pull-up while the JTAG pad function is on, i.e. while the eFuse `EFUSE_DIS_PAD_JTAG` is 0 (the default; burnt to 1, the pin floats instead): the radio's RX sees idle-high through the boot | ✅ datasheet Table 2-1 and note 6 |
| Power-up glitch | ~5 ns low (irrelevant through the diode, below) | ~5 ns low: shorter than 1/1000 of a bit at 115200 | ✅ datasheet Table 2-2 |
| ROM boot log | the ROM prints only on GPIO21 and USB, never on GPIO6 | | ✅ datasheet §3.2; esptool boot-mode docs |

Why these and not others: GPIO3, 4, 5, 7 and 10 float after reset (no pull), so a TX there could send noise during
every boot; GPIO6 is the only free pin with a pull-up from reset release, and GPIO20 is UART0's own RX pad, with
its pull-up. While the ESP32 is held in reset (CHIP_EN low, ~1 ms at power-up) every pad floats; the tool ignores
anything that isn't a frame with a valid CRC.

The firmware starts UART0 on these pins **before** UART1 (the NMEA output on GPIO21): moving UART0 detaches its
default TX pad, GPIO21, and doing that after UART1 took the pad would cut the NMEA line off. It also switches the
IDF log and the ROM `printf` channel off, since they write to UART0. Only a crash dump (panic handler) can still
come out on GPIO6; the radio's tool ignores it (no frame).

### 3.3 Wiring

```
 TX16S MK3 AUX2 header (USART3, mode LUA)          ESP32-C3 (powered from AUX1, §1.2)
 JST-GH 5-pin; pin order: MEASURE YOURS

   GND  ─────────────────────────────────────────  GND   (same ground as AUX1)
   5V       NOT CONNECTED (insulate the wire end)
   CS       NOT CONNECTED (insulate the wire end)
   RX   ◄──────────────────────────────[ 1 kΩ ]──  GPIO6   (XIAO D4)
   TX   ────────────────────[ 1 kΩ ]──────|◄────  GPIO20  (XIAO D7)
                    1 kΩ on the radio side of a small-signal Schottky, band (cathode)
                    towards the radio: BAT43 / BAT85 / 1N5711 / BAT54 (NOT a 1N5817)
```

All three parts go at the ESP32 end, under heat-shrink, like the AUX1 resistor: the diode's anode lead cut short and
soldered to the GPIO20 pad, the 1 kΩ between its cathode lead and the pigtail's TX wire. Test the diode before the
heat-shrink goes on (§3.6).

### 3.4 Back-feeding through the radio's TX, and why a diode

The radio's TX idles at ~3.3 V even while the ESP32 has no power (AUX1 *Port power* OFF, e.g. during the
power-toggle portal trick of the README). Wired straight, or through a resistor, to GPIO20 it pushes current
through the pad's protection into the ESP32's 3.3 V rail:

| | Value | Status |
|---|---|---|
| Back-feed through 1 kΩ / 10 kΩ, unprotected | (3.3 − 0.5…0.7) V / R ≈ **2.6–2.8 mA** / **0.26–0.28 mA** | 🟡 assumes a 0.5–0.7 V pad diode; Espressif documents neither the diode nor an injection limit (datasheet v2.5 Table 5-1 lists only supply pins) |
| Back-feed through a plain wire (or a bridged or reversed diode with no resistor) | limited only by PB10's output (≲ 50 Ω: V<sub>OH</sub> ≥ VDD − 0.4 V at 8 mA) and the pad: **tens of mA** from one STM32 pin, with the ESP32's rail held at roughly 2.2–2.7 V | 🟡 estimate from DS12556 Table 49; not measured |
| What that current charges (XIAO) | ~9.1 µF on 3V3, and through R4 the CHIP_EN capacitor C5 (10 kΩ / 100 nF, τ = 1 ms) | ✅ XIAO ESP32C3 schematic v1.3 sheet 3 |
| What that current charges (SuperMini) | ~23 µF on 3V3 (two 10 µF, three 1 µF and a few 100 nF), about **2.5×** the XIAO's, and CHIP_EN through UR5 10 kΩ / UC7 100 nF (τ = 1 ms, the same) | ✅ [a published SuperMini schematic](https://mischianti.org/wp-content/uploads/2025/07/esp32-c3-supermini-schematics.pdf); 🟡 clones vary |
| Consequence | the rail never fully discharges, so CHIP_EN may not drop below 0.25 × VDD for the 50 µs a clean reset needs: the ESP32 may stay half-alive, and power-ups may not be **counted** (the portal trick fails), or the chip may come up from an undefined state | 🟡 inference from datasheet Table 2-11 (t<sub>RST</sub> ≥ 50 µs below V<sub>IL_nRST</sub>); the chip's current at 1–2 V is not published |

Without any back-feed, after *Port power* OFF the chip keeps drawing milliamps until its brownout detector trips, so
3V3 falls through the brownout level within milliseconds on both boards. The rest of the way to near 0 V depends on
the chip's current at 1–2 V, which isn't published; with ~2.5× the capacitance, a SuperMini takes ~2.5× as long as
a XIAO. The README's "each OFF at least 2 s" for the portal trick is a guess with margin for both (🟡 not measured):
if a SuperMini doesn't count the power-ups (the USB log prints the reset reason), leave each OFF for 5 s.

A resistor can't fix both sides: it must be large to make the back-feed negligible, but GPIO20's internal pull-up
(45 kΩ typical, **no min/max published**) forms a divider with it, and the low level must stay below
V<sub>IL</sub> max = 0.25 × VDD = 0.825 V. With 10 kΩ the low already reads 3.3 × 10/55 = 0.6 V; any larger value,
or a stronger pull-up than typical, breaks it.

**The fix: a small-signal Schottky diode in series, anode at GPIO20, cathode towards the radio, and a 1 kΩ resistor
between the diode and the radio's TX.** The radio can then only *pull* GPIO20 low; it can never push current into
it. The high level comes from GPIO20's own pull-up, which the firmware enables (and which is on from reset anyway),
so it follows the ESP32's own rail. The 1 kΩ is the seat belt: if the diode is ever bridged by solder, fitted the
wrong way round or fails short, the back-feed is limited to the 2.6–2.8 mA of the first row instead of tens of mA,
which PB10 survives (20 mA per pin, DS12556 Table 10) and which the check of §3.6 shows. It costs at most 0.16 V of
low level and nothing measurable in rise time.

| Check (BAT43, 25 °C, unless noted) | Value | Status / source |
|---|---|---|
| Pull-up current with the radio's TX low | (3.3 − 0.3) V / 45 kΩ ≈ **67 µA** | ✅ typical R<sub>PU</sub>, datasheet v2.5 Table 5-4 |
| Low level at GPIO20, typical | radio V<sub>OL</sub> (~0.01 V at 67 µA) + 1 kΩ × 67 µA (0.07 V) + V<sub>F</sub>(67 µA) ≈ 0.2 V ⇒ **≈ 0.28 V** | ✅ Vishay BAT43 doc 85660 Rev 2.2 (~0.2 V at 0.1 mA read from its Fig. 2); 🟡 V<sub>OL</sub> |
| Low level at GPIO20, worst case | assume R<sub>PU</sub> ≥ 20 kΩ (no minimum is published) ⇒ ≤ (3.3 − 0.2) V / 20 kΩ ≈ **155 µA**. Then V<sub>OL</sub> ≤ 0.02 V (Table 49's 0.4 V at 4 mA, i.e. ≤ 100 Ω, scaled to 155 µA) + 1 kΩ × 155 µA = 0.16 V + V<sub>F</sub> ≤ 0.33 V (BAT43's limit at 2 mA, so pessimistic at 155 µA) + 0.07 V for the cold (V<sub>F</sub> rises ~1–2 mV/°C below 25 °C; −10 °C) ⇒ **≤ 0.58 V**. BAT85, BAT54 (≤ 0.32 V at 1 mA): ≤ 0.57 V. 1N5711 (≤ 0.41 V at 1 mA): **≤ 0.66 V**, the least margin. All under V<sub>IL</sub> max **0.825 V** | ✅ DS12556 Table 49 (V<sub>OL</sub> ≤ 0.4 V at 4–8 mA); V<sub>F</sub> limits: Vishay BAT43 doc 85660, MCC BAT85 rev. B, Diodes BAT54 DS11005, ST 1N5711; 🟡 the R<sub>PU</sub> bound, the V<sub>OL</sub> scaling and the temperature term |
| Rise time, radio TX low → high | node = C<sub>IN</sub> 2 pF + C<sub>D</sub> 7 pF = 9 pF; τ = 45 kΩ × 9 pF = 0.41 µs; reaching V<sub>IH</sub> (0.75 × VDD) takes ln 4 × τ = **0.56 µs = 6.5 % of the 8.68 µs bit** (0.87 µs, 10 %, with 5 pF of stray capacitance). With a 10 pF part (BAT85, BAT54 maximum): 0.75 µs, 8.6 % (1.06 µs, 12 %, with the stray 5 pF). The 1 kΩ only charges the diode's few pF on its far side (~0.01 µs), and the wire's own capacitance hangs on the radio side, driven push-pull: that's why both parts go at the ESP32 end | ✅ datasheet v2.5 Table 5-4 (C<sub>IN</sub>), BAT43 C<sub>D</sub> 7 pF typ at 1 V; BAT85/BAT54 ≤ 10 pF, 1N5711 ≤ 2 pF |
| Same with a **1N5817** | C<sub>J</sub> 125 pF ⇒ τ ≈ 5.7 µs, **7.9 µs = 91 % of a bit: fails** (and up to 1 mA leakage at 20 V) | ✅ Vishay 1N5817 doc 88525 |
| Back-feed into the unpowered ESP32 | the diode's reverse leakage at ~3.3 V, at 25 °C: **≤ 0.5 µA** (BAT43, specified at 25 V; ~0.05–0.1 µA typical), ≤ 0.2 µA (1N5711, at 50 V), **≤ 2 µA** (BAT85, BAT54, at 25 V). Leakage roughly doubles every 10 °C: **a few µA at 50 °C** | ✅ the datasheets above (BAT43 typical from its Fig. 3); 🟡 the temperature scaling |

So with the diode the back-feed is about three orders of magnitude below the unprotected case: the ESP32 powers
down as if the link weren't there. The data sheet's 45 kΩ is typical only; even at twice that, the rise takes
~1.1 µs (13 % of a bit), or ~2.1 µs (24 %) with a 10 pF part and 5 pF of stray capacitance, still well short of the
middle of the bit, where the UART samples. No external pull-up is needed. If you add one anyway, make it **22 kΩ or
more**, from GPIO20 to the ESP32's **3V3** pin, never to the radio's side or to 5 V: a stronger pull-up pushes more
current through the 1 kΩ and the diode and lifts the low level (22 kΩ: worst case ~0.75 V with a BAT43, too close
to 0.825 V for a 1N5711, which doesn't need one at 2 pF).

Equivalent parts: BAT85, 1N5711 (DO-35, easy to solder), **plain BAT54** (SOT-23: pin 1 anode, pin 3 cathode, pin 2
not connected; not the BAT54A, BAT54C or BAT54S, which hold two diodes). Any small-signal Schottky with
C<sub>D</sub> ≤ 10 pF and V<sub>F</sub> ≤ ~0.45 V at 1 mA will do (above ~0.4 V the low level gets close to its
limit, as with the 1N5711); a power Schottky (1N5817, SS14, the optional 5V diode of §1.5) will not.

### 3.5 The other direction: ESP32 TX → radio RX

- **Levels**: as on AUX1 (§1.3): V<sub>OH</sub> ≥ 2.64 V against the STM32's V<sub>IH</sub> ≥ 2.31 V. ✅
- **1 kΩ in series**, as on AUX1: it limits a wiring mistake (5V or the radio's TX on GPIO6) to a few mA. At
  115200 baud with PB11's ~5 pF and some tens of pF of wire, τ is a few tens of ns. ✅ DS12556 Table 48
- **ESP32 unpowered, radio on**: PB11 is an input with its pull-up off in UART mode (§3.1), so only its leakage
  (≤ ±250 nA, ✅ DS12556 Table 48) can flow into GPIO6: negligible. (If some future EdgeTX enabled PB11's 30–50 kΩ
  pull-up, that would be ~80 µA: still far below the unprotected RX case, but measure, §3.6.)
- **A pull-up on the mainboard** (not in the MCU) on AUX2's RX would be a different matter. Step 6 of the measuring
  procedure shows it: the RX wire reads ~3.3 V before the 10 kΩ test, and from its voltage V under that test
  R<sub>PU</sub> ≈ 10 kΩ × (3.3 V − V) / V. With the ESP32 unpowered it feeds GPIO6's pad through the 1 kΩ:
  (3.3 − ~0.6) V / (R<sub>PU</sub> + 1 kΩ), **≈ 0.25 mA for 10 kΩ**, the size of §3.4's unprotected 10 kΩ case
  (❓ no such pull-up is known; nobody has measured). A series diode can't block this one: turned so that it blocks
  the back-feed, it also stops the ESP32 from pulling the line low against that pull-up. It only matters while AUX1
  is off with the radio on, i.e. for the *Port power* trick: if you find such a pull-up, open the portal with the
  tool's *Open setup portal* button instead, and expect the §3.6 check to show a small rise.
- **ESP32 powered, radio off**: can't happen inside the radio, since the ESP32 is powered only from AUX1's switched
  5V, which is off with the radio (🟡: measured in install step 3 of the README). On the bench (ESP32 on USB, radio
  off), GPIO6 idles at 3.3 V into an unpowered FT_f pin: within the 4 V that Table 9's formula gives with VDD = 0
  and the 3.6 V of Table 48 note 5, with no positive injection path (Table 10 note 3), and the 1 kΩ limits anything
  else. The pin's leakage is then no longer the ±250 nA of a powered MCU: Table 48 allows up to 1500 nA for an FT
  pin above its supply. ✅/🟡 as in §1.3.

### 3.6 The portal trick, and measuring it

With the diode fitted the AUX2 wiring doesn't change how the ESP32 powers down, so the *Port power* ×3 trick works
as before (🟡 untested on a radio). And it's no longer needed: with the link wired, the TimeSync tool's **Open setup
portal** button (`PORTAL OPEN`, [lua-link.md](lua-link.md)) opens the portal directly; a wired connection counts as
physical access, like the trick and the BOOT button.

**Before the first power-up, test the diode** with the meter in diode mode, the AUX2 pigtail unplugged, before the
heat-shrink goes over the joints. Red probe on the **GPIO20 pad**, black on the joint between the diode and the
1 kΩ:

- **~0.15–0.45 V**: the diode conducts the right way (the reading depends on the meter's test current). Swap the
  probes: it must read **OL**.
- **OL** one way and a reading only with the probes swapped: the diode is **reversed**. Refit it.
- **~0 V both ways**: **bridged** (a solder blob, or a shorted diode). Fix it.
- **OL both ways**: **open** (a dry joint, or a dead diode). Harmless, but the link won't work.

Then, in resistance mode, the same joint to the pigtail's TX contact reads ~1 kΩ.

**After soldering, check the back-feed once**, case open. It means something only with **AUX2 = LUA**, the mode the
link runs in: with AUX2 OFF, EdgeTX doesn't start the port's UART (`serialInit()` returns before the UART init when
the mode has no baud rate, [`serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/serial.cpp) lines
481–483), so PB10 doesn't drive the line and the check proves nothing. Radio on, AUX1 = GPS with *Port power*
**OFF**, AUX2 = LUA, the AUX1 pigtail plugged in:

1. **AUX2 pigtail unplugged**: measure the ESP32's **5V** pad and its **3V3** pin against GND, and write both down.
   They needn't be 0 V: a switched-off 5V may float, and whatever reaches the 5V pad shows on 3V3 too. That's not the
   link's doing.
2. **Plug in the AUX2 pigtail** and measure 3V3 again. It should change by **less than ~50 mV**.
3. **A bigger rise** means something feeds the unpowered ESP32. If it is ~1 V or more (typically up to ~2.5 V), the
   diode is reversed or bridged, and current flows from PB10 (limited by the 1 kΩ). Either way: **AUX1 *Port power*
   ON or the radio off at once**, unplug the AUX2 pigtail, and redo the diode test. If the diode tests fine, the
   feed comes through GPIO6 from a pull-up on the radio's RX (§3.5).

No change means nothing feeds back, but an **open** diode also passes this check: the link is then dead, not
harmful, and the diode test above (or the tool's *No answer from the ESP32*) tells. Then *Port power* ON: the ESP32
starts as usual.

### 3.7 Without the link

Leave GPIO6 and GPIO20 unconnected: GPIO20's pull-up keeps it idle, the firmware never sends unasked, and GPIO6
just idles high. To compile the link out entirely, build with `-DTSYNC_LUA_LINK=0`; the CRSF builds never have it.

---

## Measure before you plug in

You need a multimeter. **Measure and map everything before you solder anything to the ESP32.**

The riskiest moment is the radio powered with its case open: the battery is in, and the back cover (which carries
the internal RF module and its antenna coax) is lifted. Rest the cover next to the radio without straining the
coax, select a model with the **internal RF module off**, keep metal tools away from the board, and don't probe the
live 1.25 mm header directly (a slipped probe can short the switched 5 V to its neighbour). Instead **plug in a
JST-GH pigtail and measure at its loose wire ends**. Strip them and land each one in its own screw-terminal slot
(or tape them apart on the bench) so that live ends can't touch each other or the board.

1. **Find GND.** **Battery out** (continuity/beep mode must never be used on a powered board). Beep each pigtail wire
   against a known ground: the GND pin of the radio's battery connector, the GND pin of the USB-C socket, or a large
   ground pad. (The USB-C shell is not always tied to GND.) One wire should beep steadily: that's GND. A short
   "chirp" on another wire is a capacitor charging, not a short.
2. **Find 5V.** Battery in, radio on, voltage mode. In *SYS → Hardware*, set the port (**AUX1** for UART5) to **GPS**
   and switch its **Port power** ON. Measure each remaining wire against GND: one reads about 5 V.
   - **Accept 4.75–5.25 V.**
   - **Anything outside that range: STOP, don't connect the ESP32**, especially above 5.5 V or near the battery
     voltage (7–8 V). Below 4.75 V suggests the wrong pin or an already loaded rail. The radio has a
     2S rail (6.6–8.4 V), and both boards pass their 5V pad to the regulator through only a diode (and, on the
     XIAO, a polyfuse). The XIAO's
     TLV757P is rated 5.5 V maximum input, 6.0 V absolute maximum (✅ [TI TLV757P](https://www.ti.com/product/TLV757P)
     datasheet SBVS322C, §5.1 and §5.3).
   - Set *Port power* OFF: it should drop well below that (an unloaded, switched-off rail may float at 1–2 V instead
     of 0 V). This also confirms the power switching that the setup-portal trick relies on.
   - Set *Port power* ON again, then **switch the radio off** and measure again; then plug a charger into the radio's
     USB-C (radio still off) and measure once more. Both should read near 0 V (🟡 expected, not yet measured on a
     radio). If 5V stays up, the ESP32 would stay powered, and drain the battery, while the radio is off.
3. **Find TX vs RX.** With the port in GPS mode, EdgeTX sets up both pins as UART pins
   (`ETX_Dir_TX_RX` in [`serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/serial.cpp)) and
   `gpio_init_af()` clears the MCU's pull-up/pull-down
   ([`stm32_gpio.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_gpio.cpp)).
   So the radio's **TX** pin is a push-pull UART output that idles **high, about 3.3 V**, and the radio's **RX** pin
   is an input with no pull in the MCU: it reads floating (anything, often drifting), or ~3.3 V if the board adds a
   pull-up, in which case both pins look the same on the meter. To tell them apart, **put a 10 kΩ resistor from each
   candidate wire to GND** in turn and measure again:
   - the push-pull **TX** stays at ~3.3 V;
   - an **RX** with a board pull-up drops to 1.65 V or less (assuming the pull-up is 10 kΩ or more);
   - a floating **RX** goes to ~0 V.

   The silkscreen should agree. Identify all four wires this way before connecting anything. The two swaps that
   cause damage are the header's **5V onto the ESP32's GPIO** (current-limited by the 1 kΩ resistor, but don't test
   it) and the ESP32's **5V pad onto the header TX** (the board's input capacitors and LDO then load a push-pull
   STM32 pin, which is specified for at most 20 mA sourced, and then only with a relaxed V<sub>OH</sub>: DS12556
   "Output driving current" and Table 49; Table 10 gives 20 mA per pin as the absolute-maximum *sink* current). If
   you are still unsure, don't guess: compare with the silkscreen under a magnifier.
4. **Pigtail wire colours mean nothing.** Write down which colour is GND, 5V, RX and TX on *your* pigtail.
5. **Then solder** per §1.2 (battery out), with the 1 kΩ resistor at the GPIO21 pad, and before the first power-up
   check that the ESP32's 5V and GND are not shorted (no steady beep between them).
6. **For the optional Lua link (§3), map the AUX2 header the same way** with a **5-pin** pigtail: steps 1–4 with
   AUX2 set to **LUA** (its TX then idles high like AUX1's in GPS mode) and AUX2's *Port power* switched ON only to
   find its 5V wire. That wire stays **unconnected**: cut it short and insulate it. Finish with AUX2's *Port power*
   OFF. The header has a fifth pin, **CS** (§1.1). CS is most likely an unused MCU pin (🟡), so on the meter it
   looks like a floating RX: with the 10 kΩ test of step 3 it reads ~0 V, and if RX floats too, **two** wires read
   ~0 V. Tell them apart by the silkscreen under a magnifier (reported
   as 5V, RX, TX, GND, CS), or just pick one: wire it as RX, and if the TimeSync tool says *No answer from the
   ESP32*, swap the two. The 1 kΩ in that wire makes a wrong guess harmless. The other one, like 5V, stays
   **unconnected**, cut short and insulated.
   If AUX2's RX reads ~3.3 V *before* the 10 kΩ test, the mainboard has a pull-up on it: note the voltage under the
   test and see §3.5.
   Solder per §3.3: 1 kΩ at GPIO6; the Schottky at GPIO20 with its band towards the radio, and a 1 kΩ between it and
   the TX wire. Test the diode, then check the back-feed (both §3.6).
