# tx16s-mk3-time-sync

**An ESP32 that gets the time from NTP over Wi-Fi and sets the clock of a RadioMaster TX16S MK3 running EdgeTX
2.12.x.** It sits inside the radio, plugs into a spare internal serial header and pretends to be a GPS receiver.
EdgeTX then corrects its own real-time clock, exactly as it would from a real GPS.

> ⚠️ **Project status: designed from the EdgeTX source code and datasheets, unit-tested, builds for both
> boards. It has NOT yet been tested inside a radio.** Pin orders come from one board photo and must be measured.
> See [docs/electrical.md](docs/electrical.md#measure-before-you-plug-in). Reports from people who try it are very
> welcome.

## Why

The TX16S MK3's real-time clock drifts. One owner measured **+289 ppm ≈ +25 s per day**
([EdgeTX #7759](https://github.com/EdgeTX/edgetx/issues/7759)). The clock stamps your flight logs and is shown in
the top bar. EdgeTX 2.12 has no network time, but it **can** set its clock from a GPS. So we give it a "GPS" that
knows the time from the internet.

EdgeTX v3.0 adds automatic drift learning ([PR #7763](https://github.com/EdgeTX/edgetx/pull/7763)). It is not in 2.12.x.
Syncs from this device go through the same `rtcAdjust()` path, so they should feed 3.0's learning as well
(🟡 from reading the 3.0 source, untested).

## How it works

```
 Wi-Fi ──► ESP32-C3 ──NTP──► UTC ──► NMEA $GPGGA + $GPRMC, 5×/s, 9600 baud ──► radio AUX port (mode: GPS)
                                                                         EdgeTX: "Adjust RTC" ──► RTC set
```

1. At power-up the ESP32 starts sending NMEA straight away: GGA with **fix quality 0**, so the radio never shows a
   fake position, and RMC with status **V** (invalid).
2. It joins a known Wi-Fi network at **8.5 dBm** transmit power and asks NTP for the time. It then **switches Wi-Fi
   off**. That normally takes a few seconds.
3. From then on, RMC carries status **A** and the current UTC time from the ESP32's own clock.
4. EdgeTX, with *Adjust RTC* on, calls `rtcAdjust()` on each valid RMC. That function checks at most once a minute
   and only corrects the clock if it is **more than 20 s off**. It adds your *Timezone* setting.

### Things the EdgeTX source taught us (v2.12.6)

| Behaviour | Consequence for this design | Source |
|---|---|---|
| The GPS port starts at 9600 baud and auto-detects, but **changes its baud rate after ~200 ms without a byte**, and only locks onto NMEA after 2 s of GGA frames arriving less than 0.5 s apart | We send a **GGA+RMC pair every 200 ms** (5 Hz) from a dedicated task. A 1 Hz stream would keep losing the lock | [`gps.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps.cpp) `gpsWakeup`, `autodetectProtocol` |
| Only **GGA** counts as a valid frame for the lock. **RMC** with status `A` triggers `rtcAdjust()` | Always GGA first, then RMC | [`gps_nmea.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gps_nmea.cpp) |
| NMEA has a **2-digit year**; EdgeTX adds 2000 | An ESP32 that hasn't synced reads 1970, which would become **2070**. We send status `V` until NTP has synced and the year is 2024–2099 | `gps_nmea.cpp`, `rtc.cpp` |
| `rtcAdjust()` does nothing in the **first ~60 s** after the radio boots, then checks at most **once per 60 s**, and only corrects errors **> 20 s** | The clock is right (to within 20 s) about 1–2 minutes after power-on | [`rtc.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/rtc.cpp) `rtcAdjust` |
| It skips the minutes **00:00 and 23:59** (UTC) but still uses up its 60 s window | We send `V` during those two minutes | `rtc.cpp` |
| The checksum must be **uppercase** hex | Uppercase it is | `gps_nmea.cpp` |
| A CLI `set rtc` is only offered on USB, not on the AUX ports | That's why we pose as a GPS | [`gui_common.cpp`](https://github.com/EdgeTX/edgetx/blob/v2.12.6/radio/src/gui/gui_common.cpp) `isSerialModeAvailable` |

## Bill of materials

| Part | Notes |
|---|---|
| **Seeed XIAO ESP32C3** *or* **ESP32-C3 SuperMini** | XIAO: well documented, 1 A LDO, external U.FL antenna (included). SuperMini: tiny and cheap with a PCB antenna. **Get one with the ME6211 regulator** (5-pin chip marked `65..`), not the 200 mA XC6206 (3-pin, `662K`). |
| **JST-GH 1.25 mm 4-pin pigtail** (single-ended, "GHR" cable housing) | For the radio's UART5 header. Wire colours are arbitrary: map them with a meter. |
| Schottky diode, e.g. 1N5817 / SS14 / BAT60 (optional) | Lets you plug USB into the ESP32 without back-feeding the radio. See [electrical §1.5](docs/electrical.md#15-back-feeding-never-usb-and-the-radio-at-the-same-time). |
| 100 µF / 10 V capacitor (optional) | Across 5V/GND at the ESP32 if you see brownout resets. |
| Heat-shrink, **Kapton tape**, double-sided **foam tape**, a small zip tie | Mounting and insulation. No 3D printing needed. |
| Multimeter | **Required.** You must identify the pins. |
| *(back-bay route only)* 5 V buck converter, 1 kΩ resistor | See [docs/crsf-bay.md](docs/crsf-bay.md). |

## Wiring

![Wiring schematic](docs/schematic.svg)

```
 TX16S MK3 UART5 header (AUX1)            ESP32-C3 (XIAO or SuperMini)
 silkscreen order on one V1.4.4 board — MEASURE YOURS

   GND  ─────────────────────────────────  GND
   5V   ──────►|──────────────────────────  5V   (diode optional, see below)
   RX   ◄────────────────────────────────  GPIO21  (labelled TX, or D6 on the XIAO)
   TX       (leave unconnected)
```

- The labels on the header are from the **radio's** point of view: the ESP32 **TX** goes to the header **RX**.
- 3.3 V logic straight into the STM32 is fine: ESP32 V<sub>OH</sub> ≥ 2.64 V against STM32 V<sub>IH</sub> ≥ 2.31 V,
  and the STM32 pins are 5 V tolerant. Details and sources: [docs/electrical.md](docs/electrical.md).
- **The ESP32's 5V pad is wired straight to its USB VBUS.** Never plug USB into the ESP32 while it is connected to the
  radio, unless you fitted the Schottky diode.
- The spare header **USART3** (AUX2) works the same way. Its reported pin orders conflict, so measure it.

| | Verified | Inferred / unknown: **measure** |
|---|---|---|
| UART5 = AUX1, TX PB6 / RX PB5, 5 V switched by PB7 | ✅ EdgeTX source | |
| USART3 = AUX2, TX PB10 / RX PB11, 5 V switched by PC13 | ✅ EdgeTX source | |
| UART5 silkscreen `GND, 5V, RX, TX` | | 🟡 one V1.4.4 board photo |
| USART3 pin order | | ❓ two sources disagree |
| Connector JST-GH, 1.25 mm pitch | | 🟡 named by an EdgeTX dev, not calipered |
| Header 5 V current budget | | ❓ unknown |
| Header 5 V really follows the port's *Power* setting | | 🟡 measure (needed for the portal trick) |

## Radio settings (EdgeTX 2.12, colour UI)

1. **SYS → Hardware → Serial ports: AUX1 = `GPS`**, and switch that port's **Power** toggle **ON** (it is off by
   default and gates the header's 5 V). Use AUX2 if you wired USART3.
2. **SYS → Radio Setup → GPS** sub-page:
   - **Timezone**: your offset from UTC. The ESP32 always sends UTC; the radio applies this offset. EdgeTX has no
     automatic daylight-saving switching, so change it yourself twice a year if your region uses DST.
   - **Adjust RTC: ON**.
3. Power-cycle the radio. After about 1–2 minutes the clock is right (within 20 s).

To test it: set the radio clock deliberately 1 minute wrong, reboot the radio, and wait 2 minutes.

## Firmware

### Build and flash with PlatformIO

```sh
pip install platformio            # or use the VS Code PlatformIO extension
pio test -e native                # unit tests, run on your computer
pio run -e xiao_esp32c3 -t upload        # Seeed XIAO ESP32C3
pio run -e supermini_esp32c3 -t upload   # ESP32-C3 SuperMini
pio device monitor                # USB log at 115200: Wi-Fi, NTP, the UTC time
```

If the upload doesn't start: hold **BOOT**, tap **RESET**, release **BOOT**, then upload again.

### Without a toolchain (browser flasher)

1. Get `merged-<board>.bin` from the GitHub Actions run of the commit you want (artifact *firmware*), or build it
   yourself with `tools/merge_bin.sh <env>`.
2. Open Espressif's web flasher **https://espressif.github.io/esptool-js/** in Chrome or Edge. Connect the board
   (BOOT-button dance if needed). Flash the merged file at address **0x0**.
3. Or from a terminal: `esptool.py --chip esp32c3 write_flash 0x0 merged-<board>.bin`.

### Wi-Fi setup: no credentials in the repo

Pick either option, or both:

**A. Setup portal (no recompiling).** The ESP32 opens a Wi-Fi access point **`TX16S-TimeSync`** for 5 minutes.
Connect to it with a phone, choose your network and enter the password. It is stored in the ESP32's flash. To open
the portal:
- on the bench: **hold the BOOT button while plugging in USB**, or
- inside the closed radio: **toggle the AUX port's Power OFF → ON three times in a row**, each ON lasting under 4 s
  (SYS → Hardware). This relies on the header's 5 V following that switch, so check it once with a meter.

The portal never opens by itself. A 2.4 GHz access point next to your ELRS module at the field would be a bad idea.

**B. Compile-time list.** Copy `include/secrets.example.h` to `include/secrets.h` (git-ignored), fill in your
networks and flash. Tip: **add your phone's hotspot**. Then "hotspot on, radio on" syncs the clock anywhere.

Both lists are used: every network from `secrets.h`, plus the one saved by the portal.

### Options

All in [`src/config.h`](src/config.h), overridable with `-D` flags in `platformio.ini`:

| Option | Default | Meaning |
|---|---|---|
| `TSYNC_WIFI_TX_POWER` | `WIFI_POWER_8_5dBm` | Wi-Fi TX power. Lower = less RF near the ELRS module and smaller current peaks |
| `TSYNC_MAX_ATTEMPTS` / `TSYNC_RETRY_INTERVAL_S` | 3 / 600 | Sync attempts per power-up, and the pause between them |
| `TSYNC_RESYNC_HOURS` | 0 (never) | Periodic re-sync while powered |
| `TSYNC_NMEA_PERIOD_MS` | 200 | Sentence pair interval. Keep it under 200 ms (see above) |
| `TSYNC_TX_PIN` | 21 | UART output pin |
| `TSYNC_LED_PIN` | 8 on SuperMini, none on XIAO | Status LED (the XIAO has no user LED) |
| `TSYNC_NTP_SERVER_1..3` | pool.ntp.org, time.google.com, time.cloudflare.com | NTP servers |
| `TSYNC_PORTAL_PASSWORD` | (open AP) | Optional WPA2 password for the portal, set it in `secrets.h` |

**Status LED (SuperMini):** fast blink = connecting / NTP; slow blink = setup portal; a short blip every 3 s =
synced; a double blip every 3 s = not synced (no network, or gave up).

**Power:** Wi-Fi is on only for the few seconds a sync takes, then off. The ESP32 can't deep-sleep afterwards,
because the radio needs the steady NMEA stream to keep its GPS port locked and to re-check its clock every minute.
With the radio off, the ESP32 is unpowered anyway.

### Bench test before installing

The USB log shows Wi-Fi, NTP and the UTC time. To check exactly what the radio will see, wire GPIO21 → RX of any
3.3 V USB-UART adapter, GND → GND (adapter TX and VCC unconnected, ESP32 on its own USB), then:

```sh
pip install pyserial
python3 tools/check_nmea.py /dev/ttyUSB0      # checks checksums, order, gaps, V→A, UTC, the 2070 trap
```

## Installing it in the radio

> ⚠️ **Safety.** Take the **battery out** before opening the radio, and keep it out while soldering. Work on an ESD
> mat or touch grounded metal first. Opening the radio may affect your warranty. You do this at your own risk.
> LiPo/Li-ion packs can burn: never let a loose wire touch battery leads.

1. **Solder the pigtail to the ESP32.** Tin the pads (GND, 5V, GPIO21/TX), use the meter-mapped wires, and cover each
   joint with heat-shrink. Fit the diode in the 5V wire if you want it, with the cathode (band) towards the ESP32.
   Leave the pigtail's TX wire unconnected, cut it short and insulate it.
2. **Bench test** as above, with the ESP32 on USB **only**.
3. **Open the radio.** Remove the battery and the back-shell screws, then lift the back cover **slowly**. The internal
   RF module is mounted on the back cover, and its antenna coax leads must not be pulled. The UART5/USART3 headers
   sit on the mainboard near the SD-card slot.
4. **Measure the header** ([procedure](docs/electrical.md#measure-before-you-plug-in)): GND, 5V switching, RX.
5. **Plug in** the JST-GH plug, the right way round (it is keyed; never force it).
6. **Mount the board** in an empty grip pocket of the back cover:
   - put a layer of **Kapton tape** on the board's underside (and over any exposed pads);
   - stick it down with **double-sided foam tape**;
   - keep the **antenna end** (SuperMini PCB antenna, or the XIAO's flexible antenna) away from the internal RF
     module, its coax leads, the gimbals' metal and the battery;
   - add **strain relief**: tape the pigtail to the shell, or loop a small zip tie through an existing feature, so the
     header connector carries no load;
   - check that no wire crosses a gimbal's travel or gets pinched by the shell or the screw posts.
7. **Close the radio** and check that the shell closes without force.
8. Set the **radio settings** above. Power on, wait 2 minutes, check the clock.

## Limitations

- After a sync the radio clock can still be **up to 20 s off**: EdgeTX only corrects errors over 20 s. For
  second-exact time, use the CLI `set rtc` over USB.
- **Nothing happens in the first ~60 s** after the radio boots. After that the radio checks once a minute.
- No Wi-Fi known at the field and no phone hotspot means no sync.
- Timezone and DST are the radio's settings, not ours.
- NMEA years run 2000–2099. Arduino-ESP32 2.x uses a 32-bit `time_t`, so a firmware rebuilt after 2037 should move to
  a newer core.
- The back-bay CRSF route is **experimental** ([docs/crsf-bay.md](docs/crsf-bay.md)).

## Troubleshooting

| Symptom | Check |
|---|---|
| Radio shows no GPS data at all | AUX port mode = GPS; the RX/TX pins (did the ESP32 TX go to the header **RX**?); 9600 baud is automatic; the ESP32 has power (LED, USB log) |
| GPS data present but the clock never changes | *Adjust RTC* is ON; wait > 2 min; the clock must be > 20 s off; the USB log must show an NTP time |
| Clock off by whole hours | The radio's **Timezone** setting |
| ESP32 resets in a loop (brownout in the log) | A weak 5 V: lower `TSYNC_WIFI_TX_POWER`, add the 100 µF capacitor, check the regulator (XC6206 clones) |
| Never connects | The SSID/password; the portal saves one network; it must be 2.4 GHz (the ESP32-C3 has no 5 GHz). Antenna inside the shell: try the XIAO's external antenna |
| Can't open the portal in the radio | Toggle Power OFF→ON 3× with each ON under 4 s; measure that the header 5 V really switches; otherwise use BOOT on the bench |

## Repository layout

```
lib/tsync_core/   pure C++: NMEA builder, CRSF frame + CRC8, calendar maths, sync policy (no Arduino)
src/              Arduino firmware (Wi-Fi, NTP, portal, output task)
test/             Unity tests, run natively: pio test -e native
tools/            check_nmea.py bench checker, merge_bin.sh
docs/             electrical.md, crsf-bay.md, schematic.svg
```

## Credits and references

- [EdgeTX](https://github.com/EdgeTX/edgetx), source read at tag
  [v2.12.6](https://github.com/EdgeTX/edgetx/tree/v2.12.6): `gps.cpp`, `gps_nmea.cpp`, `rtc.cpp`,
  `telemetry/crossfire.cpp`, `pulses/crossfire.cpp`, `targets/tx16smk3/hal.h`.
- EdgeTX issues/PRs: [#7759](https://github.com/EdgeTX/edgetx/issues/7759) (MK3 drift),
  [#7090](https://github.com/EdgeTX/edgetx/issues/7090) (JST-GH headers),
  [#7854](https://github.com/EdgeTX/edgetx/issues/7854) / [#7855](https://github.com/EdgeTX/edgetx/pull/7855) (AUX2 power),
  [#7056](https://github.com/EdgeTX/edgetx/pull/7056) (USART3 mod), [#7317](https://github.com/EdgeTX/edgetx/pull/7317) (CRSF GPS time),
  [#7763](https://github.com/EdgeTX/edgetx/pull/7763) (3.0 drift learning).
- [Taxom/tx16smk3-rtc-tools](https://github.com/Taxom/tx16smk3-rtc-tools): syncing the MK3 clock over USB.
- [delhatch/ESP32_to_Primex](https://github.com/delhatch/ESP32_to_Primex): the same NTP→NMEA idea for wall clocks.
- [tzapu/WiFiManager](https://github.com/tzapu/WiFiManager) for the setup portal.
- Calendar algorithms after Howard Hinnant's [date algorithms](http://howardhinnant.github.io/date_algorithms.html).

Not affiliated with RadioMaster or EdgeTX. MIT licence: see [LICENSE](LICENSE).
