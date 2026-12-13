# The radio tools

Lua scripts on the radio's SD card talk to the ESP32 over the port in **LUA** mode (the "Lua link",
[lua-link.md](lua-link.md)). They need the ESP32 wired with both signal wires ([install.md](install.md#3-the-wiring))
and an NMEA build of the firmware (the CRSF builds have no link).

## Install the scripts

Unzip a release's `TimeSync-lua-<version>.zip` onto the **root** of the SD card, or copy `radio/SCRIPTS/` from the
repository there. Replace older files when asked.

<!-- PENDING: monochrome tool; LUA-only route (background Lua script) -->
| On the SD card | What it is |
|---|---|
| `/SCRIPTS/TOOLS/TimeSync/` (`main.lua`, `link.lua`, `selftest.lua`, `update.lua`, and an empty `update/` folder) | The colour-screen tool |
| the monochrome tool, also under `/SCRIPTS/TOOLS/` | The monochrome-screen tool |
| `/SCRIPTS/FUNCTIONS/<script>.lua` | The background script of the [LUA-only route](lua-only-route.md) |

Open a tool from **SYS → Apps** (EdgeTX 2.12; **Tools** in 3.x), or the tools page of a monochrome radio. Set the
port the ESP32 is wired to to **LUA** first. On a one-connector install that port is normally in **GPS** mode: switch
it to LUA, use the tool, and switch it back. Only one port can be in LUA mode.

## The colour tool

For colour radios with EdgeTX 2.12.6 or later (it uses the LVGL tool API).

<!-- PENDING: monochrome tool and colour-tool layout for every colour screen -->
It fits every colour screen size, and it reads from the radio's saved settings which port is in GPS mode and which in
LUA mode, so its checks and hints name your ports.

<!-- PENDING: firmware auto mode (one-connector installs: the Test bullet below) -->
- **Status**: synced or not, the ESP32's UTC time and the last sync, the network in use (and whether it came from
  `secrets.h` or the portal) with its signal, the NTP server that answered, Wi-Fi on/off, the portal-password state.
- **Sync now**: opens a sync window at once, as at power-up.
- **Test**: syncs now and narrates it: scanning, joining *network* (its place in your priority list, its signal),
  waiting for NTP, then *synced*, or *failed* with the reason and what to do (none of your networks heard, the
  network refused the login: wrong password?, no NTP answer, ...). Then it compares the clocks: the radio's clock is
  local time, so the tool reads your *Time zone* (plus *Adjust RTC* and the port modes) from the radio's saved
  settings (`/RADIO/radio.yml`; EdgeTX 2.12 has no Lua call for it) and shows the difference in seconds (±2 s). Up to
  20 s is fine: EdgeTX leaves its clock alone. More, and EdgeTX corrects it at its next once-a-minute check from the
  GPS port (to prove it on purpose, set the radio's time a minute or more wrong first). With two connectors the GPS
  port keeps running while the tool is open, and the tool watches for that correction for about two minutes. With
  one connector the port is in LUA mode while the tool runs, so the correction comes after you switch it back to GPS.
- **What to check**: a short checklist for when the ESP32 doesn't answer (it opens by itself the first time): the
  port modes, *Port power*, the wiring, an NMEA (not CRSF/NOLINK) build, the bench test. Settings a script can see
  are marked (from the saved settings; on EdgeTX 3.0 also which port is in LUA mode). The tool keeps asking meanwhile
  and says when it finds the ESP32.
- **Networks**: the whole priority list. `secrets.h` entries are shown greyed (read-only); portal entries have *Up*,
  *Down* and *Forget*. *Add from scan* (the ESP32 scans, you pick a name, type its password) or *Add by name*.
  Unlike the portal, a network added here is **not test-joined** first (it may be out of range): it is just stored,
  and tried at the next sync.
- **Portal password**: set (typed twice) or clear. ⚠️ After a clear, the next portal is an **open first setup**.
- **Open setup portal**, and **Wipe** (portal list and portal password, as the BOOT 10 s reset), each with a
  confirmation. The Portal button replaces the power-toggle trick: the wire counts as physical access.
- **Update firmware**: installs a `firmware-<env>.bin` from the SD card ([below](#updating-the-firmware-from-the-radio)).

⚠️ EdgeTX has no password field: **what you type is visible on the radio's screen** (the tool says so). Passwords
travel the wire as hex and are never sent back, shown in a list or written to the log. EdgeTX drops trailing spaces
and its keyboard has no `^`, `` ` ``, `|` or `~`: set such passwords in the portal.

**SCAN and Sync now switch Wi-Fi on** (at the same capped power, for a few seconds): only when you ask, and never
in flight. While the setup portal runs, the tool says the portal is open until the ESP32 restarts.

## The monochrome tool

<!-- PENDING: monochrome tool -->
For monochrome radios. It shows the **status**, runs the **test** and the clock
comparison, starts **Sync now**, lists the **networks** and moves them **up**, **down** or **forgets** them, and
opens the **setup portal**. It has **no text entry** (the monochrome Lua text input, `popupInput`, is compiled out:
`ENABLE_LUA_POPUP_INPUT` is never defined, `lua/api_general.cpp:1862` @v2.12.6 ✅): add networks in the phone
[setup portal](wifi-setup.md). It has no firmware update either: on a monochrome radio, update the ESP32 over USB
([firmware.md](firmware.md#download-a-release)), unplugged from the radio first.

<!-- PENDING: firmware TIME command and RXWIN reply chunking -->
Monochrome radios read the port through a 32-byte buffer, so the firmware sends them short replies
([electrical.md §1.10](electrical.md#110-monochrome-radios-the-32-byte-receive-buffer)). While any tool is open, the
LUA-only route's background script pauses.

## Updating the firmware from the radio

With the Lua link wired, the colour tool can install a new firmware from the SD card: no USB, no opening the radio.
🟡 Not tried on hardware yet.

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
- During the update Wi-Fi is off (the tool waits until a running sync is over) and the NMEA output on GPIO21 keeps
  going; a rare slow flash erase can make a radio's GPS port re-lock (~10 s), never a wrong time.
- Firmware from before this feature (the first published one, which reports no version over USB) can't be updated
  this way: the tool says *"too old"*; flash it over USB once (`update-<env>.bin` at 0xe000 keeps its settings). The
  CRSF builds have no Lua link, so no updates from the radio either.

Protocol details: [lua-link.md §7](lua-link.md#7-firmware-update-over-the-link). From a computer (bench):
`tools/lua_link.py <port> update firmware-<env>.bin`.
