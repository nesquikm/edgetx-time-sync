# Installing it in a radio

The general steps, for any radio. A complete worked example: [TX16S MK3](install-tx16s-mk3.md). What your radio
offers: [radios.md](radios.md). Why the wiring is what it is: [electrical.md](electrical.md).

> ⚠️ **Tested in one radio so far** (a TX16S MK3, on the GPS port route). Measure before you plug anything in. Opening a radio may affect its warranty. You do
> this at your own risk.
>
> **Safety.** Take the **battery out** before opening the radio, and keep it out while soldering. Work on an ESD mat
> or touch grounded metal first. LiPo/Li-ion packs can burn: never let a loose wire touch battery leads.

> **What to expect, on every route:** EdgeTX corrects its clock only when it is **more than 20 s off** (21 s is the
> smallest offset it fixes), never in the first minute after power-on, and then at most once a minute. *Adjust RTC*
> must be ON (off by default). So the clock ends up right to within 20 s, about 1–2 minutes after power-on on the
> GPS port route, and a clock 20 s off or less is left as it is. The same in EdgeTX 2.12.6, 3.0.0-rc1 and `main`.
> Details: [what to expect](../README.md#what-to-expect).

## 1. Choose the route and the port

Look up your radio in [radios.md](radios.md):
- **A free GPS port** (11 radios): use an AUX port in **GPS** mode. Recommended: nothing to set up per model.
- **AUX port, no GPS mode:** the [LUA-only route](lua-only-route.md).
- **No usable AUX port:** the [CRSF bay route](crsf-bay.md) (EdgeTX 2.12.1 or later).

Then note what the port offers for power: switched 5 V, unswitched 5 V, 3.3 V only, or nothing
([electrical.md §1.4](electrical.md#14-where-the-esp32-gets-its-power)).

### GPS port or LUA-only: which one?

If your radio offers both, **use GPS mode**. The clock it ends up with is the same either way; the difference is how
much there is to set up and keep working.

| | GPS port route (NMEA) | LUA-only route |
|---|---|---|
| Radio setup | The port = `GPS`, *Adjust RTC* on | The port = `LUA`, *Adjust RTC* on, a Global Function running `tsync`, **and a *Date* sensor in every model** |
| New models | Nothing to do | Each one needs the sensor (*Discover new sensors*, by hand, or one button in the tool on EdgeTX 3.0) |
| While a tool is open | Keeps working: it is part of EdgeTX | Paused: EdgeTX stops Global Function scripts while a tool runs |
| Radios | The 11 with a free GPS port ([radios.md](radios.md)) | Any EdgeTX radio with an AUX port, monochrome ones included |
| The radio tool (Wi-Fi networks, updates) | Set the port to `LUA` for the visit, then back to `GPS` | Always there |

**Accuracy and EdgeTX 3.0 drift learning: no difference.** Both routes end in the same EdgeTX function,
`rtcAdjust()`: the NMEA parser calls it from `gps_nmea.cpp`, the *Date* sensor from `telemetry_sensors.cpp`, and
the CRSF route's GPS-time frame reaches the same sensor code. It takes whole seconds, checks at most once a minute and corrects only when the
clock is more than 20 s off. Each correction goes through `rtcSetTime()`, which is what 3.0's drift learning
([PR #7763](https://github.com/EdgeTX/edgetx/pull/7763)) learns from, under the same rules for every route: at least a
day since the last reference, and under 200 ppm (see [Why](../README.md#why)). ✅ read in EdgeTX v2.12.6 and `main`
at commit `29673f6` (`rtc.cpp`, `gps_nmea.cpp`, `telemetry_sensors.cpp`, `telemetry/crossfire.cpp`), checked
2026-12-16: `rtcAdjust()` and the code that reaches it from each route (the NMEA parser, the *Date* sensor, CRSF's
GPS-time frame) are the same in both, and 3.0.0-rc1 and the `3.0` branch match `main`. Drift learning is untested on a radio.

The radio never shows a fake position on the GPS route: the ESP32's GGA sentence always says *no fix*, and only
RMC's status `A` (the time is valid) lets `rtcAdjust()` run.

## 2. Bench test

Flash the ESP32, set up Wi-Fi, and test it on USB **only**, with a 3.3 V USB-UART adapter or a Flipper Zero in the
radio's place ([bench-test.md](bench-test.md)). XIAO: attach its U.FL antenna before the first USB power-up,
flashing included.

## 3. The wiring

![One connector to an AUX port](wiring-one-connector.svg)

```
 Radio AUX port                              ESP32-C3 (XIAO or SuperMini)
 (pin order: see your radio's page, then MEASURE)

   GND   ──────────────────────────────────  GND
   5V    ──────────────────────────────────  5V     only a 4.75–5.25 V pin; otherwise a separate supply
   RX    ◄──────────────────────[ 1 kΩ ]───  GPIO6   (XIAO D4, SuperMini 6)
   TX    ──────[ 1 kΩ ]──────(|◄)──────────►  GPIO20  (XIAO D7, SuperMini 20)
                         (|◄) = small-signal Schottky, band towards the radio,
                         only if the ESP32 can be unpowered while the radio is on
```

- **Two 1 kΩ resistors**, one in each signal wire, at the ESP32 end under heat-shrink
  ([why](electrical.md#12-why-each-signal-wire-has-a-resistor)).
- **The diode** (BAT43, BAT85, 1N5711 or a plain BAT54) only if the ESP32's supply can be off while the radio is on,
  e.g. a switched port whose *Port power* you turn off ([why](electrical.md#13-when-the-radio-tx-line-needs-a-schottky-diode)).
- **Power:** from the port's 5 V pin only if it reads 4.75–5.25 V. A 3.3 V pad or no power pin: a separate 5 V supply
  that is off whenever the radio is off. A pack voltage: a buck converter
  ([electrical.md §1.4](electrical.md#14-where-the-esp32-gets-its-power)). Take 5 V from exactly one connector.
- **Never plug USB into the ESP32 while it is wired to the radio:** its 5V pad is USB VBUS. Unplug it from the radio
  first ([electrical.md §1.6](electrical.md#16-back-feeding-never-usb-and-the-radio-at-the-same-time)).

These four wires serve every port mode: **GPS** (the ESP32 sends NMEA on GPIO6 until the radio's Lua script talks to
it) and **LUA** (the radio tool and the LUA-only route). GPIO21 also carries NMEA, for an
[install with two connectors](install-tx16s-mk3.md#alternative-two-connectors).

## 4. Get to the port, and measure

1. **Open the radio** if the port is inside. Lift covers slowly: an internal RF module and its antenna coax may be
   attached to them. Rest the cover beside the radio.
2. **Measure and map every pin** before anything touches the ESP32
   ([procedure](electrical.md#2-measure-before-you-plug-in)): GND by continuity with the battery out; the power pin
   with the port in GPS (or LUA) mode and *Port power* ON; TX and RX with a 10 kΩ test. Check that the power pin is
   off with the radio off, and off while it charges. Write down the colour of each wire.
3. **Stop** if the power pin reads outside 4.75–5.25 V and you planned to use it, or if a signal pin idles above
   3.3 V.

## 5. Solder

Battery out, cable unplugged from the radio:
- use the cable's own thin wires (typically 28 AWG) or 26–30 AWG silicone wire, short but with slack to reach the
  mounting spot;
- iron around 330–350 °C with leaded solder (a bit hotter for lead-free); pre-tin the pads and the wire ends, then
  join them in one quick touch;
- each resistor at the ESP32 end: one lead cut short and soldered straight to the pad, the wire to its other lead;
  heat-shrink over the whole part and both joints;
- the diode, if fitted: anode lead cut short at the GPIO20 pad, the 1 kΩ between its cathode (band) and the radio's
  TX wire. **Test it before the heat-shrink goes on**
  ([electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed));
- unused wires (an extra CS pin, an unused 5V): cut short and insulated, never connected;
- check with the meter: no short between 5V and GND, and each cable pin reaches the right pad.

## 6. First power-up

Case still open. With the radio **off**, plug in the cable and lay the ESP32 on an insulating surface. Power the radio
on, set the port's mode, switch its *Port power* ON if it has one, and watch: the SuperMini's LED flickers, then
blinks fast; nothing gets warm. While Wi-Fi is on (from ~3 s to ~13 s after power-up, longer if a join or NTP is
slow), the ESP32's 5V should stay at about **4.5 V or more** (measure at the wire side of the joint, never with a bare
probe on the pad). A meter shows only the average: start its MIN-hold right after the ESP32 powers up (*Port power*
ON, or the radio on) and keep it for about **30 s**, or use a scope. If the ESP32's supply can be off while the radio
is on, check the back-feed once ([electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed)).
Anything odd: power off and investigate.

## 7. Mount

- **Kapton tape** on the board's underside and over exposed pads. XIAO: cover its **BAT+/BAT− pads**: they are live
  whenever the board is powered, and a battery must never be connected there
  ([electrical.md §1.5](electrical.md#15-the-esp32-boards-power-path-regulator-current)).
- **Double-sided foam tape** to hold it.
- The **antenna end** away from the internal RF module, its coax, metal gimbal frames and the battery.
- **Strain relief**, so the connector carries no load; no wire across a gimbal's travel or under a screw post.
- Close the radio (battery out) without force.

## 8. Radio settings

**Both AUX routes:** **SYS → Radio Settings → GPS** on colour radios; on monochrome radios, the GPS section of the
radio setup page (`gui/128x64/radio_setup.cpp:689-705`, `gui/212x64/radio_setup.cpp:652-679` @v2.12.6 ✅):
- **Time zone**: your offset from UTC. The ESP32 always sends UTC. EdgeTX has no automatic daylight-saving
  switching, so change it yourself twice a year if your region uses DST.
- **Adjust RTC: ON**. It is off by default (`edgetx.cpp:330` @v2.12.6 ✅).

**GPS port route:** **SYS → Hardware**, *Serial port* section: the port = **`GPS`**, and its **Port power ON** if it
has that toggle. Power-cycle the radio. After about 1–2 minutes the clock is right (within 20 s). To see it work,
set the clock a minute or more wrong first: EdgeTX leaves 20 s or less alone.

**LUA-only route:** the port = **`LUA`**, then follow [lua-only-route.md](lua-only-route.md).

**The radio tool:** set the port to **`LUA`** while you use it ([radio-tools.md](radio-tools.md)). Only one port can
be in GPS mode, and only one in LUA mode.

To test: set the radio clock deliberately 1 minute wrong, reboot the radio, and wait 2–3 minutes. Or use the tool's
*Test*.
