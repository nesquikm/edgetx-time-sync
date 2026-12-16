# The CRSF bay route: a fake CRSF module in the module bay (EXPERIMENTAL)

> ⚠️ **Untested on hardware, and less certain than the AUX-port routes.** Use an AUX port
> ([GPS port or LUA-only route](radios.md)) if your radio has one. This route is for radios without a usable AUX
> port, and for people who can't or won't open the radio.

## What you need

- **EdgeTX 2.12.1 or later.** EdgeTX reads the CRSF time frame only since
  [PR #7317](https://github.com/EdgeTX/edgetx/pull/7317) (milestone 2.12.1). `GPS_TIME_ID` is absent from
  `telemetry/crossfire.h` at v2.11.9 and v2.12.0, and present from v2.12.1 (✅ checked 2026-12-13). So the radios
  whose last release is 2.11 (the STM32F2 ones) cannot use it.
- **An external module bay** and a real-time clock: every EdgeTX target except the RadioMaster T8 (no bay) and the
  iFlight Commando 8 (no RTC) ([radios.md](radios.md)).
- **Room in the bay** for the ESP32 board and a buck converter. Bays come in two sizes: **JR** (full size) and
  **nano/lite** (small). A small bay needs a small build (🟡). The iFlight Commando 14's small bay offers only CRSF
  and Ghost, which suits this route; the FlySky ST16 has a 5-pin "Stealth I/O" connector instead of a bay.
- An ESP32 flashed with a **CRSF build** (`xiao_esp32c3_crsf` or `supermini_esp32c3_crsf`).

## Idea

EdgeTX turns a CRSF **GPS time** frame (type `0x03`) from an external module into a GPS date/time telemetry
sensor named *Date*. When *Adjust RTC* is on, that sensor calls `rtcAdjust()`, the same function the NMEA GPS route uses
([`telemetry/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.cpp)
`case GPS_TIME_ID`, [`telemetry_sensors.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/telemetry_sensors.cpp)
`UNIT_DATETIME`). The ESP32 sits in the module bay and pretends to be a CRSF module that only ever reports the
time.

Frame (13 bytes, UTC; the radio adds its *Time zone*):

```
EA 0B 03  YY YY  MM  DD  hh  mm  ss  ms ms  CRC
│  │  │   └ year, big-endian       └ milliseconds (ignored by EdgeTX)
│  │  └ type 0x03 = GPS time
│  └ length = type + 9 payload + CRC = 11
└ destination: radio (0xEA)
CRC-8, polynomial 0xD5, over the type and payload bytes
```

The radio accepts it with no handshake: it only needs a valid header byte (`0xEA` or `0xC8`), a sane length and a good
CRC ([`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp)
`_validHdr`, `_processFrames`). The header byte also has to come **first** in what the radio receives: EdgeTX handles
the bytes in chunks, each one ending when the line goes idle. When no partial frame is waiting, it drops a whole
chunk whose first byte isn't `0xEA` or `0xC8` (`crossfireProcessFrame`). When the previous chunk ended in an
incomplete frame, it appends the whole new chunk to it, whatever its first byte, and parses the joined bytes from the
start of that frame. Only inside bytes that start with a valid header does it skip junk byte by byte to the next
header; a bad length byte discards the rest. So a reply must not follow other bytes without an idle gap (✅ source,
v2.12.6). The same year guard as the NMEA route applies:
nothing is sent until NTP has synced, nor during 00:00 or 23:59 UTC.

## Limits that make this the second choice

- **No Lua link** ([lua-link.md](lua-link.md)): it is compiled out of the CRSF builds (the bay has one half-duplex
  signal, already in use). Manage the networks with the setup portal, or build an AUX-port route for that.
- It only works **while a model with an external CRSF module is selected**. In practice that means a dedicated
  "Clock sync" model that you select for a minute when the clock needs fixing.
- The *Date* sensor has to be created once per model with the telemetry page's **Discover new** button. EdgeTX only
  creates new sensors while discovery is running (`allowNewSensors` in `setTelemetryValue`).
- **The internal RF module must be off in this model.** EdgeTX runs one mixer schedule for both modules and takes
  its period from the internal module whenever that module has set one (`getMixerSchedulerPeriod()` in
  [`mixer_scheduler.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/mixer_scheduler.cpp)). An
  internal ELRS module sets it to its own packet interval: its baud-rate period (2 ms at the default 921k) until
  it reports its packet rate, then that rate, as short as 0.85 ms at high packet rates (`crossfireSetupMixerScheduler`
  in [`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp),
  `INT_CROSSFIRE_PERIOD` in
  [`telemetry/crossfire.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.h), the
  921k default in [`edgetx.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/edgetx.cpp),
  `MIN_REFRESH_RATE`). Each tick sends a frame to every module (`pulsesSendChannels` in
  [`pulses/pulses.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/pulses.cpp)), so the
  external port would get a frame every 1–2 ms instead of every 4 or 16 ms: little room for a reply, so replies
  would often collide, and the "module" would keep timing out. With the internal module off its period is cleared
  and the external one sets the pace (✅ source, v2.12.6). EdgeTX itself would allow both modules; the only pairing
  it forbids is an internal ISRM module with an external Ghost module (`areModulesConflicting()` in
  [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp)).
- The bay's power is the radio's battery: **6.6–8.4 V** on 2S radios (e.g. the TX16S family), 7.4 V through an
  XT30 on the Jumper T20 (🟡 review), and only through the balance lead on the FlySky ST16 (🟡 manual). So you need
  a **5 V buck converter** and a **0.5 A polyfuse** in its input lead (spec under [Wiring](#wiring)).
- The S.Port line is **half-duplex**: the radio sends its own frames on the same wire. Its **polarity depends on the
  radio** (see [Per radio](#per-radio-baud-rate-and-polarity)). On the STM32H7 radios (the TX16S MK3 among them),
  EdgeTX's "normal" CRSF polarity turns the USART's own pin inversion on, so the line idles low, and it enables a
  pull-down ([`hal/module_port.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/hal/module_port.cpp),
  [`boards/generic_stm32/module_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/module_ports.cpp)
  `_sport_set_inverted`, [`stm32_usart_driver.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_usart_driver.cpp)).
  The firmware therefore runs its pin inverted with a weak pull-down: it expects that idle-low line. It listens, and in the gap right after a
  complete, valid radio frame it switches its pin to output, sends 13 bytes (about 0.33 ms at 400 kbaud, 1.13 ms at
  115200) and switches back to input.
- What the radio sends, with the internal module off: one frame per period, **4 ms** at 400 kbaud and **16 ms**
  at 115200 (`CROSSFIRE_FRAME_PERIODS` in
  [`telemetry/crossfire.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.h)). After
  a model-ID frame, a real module answers the radio's device ping. This firmware never does (it sends no
  `DEVICE_INFO`), so `crossfireModuleStatus.queryCompleted` stays false and the radio sends a **6-byte ping**
  (`C8 04 28 00 EA` + CRC) every period instead of its **27-byte channel frame** (`EE 19 16`, 22 channel bytes, a
  status byte, CRC) (✅ `setupPulsesCrossfire` in
  [`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp)). The
  firmware replies after either kind.
- The gap after a radio frame (internal module off): at 400 kbaud a ping takes 0.15 ms and a channel frame
  0.68 ms, which leaves 3.85 ms or 3.3 ms of a 4 ms period; at 115200 they take 0.52 ms or 2.3 ms, which leaves
  15.5 ms or 13.7 ms of 16 ms. The firmware polls once per millisecond, so its reply should fit in the gap.
- The firmware replies **every 250 ms**. EdgeTX declares a module dead when it hasn't sent a valid frame for 500 ms
  (`MODULE_ALIVE_TIMEOUT`), and sends the model-ID frame again when it comes back; replying at half that period keeps
  the "module" alive. If a reply collides with a radio frame, the radio usually just drops it (bad CRC) and takes
  the next one 250 ms later. A reply that the radio receives cut short is different
  (the radio stops listening while it transmits, `_half_duplex_output` in
  [`stm32_usart_driver.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_usart_driver.cpp)):
  EdgeTX keeps the incomplete frame and appends the next reply to it (`crossfireProcessFrame`, `_processFrames` in
  [`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp)). The
  joined frame is checked only by its 8-bit CRC, which a mix of two replies still passes about **1 time in 256**,
  and then, unless the cut came after the seconds byte, the *Date* sensor gets a wrong date or time. What stands
  between that and a wrong clock is `rtcAdjust()`: it looks at one reading a minute and ignores the rest, so a bad
  reading has to be the one it picks, and the next good reading corrects the clock a minute later (✅ source,
  v2.12.6; 🟡 the odds are from a simulation of the CRC over two joined replies, 250 ms apart, at every cut point
  and at random times in 2026–2030: about 1 in 256 at each cut point; not measured on a radio). It needs a reply cut short first, which is rare. (In 2026 the year byte `0xEA` is also a valid header
  byte, so a leftover could stick and swallow every later reply until the model was selected again; 🟡 a simulation
  of that code found it only for replies dated August to November 2026, and from 2027 on the year byte is `0xEB`.)
  The firmware sends nothing before NTP has synced, and nothing while Wi-Fi is connecting or
  waiting for NTP (a re-sync with `TSYNC_RESYNC_HOURS`) or while the setup portal is open, so that Wi-Fi can't delay
  a reply into the next radio frame.
- The bay's power follows the external module (🟡; on the MK3 it is switched by PD4), so selecting the "Clock sync"
  model and leaving it again quickly powers the ESP32 up and down. **Three quick model switches in a row open the setup portal**, as three quick power
  cycles do on a switched AUX port: a Wi-Fi access point until 5 minutes after the last page load (10 minutes at most), protected by the portal password (open only for
  the very first setup; see [wifi-setup.md](wifi-setup.md)). Stay on the model for more
  than a few seconds each time (🟡 that a model switch cycles the bay power this way is inferred, not
  measured).

## Per radio: baud rate and polarity

**Default CRSF baud rate.** EdgeTX stores the external CRSF baud as an index whose default 0 means **115200**
wherever `SPORT_MAX_BAUDRATE` is below 400000 or undefined, and **400000** elsewhere
([`telemetry/crossfire.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.h)
lines 155–167 ✅):
- **115200** on every STM32H7 target (TX16S MK3, TX15, GX15, H17, GX10, T15 H7, V12, V15, T15 Pro, T18 H7, T22, ST16,
  C14, PA01: no `SPORT_MAX_BAUDRATE`), and on the X10, X10 Express and X12S (`targets/horus/hal.h:628-632`:
  250000);
- **400000** on the horus "T16 family" (T15, T16, TX16S, F16, V16, T18: `targets/horus/CMakeLists.txt:64-134`,
  `hal.h:628-629`), on the monochrome radios that run 2.12 (`targets/taranis/hal.h:2482-2495`) and on the FlySky
  PL18 family (`targets/pl18/hal.h:574`).

How the menu shows this on each radio is 🟡 not checked. The firmware detects 400k or 115k itself (below), so the
default only changes the frame period.

**Polarity of the bay's S.Port pin.** EdgeTX inverts the S.Port line in three different ways
([`boards/generic_stm32/module_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/module_ports.cpp)
lines 341–364 ✅):
- **STM32H7 radios:** inside the USART (`stm32_usart_rx_inversion` / `tx_inversion`). With CRSF's "normal" polarity
  the pin idles **low** at the MCU (✅ source; the MK3 is analysed in detail below).
- **HelloRadioSky V14 and V16, FlySky PL18 family:** GPIO-controlled inverters on the board (`TELEMETRY_TX_REV_GPIO`,
  `TELEMETRY_RX_REV_GPIO` in `targets/taranis/hal.h:2427-2430`, `targets/horus/hal.h:744-746`,
  `targets/pl18/hal.h:608-609` ✅).
- **Other STM32F2/F4 radios** (TX16S MK1/MK2, Jumper, FrSky, the RadioMaster monochrome radios): fixed hardware on
  the board; monochrome radios also have a direction pin (`TELEMETRY_DIR_GPIO`, `targets/taranis/hal.h:2420-2426` ✅).

What level the **bay pin** itself idles at is ❓ **unverified on every radio**. This firmware expects an idle-low
line. **Measure your bay pin first** (under [Wiring](#wiring)); if it idles high, this firmware does not fit your
radio.

## What is uncertain

- ❓ **Bay pin order**, on every radio. A generic JR drawing is not enough. Measure: GND, VBAT (only live with an external module type set, 🟡) and the S.Port
  pin (idles at a logic level, and shows the radio's CRSF frames on a scope). See the measuring step under
  [Wiring](#wiring).
- ❓ On the TX16S MK3: whether the bay signal is the bare PA9 pin or passes through a resistor or buffer, and whether
  the board has an inverter on it. The firmware's pin definitions show none, so the bay should carry the inverted,
  idle-low signal described above. Check with a scope or logic analyser: idle low, with active-high pulses during the
  radio's frames.
- ✅ Baud rate: on the TX16S MK3 the EdgeTX **default for an external CRSF module is 115200** (shown as **115k**)
  with a 16 ms frame period ([above](#per-radio-baud-rate-and-polarity)). Other radios: same section.
  🟡 The firmware detects the baud rate itself: it starts at 400000 and, if no valid CRSF frame arrives within about
  1 s, alternates between 400000 and 115200 until one locks: two CRC-valid frames in a row (garbage at the wrong rate
  passes the 8-bit CRC about once in 256 tries, so a single match doesn't count, and nothing is sent before the
  lock). The USB log says which one did. So either setting
  works; **400k** is recommended (a 4 ms frame period instead of 16 ms).
- After any reset (power-up, brownout, watchdog, crash or software restart), until the firmware has configured it,
  GPIO21 is the ESP32's UART0 TX: it idles high and carries the
  ROM boot log onto the idle-low bay line for a fraction of a second (longer on a boot where the Arduino core first
  has to erase a full or outdated NVS partition, `initArduino()`); while the firmware sets up its UART, the pin
  also has a weak pull-up for a moment. Through the 1 kΩ resistor this is harmless, and the radio discards it (no
  valid frame). Keep VBAT well away from the S.Port wire: on the MK3, PA9 is an FT_u pin, and with EdgeTX's pull-down
  enabled it must not see more than about 3.6 V (MIN(VDD, VDDA, VDD33USB) + 0.3 V: DS12556 Table 48, note 6; Table 9
  note 4 caps FT pins at 4 V while a pull is enabled).

## Wiring

```
 Module bay                                    5 V buck            ESP32-C3 board
 VBAT (the pack, e.g. 6.6–8.4 V) ──[ PTC 0.5 A ]──► IN+   OUT+ ──────► 5V
 GND  ─────────────────────────────┬──────────► IN−   OUT− ──────► GND
                                   └────────────────────────────── GND
 S.Port (half-duplex) ◄───────[ 1 kΩ ]───────────────────────────── GPIO21 (TX / D6)
```

**An inline polyfuse in the VBAT lead**, right at the bay end, before the input capacitor and the buck: a resettable
PTC fuse with a **hold current of about 0.5 A**, rated 24 V or more, like the buck (a tripped fuse sees the pack's 8.4 V plus switch-on ringing).
The board draws well under that: even the ESP32-C3's 335 mA Wi-Fi peak (at 21 dBm; this firmware caps the power
lower), passed on by the board's linear regulator, is 1.7 W at 5 V, about 0.3 A from a 6.6 V pack through a buck at
85 % efficiency (🟡 estimate), and a polyfuse trips only on a current above its hold rating that lasts. Don't go much
below 0.5 A: the hold current drops as the fuse warms up. Without it, a short in the buck, the capacitor or the wiring inside the bay is fed straight from the
pack through the radio's bay power switch (🟡 whether that switch limits the current is not checked).

The buck converter:
- **input rated 24 V or more** (28 V or more is better) for a 2S pack: the bay's power is switched on hard (PD4 on
  the MK3), and a hot-switched 8.4 V pack can ring to about twice its voltage or more. AN88 measured 2.38×, 57.2 V from a 24 V
  step (✅ Linear Technology Application Note 88, an88f, March 2001, Table 1); 2.38 × 8.4 V is 20 V, so a 20 V
  part would have no margin ([electrical.md §1.5](electrical.md#15-the-esp32-boards-power-path-regulator-current)).
  A higher pack voltage needs a higher rating by the same rule;
- **a 22–47 µF aluminium electrolytic across the buck's input**, rated 25 V or more, + to VBAT: its series
  resistance damps that ringing. In AN88 a 47 µF / 35 V aluminium electrolytic, added across a 22 µF ceramic, kept
  the peak to 25 V from a 24 V step (✅ Table 3, trace Ch1; 🟡 not measured on this wiring). Never a solid tantalum here, as on the AUX route
  ([electrical.md §1.5](electrical.md#15-the-esp32-boards-power-path-regulator-current));
- **output 5 V, at least 0.5 A** (Wi-Fi peaks; the ESP32-C3 datasheet asks for a 0.5 A supply).

**Probe the bay carefully:** its connector carries the battery voltage (up to 8.4 V on a 2S radio) next to the
S.Port pin, which must stay under about 3.3 V (3.6 V on the MK3's PA9). **Find GND first with the battery out**, in continuity mode against a known ground (as in
[electrical.md, Measure before you plug in](electrical.md#measure-before-you-plug-in), step 1). With the radio live,
probe **one pin at a time**, from the back of the connector or with clip leads, and never let a probe tip bridge
two bay pins.

**Measure the bay's VBAT pin before wiring the buck's input to it.** With the "Clock sync" model selected
(external module CRSF, so the bay is live) it should read the radio's battery voltage (6.6–8.4 V on a 2S radio)
against the bay's GND; with the external module off it should drop to near 0 V (🟡 expected).

Then power the buck alone from the bay and check its output with a meter **before** connecting the ESP32.
Fixed-output modules get mixed up.
- **Accept 4.75–5.25 V.**
- **Anything outside that range: STOP, don't connect the ESP32** (the same rule as the AUX header,
  [electrical.md, Measure before you plug in](electrical.md#measure-before-you-plug-in), step 2).

**Measure the bay's S.Port pin before connecting anything to it.** Select the "Clock sync" model (external module
CRSF, so the bay is live) and check:
- with a meter, the pin **idles low** (near 0 V; the frames lift the average only slightly);
- with a scope or logic analyser, its pulses go **no higher than 3.3 V**;
- whether there are parts on it (a series resistor, a buffer, ESD diodes) between the bay pin and the MCU, if you
  can see them.

If the pin idles high, or swings above 3.3 V, **stop**: this route's assumptions don't hold for your radio.
**Never plug USB into the ESP32 while it is wired to the buck:** the board's 5V pad is its USB VBUS (see
[electrical.md §1.6](electrical.md#16-back-feeding-never-usb-and-the-radio-at-the-same-time)).

For insulation and mounting (Kapton on the board's underside and over the XIAO's live BAT+/BAT− pads, foam tape,
strain relief, antenna placement) follow [install.md, Mount](install.md#7-mount); insulate the buck module the
same way.

## Radio setup (dedicated "Clock sync" model)

> ⚠️ **Only on the ground, with every model powered off.** The "Clock sync" model has its internal RF module off,
> so selecting it stops the radio link: a powered or flying model goes to failsafe. Select it only
> with the aircraft unpowered, and select your flying model again before you power one up.

1. Create a new model. *Internal RF*: **OFF** (required: an active internal module would set the external
   module's frame rate, see [Limits](#limits-that-make-this-the-second-choice)). *External RF*: **CRSF**, baud
   **400k** (recommended; **115k** also works: the firmware detects either). On radios that ExpressLRS says can't run
   400K reliably without a mod (QX7, X12S, X10S, [ExpressLRS](https://www.expresslrs.org/quick-start/transmitters/tx-prep/)),
   use **115k**.
2. *SYS → Radio Settings → GPS* on colour radios (the GPS sub-page's header reads *Radio Setup / GPS*), the radio
   setup page on monochrome radios: **Adjust RTC = ON** (off by default), and set your *Time zone*.
3. Power on the ESP32 (it gets power from the bay once the external module is enabled), wait for NTP, then
   on the model's telemetry page press **Discover new** until a sensor named *Date* appears. Then press **Stop**.
4. From now on, **on the ground only**: select this model for about 2 minutes whenever you want the clock fixed.
   If the *Date* sensor stops updating, select the model again (or restart the radio): see the cut-off reply case
   under [Limits](#limits-that-make-this-the-second-choice). Remember that `rtcAdjust`
   does nothing in the first ~60 s after the radio boots, checks at most once a minute after that, and corrects
   the clock only when it is **more than 20 s off** (21 s is the smallest offset it fixes): a clock 20 s off or
   less stays as it is ([what to expect](../README.md#what-to-expect)).

## Build

```sh
pio run -e supermini_esp32c3_crsf -t upload   # or xiao_esp32c3_crsf
```

`-t upload` keeps the saved settings (networks, portal password). Without a toolchain, take the images from a
[release](firmware.md#download-a-release) and use the browser flasher:
- first install (or to erase everything): `merged-supermini_esp32c3_crsf.bin` (or `merged-xiao_esp32c3_crsf.bin`)
  at **0x0**, which erases saved networks and the portal password (the next portal is an open first setup);
- update over USB, keeping settings: `update-supermini_esp32c3_crsf.bin` (or `update-xiao_esp32c3_crsf.bin`) at
  **0xe000**. Never at 0x0: that stops the board booting until a merged image is flashed at 0x0 (nothing is
  damaged).

The CI artifact only holds the NMEA images; to build the CRSF images yourself, run
`tools/merge_bin.sh supermini_esp32c3_crsf` (or `xiao_esp32c3_crsf`). It also writes a `firmware-*_crsf.bin` app
image: that one isn't for USB. On a board that ran the NMEA build and was updated over the Lua link, flash the
merged or the update image, never the app image: at 0x10000 it can leave the old firmware running
([troubleshooting](../README.md#troubleshooting)).
