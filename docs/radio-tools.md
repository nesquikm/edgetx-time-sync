# The radio tools

Lua scripts on the radio's SD card talk to the ESP32 over the port in **LUA** mode (the "Lua link",
[lua-link.md](lua-link.md)). They need the ESP32 wired with both signal wires ([install.md](install.md#3-the-wiring))
and an NMEA build of the firmware (the CRSF builds have no link).

## Install the scripts

Unzip a release's `TimeSync-lua-<version>.zip` onto the **root** of the SD card, or copy `radio/SCRIPTS/` from the
repository there. Replace older files when asked. If the tool still looks like the old one afterwards, delete the `*.luac`
files in `/SCRIPTS/TOOLS/TimeSync/` and `/SCRIPTS/FUNCTIONS/tsync.luac`: EdgeTX keeps compiled copies of the scripts and
makes new ones by itself. Delete them too when you go back to an older version, or when the scripts on the card were
copied from the repository.

| On the SD card | What it is |
|---|---|
| `/SCRIPTS/TOOLS/TimeSync/main.lua` | The tool's entry (*TimeSync* in the tools list): it loads `color.lua` on a colour radio (where the `lvgl` module exists), `mono.lua` on a monochrome one |
| `/SCRIPTS/TOOLS/TimeSync/` `color.lua`, `link.lua`, `selftest.lua`, `update.lua`, and an empty `update/` folder | The colour-screen tool |
| `/SCRIPTS/TOOLS/TimeSync/` `mono.lua`, `monostat.lua`, `monoclk.lua`, `monochk.lua`, `mononet.lua`, `monolate.lua`, `monohelp.lua` | The monochrome-screen tool (one page file loaded at a time) |
| `/SCRIPTS/FUNCTIONS/tsync.lua` | The background clock of the [LUA-only route](lua-only-route.md) (a Global Function) |

Both tools are one folder, so one zip serves every radio; a radio ignores the other tool's files. Open the tool from
**SYS → Apps** (EdgeTX 2.12 colour; **Tools** in 3.x), or the *Tools* page of a monochrome radio (SYS, then page to
*Tools*). Set the port the ESP32 is wired to to **LUA** first. On a one-connector install using the GPS port route
that port is normally in **GPS** mode: switch it to LUA, use the tool, and switch it back. On the LUA-only route it
stays in LUA mode. Only one port can be in LUA mode.

## The colour tool

For colour radios with EdgeTX 2.12.6 or later (it uses the LVGL tool API). ✅ Run on a radio (TX16S MK3, EdgeTX
2.12.6, 2026-12-14), installed from a release's Lua zip: it connects, and its Test page reads the radio's time zone
and compares the clocks. 🟡 Not tried there yet: *Set the clock now*, the marks on *What to check*, and the
firmware update.

It fits every colour screen size (800×480, 480×272, 480×320, 320×480 and 320×240: the Lua tests build every page at
each size and check that nothing overflows, ✅ simulated), and it reads from the radio's saved settings which port is
in GPS mode and which in LUA mode, so its checks and hints name your ports. With a LUA port and **no** GPS port it
takes you for the [LUA-only route](lua-only-route.md) and checks that route's settings instead (below).

- **Buttons**: every button on the first page has a line that says what it does, and whether it switches Wi-Fi on
  (then: not in flight). *Wipe* is the last one: it erases settings on the ESP32 only, and asks first.
- **Status**: the ESP32's firmware version, synced or not, the ESP32's UTC time and the last sync, the network in use (and whether it came from
  `secrets.h` or the portal) with its signal, the NTP server that answered, Wi-Fi on/off, the portal-password state.
  If the ESP32 gave up but a [late retry](wifi-setup.md#late-retry) is on, it says so, with the interval.
- **Sync now**: opens a sync window at once, as at power-up. The ESP32 can't answer while the attempt starts (about
  3-8 s, at most ~11 s: Wi-Fi on and its scan): meanwhile the page says *Sync attempt starting...* and keeps asking.
  The same after the first network is added to an empty list (or any list change after the ESP32 gave up), which
  starts a sync at once.
- **Test**: syncs now and narrates it: scanning, joining *network* (its place in your priority list, its signal),
  waiting for NTP, then *synced*, or *failed* with the reason and what to do (none of your networks heard, the
  network refused the login: wrong password?, the login didn't finish in time: weak signal or a wrong password?, no
  NTP answer, ...). Then it compares the clocks: the radio's clock is
  local time, so the tool reads your *Time zone* (plus *Adjust RTC* and the port modes) from the radio's saved
  settings (`/RADIO/radio.yml`; EdgeTX 2.12 has no Lua call for it) and shows the difference in seconds (±2 s). Up to
  20 s is fine: EdgeTX leaves its clock alone. More, and EdgeTX corrects it at its next once-a-minute check from the
  GPS port (to prove it on purpose, set the radio's time a minute or more wrong first). With two connectors the GPS
  port keeps running while the tool is open, and the tool watches for that correction for about two minutes. With
  one connector the port is in LUA mode while the tool runs, so the correction comes after you switch it back to GPS.
- **No answer**: a request that goes unanswered is "busy", not "gone", for 15 s (spec
  [§5](lua-link.md#when-the-esp32-cant-answer): a sync attempt's start, the boot): the tool says *No reply yet* and
  asks again; only after **15 s without any reply** does it say *No answer from the ESP32* and show the hints. The
  15 s count from the first request that went unanswered, not from the last reply (time spent on a page that asks
  nothing isn't silence). A change (*Up*, *Down*, *Forget*, *Save* ...) is not sent twice: within those 15 s it says
  *No reply yet: the ESP32 is busy ... and may still do it*; check the list before trying again.
- **What to check**: a short checklist for when the ESP32 doesn't answer (it opens by itself the first time HELLO
  gets no reply for 15 s): the
  port modes, *Port power*, the wiring, an NMEA (not CRSF/NOLINK) build, the bench test. With a port in GPS mode and
  none in LUA mode it says to switch **that** port to LUA for the tool and back to GPS afterwards (one connector), and
  only as the alternative a second connector's port; with GPS on one AUX port and LUA on the other it shows the
  two-connector wiring. Settings a script can see are marked (from the saved settings; on EdgeTX 3.0 also which port
  is in LUA mode). The tool keeps asking meanwhile and says when it finds the ESP32.
- **The LUA-only route** (a port in LUA mode, none in GPS mode): the Test page reads the ESP32's time with `TIME` and
  says whether EdgeTX will correct the radio's clock (more than 20 s off) when `tsync` next sends it (every 65 s
  until the clock is right, then hourly, and at every power-on or model change; an ESP32 without the time is asked
  every 20 s, or hourly once it gave up with no late retry due); it doesn't
  watch a GPS port. If the clock is off, **Set the clock now** asks `TIME` again and hands that fresh value to EdgeTX
  exactly as `tsync.lua` would (the same *Date* sensor, date then time), then reads the clock 1.5 s later and says
  whether EdgeTX took it. That is safe while the tool is open: `tsync.lua` is paused then, and EdgeTX applies its
  own rules either way (more than 20 s off, once a minute, never in its first minute, not at 00:00 or 23:59 UTC); if
  its once-a-minute window is used up the tool says so: try again a minute later. The Test page warns, and *What to
  check* marks: *Adjust RTC*, a Global Function running `tsync` (from the saved settings' `customFn`: switch ON,
  enabled), and the *Date* sensor in the current model (`model.getSensor`). On EdgeTX 3.0 (`model.setSensor`) *What
  to check* has a **Create the Date sensor** button; on 2.12 it says how to discover or add it. `tsync` asks with
  `TIME`, which v0.1.0 lacks: with such a firmware the Test page says to update it instead of promising a
  correction. These checks are errors (red) only on a radio **without** GPS mode, where the LUA-only route is the
  only one. On a radio that also has GPS mode (`getTxGPS()` is not nil there, e.g. the TX16S MK3), a LUA port without
  a GPS port is most likely the recommended one-connector GPS port route, its port switched to LUA for the tool. So
  the Test page then leads, in the normal colour, with *set that port back to GPS after this tool: nothing else is
  needed*, and shows a missing Global Function or *Date* sensor in grey, as *only needed for the LUA-only route
  (radios without GPS mode, or if you chose it)*; *What to check* says the same first and leaves those two items
  unmarked (not ✗). *Adjust RTC* OFF stays a warning on every route: EdgeTX takes no time from the GPS port without
  it either. The monochrome tool's *Setup check* agrees (`--` instead of `!!` for those two, after a line on the
  one-connector route), and its *Test clock* names both routes.
- **Networks**: the whole priority list. `secrets.h` entries are shown greyed (read-only); portal entries have *Up*,
  *Down* and *Forget*. *Add from scan* (the ESP32 scans, you pick a name, type its password) or *Add by name*.
  *Add from scan* asks again when the scan's start goes unanswered (a repeat gets the same "running"), waits up to
  15 s while Wi-Fi is busy with a sync (*Wi-Fi is busy: waiting to scan*), and gives up 15 s after the scan started.
  Unlike the portal, a network added here is **not test-joined** first (it may be out of range): it is just stored,
  and tried at the next sync.
- **Portal password**: set (typed twice) or clear. ⚠️ After a clear, the next portal is an **open first setup**.
- **Late retry** (off by default): what the ESP32 does when the sync after power-up gave up. On, it tries once more
  every few minutes until it has the time. A switch, the interval (5 to 240 minutes) and the hard cap (Wi-Fi off after
  30 to 150 seconds), then **Save**: nothing changes before that, and it counts at once, without a restart. The lists
  offer common values; one between them, set in the portal, is shown and kept until you pick another. ⚠️ A retry can
  switch Wi-Fi on in flight; a small telemetry loss is possible. A firmware without it: the page says to update it.
  Details: [wifi-setup.md](wifi-setup.md#late-retry). 🟡 Not yet tried on a radio.
- **Open setup portal**, and **Wipe** (portal list and portal password, and the late retry back to its default, as the
  BOOT 10 s reset), each with a confirmation. The Portal button replaces the power-toggle trick: the wire counts as physical access.
- **Update firmware**: installs a `firmware-<env>.bin` from the SD card ([below](#updating-the-firmware-from-the-radio)).

⚠️ EdgeTX has no password field: **what you type is visible on the radio's screen** (the tool says so). Passwords
travel the wire as hex and are never sent back, shown in a list or written to the log. EdgeTX drops trailing spaces
and its keyboard has no `^`, `` ` ``, `|` or `~`: set such passwords in the portal.

**SCAN and Sync now switch Wi-Fi on** (at the same capped power, for a few seconds): only when you ask, so don't
press them in flight. The *Late retry*, if you switch it on, does it by itself, possibly in flight. While the setup portal runs, the tool says the portal is open until the ESP32 restarts.

The tool wants whole replies: before its first request it sends `RXWIN 0`, and again after a request whose time ran
out on a reply cut short (the first piece of a paced reply), so a reply window left by a monochrome tool or a bench
client (`lua_link.py --rxwin`) within the last 90 s can't break it. A firmware without `RXWIN` (v0.1.0) answers
`ER UNKNOWN`, the portal `ER PORTAL`: both are ignored.

## The monochrome tool

For monochrome radios (128×64 and 212×64 screens), EdgeTX 2.12. 🟡 Simulated only (test/lua/test_mono.lua: both screen
widths, a 32-byte receive ring, a fake ESP32 that paces its replies); not yet run on a radio. A menu (*ENTER* opens,
*RTN/EXIT* goes back, the wheel or +/- keys move) with:
- **Status**: firmware, synced or not, the ESP32's UTC, the last sync, the sync state, the network with its signal,
  the NTP server, Wi-Fi on/off; the late retry's interval if the ESP32 gave up and one is on. Read again every 2 s.
- **Test clock**: the ESP32's UTC (`TIME`) against the radio's clock (local time minus your *Time zone*, read from
  `/RADIO/radio.yml`), the difference, and whether EdgeTX will correct it (more than 20 s). *ENTER* sets the clock
  now, as on the colour tool, and says whether EdgeTX took it.
- **Sync now**: starts a sync and follows it (joining Wi-Fi, NTP, synced or failed). The ESP32 doesn't answer for
  about 3-8 s (at most ~11 s) while the attempt starts; the page says so and keeps waiting: one `STATUS` (and one
  copy of it) and no `SYNC` sent again meanwhile, so nothing piles up that the 31-byte buffer would lose afterwards.
  It gives up only after 15 s without any reply.
- **Networks**: the priority list (`*` = from `secrets.h`, fixed). *ENTER* on a portal entry: **Up**, **Down**,
  **Forget** (asks first), **Back**.
- **Setup portal**: opens the phone setup portal (asks first).
- **Setup check**: what the [LUA-only route](lua-only-route.md) needs: a port in LUA mode, *Adjust RTC*, the Global
  Function running `tsync` (and the radio's Global Functions not turned off), the *Date* sensor in this model
  (*ENTER* creates it on EdgeTX 3.0).
- **Late retry** (off by default): *ENTER* switches it on or off, or takes the next interval or hard cap; then *Save*.
  The same settings and the same warning as on the colour tool: a retry can switch Wi-Fi on in flight.
- **Help**: what each of these entries does. It is the last entry, below the screen's edge: scroll down (the menu's
  title counts the entries, `1/8`).

It has **no text entry** (the monochrome Lua text input, `popupInput`, is compiled out: `ENABLE_LUA_POPUP_INPUT` is
never defined, `lua/api_general.cpp:1862` @v2.12.6 ✅): add networks in the phone [setup portal](wifi-setup.md). It has
no firmware update either: an update is a ~935 KB transfer in 156-byte base64 chunks with a sender that paces itself
by the radio's FIFO and recovers from gaps (`update.lua`), a lot of code for a radio whose Lua heap is tens of KB. On a monochrome radio, update the ESP32 over USB
([firmware.md](firmware.md#download-a-release)), unplugged from the radio first.

**Memory.** A monochrome radio compiles each `.lua` itself into a small Lua heap, so the tool is a core (`mono.lua`:
the link, the menu, drawing) plus one page file at a time, loaded when a page opens and dropped when you go back to
the menu. On the host (Lua 5.3 with EdgeTX's 32-bit numbers, but 64-bit pointers, so above the radio's real need) the
launcher, the core and one page keep 34-38 KB from source (26-28 KB from stripped bytecode); compiling a page peaks at
up to 47 KB. ❓ Not measured on a radio.

Monochrome radios read the port through a 32-byte buffer, so the firmware sends them short replies
([electrical.md §1.10](electrical.md#110-monochrome-radios-the-32-byte-receive-buffer)). While any tool is open, the
LUA-only route's background script pauses.

The monochrome tool asks for them: `RXWIN 24` before its first request and again after a timeout that brought bytes
but no reply (the ESP32 may have restarted meanwhile and send whole replies again), then it puts each longer reply
together from 24-byte pieces with `+<offset>` ([lua-link.md §3.1](lua-link.md)), asking once for each piece. A
silence is a hold-up, not a lost line: it sends the request once more (never `SYNC`), no second `+` for the same
piece, and says *No answer* only after 15 s without any reply (a piece still missing 12 s after its `+` won't come:
then `RXWIN 24` and the request again). Replies that keep arriving damaged (a reply's start, never a whole one,
after 3 tries; the copy sent into a silence doesn't count) end in *Garbled reply*, not *No answer*: the ESP32 does
answer (since 0.2.0). After 80 s without a request it sends `RXWIN 24` again first (the ESP32
resets the window when its pin goes back to NMEA after 90 s). It empties the port before each request. A firmware without `RXWIN` answers
`ER UNKNOWN`: the tool asks you to update the firmware over USB. `RXWIN` and `TIME` came in the same firmware change,
so v0.1.0 has neither: there *Test clock* says to update too, and the LUA-only route can't work until you do.

## Updating the firmware from the radio

With the Lua link wired, the colour tool can install a new firmware from the SD card: no USB, no opening the radio.
🟡 Bench-tested on an ESP32-C3 (the radio's real Lua against a real ESP32), not yet in a radio.

1. Get **`firmware-<env>.bin`** for your board: `firmware-xiao_esp32c3.bin` or `firmware-supermini_esp32c3.bin`,
   from a [release](firmware.md#download-a-release) (recommended), the GitHub Actions run of the commit you want
   (artifact *firmware*), or build it with `tools/merge_bin.sh <env>` (it writes it next to `merged-<env>.bin`, with
   the same secrets refusals). **Not** `merged-*.bin` or `update-*.bin`: those are for USB.
2. Copy it to the SD card into **`/SCRIPTS/TOOLS/TimeSync/update/`** (create the folder; not `/FIRMWARE`, which is
   the radio's own). Update the radio's scripts from the same release or commit too.
3. *SYS → Apps → TimeSync → **Update firmware***. The tool lists the files there with what they are; a file for the
   other board, a CRSF build, a merged image, an `update-*.bin` or a damaged header is greyed out with the reason.
   Pick one: it shows the installed and the new version (the same version asks whether to reinstall) and the expected
   time.
4. Wait **about 4 minutes** (~935 KB at ~4.1 KB/s, 🟡 modelled on a colour radio): a bar, the speed and the time
   left. *Cancel* stops it at any point before the switch; the old firmware stays.
5. The ESP32 checks the image (the SHA-256 of what it received, the image's own checks), switches, restarts, and the
   tool shows **"Updated: old → new"**. **Keep the radio on and the tool open until then**: the new firmware is on
   trial until the tool talks to it (below).

What protects you:
- **Nothing changes until the whole image arrived and passed every check**: a cancel, a closed tool (the ESP32 drops
  the half-received image after 15 s), a lost line, a damaged file or power loss mid-transfer leave the old firmware
  running. A file for the wrong board (XIAO vs SuperMini) or variant (NMEA vs CRSF) is refused after its first
  352 bytes, before anything is written.
- **Rollback**: a newly installed firmware must prove that its Lua link works (the tool's first request after the
  restart does that). If it doesn't within 5 minutes (`TSYNC_UPDATE_TRIAL_S`), or the ESP32 is reset before that,
  the bootloader starts the previous firmware again: the tool says it was rolled back if that happens while it
  waits; otherwise the Update page says so later, with the old version running. So switching the radio off right
  after an update also brings the old firmware back: harmless, update again.
- A firmware whose link works but that is broken in some other way stays installed: recovery is USB flashing
  (`update-<env>.bin` at 0xe000, which keeps the settings), with the ESP32 taken out of the radio or its cable
  unplugged.
- During the update Wi-Fi is off (the tool waits until a running sync is over: up to 3 minutes of "Wi-Fi is busy",
  and a start that gets no reply at all is asked again for 15 s, as is the version check after the restart, whose
  first sync attempt silences the new firmware for a few seconds right after it answered). With two connectors the NMEA output
  on GPIO21 keeps going to the GPS port; a rare slow flash erase can make it re-lock (~10 s), never a wrong time.
- Firmware from before this feature (the first published one, which reports no version over USB) can't be updated
  this way: the tool says *"too old"*; flash it over USB once (`update-<env>.bin` at 0xe000 keeps its settings). The
  CRSF builds have no Lua link, so no updates from the radio either.

Protocol details: [lua-link.md §7](lua-link.md#7-firmware-update-over-the-link). From a computer (bench):
`tools/lua_link.py <port> update firmware-<env>.bin`.
