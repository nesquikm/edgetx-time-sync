# Bench test before installing (Flipper Zero)

Test everything on the desk first: the ESP32 on its own USB, and a **Flipper Zero** (stock firmware, *GPIO → USB-UART
Bridge*) or any **3.3 V** USB-UART adapter as the radio's stand-in. Flipper channel **"13,14"**: pin **13 = TX**,
pin **14 = RX**, GND on pins 8/11/18. Set the bridge's baud rate to a **fixed** value, never *Host*. Both
devices use 3.3 V logic: treat the Flipper's GPIO pins as 3.3 V only, inputs included.

> ⚠️ **Never connect** the Flipper's 3.3 V or 5 V pins, nor the radio connector's 5V, to anything in these setups.
> Signal wires and **one common GND** only. The ESP32 is powered by its own USB; the Flipper by its own USB.

<img src="photos/bench-flipper.jpg" width="640" alt="A Flipper Zero in USB-UART bridge mode at 115200 baud, wired to a XIAO ESP32-C3 on its own USB">

*The bench: the Flipper's USB-UART bridge on pins 13/14 (here at 115200 for the Lua link) plus GND on pin 18, and the
XIAO behind it on its own USB. Its 3.3 V and 5 V pins stay unconnected.*

One Flipper bridges **one UART at a time**: run (b) and (c) one after the other (re-wire, change the baud), or use a
second adapter for one of them.

**(a) USB log.** Plug the ESP32 into the computer and open its USB serial port at 115200 (e.g.
`pio device monitor`). Expected: `[tsync] mode NMEA, TX pin 21`, `[tsync] Lua link on UART0: RX 20, TX 6, 115200
baud`, the networks in priority order, the scan, then `[ntp] UTC <date time> via <server>, Wi-Fi off` (the NTP
server that answered; usually `time.cloudflare.com`, [how it asks](lua-link.md#5-firmware-behaviour)). If that
wasn't the first request's quick answer, an `[ntp] answered after N ms: …` line follows with each server, its address
if DNS gave one, and what it did, with when each request went out after the `connected` line (`answered (sent at
1333 ms)`, `asked, no answer (2 requests, sent at 0, 2000 ms)`, `no address (…)`); an `[ntp] timeout after 30 s: …`
line has the same list.
No passwords appear in it.
Don't time anything from the log's arrival times: the USB port is not a clock. The firmware writes it waiting
~2 ms at most, once, when nobody reads (the NMEA task writes nothing to it), and before 0.2.0 a line could even stick in the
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
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 retry                  # the late retry's settings
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 retry-set on --every 5 --cap 90   # and `retry-set off` afterwards
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 portal --yes           # then join TimeSync-Setup; close it
python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 update firmware-xiao_esp32c3.bin   # about 3 minutes; see below
python3 tools/lua_link.py --self-test                                         # no hardware: the shared vectors
```

`-v` prints every line on the wire (passwords replaced by `<hidden>`, also in lines an adapter echoes back; in a line
that doesn't parse every run of hex digits is masked). `raw` refuses `ADD`/`PPWSET` with a password: use `add` /
`ppw-set`, which ask for it. Watch the USB log meanwhile:
`[link] flash write: N ms` after each change (the longest is also in `status` as `flash`; tens of ms is normal,
over ~280 ms would make the radio's GPS port re-lock).

**The USB port closed, the board still on the computer.** Until 0.2.0 the ESP32 could stop for good in this state
(link, sync and portal; v0.1.0 has the same mechanism): once ~256 bytes of USB log piled up with nobody reading, the
next line waited forever. Since 0.2.0 the TX ring is 2 KB (it was 256 B), so filling it takes a few syncs. With (c)
wired, all three must still answer:
1. Open the USB log, then close it (quit the monitor; leave the cable in). Wait **100 s** (past the link pin's 90 s
   hold, whose switch-back line is logged into the closed port), then `lua_link.py … hello`: `OK 1 …` at once.
2. Port still closed: `lua_link.py … sync --wait` **six times** in a row (a sync logs ~400 B; six fill the 2 KB
   ring): each ends with the sync done, rc 0, and `hello` still answers afterwards.
3. Unplug the ESP32 and plug it back in with **no terminal open** (a plain power-up, no port-open reset), wait
   60 s, run `sync --wait` three times (the boot logs ~1 KB), then `hello`: `OK 1 …`.

Then open the USB log again: new lines come (those written while it was closed are lost, oldest first). A board that
stops answering here has the old firmware: opening its port resets it.

**Long lines with the port open.** With the USB log open, every line must come whole, the boot's burst and the
`[ntp] answered after …` lines too (several hundred bytes with their `sent at …` lists): no line that starts in
the middle or runs into the next. A cut line means the TX ring is too small for the 1 ms TX timeout (`setup()` in
`src/main.cpp`: a write that finds the ring full gives up after one pass, reading host or not).

**(d) The radio tool without a radio: EdgeTX Companion's simulator.** Companion's colour-radio simulators (e.g. the
**TX16S MK3**, 800×480) run Lua tools with real serial ports: the **Tools → Serial Ports** menu maps the simulated
AUX1/AUX2 to host serial devices (✅ EdgeTX source: `companion/src/simulation/hostserialconnector.cpp`, `simulatormainwindow.ui`;
`targets/simu/opentxsimulator.cpp` installs the host driver on both AUX ports). The standalone SDL simulator has
only a null serial driver: use Companion's. Copy `radio/SCRIPTS/` into the simulator's SD folder (profile *SD
Structure path*), set a port (e.g. **AUX2**) to **LUA** in the simulated *SYS → Hardware*, map that port to the
adapter wired as in (c), and open *SYS → Apps → TimeSync*. (🟡 Not tried yet; `serialSetPower` doesn't exist in the
simulator, and the tool doesn't use it.) The simulator does **not** reproduce a monochrome radio's 32-byte receive
buffer (🟡): test monochrome radios on hardware.

The silences of [lua-link.md §5](lua-link.md#when-the-esp32-cant-answer) to see once there (or on the radio), since
the tools changed on 2026-12-13 (🟡 simulated only, `test/lua/test_color.lua` §15 and `test_mono.lua`):
- *Sync now* on the Status page: *Sync attempt starting...* for a few seconds, never *No answer*, and the status
  comes back by itself; *What to check* doesn't open.
- Add a network to an **empty** list (a build without `secrets.h` networks, every portal entry forgotten): the same
  text while the sync it starts begins.
- *Add from scan* right after *Sync now*: *Wi-Fi is busy: waiting to scan*, then the scan; never *No answer*.
- `lua_link.py --rxwin 24 <port> status` (a 24-byte reply window), then open the tool within 90 s: it reads whole
  replies (it sends `RXWIN 0` before `HELLO`) and shows the status at once.
- The ESP32's link wires pulled: *No reply yet* first, *No answer from the ESP32* (and *What to check*) only 15 s
  later.
- A minute on the Networks page without touching anything, then *Up* or *Add from scan* while the window's next
  attempt starts (a failing window: every network out of range, an attempt every 30 s): *No reply yet* (for *Up*:
  *... may still do it*), never *No answer* at once (2026-12-13).
- Monochrome: 90 s or more in the menu, then *Networks*: the USB log shows `RXWIN 24` before the first `NET`, and
  the list reads without a garbled reply (the window went back to 0 with the pin's return to NMEA).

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

**(f) The radio's own Lua against the real ESP32, without a radio.** (d) needs Companion and clicks; these two
bridges run the tool's **real** code unattended against the ESP32 wired as in (c) (any 3.3 V USB-UART adapter, or
the Flipper bridge at a **fixed 115200**), and model what the radio's serial hardware does, in real time:
`getTime()` follows the wall clock, `run()` comes every 50 ms (the colour GUI's pace), what the script writes goes
through EdgeTX's 512-byte LUA-port transmit FIFO (511 usable; overflow is **dropped and counted**) drained at 115200
baud, and what arrives lands in the radio's receive ring (512 bytes on colour radios, 32 on monochrome ones; a lap
over unread bytes is counted). Every update scenario fails if a byte was dropped or the ring overran once the
tool had drained it at start (before that, auto mode's NMEA junk laps it, as on a radio: harmless).

- **Host Lua** (`tools/lua_bench.py`, [`test/hw/`](../test/hw)): a Lua 5.3 built like EdgeTX's (`-DLUA_32BITS`) runs
  `link.lua` and `update.lua` exactly as `color.lua` does (`test/hw/lbench.lua`: drain, `HELLO`, `UINFO`, the file
  list, the transfer one `step()` per `run()`, then `HELLO`/`UINFO` again), with the EdgeTX API from
  `test/hw/edgetx_shim.lua` and the files of a scratch "SD card". Each scenario is a fresh run of the tool and ends
  in `PASS`/`FAIL` from the tool's own result plus a follow-up `HELLO`/`UINFO`:

  ```sh
  LUA=/path/to/lua-5.3-LUA_32BITS python3 tools/lua_bench.py run /dev/cu.usbserial-XXXX \
      --image firmware-xiao_esp32c3.bin --old-image firmware-xiao_esp32c3-previous.bin
  # one scenario at a time: --scenario normal (cancel, cut-short, cut-long, flip, trunc, wrong-board,
  # wrong-board-esp, downgrade, upgrade, no-confirm); WORK=/tmp/lua-bench keeps the scratch SD card
  ```

  `--old-image` must itself be a build with the update session and the trial (v0.1.0 or later, same board and
  variant), or `downgrade` leaves an ESP32 only USB can update. Both bridges take the port exclusively (an
  advisory lock plus `TIOCEXCL`): close `lua_link.py`, terminals and the simulator first. They send nothing but
  what the Lua writes: no `WIPE`, no esptool (opening the port raises DTR/RTS as any terminal does: wire
  only TX, RX and GND to the link, never an adapter's auto-reset lines).
  `normal`/`upgrade` install `--image`, `downgrade` `--old-image` (default: `--image` again, a reinstall);
  `cancel` presses *Cancel* at 30 %; `cut-short`/`cut-long` stop relaying bytes both ways at 40 % for 3 s (the
  transfer recovers) / 20 s (it gives up after 5 restarts; the ESP32 ends its session itself); `flip`/`trunc`
  damage the file on the SD (`ER HASH` at `UEND`); `wrong-board` is refused by the tool before anything is sent,
  `wrong-board-esp` sends it anyway (a driver override the tool doesn't have) to see the ESP32's own `ER IMAGE
  BOARD`; `no-confirm` leaves the tool the moment `UAPPLY` is answered, sends nothing for 310 s and expects the
  ESP32 to have **rolled back** by itself (`UINFO` boot `RB`, the version from before). An install on the
  untouched line must need no restart of the data pipeline (`restarts 0`): restarts there mean lines lost to
  pacing, which they would otherwise hide at a lower rate. A full-size image takes
  ~4 minutes per install, so all eleven take about 45 minutes; the run ends on `--image`'s version. Watch the USB
  log meanwhile: `[ota] receiving`, `[link] flash write: N ms (update, ...)`, `[ota] the link works: new firmware …
  confirmed`, and for `no-confirm` `[ota] rolling back to the previous firmware`.

  Both bridges report the **data phase** from `UBEGIN`'s answer (`t_data_start_ms`) to the last chunk, and the wait
  before it apart (`after N s waiting for UBEGIN` / `begin phase N s`: `ER BUSY` while a sync runs, a start that got
  no reply), so the B/s is the transfer's own rate and can be held against the tool's progress display. Before
  2026-12-13 it counted from `t_start_ms` (the transfer made), and a 2026-12-13 bench run's `upgrade` printed 4182 B/s for a data
  phase that ran at ~4423 B/s after 12.4 s of `ER BUSY`. `line_bytes` (the bridges print *line bytes*; *bytes
  written* before) is what went on the wire, UDATA lines and all, not what was written to flash. Every change of the
  tool's note is logged (`note: ...`, counted in `notes`): the first `BUSY` retry, a `UBEGIN` that got no reply. A
  run of `BUSY` retries keeps the same note, so it logs once; `ubegins` counts every `UBEGIN` sent (1 when the first
  was answered; *sent N times* / *UBEGIN sent N* in the bridges' output). `run --emu --busy-s 8` has the emulator
  answer `ER BUSY` for its first 8 s, to see that path without a real sync (2026-12-13: before, the
  bench said each retry showed up as a `note:` line; it showed one).
- **The tool's screens** (`tools/lua_bench.py screens`, `test/hw/screen_mock.lua`): the REAL tool, `main.lua`
  loading `color.lua` (with an `lvgl` mock: the page tree, its function params re-read after every `run()`, a
  confirm or menu pausing `run()` as in EdgeTX) or `mono.lua` and its pages (an `lcd` mock, the `EVT_VIRTUAL_*`
  keys, a **32-byte** receive ring: 31 usable, `RXWIN 24` and `+` pieces), headless against the serial device.
  Each scenario presses buttons or keys from a script and prints the text the screen shows over time (the whole
  screen when its title changes, then the lines that came `+` and went `-`), and fails if a step's text did not
  show in time, a text it needs never showed, or a text it must never show did (`No answer from the ESP32`,
  `stopped answering`):

  ```sh
  LUA=/path/to/lua-5.3-LUA_32BITS python3 tools/lua_bench.py screens /dev/cu.usbserial-XXXX --wire wire.log
  # one at a time: --screen status (sync, nets, scan, test, test-one, late, mono-status, mono-sync, mono-clock, mono-late)
  python3 tools/lua_bench.py screens --emu --scan-ms 7800 --join-hold-ms 380   # the bench's longest silence
  ```

  `--wire LOG` appends every byte the tool's side read (`<`) and wrote (`>`) to LOG, with the computer's clock
  (seconds since 1970, so it lines up with a timestamped USB log) and a `# scenario <name>` line before each run:
  what tells two replies in one burst from one damaged reply (one such case on 2026-12-13 had none, and stayed unexplained).

  `status` (idle: the rows fill in), `sync` (*Sync now*: *Sync attempt starting…* shows during the 7-8 s silence,
  then *joining Wi-Fi*, then *done* within 45 s of it; never *No answer*), `nets` (the saved list: *Networks (tried top first)* and an
  entry `1. …`), `scan` (*Add from scan*: `SCAN` runs, the list comes, *Choose a network* picks the second one into
  *Add a network*, its name filled in as *Network: …*, never the typed-name field; nothing is saved), `test` (the Test page through a whole sync), `mono-status` (Status, waiting
  up to 53 s for *Sync: done*: opened right after the port-open boot it reads `STATUS` through the boot's sync
  attempt), `mono-sync` (*doesn't answer while it scans*, then *Synced.*), `mono-clock` (*Test clock*), and `late` and
  `mono-late` (the *Late retry* page reads the settings and saves them unchanged; they need a firmware with it). The mono
  scenarios also fail on *Garbled reply*. `sync`, `test` and `mono-sync` each start a sync on the ESP32 (Wi-Fi on
  for ~10 s); nothing else changes it. Every scenario's steps and texts hold on any ESP32 with a saved network in
  range; with `--emu` they also check the emulator's own names (`1. home`, the scan's `neighbour-5G`, *Network:
  cafe*). Before 0.2.0, `nets` and `scan` wanted those names on a device too, so they could
  pass only on the emulator, and `mono-status` and `sync` gave *done* ~15 s, so a sync whose NTP took longer failed
  them. The waits now come from the firmware's limits (a join up to 10 s, NTP up to 30 s, a `STATUS` poll, plus the
  scan for `mono-status`; `tools/lua_bench.py`), so they fail only on an attempt that failed.
  `--emu` gives the emulator two saved networks (`home`, `cafe`) and its sync model: a sync attempt blocks its loop
  for `--scan-ms` (7000) + `--join-hold-ms` (350) while bytes queue, `SCAN` takes `--link-scan-ms` (7000) and finds
  six networks.
- **EdgeTX's own Lua** (`test/edgetx/bridge.sh`, `test/edgetx/bridge_serial.cpp`): the scripts inside EdgeTX
  v2.12.6's test build, over EdgeTX's real Lua serial path (`serialInit(SP_AUX1, UART_MODE_LUA)`), with a driver
  for the AUX UART that forwards to the serial device. Needs the EdgeTX tree and builds of `test/edgetx/run.sh`
  (same `WORK`; run that once first). `tsync` runs `tsync.lua` as a Global Function (the X10 and the Boxer build)
  until EdgeTX's RTC holds the ESP32's `TIME` plus the time zone (`TSYNC_TZ`, hours, default 2; the ESP32 must
  have synced: `lua_link.py … status`); `update` installs a file from the simulated SD card with `update.lua` in a
  Lua state made the way EdgeTX makes one for a tool (X10 build only: there is no update on monochrome radios):

  ```sh
  test/edgetx/bridge.sh /dev/cu.usbserial-XXXX tsync
  test/edgetx/bridge.sh /dev/cu.usbserial-XXXX update firmware-xiao_esp32c3.bin   # TSYNC_SHOW_LINES=1: every frame
  ```

No ESP32 at hand: `python3 tools/lua_bench.py emu` builds and starts `test/hw/esp32_emu.cpp` (the firmware's own
link handler and update session from `lib/tsync_core`, with a model of the board's UART, auto mode, flash-write
stalls with its 128-byte receive FIFO, restart, trial and rollback; a 20 s trial instead of 300 s) and prints the
pseudo-terminal to use as the port; `python3 tools/lua_bench.py run --emu` runs every scenario against it with
synthetic images. Its sync model (`--nets home --boot-sync 1`: an attempt at every boot, blocking the loop for
`--scan-ms` + `--join-hold-ms`) shows the trial boot's hold (§7.4 of [lua-link.md](lua-link.md)): `run --emu
--scenario normal --nets home --boot-sync 1 --boot-ms 300` logs `[ota] … confirmed (Wi-Fi off)` before `[wifi]
attempt 1/2`, and `--hold 0` (the firmware before 0.2.0) the confirmation during the attempt. (On Linux the ports are `/dev/ttyUSB0`, `/dev/ttyACM0` and so on.)

What the bridges do **not** reproduce: the radio's CPU (a `run()` of the transfer takes ~0.2 ms, at most
~1.5 ms, in the EdgeTX debug build on a computer; on an STM32 it is slower, and a GUI loop slower than 50 ms slows
the transfer, §7.5 of [lua-link.md](lua-link.md)), the SD card's read speed, EdgeTX's Lua memory limit and
instruction-count preemption (the host Lua has neither; the EdgeTX bridge runs the tool's state without the GUI
and its modal windows), the actual DMA and UART interrupt timing (the TX FIFO is drained in ~1 ms steps), and the
radio's own pin levels: the adapter stands in for the radio's TX/RX. Nor what a radio's 115200 port makes of the
NMEA that auto mode sends at 9600 before the first request: the Flipper drops those framing-error bytes, an STM32
may deliver them (§1.1 of [lua-link.md](lua-link.md#11-auto-mode-nmea-on-the-links-tx-pin-until-a-link-client-talks);
only `test/lua` models them). A USB-UART adapter adds latency the radio
doesn't have (an FTDI chip's latency timer is 16 ms by default; the Flipper's USB bridge a few ms): it can make a
bench run slower. A pass here proves the Lua against the firmware over a real serial line;
the radio itself still has to show the same in (d) or on the bench with the radio.

**(g) PASS list.** Install only when all of these hold:

- [ ] (a) USB log: `[ntp] UTC … via <server>, Wi-Fi off` with the right UTC time, normally within a second or two
      of `asking NTP` (no `[ntp] answered after` line); no password in the log.
- [ ] (b) `check_nmea.py` exits 0: status V first, then A with the computer's UTC (±5 s), no gap over 200 ms.
- [ ] (c) `lua_link.py` `hello` shows the firmware version; `status` shows `synced`; `list` matches the USB log's
      priority list; `scan` finds your networks; `add`/`up`/`forget` work and the USB log shows `[link] flash
      write` under ~100 ms; `sync --wait` ends in `DONE`; `test --compare-clock` ends in `synced` with a clock
      difference of a second or two; `diag` after a wrong password (add a network with a wrong one) says
      `wrong password?` (driver reason 202) or *didn't finish the login in time (weak signal, or a wrong password)*
      (reason 15 or 204: a weak signal ends that way too); `portal --yes` opens `TimeSync-Setup` and the ESP32
      restarts when it closes.
- [ ] (c) `update` with the image of the running version (it asks "reinstall?") ends in `updated` with the USB log
      showing `[ota] the link works: new firmware … confirmed`; then once more with the link wires pulled right
      after the restart: after 5 minutes the log shows the rollback and `hello` reports the previous version.
- [ ] (c) *(if you want the late retry; 🟡 not run on hardware yet)* With every known network out of reach,
      `retry-set on --every 5`: the USB log shows `[wifi] late retry: on (every 5 min, 90 s at most)`. Power-cycle:
      `retry` shows the same settings, and once the power-up attempts have failed the log shows `[wifi] giving up for
      now, late retry in 5 min`, then about 5 minutes later `[wifi] attempt 1/1 (late retry)`; with a network back in
      reach the next one syncs and no more follow. End with `retry-set off --every 30`.
- [ ] (c) With the link wires **unplugged** the NMEA output on GPIO21 in (b) is unchanged (run (b) again).
- [ ] (d) *(optional)* The TimeSync tool in the simulator shows the same status and list.
- [ ] (f) *(optional, before trusting a firmware update from the radio)* `lua_bench.py run` ends with every
      scenario `PASS`, and `bridge.sh … tsync` (both builds) and `bridge.sh … update` pass.
- [ ] (e) The radio clock moves 30 s with `send_nmea.py`.
- [ ] *(if you fit the diode)* Before the heat-shrink goes on: the diode test of
      [electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed) reads ~0.15–0.45 V one way, OL
      the other.
- [ ] *(if the ESP32 can be unpowered with the radio on)* Later, in the radio: with the ESP32's supply off and the
      port in LUA mode, connecting the radio's TX moves the ESP32's 3V3 by less than ~50 mV
      ([electrical.md §1.11](electrical.md#111-testing-the-diode-and-the-back-feed)).
