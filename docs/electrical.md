# Electrical design

This page explains why the wiring is what it is. Section 1 holds for every radio. Section 2 is the measuring
procedure. Section 3 holds the detailed, sourced facts for the TX16S MK3, the radio this project was designed on and first tested in.
Other radios: [radios.md](radios.md).

Every claim is labelled:

- ✅ **verified**: checked against a primary source (datasheet, schematic, EdgeTX source at tag `v2.12.6`), which is
  linked. Or tested in a radio: then the radio and the date are named, e.g. (TX16S MK3, 2026-12-14).
- 🟡 **inferred**: follows from the sources, or was seen in a photo or a forum post, but has not been measured on a
  radio.
- ❓ **unknown**: no source found. **Measure it yourself.**

STM32H750 table numbers refer to datasheet DS12556 **Rev 8** (January 2026), section 6 "Electrical characteristics
(rev Y)". For silicon revision V the same data is in section 7 (Tables 107, 108, 145 and 146 instead of 9, 10, 48
and 49); the values cited here are identical in both. Table 7 (pin definitions) is common to both. The H750 is the
MCU of the TX16S MK3; other radios use other STM32 parts, whose figures we have not re-read (🟡 same CMOS class).

> ⚠️ **Tested in one radio so far** (a TX16S MK3, one connector on UART5, GPS mode, 2026-12-14). Your radio or board
> revision may differ. Before anything plugs into the radio, check every pin with a multimeter, using
> [the procedure below](#2-measure-before-you-plug-in).

---

## 1. Principles for every radio

### 1.1 Logic levels: 3.3 V only

| Check | Value | Status / source |
|---|---|---|
| ESP32-C3 output high, V<sub>OH</sub> min | 0.8 × VDD = **2.64 V** at 3.3 V | ✅ [ESP32-C3 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c3_datasheet_en.pdf) v2.5, Table 5-4 |
| STM32H750 input high, V<sub>IH</sub> min | 0.7 × VDD = **2.31 V** (CMOS spec) | ✅ [STM32H750VB datasheet DS12556](https://www.st.com/resource/en/datasheet/stm32h750vb.pdf) Table 48 |
| ⇒ ESP32 TX → radio RX | 2.64 V > 2.31 V, so a **direct connection is valid**. No level shifter is needed | ✅ for the H750; 🟡 for other STM32 radios |
| ESP32-C3 GPIOs | **not** 5 V tolerant (V<sub>IH</sub> max = VDD + 0.3 V) | ✅ ESP32-C3 datasheet v2.5, Table 5-4 |
| What EdgeTX says | *"Warning: Do not exceed 3.3V on TX/RX pins!"* under each non-USB serial port | ✅ [`hw_serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/colorlcd/radio/hw_serial.cpp) line 68, `STR_TTL_WARNING` |

Treat every AUX pin as **3.3 V only**; this design never drives more. The radio's TX is a push-pull UART output that
idles **high (about 3.3 V)**; its RX is an input. The labels `RX` and `TX` on a connector are from the **radio's**
point of view: the ESP32's TX goes to the radio's RX.

One known exception: the battery-bay port of the 2014 Taranis X9D family uses RS-232 polarity (idle 0 V); see
[radios.md](radios.md#taranis-x9d--x9d-2014).

### 1.2 Why each signal wire has a resistor

Both resistors go **at the ESP32 end**, soldered to the pad and covered with heat-shrink, so they protect whatever
wire ends up on that pad.

- **ESP32 TX → 1 kΩ → radio RX.** If the ESP32 runs while the radio is off (on USB on the bench, or from a supply
  that outlives the radio), its idle-high TX would push current into the radio's unpowered RX pin; the resistor
  keeps that small. It also limits the current if a wiring mistake puts the connector's 5 V or the radio's TX on
  this pad.
- **Radio TX → 1 kΩ → ESP32 RX.** If the ESP32 is unpowered while the radio is on, the radio's idle-high TX feeds the
  ESP32 through its input protection; the resistor keeps that to about 2.6–2.8 mA instead of tens of mA. With the
  diode of §1.3 fitted it is the seat belt for a bridged or reversed diode.

The numbers:
- **A 5V/RX mix-up** that puts 5 V on an ESP32 GPIO: at most about (5 − 3.6) V / 1 kΩ ≈ **1.4 mA** through the
  ESP32's input protection diode with the ESP32 powered, and below ~4.4 mA ((5 − 0.6) V / 1 kΩ) with it unpowered,
  instead of whatever the 5 V rail can deliver.
- **Back-powering** an unpowered ESP32 from a radio pin that idles high: (3.3 − 0.5…0.7) V / 1 kΩ ≈ **2.6–2.8 mA**
  (🟡 assumes a 0.5–0.7 V pad diode; Espressif documents neither the diode nor an injection limit).
- **Cost:** none. At 9600 baud a bit lasts 104 µs, at 115200 8.7 µs. An STM32 input is a few pF and leaks
  nanoamps (PB5 on the MK3: ≤ ±250 nA, about 5 pF, ✅ DS12556 Tables 7 and 48), so with a few tens of pF of wire the
  RC time constant is a few tens of ns.

(🟡 Espressif publishes no injection-current limit for ESP32-C3 GPIOs; a few mA through the protection diode is
the usual rule of thumb, not a datasheet figure.) **Never** connect a connector's **5V** pin to an ESP32 GPIO on
purpose. With the resistor fitted, a 5V/RX swap is current-limited and the ESP32 should survive it (🟡), but don't
rely on that: measure first.

### 1.3 When the radio-TX line needs a Schottky diode

**The diode is needed only if the ESP32 can be unpowered while the radio is on.** The radio's TX idles at 3.3 V
whenever the radio is on, and wired to an unpowered ESP32 (even through 1 kΩ) it keeps the ESP32's 3.3 V rail
half-charged, so the ESP32 may not reset cleanly and the power-toggle portal trick stops counting power-ups. A
small-signal Schottky in series lets the radio pull the ESP32's RX low but never push current into it; the ESP32's
own pull-up makes the high level.

When can the ESP32 be off with the radio on?
- **Its supply is a switched port** (*Port power* in EdgeTX) and that switch is turned off: by hand, by the
  power-toggle portal trick, or because the ESP32 takes its power from a **different** port than the one whose TX it
  listens to. Ports with a *Port power* switch in the firmware: AUX1 on TX16S MK3, TX15, GX15, H17, TX16S, F16, V16,
  GX10, T15 H7, V15; AUX2 on TX16S MK3, TX15, GX15, H17, TX16S, T16 (on the T16 it probably drives a module-enable
  pad, not the supply, 🟡) ([radios.md](radios.md)).
- **Not** when the supply is on whenever the radio is on: a 5 V header that EdgeTX cannot switch, or a separate supply that is off
  only when the radio is off. Then the diode is optional; keep both resistors.

If you keep a switched port's *Port power* **ON** and open the setup portal with the radio tool's **Portal**
button instead of the power-toggle trick, the diode is optional there too. That is the recommended one-connector
install ([TX16S MK3 example](install-tx16s-mk3.md)).

If you fit the diode: a **small-signal** Schottky, **anode at the ESP32's RX pad (GPIO20), cathode (band) towards the
radio**, and the 1 kΩ between the diode and the radio's TX. All three parts go at the ESP32 end. Test the diode
before the heat-shrink goes on (§1.11).

Why the numbers work (worked with the MK3's STM32H750 for the radio side; ESP32 side from its datasheet):

| Check (BAT43, 25 °C, unless noted) | Value | Status / source |
|---|---|---|
| Pull-up current with the radio's TX low | (3.3 − 0.3) V / 45 kΩ ≈ **67 µA** | ✅ typical R<sub>PU</sub>, ESP32-C3 datasheet v2.5 Table 5-4 |
| Low level at GPIO20, typical | radio V<sub>OL</sub> (~0.01 V at 67 µA) + 1 kΩ × 67 µA (0.07 V) + V<sub>F</sub>(67 µA) ≈ 0.2 V ⇒ **≈ 0.28 V** | ✅ Vishay BAT43 doc 85660 Rev 2.2 (~0.2 V at 0.1 mA read from its Fig. 2); 🟡 V<sub>OL</sub> |
| Low level at GPIO20, worst case | assume R<sub>PU</sub> ≥ 20 kΩ (no minimum is published) ⇒ ≤ (3.3 − 0.2) V / 20 kΩ ≈ **155 µA**. Then V<sub>OL</sub> ≤ 0.02 V (Table 49's 0.4 V at 4 mA, i.e. ≤ 100 Ω, scaled to 155 µA) + 1 kΩ × 155 µA = 0.16 V + V<sub>F</sub> ≤ 0.33 V (BAT43's limit at 2 mA, so pessimistic at 155 µA) + 0.07 V for the cold (V<sub>F</sub> rises ~1–2 mV/°C below 25 °C; −10 °C) ⇒ **≤ 0.58 V**. BAT85, BAT54 (≤ 0.32 V at 1 mA): ≤ 0.57 V. 1N5711 (≤ 0.41 V at 1 mA): **≤ 0.66 V**, the least margin. All under V<sub>IL</sub> max **0.825 V** | ✅ DS12556 Table 49 (V<sub>OL</sub> ≤ 0.4 V at 4–8 mA); V<sub>F</sub> limits: Vishay BAT43 doc 85660, MCC BAT85 rev. B, Diodes BAT54 DS11005, ST 1N5711; 🟡 the R<sub>PU</sub> bound, the V<sub>OL</sub> scaling and the temperature term |
| Rise time, radio TX low → high | node = C<sub>IN</sub> 2 pF + C<sub>D</sub> 7 pF = 9 pF; τ = 45 kΩ × 9 pF = 0.41 µs; reaching V<sub>IH</sub> (0.75 × VDD) takes ln 4 × τ = **0.56 µs = 6.5 % of the 8.68 µs bit** (0.87 µs, 10 %, with 5 pF of stray capacitance). With a 10 pF part (BAT85, BAT54 maximum): 0.75 µs, 8.6 % (1.06 µs, 12 %, with the stray 5 pF). The 1 kΩ only charges the diode's few pF on its far side (~0.01 µs), and the wire's own capacitance hangs on the radio side, driven push-pull: that's why both parts go at the ESP32 end | ✅ datasheet v2.5 Table 5-4 (C<sub>IN</sub>), BAT43 C<sub>D</sub> 7 pF typ at 1 V; BAT85/BAT54 ≤ 10 pF, 1N5711 ≤ 2 pF |
| Same with a **1N5817** | C<sub>J</sub> 125 pF ⇒ τ ≈ 5.7 µs, **7.9 µs = 91 % of a bit: fails** (and up to 1 mA leakage at 20 V) | ✅ Vishay 1N5817 doc 88525 |
| Back-feed into the unpowered ESP32 | the diode's reverse leakage at ~3.3 V, at 25 °C: **≤ 0.5 µA** (BAT43, specified at 25 V; ~0.05–0.1 µA typical), ≤ 0.2 µA (1N5711, at 50 V), **≤ 2 µA** (BAT85, BAT54, at 25 V). Leakage roughly doubles every 10 °C: **a few µA at 50 °C** | ✅ the datasheets above (BAT43 typical from its Fig. 3); 🟡 the temperature scaling |

Without the diode, what the back-feed charges:

| | Value | Status |
|---|---|---|
| Back-feed through a plain wire (or a bridged or reversed diode with no resistor) | limited only by the radio pin's output (MK3 PB10: ≲ 50 Ω, V<sub>OH</sub> ≥ VDD − 0.4 V at 8 mA) and the pad: **tens of mA** from one STM32 pin, with the ESP32's rail held at roughly 2.2–2.7 V | 🟡 estimate from DS12556 Table 49; not measured |
| What that current charges (XIAO) | ~9.1 µF on 3V3, and through R4 the CHIP_EN capacitor C5 (10 kΩ / 100 nF, τ = 1 ms) | ✅ [XIAO ESP32C3 schematic v1.3](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf) sheet 3 |
| What that current charges (SuperMini) | ~23 µF on 3V3 (two 10 µF, three 1 µF and a few 100 nF), about **2.5×** the XIAO's, and CHIP_EN through UR5 10 kΩ / UC7 100 nF (τ = 1 ms, the same) | ✅ [a published SuperMini schematic](https://mischianti.org/wp-content/uploads/2025/07/esp32-c3-supermini-schematics.pdf); 🟡 clones vary |
| Consequence | the rail never fully discharges, so CHIP_EN may not drop below 0.25 × VDD for the 50 µs a clean reset needs: the ESP32 may stay half-alive, and power-ups may not be **counted** (the portal trick fails), or the chip may come up from an undefined state | 🟡 inference from datasheet Table 2-11 (t<sub>RST</sub> ≥ 50 µs below V<sub>IL_nRST</sub>); the chip's current at 1–2 V is not published |

A resistor alone can't fix both sides: it must be large to make the back-feed negligible, but GPIO20's internal
pull-up (45 kΩ typical, **no min/max published**) forms a divider with it, and the low level must stay below
V<sub>IL</sub> max = 0.25 × VDD = 0.825 V. With 10 kΩ the low already reads 3.3 × 10/55 = 0.6 V; any larger value,
or a stronger pull-up than typical, breaks it.

With the diode the back-feed is about three orders of magnitude below the unprotected case: the ESP32 powers down as
if the link weren't there. The data sheet's 45 kΩ is typical only; even at twice that, the rise takes ~1.1 µs (13 % of
a bit), or ~2.1 µs (24 %) with a 10 pF part and 5 pF of stray capacitance, still well short of the middle of the bit,
where the UART samples. No external pull-up is needed. If you add one anyway, make it **22 kΩ or more**, from GPIO20
to the ESP32's **3V3** pin, never to the radio's side or to 5 V: a stronger pull-up pushes more current through the
1 kΩ and the diode and lifts the low level (22 kΩ: worst case ~0.75 V with a BAT43, too close to 0.825 V for a
1N5711, which doesn't need one at 2 pF).

Parts: **BAT43**, BAT85, 1N5711 (DO-35, easy to solder), or a **plain BAT54** (SOT-23: pin 1 anode, pin 3 cathode,
pin 2 not connected; not the BAT54A, BAT54C or BAT54S, which hold two diodes). Any small-signal Schottky with
C<sub>D</sub> ≤ 10 pF and V<sub>F</sub> ≤ ~0.45 V at 1 mA will do (above ~0.4 V the low level gets close to its
limit, as with the 1N5711); a power Schottky (1N5817, SS14) will not.

### 1.4 Where the ESP32 gets its power

An ESP32-C3 needs 3.0–3.6 V from a supply that can deliver **at least 0.5 A**, and its Wi-Fi transmitter peaks at
**335 mA** (✅ ESP32-C3 datasheet v2.5, Tables 5-2 and 5-7). Both supported boards take **5 V on their 5V pad** and
regulate it down (§1.5). What the radio's connector offers decides how you power it:

| The connector offers | Radios (see [radios.md](radios.md)) | Power the ESP32 from | Diode (§1.3) |
|---|---|---|---|
| **5 V, switched by *Port power*** | TX16S MK3 (✅ UART5's 5V pin runs a XIAO with *Port power* ON, 2026-12-14; that OFF switches it off: 🟡 measure), TX16S MK1/MK2, TX15, V15 (EXT port) (🟡 silkscreen or reports). The firmware also has a *Port power* switch on GX15, H17, F16, V16, GX10 and T15 H7, but what their connector carries is ❓: measure | the connector's 5V pin; keep its *Port power* ON | only if that 5 V can be off while the radio is on |
| **5 V, not switchable** (on whenever the radio is on) | Boxer "BLE" header, MT12 "+" (🟡 both) | the connector's 5V pin; check that it is **off with the radio off**, or the ESP32 keeps running and drains the battery | optional |
| **3.3 V only** | Jumper T16 and T18 AUX1 pads, T15 (F429) header, FrSky X10 P2, maybe Zorro | a **separate supply** (below). Do not run Wi-Fi from the radio's MCU rail: its current budget is unknown | optional if that supply is off whenever the radio is off |
| **no power pin** | HelloRadioSky V12 | a separate supply | as above |
| **the battery pack** | FrSky X12S P13 (VMAIN), external module bays | a **5 V buck converter** (below) | — |

**A separate supply** means a 5 V buck converter, output at least 0.5 A, fed from a point that is **off whenever the
radio is off** (find one with a meter; ❓ per radio), with its GND joined to the radio's GND. Its output goes to the
ESP32's 5V pad.

**Battery-pack voltages for a buck's input** (choose the input rating from these):
- 2S Li-ion/LiPo packs and most external module bays: **6.6–8.4 V** (e.g. TX16S manual "Voltage Range: 6.6-8.4V
  DC", 🟡 that the bay pin is the raw pack). A pack that is switched on hard rings: AN88 measured 2.38× the step
  (✅ Linear Technology Application Note 88, an88f, March 2001, Table 1), so the CRSF bay route asks for a buck
  rated **24 V or more** ([crsf-bay.md](crsf-bay.md#wiring)).
- FrSky X12S: a **9.6 V NiMH** pack (🟡 retail listings), about **11–11.5 V** fresh off the charger (🟡 generic
  NiMH). Use a buck rated for **12 V input or more, ideally 16 V or more**; if that rail turns out to be switched on
  hard (❓), size it for ringing as above.
- Jumper T20 bay: **7.4 V** through an XT30 (🟡 review).

**Rules for every install:**
- **Take 5 V from exactly one connector.** Never join the 5V pins of two headers: they are switched separately, and
  joining them back-feeds a rail that EdgeTX has switched off (on the MK3, AUX2's switch PC13 is also the Bluetooth
  power switch, `targets/tx16smk3/hal.h:582-587` ✅).
- **Never feed a pack voltage or a 3.3 V pad to the ESP32's 5V pad** without checking: a pack voltage exceeds the
  regulator's limits (§1.5); 3.3 V is too low for it.
- **Never plug USB into the ESP32 while it is wired to the radio** (§1.6).

### 1.5 The ESP32 boards: power path, regulator, current

| Item | Value | Status / source |
|---|---|---|
| ESP32-C3 supply | 3.0–3.6 V; the supply must deliver at least 0.5 A | ✅ ESP32-C3 datasheet v2.5, Table 5-2 |
| ESP32-C3 Wi-Fi TX peak | **335 mA** (802.11b, 1 Mbps, 21 dBm). RX about 84 mA | ✅ ESP32-C3 datasheet v2.5, Table 5-7 |
| XIAO ESP32C3 power path | 5V pad (= USB VBUS) → 500 mA polyfuse F1 (net `USB_FUSED_5V`) → diode D1 (MSK4005) → TI **TLV75733P** LDO (U2, TLV75733PDBVR: DBV package, SOT-23-5; rated 1 A output current; Seeed's schematic labels the 3V3 rail "700mA"). A load switch Q1 (LP0404N3T5G) also lets a battery on VBAT feed the LDO | ✅ [XIAO ESP32C3 schematic v1.3](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf), [TI TLV757P datasheet](https://www.ti.com/lit/ds/symlink/tlv757p.pdf) SBVS322C §5.3 |
| XIAO: the 5V pad also feeds the Li-ion **charger** U1 (XC6802 per the drawing; ETA4054 per the rev 1.1 note in its revision history; VIN = `USB_FUSED_5V`), whose output is the `VBAT` net on the underside **BAT+/BAT− pads** (`BAT0`/`GND0` in the schematic) | ✅ schematic v1.3 p. 3 (revision history p. 2). So: **never connect a battery** to BAT+/BAT− in the radio: R22 = 2.7 kΩ sets the charge current to about 370 mA (XC6802: I<sub>BAT</sub> = 1000 / R<sub>SEN</sub> with V<sub>ISEN</sub> = 1.0 V typ., ✅ Torex XC6802 datasheet ETR2501-009 p. 5, *Operational explanation*, consistent with the p. 4 table: R<sub>SEN</sub> = 2 kΩ gives 465–523 mA; read from [LCSC's copy](https://atta.szlcsc.com/upload/public/pdf/source/20171225/C160463_15141883985991203342.pdf), checked 2026-12-14, as Torex's own download refused scripted access; 🟡 if the board carries the ETA4054 instead), and 370 mA of charging plus the 335 mA Wi-Fi peak is more than the 500 mA fuse. And **cover those pads with Kapton**: with the board powered they are live, up to ~4.2 V (🟡 the charger's float voltage, not measured with no battery) | same schematic |
| XIAO regulator input limits | TLV757P: 5.5 V maximum input, 6.0 V absolute maximum | ✅ [TI TLV757P](https://www.ti.com/product/TLV757P) datasheet SBVS322C, §5.1 and §5.3 |
| ESP32-C3 SuperMini power path | 5V pin (= USB VBUS) → BAT60J Schottky → **ME6211C33** LDO | ✅ [vendor page + schematic](https://www.nologo.tech/en/product/esp32/esp32c3SuperMini/esp32C3SuperMini.html) |
| ME6211C33 output current | about 500 mA, a **typical** figure (SOT23-5, V<sub>IN</sub> = V<sub>OUT</sub> + 1 V); input 6.5 V absolute maximum | 🟡 ME6211 datasheet (Microne), read from a distributor copy |
| SuperMini clones with an **XC6206** | rated **200 mA** (the guaranteed maximum output current of the 3.3 V version): too weak for Wi-Fi peaks. Avoid them | 🟡 XC6206 datasheet (Torex), read from a distributor copy. Marking codes (`662x`, often `662K`, on a 3-pin XC6206, where the last character varies; `65..` on a 5-pin ME6211) are community knowledge |
| A radio connector's 5 V budget | ❓ unknown on every radio we know of | — |

So **accept 4.75–5.25 V** on whatever feeds the 5V pad, and stop at anything else (§2).

The firmware keeps the power demand low on purpose:
- Wi-Fi transmit power is capped at **8.5 dBm** (`WIFI_POWER_8_5dBm`) instead of about 20 dBm. The 335 mA datasheet
  peak is for 21 dBm; at 8.5 dBm the peak current is lower (🟡 no datasheet figure at that level).
- **Wi-Fi is switched off** as soon as NTP has answered, normally a few seconds after power-up. After that the ESP32
  only runs a UART. The chip draws 23–28 mA at 160 MHz with Wi-Fi clock-gated (✅ ESP32-C3 datasheet v2.5, Table 5-8,
  modem-sleep); it can be higher during flash access (footnote 3 of the same table quotes 10 mA for SPI 2-line
  flash); allow about 25–45 mA for the whole board (🟡). Measured: 19.8 mA for a whole XIAO, see below.
- If the first attempt fails (no join within 30 s, or no NTP answer within 30 s), it makes a second attempt 30 s
  after that failure, then gives up and stays Wi-Fi-off until the next power-up (unless you switch the
  [late retry](wifi-setup.md#late-retry) on; it is off by default). A hard limit
  (`TSYNC_WIFI_WINDOW_S`, 150 s) forces Wi-Fi off whatever it is doing, and the window opens about 3 s after
  power-up, so with the defaults **all Wi-Fi activity ends within about 3 minutes of the ESP32 powering up**
  (3 s + 150 s, plus up to ~10 s for a blocking scan to return: 6.8–7.8 s measured on the bench, 2026-12-13; the
  Arduino core waits 10 s at most). The setup portal, which only opens on request, is
  separate. With the late retry on, a failed power-up sync is followed by one more attempt every 30 minutes (5–240),
  each with its own hard cap of 90 s (30–150, plus the same ~10 s), until one succeeds.

**Measured current** (✅ XIAO ESP32-C3, firmware 0.2.2, at its 5 V input through a POWER-Z KM003C USB meter at 1000
samples/s, 2026-12-14; powered over USB with the data lines connected to a computer, which the radio doesn't do; the
meter averages over 1 ms, so the shortest Wi-Fi transmit spikes are higher than the maxima shown):

<img src="photos/bench-power-z.jpg" width="640" alt="The XIAO powered through a POWER-Z KM003C meter reading 5.06 V, 20.8 mA, 0.105 W, with a Flipper Zero as the radio's stand-in">

*The setup: the XIAO's USB-C through the POWER-Z KM003C (idle here: 5.06 V, 20.8 mA, 0.105 W), the Flipper as the
radio's stand-in on the serial pins.*


| State | Mean | Max (1 ms) | How long |
|---|---|---|---|
| Idle: Wi-Fi off, NMEA every 100 ms | **19.8 mA** (0.10 W) | 23 mA | all the time after the sync |
| A sync (scan, join, NTP), 3 runs | ≈ 0.17 mAh above idle per sync | 176–187 mA | Wi-Fi on for 9–11 s |
| Power-up or restart, then the sync, 2 runs | ≈ 0.17 mAh above idle | **215–218 mA** | ~10 s |
| Lua link busy (81 `STATUS` requests in 25 s) | 19.8 mA | 30 mA | as long as the tool runs |
| Setup portal open (access point on) | **88 mA** | 189 mA | only while someone sets it up (10 min at most) |

So the ESP32 costs about **0.1 W** for as long as the radio is on: one sync per power-up (the defaults:
`TSYNC_RESYNC_HOURS 0`, late retry off) adds a fraction of a milliamp-hour. Plan the supply for peaks of about **250 mA** (a margin over
the 218 mA seen), and 335 mA if you raise the transmit power cap.

The optional capacitor across 5V/GND at the ESP32 board (22–47 µF, last resort) smooths Wi-Fi current steps if the
supply turns out to be weak (symptom: the ESP32 resets in a loop, with "brownout" in the USB log).
- **Type: an aluminium electrolytic** (a polymer one also works), 10 V or more, **polarity marked: + to 5V**. Why
  not a ceramic: the board's own input capacitors are small ceramics, and *adding* a large low-loss ceramic at the end
  of a ~10 cm wire behind a supply that is switched on hard (*Port power*, three times in a row for the portal
  trick) forms an underdamped LC circuit that can ring to twice the supply voltage or more (AN88 measured 57.2 V
  from a 24 V step, 2.38×: ✅ Table 1); the TLV757P on the XIAO is rated 6.0 V absolute maximum (✅ SBVS322C §5.1).
  An electrolytic's series resistance damps that ringing: in AN88 a 47 µF / 35 V aluminium electrolytic (0.44 Ω
  ESR), added across a 22 µF ceramic, kept the peak to 25 V from 24 V (✅ Table 3, trace Ch1; Linear Technology
  Application Note 88, "Ceramic Input Capacitors Can Cause Overvoltage Transients", an88f, March 2001, now hosted by
  [Analog Devices](https://www.analog.com/media/en/technical-documentation/application-notes/an88f.pdf); 🟡 not
  measured on this wiring).
- **Never a solid tantalum**: on a rail that is switched on hard, the inrush surge can make one fail short (✅
  KYOCERA AVX technical paper ["Voltage Derating Rules for Solid Tantalum and Niobium Capacitors"](https://www.kyocera-avx.com/docs/techinfo/Tantalum-NiobiumCapacitors/voltaged.pdf):
  high surge currents in low impedance applications "can result in a hard short"). AN88's trace R3 does damp
  with a tantalum (a 22 µF AVX TPS, Table 3); that is one specific series, not a licence for a generic solid
  tantalum on a hot-switched rail.
- **A ceramic only with about 1 Ω in series**, for the same damping reason.
- If you have a scope, look at the 5V pad the first time you switch *Port power* ON.

Don't go bigger: on a switched port a large capacitor means a large inrush current, repeated three times by the
portal trick. With the 5V Schottky of §1.6 fitted and USB plugged in, it also sits on USB VBUS, and USB expects at
most 10 µF on VBUS at attach without inrush limiting (USB 2.0 §7.2.4.1): one more reason to unplug the ESP32 from the
radio before connecting USB. A brownout reset loop caused by Wi-Fi does **not** open the setup portal: the
power-cycle counter is cleared before Wi-Fi first starts. A brownout reset *before* that point (in the first ~3 s,
e.g. capacitor inrush on a weak rail) does count as a power-up, like a power-on reset.

### 1.6 Back-feeding: never USB and the radio at the same time

✅ On **both** boards the 5V pad is wired straight to the USB-C **VBUS**:
- XIAO ESP32C3: pad `5V` = net `VUSB`. Seeed: *"5V – This is 5v out from the USB port"*; to use it as an input
  *"you must have some sort of diode … between your external power source and this pin"*.
  [Wiki](https://wiki.seeedstudio.com/XIAO_ESP32C3_Getting_Started/), [schematic](https://files.seeedstudio.com/wiki/XIAO_WiFi/Resources/XIAO_ESP32C3_v1.3_SCH_260116.pdf).
- SuperMini: the 5V pin is VBUS, upstream of its BAT60J diode. The vendor says *"when connecting external power
  supply, USB cannot be connected … USB and external power supply can only choose one"*.
  [Vendor page](https://www.nologo.tech/en/product/esp32/esp32c3SuperMini/esp32C3SuperMini.html).

So if you plug a USB cable into the ESP32 while it is wired to the radio, your computer's 5 V and the radio's 5 V are
shorted together through the cable, and the ESP32's TX drives the radio's RX pin while the radio may be off. The rule
is simply: **unplug the ESP32 from the radio before connecting USB** (do USB work on the bench).

A power Schottky (1N5817, SS14) in the 5V wire doesn't make USB-while-wired safe: it stops USB from feeding the
radio's 5 V rail, but not the signal back-feed (the USB-powered ESP32's TX still drives the radio's RX pin while the
radio is off), nor the radio feeding the computer's VBUS. Before 0.2.0 this section and the BOM offered it as an
option; it is gone.

### 1.7 Ground

The radio's GND and the ESP32 board's GND must be connected. The signals have no other return path. Use the GND pin
of the same connector, not a random screw. With a separate supply, join its GND too.

### 1.8 RF: Wi-Fi next to a 2.4 GHz RF module

There is no primary source quantifying desense between an ESP32 and an ELRS module inches away. These are
engineering precautions (🟡), not measured results:
- With the defaults Wi-Fi is on only around power-up: a successful sync takes seconds; if the first attempt fails
  they make one more attempt 30 s after it fails, and a hard 150 s limit forces Wi-Fi off, so all Wi-Fi activity is over
  within about **3 minutes** of power-up. Two options, both off by default, break this
  promise: `TSYNC_RESYNC_HOURS` (a re-sync can happen mid-flight) and the [late retry](wifi-setup.md#late-retry).
- **Late retry on:** if the power-up sync failed, a retry can switch Wi-Fi on in flight, for up to its hard cap (90 s
  by default, plus up to ~10 s for a scan); a small telemetry loss is possible (🟡 not measured). It ends with the
  first successful sync, so a radio that has synced since power-up is as quiet as with the defaults.
- TX power is capped at 8.5 dBm by default (`TSYNC_WIFI_TX_POWER`).
- Mount the ESP32 board's **antenna away from** the internal RF module, its coax leads and the radio's antennas.
  Keep the antenna (the PCB antenna end of a SuperMini, or the XIAO's flexible U.FL antenna) **clear of metal gimbal
  frames and of the battery**.
- To be extra safe, **power the radio on and wait about 3 minutes before you fly** (with the late retry on that is
  not enough: check that the ESP32 has synced, or leave it off). Or set `TSYNC_MAX_ATTEMPTS`
  to 1, which limits Wi-Fi to roughly the first minute (≤ ~75 s: the ~3 s start delay, Wi-Fi's start (≤ 1 s), a
  scan of up to ~10 s (6.8–7.8 s measured),
  at most 30 s of joins however many networks are known, and the 30 s NTP timeout).

### 1.9 Pins on the ESP32

| ESP32 pin | XIAO / SuperMini label | Role |
|---|---|---|
| **GPIO6** | D4 / 6 | TX of the **one-connector** cable: Lua-link replies at 115200, and NMEA at 9600 while no link request has come in (below) |
| **GPIO20** | D7 / 20 (often "RX") | RX of the one-connector cable: Lua-link requests at 115200 |
| **GPIO21** | D6 / 21 (often "TX") | NMEA output for the **two-connector** install, and the CRSF builds' bay pin |

**Auto mode.** From power-up, and whenever no valid Lua-link request has arrived for about 90 s, the firmware also
sends the NMEA stream on GPIO6 at 9600 baud. The first valid request switches GPIO6 back to link replies at 115200.
So one cable works whether the radio's port is set to **GPS** or to **LUA**. GPIO21 keeps sending NMEA all the time,
for installs that use two connectors.

Why GPIO6 and GPIO20, both on UART0 through the GPIO matrix (`TSYNC_LINK_TX_PIN` / `TSYNC_LINK_RX_PIN`):

| Requirement | GPIO20 (RX) | GPIO6 (TX) | Source |
|---|---|---|---|
| Broken out on both boards | XIAO **D7**, SuperMini **20** (often "RX") | XIAO **D4**, SuperMini **6** | ✅ board pinouts |
| Not a strapping pin (2, 8, 9) | ✅ | ✅ | ESP32-C3 datasheet v2.5 Table 3-1 |
| Not GPIO21 (the NMEA line), not the LED (8), BOOT (9), flash (11–17) or USB (18, 19) | ✅ | ✅ | `static_assert`s in `src/main.cpp` |
| State from reset release until the firmware starts | input **with weak pull-up** ("IE, WPU") | input with weak pull-up while the JTAG pad function is on, i.e. while the eFuse `EFUSE_DIS_PAD_JTAG` is 0 (the default; burnt to 1, the pin floats instead): the radio's RX sees idle-high through the boot | ✅ datasheet Table 2-1 and note 6 |
| Power-up glitch | ~5 ns low (irrelevant through the diode) | ~5 ns low: shorter than 1/1000 of a bit at 115200 | ✅ datasheet Table 2-2 |
| ROM boot log | the ROM prints only on GPIO21 and USB, never on GPIO6 | | ✅ datasheet §3.2; esptool boot-mode docs |

GPIO3, 4, 5, 7 and 10 float after reset (no pull), so a TX there could send noise during every boot; GPIO6 is the
only free pin with a pull-up from reset release, and GPIO20 is UART0's own RX pad, with its pull-up. While the ESP32
is held in reset (CHIP_EN low, ~1 ms at power-up) every pad floats; the radio ignores anything that isn't a valid
frame.

The firmware starts UART0 on these pins **before** UART1 (the NMEA output on GPIO21): moving UART0 detaches its
default TX pad, GPIO21, and doing that after UART1 took the pad would cut the NMEA line off. It also switches the
IDF log and the ROM `printf` channel off, since they write to UART0. Only a crash dump (panic handler) can still
come out on GPIO6; the radio ignores it (no frame).

With nothing wired to GPIO20, its pull-up keeps it idle. To compile the link out entirely, build with
`-DTSYNC_LUA_LINK=0`; the CRSF builds never have it.

### 1.10 Monochrome radios: the 32-byte receive buffer

EdgeTX reads an AUX port through a ring buffer that DMA fills: **512 bytes on targets with SDRAM** (every colour
radio), **32 bytes without** (every monochrome radio) (`boards/generic_stm32/aux_ports.cpp:32-37` @v2.12.6 ✅).
Nothing detects an overrun: the DMA write position laps the read position, and the ring holds at most 31 unread
bytes. A Lua script drains it at best every ~50 ms, as the lowest-priority task. So on a monochrome radio any reply
longer than 31 bytes is silently corrupted.

The firmware therefore keeps replies for monochrome radios short: a dedicated time request whose reply is at most
30 bytes, and longer replies sent in short chunks that the radio paces. The client empties the ring before every
request. Details: [lua-link.md](lua-link.md).

The GPS mode, whose NMEA burst is about 79 bytes, does not exist on any monochrome radio, so the ring size does not
matter for the GPS port route.

### 1.11 Testing the diode and the back-feed

**Before the first power-up, test the diode** with the meter in diode mode, the cable unplugged from the radio,
before the heat-shrink goes over the joints. Red probe on the **GPIO20 pad**, black on the joint between the diode
and the 1 kΩ:

- **~0.15–0.45 V**: the diode conducts the right way (the reading depends on the meter's test current). Swap the
  probes: it must read **OL**.
- **OL** one way and a reading only with the probes swapped: the diode is **reversed**. Refit it.
- **~0 V both ways**: **bridged** (a solder blob, or a shorted diode). Fix it.
- **OL both ways**: **open** (a dry joint, or a dead diode). Harmless, but the link won't work.

Then, in resistance mode, the same joint to the cable's radio-TX contact reads ~1 kΩ.

**Check the back-feed once**, where the ESP32's supply can be off while the radio's TX is live. It means something
only with that port in **LUA** or **GPS** mode: with the port OFF, EdgeTX doesn't start the port's UART
(`serialInit()` returns before the UART init when the mode has no baud rate,
[`serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/serial.cpp) lines 481–483), so the radio's
TX isn't driven and the check proves nothing. Radio on, the ESP32's supply **off**:

1. **Radio-TX wire unplugged** (or the cable unplugged): measure the ESP32's **5V** pad and its **3V3** pin against
   GND, and write both down. They needn't be 0 V: a switched-off 5V may float, and whatever reaches the 5V pad shows
   on 3V3 too.
2. **Connect the radio's TX** and measure 3V3 again. It should change by **less than ~50 mV**.
3. **A bigger rise** means something feeds the unpowered ESP32. If it is ~1 V or more (typically up to ~2.5 V), the
   diode is reversed or bridged (or missing), and current flows from the radio's TX (limited by the 1 kΩ). Either
   way: **supply on or the radio off at once**, unplug, and redo the diode test. If the diode tests fine, the feed
   comes through GPIO6 from a pull-up on the radio's RX ([§3.6](#36-esp32-tx--radio-rx-on-the-mk3)).

No change means nothing feeds back, but an **open** diode also passes this check: the link is then dead, not
harmful, and the diode test above (or the tool's *No answer from the ESP32*) tells.

---

## 2. Measure before you plug in

<a id="measure-before-you-plug-in"></a>

You need a multimeter. **Measure and map everything before you solder anything to the ESP32.** Pin orders in this
project come from silkscreens and forum posts; yours may differ.

The riskiest moment is the radio powered with its case open: the battery is in, and the back cover may carry the
internal RF module and its antenna coax. Rest the cover next to the radio without straining the coax, select a model
with the **internal RF module off**, keep metal tools away from the board, and don't probe a live fine-pitch header
directly (a slipped probe can short 5 V to its neighbour). Instead **plug in a matching pigtail and measure at its
loose wire ends**. Strip them and land each one in its own screw-terminal slot (or tape them apart on the bench) so
that live ends can't touch each other or the board. On an external port, plug in a cable the same way.

1. **Find GND.** **Battery out** (continuity/beep mode must never be used on a powered board). Beep each wire against
   a known ground: the GND pin of the radio's battery connector, the GND pin of the USB-C socket, or a large ground
   pad. (The USB-C shell is not always tied to GND.) One wire should beep steadily: that's GND. A short "chirp" on
   another wire is a capacitor charging, not a short.
2. **Find the power pin, if any.** Battery in, radio on, voltage mode. In *SYS → Hardware* set the port to **GPS** (or
   **LUA** where there is no GPS mode), and switch its **Port power** ON if it has one. Measure each remaining wire
   against GND.
   - **Accept 4.75–5.25 V** for the ESP32's 5V pad.
   - **Anything outside that range: STOP, don't connect it to the ESP32's 5V pad.** Above 5.5 V or near the battery
     voltage means a pack rail (the XIAO's regulator input is rated 5.5 V, 6 V absolute maximum; the SuperMini's
     ME6211 6.5 V absolute maximum, §1.5). About 3.3 V means a 3.3 V pad: use a separate supply (§1.4). Below
     4.75 V otherwise suggests the wrong pin or a loaded rail.
   - With *Port power*: set it OFF. The pin should drop well below 5 V (an unloaded, switched-off rail may float at
     1–2 V instead of 0 V). This confirms the switch that the power-toggle portal trick relies on.
   - **Switch the radio off** and measure again; then plug a charger into the radio's USB (radio still off) and
     measure once more. Both should read near 0 V (🟡 expected, not yet measured on any radio). If the pin stays up,
     the ESP32 would stay powered, and drain the battery, while the radio is off.
3. **Find TX vs RX.** With the port in GPS or LUA mode, EdgeTX sets up both pins as UART pins (`ETX_Dir_TX_RX` in
   [`serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/serial.cpp)), and on STM32
   `gpio_init_af()` clears the MCU's pull-up/pull-down
   ([`stm32_gpio.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_gpio.cpp)).
   So the radio's **TX** pin idles **high, about 3.3 V**, and the radio's **RX** pin reads floating (anything, often
   drifting), or ~3.3 V if the board adds a pull-up, in which case both pins look the same on the meter. To tell them
   apart, **put a 10 kΩ resistor from each candidate wire to GND** in turn and measure again:
   - the push-pull **TX** stays at ~3.3 V;
   - an **RX** with a board pull-up drops to 1.65 V or less (assuming the pull-up is 10 kΩ or more);
   - a floating **RX** goes to ~0 V.

   The silkscreen should agree (some boards have it swapped: [radios.md](radios.md)). The three swaps that cause
   damage are the connector's **5V onto an ESP32 GPIO** (current-limited by the 1 kΩ, but don't test it), the ESP32's
   **5V pad onto the radio's TX** (the board's input capacitors and LDO then load a push-pull MCU pin; on the MK3's
   STM32H750 that pin is specified for at most 20 mA sourced: DS12556 "Output driving current" and Table 49), and
   **GND and 5V reversed**: no resistor limits that current, an electrolytic across 5V/GND
   ([above](#15-the-esp32-boards-power-path-regulator-current)) is reverse-biased, and on the XIAO the Li-ion charger,
   whose VIN sits on the 5V pad behind the fuse, sees a reverse supply (🟡 the outcome is not tested, on purpose).
   GND is the wire found in step 1: check it again on the soldered cable before the first power-up. If you
   are still unsure, don't guess: compare with the silkscreen under a magnifier.
4. **Wire colours mean nothing.** Write down which colour is GND, 5V, RX and TX on *your* cable.
5. **Extra pins** (e.g. a CS or EN pin) look like a floating RX on the meter. Use the silkscreen, or pick one, wire it
   as RX, and swap if the radio tool gets no answer: the 1 kΩ makes a wrong guess harmless. The unused pin stays
   **unconnected**, cut short and insulated.
6. **Then solder** (battery out), with the 1 kΩ resistors at the ESP32 end, and before the first power-up check that
   the ESP32's 5V and GND are not shorted (no steady beep between them).

---

## 3. TX16S MK3 specifics

The detailed, sourced facts for the TX16S MK3. The install itself: [install-tx16s-mk3.md](install-tx16s-mk3.md).

### 3.1 What the radio offers

| Fact | Status | Source |
|---|---|---|
| AUX1 is `UART5`: TX = PB6, RX = PB5. Its power switch is GPIO PB7, driven by the port's *Port power* setting (with it ON the header's 5V pin powers the ESP32: ✅ TX16S MK3, 2026-12-14; that OFF switches it off: 🟡 measure) | ✅ | [`targets/tx16smk3/hal.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/hal.h) lines 555–566 (`AUX_SERIAL_*`, `AUX_SERIAL_PWR_GPIO`) |
| AUX2 is `USART3`: TX = PB10, RX = PB11. Its power switch is GPIO PC13 (that it switches the header's 5V pin: 🟡 measure). It exists because `BLUETOOTH` is off by default, and the release builds keep the default: they pass only `-DPCB=TX16SMK3` | ✅ | same file, lines 568–580; [`CMakeLists.txt`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/tx16smk3/CMakeLists.txt) lines 37–41; [`tools/build-common.sh`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/tools/build-common.sh) lines 143–144, [`build_fw.yml`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/.github/workflows/build_fw.yml) lines 106 and 139 (tag builds, no extra options) |
| On main (3.0), the new `KCX_BTAUDIO` option also removes AUX2 | ✅ | main `targets/tx16smk3/CMakeLists.txt` lines 38–44 |
| PC13 is also the Bluetooth module's power switch in `BLUETOOTH` builds | ✅ | `hal.h` lines 582–587 |
| Both are on JST-GH headers on the mainboard | ✅ both seen there, right of the SD-card slot (TX16S MK3, board V1.4.4, 2026-12-14); an EdgeTX developer (a member of the EdgeTX GitHub organisation) says so too | [EdgeTX #7090](https://github.com/EdgeTX/edgetx/issues/7090#issuecomment-3890450586): *"USART3 and UART5, both on JST GH headers on the mainboard"* |
| JST-GH means a 1.25 mm pitch | 🟡 by the GH spec; the header on a radio has not been calipered. A JST-GH 1.25 mm 4-pin pigtail fits UART5 (✅ TX16S MK3, 2026-12-14) | JST GH series |
| 4-pin header silkscreened `UART5`: **GND, 5V, RX, TX** | ✅ silkscreen on a V1.4.4 board, and the install wired to this order works (TX16S MK3, 2026-12-14; [install-tx16s-mk3.md](install-tx16s-mk3.md#the-headers)). Other revisions may differ: confirm with a meter | — |
| 5-pin header silkscreened `USART3`: **5V, RX, TX, GND, CS**, top to bottom | 🟡 silkscreen on one reported board; confirm with a meter. [PR #7056](https://github.com/EdgeTX/edgetx/pull/7056) lists the signals as GND, 5V, RX, TX, CS: a signal list, not the physical order | PR #7056 |
| CS is probably the Bluetooth module's enable line, which `BLUETOOTH` builds put on PE6; this build leaves PE6 unused | 🟡 | `hal.h` (`BT_EN_GPIO`) |
| The header labels `RX` and `TX` are from the **radio's** point of view (`RX` = PB5 = the radio listens) | ✅ on UART5: the ESP32's TX on the header's `RX` works, in GPS and in LUA mode (TX16S MK3, 2026-12-14). 🟡 on USART3: the usual convention, matching the firmware names | — |
| Current available from the header's 5 V | ❓ **not published anywhere we could find** | — |
| In `BLUETOOTH` builds the AUX2/BT connector had **no 5 V** (a module "has to be powered externally") | ✅ fixed by [PR #7855](https://github.com/EdgeTX/edgetx/pull/7855) (in 2.12.5 and later) | [EdgeTX #7854](https://github.com/EdgeTX/edgetx/issues/7854) |
| The AUX1 power toggle works | 🟡 one user's report | [EdgeTX #7854](https://github.com/EdgeTX/edgetx/issues/7854) |
| Either port may be **GPS** or **LUA**, but each mode on only one port | ✅ | `gui/gui_common.cpp` `isSerialModeAvailable` (lines 569–571), `serial.cpp` |
| LUA mode starts at **115200 8N1** (`LUA_DEFAULT_BAUDRATE`); a script could change it with `setSerialBaudrate()`, and the TimeSync tool never does | ✅ | `serial.cpp` `serialSetupPort()`, `boards/rm-h750/board.h` (the MK3 sets `BOARD rm-h750`), `lua/api_general.cpp` |
| The AUX receive buffer is a **512-byte ring** filled by circular DMA (the MK3 sets `SDRAM`), whether or not a script reads it. Nothing detects an overrun, so more than 511 unread bytes are lost | ✅ | [`aux_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/aux_ports.cpp) lines 32–37; `stm32_usart_driver.cpp` line 347 (`LL_DMA_MODE_CIRCULAR`); `stm32_serial_driver.cpp` `stm32_serial_get_byte()`, lines 421–451 |
| In UART mode both pins are alternate-function pins with the MCU's pull-up/pull-down **off**, so the radio's TX is push-pull and **idles high (~3.3 V)** and its RX floats | ✅ | `serial.cpp` (`ETX_Dir_TX_RX`), `stm32_gpio.cpp` `gpio_init_af()` |
| The radio's TX idles high **whatever the port's *Port power* says** (that switch only drives the header's 5V pin) | 🟡 follows from the rows above | — |
| Screen 800×480 | ✅ | `hal.h` lines 648–652 |

### 3.2 Logic-level details on the STM32H750

| Check | Value | Status / source |
|---|---|---|
| PB5, PB6, PB10, PB11, PA9 | 5 V tolerant at the MCU (PB5 is FT, PB6/PB10/PB11 are FT_f, PA9 is FT_u), but only up to Min(Min(VDD, VDDA, VDD33USB, VBAT) + 4 V, 6 V). With the radio off that leaves about 3.6–4 V: the Table 9 formula with VDD = 0 gives 4 V, and Table 48 note 5 (V<sub>IN</sub> < Max(VDDXXX) + 3.6 V, the condition of the FT leakage spec) gives 3.6 V. Neither is specified with the MCU unpowered: Table 9 note 1 requires all supplies to be connected, and Table 10 note 3 only rules out positive injection below the specified maximum. While a pull-up or pull-down is enabled, Table 9 note 4 caps FT pins at 4 V, and an FT_u pin at MIN(VDD, VDDA, VDD33USB) + 0.3 V ≈ 3.6 V (Table 48 note 6): that is PA9, whose pull-down EdgeTX enables (§3.7). And the radio may have parts between MCU and header. Treat the header as **3.3 V only** | ✅ DS12556 Tables 7, 9, 10, 48 |
| PB10/PB11 are **FT_f** pins; positive injection is "not possible" on them (no clamp to VDD) | ✅ | DS12556 Rev 8 Table 7, Table 10 note 3 |
| The ESP32 powered while the radio is off (e.g. on USB with the 5V Schottky fitted): its TX idles at 3.3 V into an unpowered PB5 or PB11 | 3.3 V is within the FT limit that the Table 9 formula gives even with VDD at 0 V, but that table assumes powered supplies (note 1): 🟡. The 1 kΩ limits anything else. The pin's leakage is then no longer the ±250 nA of a powered MCU: Table 48 allows up to 1500 nA for an FT pin above its supply | ✅/🟡 DS12556 Tables 9, 10, 48 |

### 3.3 Port power switching

✅ In EdgeTX the port's power pin is driven by the *Port power* setting of that serial port
(`AUX_SERIAL_PWR_GPIO` PB7 for AUX1, `AUX2_SERIAL_PWR_GPIO` PC13 for AUX2) through
[`boards/generic_stm32/aux_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/aux_ports.cpp).
In the colour UI that is the **Port power** toggle next to the port's mode (shown only for ports that have a power
pin: [`hw_serial.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/colorlcd/radio/hw_serial.cpp)).
It is off on a fresh EdgeTX setup. A user reports the AUX1 power toggle works
([#7854](https://github.com/EdgeTX/edgetx/issues/7854)). With it ON, UART5's 5V pin powers the ESP32 (✅ TX16S MK3,
2026-12-14). 🟡 That the header's 5V pin follows it when switched OFF has not been
measured by us. Check it ([§2](#2-measure-before-you-plug-in), step 2).

### 3.4 One connector on UART5: why no diode

The recommended MK3 install takes everything from UART5 (AUX1): GND, 5V, and both signals, each through 1 kΩ
([install-tx16s-mk3.md](install-tx16s-mk3.md)). ✅ It works that way, with no diode, in GPS and in LUA mode (TX16S
MK3, 2026-12-14). It leaves the diode out under three conditions:
- **AUX1's *Port power* stays ON.** Then the ESP32 is powered whenever the radio is on, and the radio's TX (PB6)
  never meets an unpowered ESP32 (§1.3).
- **Open the setup portal with the radio tool's Portal button**, not with the power-toggle trick (which switches
  that 5 V off with the radio on).
- **Unplug the ESP32 from the radio before connecting it to USB**: the XIAO's and SuperMini's 5V pad is USB VBUS
  (§1.6), and with the radio off the ESP32's TX would drive an unpowered PB5.

If you switch AUX1's *Port power* off with the radio on, the radio's TX back-feeds the ESP32 at ~2.6–2.8 mA through
the 1 kΩ (§1.2). That is limited, but it may stop the ESP32 from resetting cleanly: switch it back on, or fit the
diode if you want the power-toggle trick.

UART5 is chosen over USART3 because AUX2 vanishes in Bluetooth builds (and, from EdgeTX 3.0, `KCX_BTAUDIO` builds;
in a Bluetooth build PC13 powers the Bluetooth module instead), and UART5's 4-pin header carries exactly the four
signals needed.

<a id="3-optional-lua-link-on-aux2"></a>

### 3.5 Two connectors: the Lua link on USART3 (AUX2)

The alternative install keeps NMEA on UART5 (AUX1, from GPIO21, §1.9) and adds the Lua link on USART3 (AUX2), so the
GPS route and the radio tool run at the same time. The ESP32 is powered from **AUX1 only**: **never** connect
AUX2's 5V, and never join the two 5V pins (§1.4). AUX2's CS stays unconnected too.

On this install **the diode is required** if AUX1's *Port power* is ever switched off with the radio on (the
power-toggle trick does exactly that): AUX2's TX (PB10) idles high whatever either port's *Port power* says, and the
ESP32's power comes from the other header. AUX1's TX (PB6) stays unconnected: GPS mode needs no return wire, and its
idle-high TX would back-power the ESP32 the same way.

```
 TX16S MK3 AUX2 header (USART3, mode LUA)          ESP32-C3 (powered from AUX1)
 JST-GH 5-pin; silkscreen 5V, RX, TX, GND, CS on a reported board: MEASURE YOURS

   5V       NOT CONNECTED (insulate the wire end)
   RX   ◄──────────────────────────────[ 1 kΩ ]──  GPIO6   (XIAO D4)
   TX   ────────────────────[ 1 kΩ ]──────|◄────  GPIO20  (XIAO D7)
   GND  ─────────────────────────────────────────  GND   (same ground as AUX1)
   CS       NOT CONNECTED (insulate the wire end)
                    1 kΩ on the radio side of a small-signal Schottky, band (cathode)
                    towards the radio: BAT43 / BAT85 / 1N5711 / BAT54 (NOT a 1N5817)
```

With the diode fitted, the AUX2 wiring doesn't change how the ESP32 powers down, so the *Port power* ×3 trick works
as before (🟡 untested on a radio). It is no longer needed either: the tool's **Portal** button opens the portal
directly. Check the back-feed as in §1.11 with AUX1 *Port power* **OFF** and AUX2 = **LUA**.

### 3.6 ESP32 TX → radio RX on the MK3

- **Levels**: V<sub>OH</sub> ≥ 2.64 V against the STM32's V<sub>IH</sub> ≥ 2.31 V (§1.1). ✅
- **1 kΩ in series**: it limits a wiring mistake (5V or the radio's TX on GPIO6) to a few mA. At 115200 baud with
  PB11's ~5 pF and some tens of pF of wire, τ is a few tens of ns. ✅ DS12556 Table 48
- **ESP32 unpowered, radio on**: PB5/PB11 are inputs with their pull-ups off in UART mode (§3.1), so only their
  leakage (≤ ±250 nA, ✅ DS12556 Table 48) can flow into GPIO6: negligible. (If some future EdgeTX enabled the
  30–50 kΩ pull-up, that would be ~80 µA: still far below the unprotected TX case, but measure, §1.11.)
- **A pull-up on the mainboard** (not in the MCU) on the radio's RX would be a different matter. Step 3 of the
  measuring procedure shows it: the RX wire reads ~3.3 V before the 10 kΩ test, and from its voltage V under that
  test R<sub>PU</sub> ≈ 10 kΩ × (3.3 V − V) / V. With the ESP32 unpowered it feeds GPIO6's pad through the 1 kΩ:
  (3.3 − ~0.6) V / (R<sub>PU</sub> + 1 kΩ), **≈ 0.25 mA for 10 kΩ** (❓ no such pull-up is known; nobody has
  measured). A series diode can't block this one: turned so that it blocks the back-feed, it also stops the ESP32
  from pulling the line low against that pull-up. It only matters while the ESP32 is off with the radio on: if you
  find such a pull-up, keep *Port power* on, and expect the §1.11 check to show a small rise.
- **ESP32 powered, radio off**: can't happen inside the radio when the ESP32 is powered only from a switched header
  5V, which is off with the radio (🟡: measured in step 2 of §2). On the bench see §3.2.

### 3.7 The back module bay

See [crsf-bay.md](crsf-bay.md) for the route. The MK3's bay facts:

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
1 kΩ series resistor** (§1.2). The resistor limits the current if both ends ever drive the line at once. CRSF at
400 kbaud has 2.5 µs per bit (8.7 µs at 115200), which a 1 kΩ resistor with ~100 pF of line capacitance
(τ ≈ 0.1 µs) passes easily. The firmware runs its pin inverted with a weak pull-down while listening, matching the
radio's idle-low line. The same USB back-feed warning applies: the buck's output lands on the ESP32's USB VBUS.

---

## 4. Other radios

The per-radio facts (where the port is, what power it offers) are in [radios.md](radios.md). Electrical points that
differ from the MK3:
- **3.3 V pads instead of 5 V** on Jumper T16/T18 (AUX1), Jumper T15 (F429) and FrSky X10 (P2): power the ESP32
  separately (§1.4).
- **Pack voltage on the connector** on the FrSky X12S (P13 "VMAIN", a 9.6 V NiMH pack): buck only (§1.4).
- **Unswitchable 5 V** on the RadioMaster Boxer "BLE" header and the MT12 "+" pin (🟡): no power-toggle portal trick;
  use the tool's Portal button. Measure that the 5 V is off with the radio off.
- **Floating serial lines** on the Boxer froze one radio when a cable was left unterminated
  ([EdgeTX #7644](https://github.com/EdgeTX/edgetx/issues/7644) 🟡): never leave a loose wire on the radio's RX.
- **RS-232 polarity** on the 2014 Taranis X9D battery-bay port (idle 0 V): not supported ([radios.md](radios.md#taranis-x9d--x9d-2014)).
- **Swapped silkscreen** on the TX16S MK2's internal J2 connector (🟡): trust the meter, not the print.
- **Module bays** differ in size (JR, nano/lite), power and signal polarity: [crsf-bay.md](crsf-bay.md).
