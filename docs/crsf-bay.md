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

Frame (13 bytes, UTC; the radio adds its *Timezone*):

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
- The date/time sensor has to be created once per model with **Telemetry → Discover new sensors**. EdgeTX only
  creates new sensors while discovery is running (`allowNewSensors` in `setTelemetryValue`).
- The internal ELRS module can keep running. The only internal/external pairing EdgeTX forbids is an internal ISRM
  module with an external Ghost module (✅ `areModulesConflicting()` in
  [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp)).
- The bay's power is the raw 2S battery (6.6–8.4 V), so you need a **5 V buck converter**.
- The S.Port line is **half-duplex**: the radio sends its channel frames on the same wire. The firmware listens,
  and in the gap right after a complete radio frame it switches its pin to output, sends 13 bytes (about 0.33 ms at
  400 kbaud) and switches back to input.

## What is uncertain

- ❓ **Bay pin order** on the MK3. Measure: GND, VBAT (only live with an external module type set, 🟡) and the S.Port
  pin (idles at a logic level, and shows the radio's CRSF frames on a scope).
- ❓ Whether the bay signal is the bare PA9 pin or passes through a resistor or buffer.
- 🟡 EdgeTX configures PA9 with an internal **pull-down** in this mode (normal polarity, one-wire, STM32H7 code path).
  While listening, the firmware enables the ESP32's weak internal **pull-up** so the line idles high, as a UART line
  should. If the bay pin really is the bare MCU pin with only that pull-down, the idle level is set by two weak
  resistors fighting each other. Check it with a scope or logic analyser before trusting this route.
- ❓ The CRSF frame period that EdgeTX uses with no real module answering, and so how large the reply gap is. The
  firmware polls once per millisecond. If its replies collide with radio frames, the radio just drops them (bad CRC)
  and the next attempt comes 0.5 s later.
- ❓ Baud rate: EdgeTX's default for an external CRSF module is 400 000 (index 1 of `CROSSFIRE_BAUDRATES` when the
  port supports it). Set the model's external module baud rate to **400K**, or rebuild with `-DTSYNC_CRSF_BAUD=...`.

## Wiring

```
 Back module bay                          5 V buck            ESP32-C3 board
 VBAT (2S, 6.6–8.4 V) ───────────────────► IN+   OUT+ ──────► 5V
 GND  ────────────────────────┬──────────► IN−   OUT− ──────► GND
                              └────────────────────────────── GND
 S.Port (PA9, half-duplex) ◄──[ 1 kΩ ]──────────────────────── GPIO21 (TX / D6)
```

Check the buck converter's output with a meter **before** connecting the ESP32. Fixed-output modules get mixed up.

## Radio setup (dedicated "Clock sync" model)

1. Create a new model. *Internal RF*: off (or leave it; it doesn't matter). *External RF*: **CRSF**, baud **400K**.
2. *SYS → Radio Setup → GPS*: **Adjust RTC = ON**, and set your *Timezone*.
3. Power on the ESP32 (it gets power from the bay once the external module is enabled), wait for NTP, then
   *Telemetry → Discover new sensors* until a GPS date/time sensor appears. Stop discovery.
4. From now on: select this model for about 2 minutes whenever you want the clock fixed. Remember that `rtcAdjust`
   does nothing in the first ~60 s after the radio boots.

## Build

```sh
pio run -e supermini_esp32c3_crsf -t upload   # or xiao_esp32c3_crsf
```
