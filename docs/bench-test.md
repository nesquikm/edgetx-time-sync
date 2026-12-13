# Bench test before installing (Flipper Zero)

Test everything on the desk first: the ESP32 on its own USB, and a **Flipper Zero** (stock firmware, *GPIO → USB-UART
Bridge*) or any **3.3 V** USB-UART adapter as the radio's stand-in. Flipper channel **"13,14"**: pin **13 = TX**,
pin **14 = RX**, GND on pins 8/11/18. Set the bridge's baud rate to a **fixed** value, never *Host*. Both
devices use 3.3 V logic: treat the Flipper's GPIO pins as 3.3 V only, inputs included.

> ⚠️ **Never connect** the Flipper's 3.3 V or 5 V pins, nor the radio connector's 5V, to anything in these setups.
> Signal wires and **one common GND** only. The ESP32 is powered by its own USB; the Flipper by its own USB.

One Flipper bridges **one UART at a time**: run (b) and (c) one after the other (re-wire, change the baud), or use a
second adapter for one of them.

**(a) USB log.** Plug the ESP32 into the computer and open its USB serial port at 115200 (e.g.
`pio device monitor`). Expected: `[tsync] mode NMEA, TX pin 21`, `[tsync] Lua link on UART0: RX 20, TX 6, 115200
baud`, the networks in priority order, the scan, then `[ntp] UTC <date time>, Wi-Fi off`. No passwords
appear in it.
Don't time anything from the log's arrival times: the USB port is not a clock. The firmware writes it without ever
waiting (so it can't hold up the NMEA stream), and up to bench round 1 (2026-12-13) a line could even stick in the
ESP32 until the next one was written, minutes later; the firmware now re-arms the port every 50 ms, so a line comes
within about that. Durations worth knowing are in the lines themselves (`flash write: N ms`, `scan done after N ms`).

**(b) The NMEA output.** ESP32 **GPIO21 → 1 kΩ → Flipper pin 14 (RX)**, GND ↔ GND. Bridge at a **fixed 9600**.
Start the checker *before* powering the ESP32, so it sees status V first:

```sh
pip install pyserial
python3 tools/check_nmea.py /dev/cu.usbmodemflip_XXXX1    # any 3.3 V USB-UART adapter works the same
# checks checksums, order, gaps, UTC, the 2070 trap; fails if no status A is seen in --seconds (default 180)
# and warns if A comes before any V (start it before powering the ESP32, so it sees V first)
```

<!-- PENDING: firmware auto mode (NMEA on GPIO6 until a Lua-link request arrives) -->
The one-connector cable sends NMEA on **GPIO6** too, until the first link request: run (b) once more with the
Flipper's pin 14 on GPIO6's resistor instead of GPIO21, with nothing sending to GPIO20.

**(c) The Lua link.** With the cable's own parts already soldered at the ESP32 (1 kΩ at GPIO6; 1 kΩ at GPIO20, plus
the Schottky if your install has one, [wiring](install.md#3-the-wiring)): **GPIO6 → 1 kΩ → Flipper pin 14 (RX)**,
**Flipper pin 13 (TX) → 1 kΩ (→ Schottky) → GPIO20**, GND ↔ GND. Bridge at a **fixed 115200**. Then exercise every
command the radio's tool uses:

```sh
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 hello
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 status
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 list
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 scan
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 add "Bench test"       # asks for the password twice
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 up "Bench test"
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 forget "Bench test"
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 sync --wait
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 test --compare-clock   # sync now, narrated; Δ to this computer
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 diag                   # why the last attempt failed
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 portal --yes           # then join TimeSync-Setup; close it
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 update firmware-xiao_esp32c3.bin   # about 3 minutes; see below
python3 tools/lua_link.py --self-test                                         # no hardware: the shared vectors
```

`-v` prints every line on the wire (passwords replaced by `<hidden>`, also in lines an adapter echoes back; in a line
that doesn't parse every run of hex digits is masked). `raw` refuses `ADD`/`PPWSET` with a password: use `add` /
`ppw-set`, which ask for it. Watch the USB log meanwhile:
`[link] flash write: N ms` after each change (the longest is also in `status` as `flash`; tens of ms is normal,
over ~280 ms would make the radio's GPS port re-lock).

**(d) The radio tool without a radio: EdgeTX Companion's simulator.** Companion's colour-radio simulators (e.g. the
**TX16S MK3**, 800×480) run Lua tools with real serial ports: the **Tools → Serial Ports** menu maps the simulated
AUX1/AUX2 to host serial devices (✅ EdgeTX source: `companion/src/simulation/hostserialconnector.cpp`, `simulatormainwindow.ui`;
`targets/simu/opentxsimulator.cpp` installs the host driver on both AUX ports). The standalone SDL simulator has
only a null serial driver: use Companion's. Copy `radio/SCRIPTS/` into the simulator's SD folder (profile *SD
Structure path*), set a port (e.g. **AUX2**) to **LUA** in the simulated *SYS → Hardware*, map that port to the
adapter wired as in (c), and open *SYS → Apps → TimeSync*. (🟡 Not tried yet; `serialSetPower` doesn't exist in the
simulator, and the tool doesn't use it.) The simulator does **not** reproduce a monochrome radio's 32-byte receive
buffer (🟡): test monochrome radios on hardware.

**(e) Install day, radio side first: a fake GPS from the computer** (radios with GPS mode). Before the ESP32 goes
in, check the radio's half of the GPS port route with a scripted GPS whose time is **30 s off**: with the port
mapped ([install.md](install.md#4-get-to-the-port-and-measure)), **Flipper pin 13 (TX) → 1 kΩ → the port's RX**,
GND ↔ GND, nothing on 5V or the port's TX. Bridge at a **fixed 9600**. Radio: that port = GPS, *Adjust RTC* ON, then
reboot it and run:

```sh
python3 tools/send_nmea.py /dev/cu.usbmodemflip_XXXX1 --offset 30   # GGA+RMC at 10 Hz, 9600 8N1, 5 s of V first
```

Within ~2 minutes of the reboot the radio's clock jumps **30 s ahead** of the computer's UTC (plus your time zone).
Stop with Ctrl-C (it stops after 300 s anyway) and set the clock back, or let the ESP32 fix it later. This proves
the port's RX pin, the port settings and *Adjust RTC* before anything is soldered. (`--self-test` checks its output
against `check_nmea.py`.)

**(f) PASS list.** Install only when all of these hold:

- [ ] (a) USB log: `[ntp] UTC …, Wi-Fi off` with the right UTC time; no password in the log.
- [ ] (b) `check_nmea.py` exits 0: status V first, then A with the computer's UTC (±5 s), no gap over 200 ms.
- [ ] (c) `lua_link.py` `hello` shows the firmware version; `status` shows `synced`; `list` matches the USB log's
      priority list; `scan` finds your networks; `add`/`up`/`forget` work and the USB log shows `[link] flash
      write` under ~100 ms; `sync --wait` ends in `DONE`; `test --compare-clock` ends in `synced` with a clock
      difference of a second or two; `diag` after a wrong password (add a network with a wrong one) says
      `wrong password?`; `portal --yes` opens `TimeSync-Setup` and the ESP32
      restarts when it closes.
- [ ] (c) `update` with the image of the running version (it asks "reinstall?") ends in `updated` with the USB log
      showing `[ota] the link works: new firmware … confirmed`; then once more with the link wires pulled right
      after the restart: after 5 minutes the log shows the rollback and `hello` reports the previous version.
- [ ] (c) With the link wires **unplugged** the NMEA output on GPIO21 in (b) is unchanged (run (b) again).
- [ ] (d) *(optional)* The TimeSync tool in the simulator shows the same status and list.
- [ ] (e) The radio clock moves 30 s with `send_nmea.py`.
- [ ] *(if you fit the diode)* Before the heat-shrink goes on: the diode test of
      [electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed) reads ~0.15–0.45 V one way, OL
      the other.
- [ ] *(if the ESP32 can be unpowered with the radio on)* Later, in the radio: with the ESP32's supply off and the
      port in LUA mode, connecting the radio's TX moves the ESP32's 3V3 by less than ~50 mV
      ([electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed)).
