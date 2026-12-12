# Secondary route: fake CRSF module in the back bay (EXPERIMENTAL)

> ⚠️ **Untested on hardware, and less certain than the main route.** Use the internal-header NMEA route if you can
> open the case. This route exists for people who can't or won't open the radio.

## Idea

EdgeTX turns a CRSF **GPS time** frame (type `0x03`) from an external module into a *GPS date/time* telemetry
sensor. When *Adjust RTC* is on, that sensor calls `rtcAdjust()`, the same function the NMEA GPS route uses
([`telemetry/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.cpp)
`case GPS_TIME_ID`, [`telemetry_sensors.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/telemetry_sensors.cpp)
`UNIT_DATETIME`). The ESP32 sits in the back module bay and pretends to be a CRSF module that only ever reports the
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

The radio accepts it with no handshake: it only needs a valid header byte (`0xEA` or `0xC8`), a sane length and a
good CRC ([`pulses/crossfire.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/pulses/crossfire.cpp)
`_processFrames`). The same year guard as the NMEA route applies: nothing is sent until NTP has synced, nor
during 00:00 or 23:59 UTC.

## Limits that make this the second choice

- It only works **while a model with an external CRSF module is selected**. In practice that means a dedicated
  "Clock sync" model that you select for a minute when the clock needs fixing.
- The date/time sensor has to be created once per model with the telemetry page's **Discover new** button. EdgeTX only
  creates new sensors while discovery is running (`allowNewSensors` in `setTelemetryValue`).
- The internal ELRS module can keep running. The only internal/external pairing EdgeTX forbids is an internal ISRM
  module with an external Ghost module (✅ `areModulesConflicting()` in
  [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp)).
- The bay's power is the raw 2S battery (6.6–8.4 V), so you need a **5 V buck converter**.
- The S.Port line is **half-duplex and inverted** (idle low): the radio sends its channel frames on the same wire.
  On the STM32H7, EdgeTX's "normal" CRSF polarity turns the USART's own pin inversion on, and it enables a
  pull-down ([`hal/module_port.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/hal/module_port.cpp),
  [`boards/generic_stm32/module_ports.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/boards/generic_stm32/module_ports.cpp)
  `_sport_set_inverted`, [`stm32_usart_driver.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/targets/common/arm/stm32/stm32_usart_driver.cpp)).
  The firmware therefore runs its pin inverted with a weak pull-down. It listens, and in the gap right after a
  complete radio frame it switches its pin to output, sends 13 bytes (about 0.33 ms at 400 kbaud) and switches back
  to input.
- At 400 kbaud EdgeTX sends a channel frame every **4 ms** (`CROSSFIRE_FRAME_PERIODS` in
  [`telemetry/crossfire.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.h)). A
  26-byte frame takes about 0.65 ms, which leaves a gap of about 3.3 ms. The firmware polls once per millisecond,
  so its reply should fit in that gap. If a reply ever collides with a radio frame, the radio drops it (bad CRC) and
  the next attempt comes 0.5 s later.

## What is uncertain

- ❓ **Bay pin order** on the MK3. Measure: GND, VBAT (only live with an external module type set, 🟡) and the S.Port
  pin (idles at a logic level, and shows the radio's CRSF frames on a scope).
- ❓ Whether the bay signal is the bare PA9 pin or passes through a resistor or buffer.
- ❓ Whether the MK3 has a board-level inverter or buffer on the bay pin. The firmware's pin definitions show none, so
  the bay should carry the inverted, idle-low signal described above. Check with a scope or logic analyser: idle
  low, with active-high pulses during the radio's frames.
- ✅ Baud rate: on the TX16S MK3 the EdgeTX **default for an external CRSF module is 115200** with a 16 ms frame
  period, because `SPORT_MAX_BAUDRATE` is not defined for this target, so stored value 0 maps to index 0
  ([`telemetry/crossfire.h`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/telemetry/crossfire.h)).
  The firmware uses 400 000, so you **must** set the model's external module baud rate to **400K**. Or rebuild with
  `-DTSYNC_CRSF_BAUD=115200`.
- At power-up, until the firmware has configured it, GPIO21 is the ESP32's UART0 TX: it idles high and carries the
  ROM boot log onto the idle-low bay line for a fraction of a second. Through the 1 kΩ resistor this is harmless, and
  the radio discards it (no valid frame). Keep VBAT well away from the S.Port wire: with EdgeTX's pull-down enabled,
  PA9 must not see more than about 4 V (DS12556 Table 9, note 4).

## Wiring

```
 Back module bay                          5 V buck            ESP32-C3 board
 VBAT (2S, 6.6–8.4 V) ───────────────────► IN+   OUT+ ──────► 5V
 GND  ────────────────────────┬──────────► IN−   OUT− ──────► GND
                              └────────────────────────────── GND
 S.Port (PA9, half-duplex) ◄──[ 1 kΩ ]──────────────────────── GPIO21 (TX / D6)
```

Check the buck converter's output with a meter **before** connecting the ESP32. Fixed-output modules get mixed up.
**Never plug USB into the ESP32 while the buck feeds it:** the board's 5V pad is its USB VBUS (see
[electrical.md §1.5](electrical.md#15-back-feeding-never-usb-and-the-radio-at-the-same-time)).

## Radio setup (dedicated "Clock sync" model)

1. Create a new model. *Internal RF*: off (or leave it; it doesn't matter). *External RF*: **CRSF**, baud
   **400K** (required: the default is 115200).
2. *SYS → Radio Setup* (the radio settings page) *→ GPS*: **Adjust RTC = ON**, and set your *Time zone*.
3. Power on the ESP32 (it gets power from the bay once the external module is enabled), wait for NTP, then
   on the model's telemetry page press **Discover new** until a GPS date/time sensor appears. Stop discovery.
4. From now on: select this model for about 2 minutes whenever you want the clock fixed. Remember that `rtcAdjust`
   does nothing in the first ~60 s after the radio boots.

## Build

```sh
pio run -e supermini_esp32c3_crsf -t upload   # or xiao_esp32c3_crsf
```
