# Installing it in a RadioMaster TX16S MK3

This is the worked example: the radio this project was designed on, and the first it was tested in. Other radios: [radios.md](radios.md). The
general steps (bench test, measuring, soldering) are in [install.md](install.md); this page fills in the MK3's
details. The sourced electrical facts are in [electrical.md §3](electrical.md#3-tx16s-mk3-specifics).

> ⚠️ **Tested in one radio.** The recommended install (one connector on UART5, GPS mode, a XIAO ESP32-C3) worked in
> one TX16S MK3 on EdgeTX 2.12.6 (2026-12-14). The two-connector and module-bay alternatives are still untested, and
> your board revision may differ. **Measure before you plug anything in**
> ([procedure](electrical.md#2-measure-before-you-plug-in)). Opening the radio may affect your warranty. You do this
> at your own risk.

## What you build

**Recommended: one connector on UART5 (AUX1).** One 4-wire JST-GH pigtail from the UART5 header to the ESP32 carries
power and both signals. Each signal wire has a 1 kΩ resistor at the ESP32 end. No diode.

- Set AUX1 to **GPS** normally: the clock syncs in every model, and there is nothing else to set up.
- Set AUX1 to **LUA** for a while when you want the radio tool (status, test, networks, firmware update), then back
  to GPS. The ESP32 answers the tool on the same wires, and goes back to sending NMEA about 90 s after the tool's
  last request.

The same cable also serves the [LUA-only route](lua-only-route.md): leave AUX1 in **LUA** for good. The tool is then
always available, but every model needs a *Date* sensor and the Global Function must run. GPS mode needs only
*Adjust RTC*, so it stays the simpler choice.

<img src="photos/xiao-harness.jpg" width="640" alt="The finished harness: JST-GH plug, twisted 4-wire pigtail, XIAO in clear heat-shrink with its FPC antenna">

<img src="photos/xiao-front.jpg" width="315" alt="The XIAO's front in clear heat-shrink, the pigtail and the antenna's U.FL plug"> <img src="photos/xiao-back-wiring.jpg" width="315" alt="The XIAO's back: the four wires and a 1 kΩ resistor under the heat-shrink">

*The harness as built for the first in-radio test (2026-12-14): the JST-GH plug for UART5, a twisted 4-wire
pigtail, and the XIAO with its FPC antenna. The board is wrapped in clear heat-shrink, which also covers the BAT+/BAT−
pads; the 1 kΩ resistors sit at the ESP32 end, under it.*

Two alternatives: [two connectors](#alternative-two-connectors) (GPS and the tool at the same time), and the
[back module bay](#alternative-the-back-module-bay) (no case opening).

## Parts

| Part | Notes |
|---|---|
| ESP32-C3 board: **Seeed XIAO ESP32C3** or **ESP32-C3 SuperMini** | See the [README's bill of materials](../README.md#bill-of-materials). XIAO: attach its U.FL antenna before the first USB power-up |
| **JST-GH 1.25 mm 4-pin pigtail**, single-ended ("GHR" housing) | For the UART5 header. Wire colours are arbitrary: map them with a meter |
| **Two 1 kΩ resistors** (¼ W through-hole or 0805) | One in each signal wire, at the ESP32 end |
| Heat-shrink, Kapton tape, double-sided foam tape, a small zip tie | Mounting and insulation |
| Multimeter, and a 10 kΩ resistor for the RX/TX test | **Required** |

## The headers

The MK3 has two internal JST-GH headers on the mainboard, right of the SD-card slot ([photo](#step-by-step)). The silkscreen next to them, on board revision V1.4.4, reads:

| Header | EdgeTX port | Silkscreen, in order | Pins (EdgeTX source ✅) |
|---|---|---|---|
| `UART5`, 4 pins | AUX1 | **GND, 5V, RX, TX** | TX PB6, RX PB5, 5 V switch PB7 |
| `USART3`, 5 pins | AUX2 | **5V, RX, TX, GND, CS** (top to bottom) | TX PB10, RX PB11, 5 V switch PC13 |

UART5's order is ✅ confirmed (TX16S MK3, board V1.4.4, 2026-12-14): the install wired to it works, in GPS and in
LUA mode. USART3's order is still 🟡 one report. Other revisions may differ. **Confirm every pin with a meter:** beep each pad to its socket pin (battery out), and
find 5V with the port's *Port power* ON ([procedure](electrical.md#2-measure-before-you-plug-in)). RX and TX are
the radio's: the ESP32's TX goes to the header's RX.

## Wiring

![One connector on the TX16S MK3's UART5 header](wiring-tx16s-mk3-uart5.svg)

```
 TX16S MK3 UART5 header (AUX1)              ESP32-C3 (XIAO or SuperMini)
 4-pin JST-GH; silkscreen order on a V1.4.4 board: MEASURE YOURS

   GND  ──────────────────────────────────  GND
   5V   ──────────────────────────────────  5V
   RX   ◄──────────────────────[ 1 kΩ ]───  GPIO6   (XIAO D4, SuperMini 6)
   TX   ──────────────────────[ 1 kΩ ]──►  GPIO20  (XIAO D7, SuperMini 20)
                     both resistors at the ESP32 end, under heat-shrink
```

## Rules for this install

- **AUX1's *Port power* stays ON.** The ESP32 then has power whenever the radio is on, so the radio's TX never
  back-feeds an unpowered ESP32. That is why no diode is needed
  ([electrical.md §3.4](electrical.md#34-one-connector-on-uart5-why-no-diode)).
- **Open the setup portal with the radio tool's Portal button**, not with the power-toggle trick (which switches
  that 5 V off with the radio on).
- **Unplug the ESP32 from the radio before connecting it to USB.** Its 5V pad is USB VBUS, so USB would feed the
  radio's 5 V rail, and its TX would drive the radio's RX while the radio is off
  ([electrical.md §1.6](electrical.md#16-back-feeding-never-usb-and-the-radio-at-the-same-time)).
- **Never join the 5V pins of the two headers.** Take 5 V from UART5 only. They are switched separately (PB7 and
  PC13; in a Bluetooth build PC13 is the Bluetooth module's power switch instead, `targets/tx16smk3/hal.h:581-587`).
- **Use UART5, not USART3.** AUX2 disappears in Bluetooth builds (and, from EdgeTX 3.0, `KCX_BTAUDIO` builds), and UART5's 4 pins are
  exactly the 4 wires needed.

## Step by step

> ⚠️ **Safety.** Take the **battery out** before opening the radio, and keep it out while soldering. Work on an ESD
> mat or touch grounded metal first. LiPo/Li-ion packs can burn: never let a loose wire touch battery leads.

1. **Bench test** the flashed ESP32 on USB **only** ([bench test](bench-test.md)). XIAO: its U.FL antenna must
   already be attached before the first USB power-up, flashing included.
2. **Open the radio.** Remove the battery and the back-shell screws, then lift the back cover **slowly**. The internal
   RF module is reported to sit on the back cover (check yours), and its antenna coax leads must not be pulled: rest
   the cover beside the radio.
3. **Measure and map first** ([procedure](electrical.md#2-measure-before-you-plug-in)). Plug the pigtail into UART5
   (it is keyed; never force it) and measure at its loose ends, landed in a screw terminal or taped apart so they
   can't touch:
   - GND by continuity, battery out;
   - 5V with AUX1 = **GPS** and *Port power* **ON**: **accept 4.75–5.25 V**. Anything outside that range, especially
     above 5.5 V or near the battery voltage (7–8 V): **STOP, don't connect the ESP32**;
   - *Port power* OFF: 5V drops well below that; radio **off**, and off but **charging on USB-C**: near 0 V;
   - RX and TX with the 10 kΩ test.

   Write down the colour of each wire. Finish with *Port power* **OFF**, then the battery back out.
4. **Solder the pigtail to the ESP32**, battery out, pigtail unplugged from the radio:
   - use the pigtail's own thin wires (typically 28 AWG) or 26–30 AWG silicone wire, kept short but with enough slack
     to reach the mounting spot;
   - iron around 330–350 °C with leaded solder (a bit hotter for lead-free); pre-tin the pads and the wire ends, then
     join them in one quick touch;
   - GND → **GND**, 5V → **5V**, RX → **1 kΩ → GPIO6**, TX → **1 kΩ → GPIO20**;
   - each resistor at the **ESP32 end**: one lead cut short and soldered straight to the pad, the wire to its other
     lead; heat-shrink over the whole resistor and both joints;
   - check with the meter: no short between 5V and GND, and each pigtail pin reaches the right pad.
5. **First power-up with the case still open.** With the radio **off** (battery in), plug in the pigtail, and lay the
   ESP32 on an insulating surface (not on the board). Power the radio on, set AUX1 = **GPS**, switch its *Port power*
   **ON** and watch: the SuperMini's LED flickers, then blinks fast; nothing gets warm; after about 2 minutes the
   radio clock is corrected (set it 1 minute wrong first to see it).
   - While Wi-Fi is on (SuperMini: the LED blinks fast; XIAO: from ~3 s to ~13 s after *Port power* ON, longer if a
     join or NTP is slow), measure the ESP32's 5V against GND at the solder joint on the wire side, or with a clip
     lead, never with a bare probe tip on the pad (on the XIAO the 5V pad sits next to GND). It should stay at about
     **4.5 V or more**; lower is an early warning of brownouts. A meter shows only the average: use its MIN-hold if
     it has one, or a scope. Clip the leads on first, start MIN-hold right after *Port power* ON and keep it for
     about **30 s**, so it covers the whole Wi-Fi window. The real test is no brownout resets over a few power-ups.
   - Then set AUX1 = **LUA** and open *SYS → Apps → TimeSync*: it shows the status within a few seconds. Set AUX1
     back to **GPS**.
   - Anything odd: *Port power* OFF and investigate before going further.

   <img src="photos/tx16s-mk3-xiao-on-uart5.jpg" width="640" alt="First power-up: the XIAO on an insulating mat, plugged into UART5, case open">

   *First power-up: the pigtail in UART5 (below USART3, right of the SD slot), the ESP32 on the mat beside the
   radio, the back cover off.*
6. **Mount the board** in an empty grip pocket of the back cover:
   - put a layer of **Kapton tape** on the board's underside (and over any exposed pads). XIAO: cover its **BAT+/BAT−
     pads**: they are live (up to ~4.2 V from the on-board charger) whenever the board is powered, and a battery must
     never be connected there ([electrical.md §1.5](electrical.md#15-the-esp32-boards-power-path-regulator-current));
   - stick it down with **double-sided foam tape**;
   - keep the **antenna end** away from the internal RF module, its coax leads, the gimbals' metal and the battery;
   - add **strain relief**: tape the pigtail to the shell, or loop a small zip tie through an existing feature, so the
     header carries no load;
   - check that no wire crosses a gimbal's travel or gets pinched by the shell or the screw posts.

   <img src="photos/tx16s-mk3-xiao-mounted.jpg" width="640" alt="The XIAO stuck in the back cover's grip pocket with foam tape, its pigtail held by a zip tie">

   *Mounted: foam tape in the back cover's grip pocket, a small zip tie through the shell as strain relief, and the
   FPC antenna stuck to the cover above it, away from the gimbals.*
7. **Close the radio** (battery out) and check that the shell closes without force.
8. Set the **radio settings** below. Power on, wait 2 minutes, check the clock.

## Radio settings

1. **SYS → Hardware**, *Serial port* section: **AUX1 = `GPS`**, **Port power ON**. The warning under the port
   ("Warning: Do not exceed 3.3V on TX/RX pins!") is satisfied: the ESP32 drives 3.3 V.
2. **SYS → Radio Settings → GPS** sub-page (the GPS sub-page's header reads *Radio Setup / GPS*):
   - **Time zone**: your offset from UTC. EdgeTX has no automatic daylight-saving switching, so change it yourself
     twice a year if your region uses DST.
   - **Adjust RTC: ON**. It is off by default.
3. Copy the radio's scripts to the SD card ([radio tools](radio-tools.md#install-the-scripts)).
4. For the tool: AUX1 = **`LUA`**, then *SYS → Apps → TimeSync*. Back to **`GPS`** when you are done. Only one port
   can be in GPS mode, and only one in LUA mode.

To test: set the radio clock deliberately 1 minute wrong, reboot the radio, and wait 2 minutes. Or use the tool's
**Test**.

What to expect: EdgeTX corrects the clock only when it is **more than 20 s off** (21 s is the smallest offset it
fixes), never in the first minute after power-on, and then at most once a minute. So the clock ends up right to
within 20 s, and a clock set only a few seconds wrong is left as it is: that is EdgeTX, not a fault
([what to expect](../README.md#what-to-expect)).

## Alternative: two connectors

NMEA on UART5 (AUX1) from GPIO21, and the Lua link on USART3 (AUX2) from GPIO6/GPIO20. The GPS route and the radio
tool then run at the same time, with nothing to switch. It costs a second pigtail and, usually, a diode.

![Two connectors on the TX16S MK3](wiring-tx16s-mk3-two-connector.svg)

```
 UART5 header (AUX1, mode GPS)              ESP32-C3
   GND  ──────────────────────────────────  GND
   5V   ──────────────────────────────────  5V
   RX   ◄──────────────────────[ 1 kΩ ]───  GPIO21  (XIAO D6)
   TX       NOT CONNECTED

 USART3 header (AUX2, mode LUA)             (the same ESP32, powered from AUX1 only)
   5V       NOT CONNECTED
   RX   ◄──────────────────────[ 1 kΩ ]───  GPIO6   (XIAO D4)
   TX   ──────────[ 1 kΩ ]──────────|◄────  GPIO20  (XIAO D7)
   GND  ──────────────────────────────────  GND
   CS       NOT CONNECTED
              small-signal Schottky (BAT43 / BAT85 / 1N5711 / BAT54), band towards the radio
```

- **Extra parts:** a **JST-GH 5-pin pigtail** for USART3, a third 1 kΩ, and a **small-signal Schottky** (BAT43,
  BAT85 or 1N5711 in DO-35, or a plain BAT54 in SOT-23; not BAT54A/C/S, and not a power Schottky like the 1N5817,
  which is too slow at 115200 baud).
- **Power from UART5 only.** AUX2's 5V and CS stay unconnected, cut short and insulated.
- **The diode is required** if AUX1's *Port power* is ever off with the radio on (the power-toggle portal trick):
  AUX2's TX idles high whatever its *Port power* says
  ([electrical.md §3.5](electrical.md#35-two-connectors-the-lua-link-on-usart3-aux2)). Test it before the
  heat-shrink goes on, and check the back-feed once
  ([electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed)).
- **AUX1's TX stays unconnected:** GPS mode needs no return wire, and its idle-high TX would back-power the ESP32
  whenever AUX1's power is off.
- **Never plug USB into the ESP32 while it is wired** (unplug the pigtails first,
  [electrical.md §1.6](electrical.md#16-back-feeding-never-usb-and-the-radio-at-the-same-time)).
- **Map the USART3 header** with a 5-pin pigtail, AUX2 = **LUA**, its *Port power* ON only while you find its 5V
  wire. CS looks like a floating RX on the meter: use the silkscreen, or wire one as RX and swap if the tool gets no
  answer (the 1 kΩ makes a wrong guess harmless).
- **Settings:** AUX1 = **GPS** with *Port power* ON; AUX2 = **LUA** with *Port power* OFF (nothing uses it).
- **Firmware:** an NMEA build (`xiao_esp32c3` or `supermini_esp32c3`).

## Alternative: the back module bay

No case opening: the ESP32 sits in the JR bay as a fake CRSF module. Experimental, and it needs a dedicated model and
a buck converter. See [crsf-bay.md](crsf-bay.md). On the MK3 the bay signal is PA9 and its default CRSF baud rate is
115200 ([electrical.md §3.7](electrical.md#37-the-back-module-bay)).
