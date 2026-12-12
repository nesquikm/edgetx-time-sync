# Lua link: managing the ESP32 from the radio (protocol v1)

The **Lua link** is an optional second serial connection between the ESP32 and the radio's spare **AUX2** header
(`USART3`). With it, an EdgeTX tool script on the radio (*SYS → Tools → TimeSync*) shows the sync status and edits
the saved Wi-Fi networks, without opening the radio and without the Wi-Fi setup portal. The portal stays available;
both edit the same list. Wiring: [electrical.md §3](electrical.md#3-optional-lua-link-on-aux2). Bench testing
without a radio: [README](../README.md#bench-test-before-installing-flipper-zero).

This page is the **specification**. Three implementations follow it and are tested against the same vectors,
[`test/vectors/lua_link.txt`](../test/vectors/lua_link.txt), so they cannot drift apart:

| Side | Code | Tests |
|---|---|---|
| ESP32 | `lib/tsync_core/src/lua_link.*` (framing), `link_handler.*` (commands), glue in `src/main.cpp` | `test/test_lua_link` (native) |
| Radio | `radio/SCRIPTS/TOOLS/TimeSync/main.lua` (+ `link.lua`) | `test/lua/run.sh` (host Lua 5.3, mocked EdgeTX API) |
| Host | `tools/lua_link.py` (any serial port: USB-UART adapter, Flipper Zero, the Companion simulator via its Tools → Serial Ports menu) | `tools/lua_link.py --self-test`, `test/python/` |

## 1. Physical layer

- AUX2 in EdgeTX mode **LUA**: **115200 baud, 8N1**, 3.3 V TTL, no flow control (EdgeTX's default for LUA ports,
  `LUA_DEFAULT_BAUDRATE`; a script could change it with `setSerialBaudrate()`, and this one never does).
- The ESP32 uses its **UART0**, routed through the GPIO matrix to RX = GPIO20 (XIAO `D7`) and TX = GPIO6 (XIAO `D4`)
  ([electrical.md §3](electrical.md#3-optional-lua-link-on-aux2)). Three wires to AUX2 (a 5-pin header: GND, 5V,
  RX, TX, CS): GND; ESP32 TX → 1 kΩ → radio RX; radio TX → 1 kΩ → small-signal Schottky (band towards the radio) →
  ESP32 RX. **Never AUX2's 5V or CS.** The diode
  stops the radio's idle-high TX from back-powering an unpowered ESP32; the internal pull-up on RX makes the high
  level, so an unconnected RX idles high and reads nothing.
- The link is **optional**: with nothing wired, the firmware behaves as before. It only ever speaks in reply to a
  valid request, so an unconnected TX pin just idles high.
- Not in the CRSF builds (`-DTSYNC_MODE_CRSF`): the module bay has no second UART, so the link is compiled out.

## 2. Lines

Every message is one line of printable ASCII (bytes `0x20`–`0x7E`) ended by **LF** (`0x0A`):

```
TS1 <id> <word> [<field> ...]*<crc>\n
```

| Part | Rule |
|---|---|
| `TS1` | Magic `TS` and the protocol version, one digit (`1`). |
| `<id>` | Request id: exactly **4 uppercase hex digits**. The radio picks it; the reply echoes it. |
| `<word>` | Request: the command (`A`–`Z`, 1–8 letters). Reply: `OK` or `ER`. |
| `<field>` | 1–128 bytes from `0x21`–`0x7E` except `*`. |
| separators | **Exactly one space** between parts; none before `*`, none at the end. |
| `*<crc>` | `*`, then **CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`, not reflected, no final XOR) of every byte from the `T` up to, not including, the `*`, as **4 uppercase hex digits**. Check value: `123456789` → `29B1`. |
| length | A request line is at most **240 bytes**, a reply line at most **200 bytes**, both counting the LF. At most 4 fields in a request, 12 in a reply. |

Why these choices:
- **LF only.** EdgeTX's `serialRead()` returns at the first `\n` *or* `\r` (`lua/api_general.cpp`); a CR would split
  a line in two. Receivers treat a CR like an LF (an empty line is ignored), senders never send one.
- **Replies ≤ 200 bytes, one request at a time.** The AUX2 receive buffer on the radio is a 512-byte ring with no
  overflow detection (filled by circular DMA: more than 512 unread bytes are silently overwritten,
  [electrical.md §3.1](electrical.md#31-what-the-radio-offers)), and it fills even while no script reads it. The ESP32 never sends anything unasked, so at most
  one reply is ever in flight; lists are read one entry per request.
- **CRC-16, not CRC-32.** EdgeTX 2.12 runs Lua 5.3 with 32-bit integers and single-precision floats
  (`LUA_32BITS`); a 16-bit CRC needs no sign or precision tricks there.

### Values inside fields

| Type | Encoding |
|---|---|
| text (SSID, password) | **Uppercase hex** of the bytes, two digits per byte (`cafe` → `63616665`). The empty string is `-`. Hex keeps spaces, `*`, and non-ASCII bytes out of the frame. |
| integer | Decimal, optional leading `-`, no leading zeros (`0`, `-61`, `1765000000`). |
| flag | `0` or `1`. |
| word | Uppercase letters as listed per command. |

A receiver rejects lowercase hex, odd-length hex, leading zeros and out-of-range numbers.

## 3. The exchange

- The **radio is the master**: it sends one request, waits for its reply, and only then sends the next.
- The **ESP32 only ever sends replies**, and one reply per request at most.
- Timeout: a client waits **1 s** for a reply, then re-sends the **same line** (same id): **3 sends** in all, then
  it gives up. A changing
  command may take a few hundred ms when it writes flash.
- A new request gets a new id. The Lua tool starts at a pseudo-random id (from `getTime()`) and counts up, wrapping
  `FFFF` → `0001`.

### What the ESP32 does with a line

1. A line that doesn't start with `TS`, a digit and a space, or that is longer than 240 bytes, is **ignored**
   (noise; e.g. a boot log). No reply. So is a line whose bytes stop for **1 s** or more before its LF: the bytes
   after the gap start a new line. A sender writes each line in one go, and a client re-sends the whole line after
   1 s without a reply anyway.
2. A line in that shape whose id isn't 4 hex digits is ignored. No reply.
3. A CRC that doesn't match: `ER CRC`.
4. Version other than `1` (CRC correct): `ER VERSION 1`.
5. Any other violation of §2 (CRC correct): `ER FORMAT`.
6. **Rate limit:** at most 10 requests get past this step in any 1 s span (a sliding window); one more gets
   `ER RATE` (nothing done). Lines refused in steps 1-5 and requests answered `ER RATE` don't count, so line noise
   can't lock the radio out, and a client that waits 1 s after an `ER RATE` gets through.
7. **While the Wi-Fi setup portal runs:** every request gets `ER PORTAL` (nothing done). The ESP32 restarts when the
   portal closes.
8. **Repeats:** a request that **changes** something (`ADD`, `FORGET`, `UP`, `DOWN`, `PPWSET`, `PPWCLR`, `WIPE`)
   with the same id and CRC as the previous executed one, within 5 s of it, is **not executed again**: the ESP32
   re-sends the reply it sent then. So a retry after a lost reply never moves a network twice. Every other command
   is naturally repeatable.
9. **Flash pacing:** a changing request less than 500 ms after the previous one gets `ER WAIT` (nothing done; retry
   after 0.5 s). Writes to flash briefly stop every task on the single-core ESP32-C3; this keeps them apart.
10. Otherwise the command runs (§4).

`ER` replies: `TS1 <id> ER <CODE> [<detail>]*<crc>`.

| Code | Meaning | Retry? |
|---|---|---|
| `CRC`, `FORMAT` | The line was damaged or malformed | yes |
| `VERSION` | Protocol version not spoken; detail = the version the ESP32 speaks | no |
| `UNKNOWN` | Unknown command | no |
| `ARGS` | Wrong number or form of fields | no |
| `RATE`, `WAIT` | Too many requests / too soon after a flash write | after 1 s / 0.5 s |
| `BUSY` | Wi-Fi is busy (a sync attempt or a scan runs) | later |
| `PORTAL` | The setup portal is open | after the ESP32 restarts |
| `RANGE` | Index past the end of the list | no |
| `NOSCAN` / `SCAN` | No scan made yet / the scan failed | `SCAN` again |
| `NONETS` | No network known: nothing to sync with | no |
| `SSID` / `PASS` | SSID not 1–31 bytes / password not empty, 8–63 bytes or 64 hex digits | no |
| `FULL` | The portal list holds 5 networks: forget one first | no |
| `NOSUCH` | No such entry (index and SSID must both match) | re-read the list |
| `EDGE` | Can't move further up/down | no |
| `PPWLEN` / `PPWCHARS` | Portal password not 8–63 characters / not printable ASCII | no |
| `FIXED` | The portal password is compiled in (`TSYNC_PORTAL_PASSWORD`): can't be changed here | no |
| `STORE` | Flash write failed: nothing changed | maybe |
| `UNAVAIL` | Saved settings unreadable at boot: nothing can be changed (recovery: `WIPE`); also any list change while the stored list has an unknown (newer) format, until the portal's *Forget all* or `WIPE` | no |
| `NOPORTAL` | The setup portal can't run (stored portal password unusable, or a firmware self-check failed) | no |
| `INTERNAL` | A reply didn't fit (a bug) | no |

## 4. Commands

`<slot>` is a position in the **portal list** (0 = its top), the list the portal, `ADD` and `FORGET` work on.
Networks compiled in from `secrets.h` are listed but read-only. Changes made while a sync attempt is running take
effect at the next attempt (`STATUS` `pend` = 1 until then).

### `HELLO`: who are you

`TS1 0001 HELLO*…` → `OK <proto> <fw> <board> <maxnets>`

| Field | Value |
|---|---|
| `proto` | `1` |
| `fw` | firmware version (`TSYNC_FW_VERSION`), a field of `0x21`–`0x7E` |
| `board` | `XIAO`, `SUPERMINI` or `OTHER` |
| `maxnets` | `5`, the portal list's size |

### `STATUS`

→ `OK <synced> <utc> <last> <state> <wifi> <ppw> <src> <rssi> <ssid> <ntp> <flash> <pend>`

| Field | Value |
|---|---|
| `synced` | `1` once NTP has set the ESP32's clock since power-up |
| `utc` | the ESP32's UTC time, Unix seconds; `0` until synced |
| `last` | when the last NTP sync happened, Unix seconds; `0` if never |
| `state` | the sync schedule: `IDLE` (an attempt is due), `CONNECT` (scan/join), `NTP` (waiting for NTP), `DONE`, `GAVEUP`, `NONETS` (no network known) |
| `wifi` | `OFF`, `SYNC` (on for a sync attempt) or `SCAN` (on for a `SCAN`) |
| `ppw` | portal password: `COMPILED`, `SET`, `OPEN` (none: the next portal is an **open** first setup), `LOCKED` (unreadable, or set once and since lost: the portal refuses to open) |
| `src` | the network of the last successful sync or the current join: `S` (secrets.h), `P` (portal list) or `-` |
| `rssi` | its signal at the scan, dBm; `0` if none |
| `ssid` | its SSID (hex), `-` if none |
| `ntp` | the NTP server that answered last (host name as configured, if it is 1–40 characters of `A-Z a-z 0-9 . -`; else `?`), `-` if none |
| `flash` | the longest flash write a link command caused since power-up, ms (the NMEA stall, see §5) |
| `pend` | `1` while changes wait for a running sync attempt to end |

**Year 2038:** `utc` and `last` are 32-bit signed integers, like every integer field (and like the firmware's
`time_t` on Arduino-ESP32 2.x). The last time they can carry is `2147483647` = 2038-01-19 03:14:07 UTC; after it
they come out negative. That is also when this firmware stops syncing ([README](../README.md), limits: its year
guard then leaves the radio's clock alone). `tools/lua_link.py` prints a negative value as invalid; a firmware
built on a 64-bit-`time_t` core would need a new protocol version with wider fields.

### `NET <i>`: one entry of the priority list

The list the ESP32 tries, top first: the `secrets.h` networks (file order), then the portal list (portal order).

→ `OK <i> <n> <src> <slot> <open> <used> <ssid>`

| Field | Value |
|---|---|
| `i`, `n` | this entry and the number of entries |
| `src` | `S` (secrets.h: read-only) or `P` (portal list) |
| `slot` | its index in its own list (for `P`: the slot `FORGET`/`UP`/`DOWN` take) |
| `open` | `1` if it has no password |
| `used` | `0` if an identical entry (same SSID and password) above it makes it never tried |
| `ssid` | hex |

`i ≥ n` → `ER RANGE`. Passwords are **never** sent, in any reply.

### `SCAN`, `SCANR <i>`: what the ESP32 can hear

`SCAN` starts a Wi-Fi scan (Wi-Fi on at the capped transmit power for ~2–4 s, at most 10 s) → `OK RUN`, also when
one already runs. `ER BUSY` while a sync is due or running (`state` `IDLE`, `CONNECT` or `NTP`).

`SCANR <i>` reads it:
- `OK RUN` while the scan runs;
- `OK <n> <i> <rssi> <open> <ssid>` for entry `i < n`: unique SSIDs (the strongest access point of each), strongest
  first, at most 16, hidden networks left out;
- `OK <n>` for `i ≥ n`;
- `ER NOSCAN` before any scan, `ER SCAN` if it failed.

### `ADD <ssid> <pass>`: add or update a portal-list network

Both hex; `pass` `-` = an open network. No test join (the network may be out of range now). A known SSID keeps its
slot and gets the new password; a new one goes to the bottom.

→ `OK ADDED <slot>`, `OK UPDATED <slot>`, `OK SAME <slot>` (identical: nothing written); or `ER SSID`, `PASS`,
`FULL`, `STORE`, `UNAVAIL`.

When the list changes (`ADD`, `FORGET`, …), the firmware applies it once no sync attempt or scan is running (until
then `STATUS` shows `pend` = 1). If it knew no network before (state `NONETS`), the first network added starts a
sync window at once, as `SYNC` would; during a scan this happens as soon as the scan is over. If the change leaves
no network at all, the schedule parks in `NONETS`: no sync and no radio until a network is added again.

The password is **write-only**: never echoed, logged or listed. The host client `tools/lua_link.py` reads it
with `getpass` (or one line from stdin), never from the command line: its `raw` command refuses `ADD`/`PPWSET`
with a password field. Its `-v` and `monitor` output show the password field of an `ADD`/`PPWSET` line as
`<hidden>`, also in lines an adapter echoes back, and mask every run of 2+ hex digits in a line that doesn't
parse (a damaged echo). Note: the firmware joins only networks its scan
sees, so a **hidden** network can be added but is never joined.

### `FORGET <slot> <ssid>`, `UP <slot> <ssid>`, `DOWN <slot> <ssid>`

Portal list only; slot **and** SSID must match the entry, so a stale list can't hit the wrong one.
`FORGET` → `OK`; `UP`/`DOWN` → `OK <newslot>`; or `ER NOSUCH`, `EDGE`, `STORE`, `UNAVAIL`.

### `SYNC`: sync now

Opens a fresh sync window now (the same schedule as at power-up: up to `TSYNC_MAX_ATTEMPTS` attempts, Wi-Fi off at
the latest `TSYNC_WIFI_WINDOW_S` later) → `OK STARTED`, or `OK RUNNING` if an attempt is already running; `ER NONETS`
if no network is known; `ER BUSY` during a `SCAN`.

### `PPWSET <pw>`, `PPWCLR`: the portal password

The wired link counts as physical access, so it may set or clear the setup portal's password without knowing the
old one (nothing reachable over Wi-Fi can).
- `PPWSET <pw>` (hex; 8–63 printable ASCII characters) → `OK`; `ER PPWLEN`, `PPWCHARS`, `FIXED`, `STORE`,
  `UNAVAIL`.
- `PPWCLR` → `OK`; `ER FIXED`, `STORE`, `UNAVAIL`. **After a clear the next portal session is an OPEN first setup**:
  anyone in range who saves a network first also chooses the new password. Set a new one instead when you can.

### `WIPE ERASE`: forget the portal list and the portal password

The same as holding BOOT for 10 s: the portal list and the portal password are erased (`secrets.h` and a compiled-in
password stay); the next portal is an open first setup. The literal `ERASE` is required (`ER ARGS` without it).
→ `OK`; `ER STORE`.

### `PORTAL OPEN`: open the Wi-Fi setup portal now

The wired link counts as physical access, so it can open the setup portal directly: no power-toggle trick, no BOOT
button. The literal `OPEN` is required (`ER ARGS` without it). → `OK`, sent before the portal starts; then the ESP32
runs the portal exactly as after the power trick (same access point, password, timeouts and TX power cap) and
restarts when it closes. Meanwhile every request gets `ER PORTAL`, so a client that re-sends after a lost `OK` sees
`ER PORTAL`: to a **re-send** (after a timeout, `ER CRC` or `ER FORMAT`) of this command that means success, and both clients
treat it so. To the first send (or a re-send after `ER RATE`/`WAIT`, which weren't executed) it means the portal
was already open: an error like for any other request. `ER BUSY` while a sync window is open or a scan runs (Wi-Fi in
use: try again once `STATUS` shows `wifi` = `OFF`); `ER NOPORTAL` if the portal can't run (an unusable stored
password: recover with `WIPE ERASE` or the BOOT button). Not a changing command: no flash write, no pacing, no
replay cache.

## 5. Firmware behaviour

- **One task.** The link is read, parsed and answered in the Arduino `loop()` task, the same task that runs the sync
  schedule and the portal, so the network list is never touched by two tasks at once (no mutex needed). The NMEA
  output keeps its own higher-priority task.
- **Changes during a sync.** The sync attempt works on a copy of the priority list. Changes are applied to the copy
  only while no attempt runs (`pend` = 1 meanwhile).
- **Flash writes and the NMEA stream.** On the single-core ESP32-C3 a flash write disables the cache, so no task
  runs from flash until it ends; the UART keeps sending what is already in its 128-byte hardware FIFO. EdgeTX
  switches its GPS baud rate after ~200 ms without a byte. So a changing command waits for the NMEA task to queue a
  sentence pair (at most ~100 ms) and starts writing right after it: the ~82 ms the pair takes on the wire then
  count towards the stall, and the line goes quiet only if the write takes more than ~280 ms. A typical NVS write
  takes a few ms; one that has to erase a 4 KB sector takes typically tens of ms, rarely more (flash datasheets
  allow a few hundred ms per sector erase). If it ever exceeds that, EdgeTX cycles its baud rates and re-locks
  within ~10 s (`test/test_edgetx_timing`); no wrong time results. Each write's duration is logged on USB
  (`[link] flash write: N ms`) and the longest is in `STATUS` (`flash`), so you can measure it on the bench.
- **Silent during the portal**: requests get `ER PORTAL` and nothing else happens. The portal ends in a restart.
- **The boot.** UART0 is started early in `setup()`, so its TX pin idles high from then on; replies only start once
  `loop()` runs. Before that the ESP32's ROM prints its boot banner on **GPIO21** (the NMEA line, as before), not on
  the link's TX. A crash dump (panic handler) would come out on the link's TX: the radio's tool ignores such lines
  (no `TS` frame, no valid CRC).
- **Wi-Fi.** `SCAN` and `SYNC` switch Wi-Fi on outside the power-up window, at the same capped transmit power, only
  when you ask for it from the radio. Don't run them in flight.

## 6. The radio tool

`radio/SCRIPTS/TOOLS/TimeSync/` goes to the SD card as `/SCRIPTS/TOOLS/TimeSync/`; it shows up in *SYS → Tools* as
**TimeSync**. EdgeTX 2.12.6 or later (LVGL tool API, `useLvgl = true`), colour screen. Set **AUX2 = LUA** in *SYS →
Hardware* first (only one port can be in LUA mode). Screens:

- **Status**: synced or not, the ESP32's UTC time and the last sync, the network and its signal, the NTP server,
  the Wi-Fi state, the portal-password state. Buttons: *Sync now*, *Networks*, *Portal password*, *Open portal*
  (confirmation), *Wipe*.
- **Networks**: the priority list; `secrets.h` entries greyed (read-only); portal entries with *Up*, *Down*,
  *Forget* (confirmation). *Add from scan* (scan, pick an SSID, type its password) and *Add by name* (type an SSID,
  e.g. one out of range now; a hidden network is never joined).
- **Password entry** uses `lvgl.textEdit`, which **shows what you type** (EdgeTX has no password field): the screen
  says so. Close the keyboard with its ✓ key (in 2.12 the Enter key does nothing). Two limits of EdgeTX's text
  field: it **drops trailing spaces** (`libui/textedit.cpp`, `trim()`), and its on-screen keyboard (LVGL 8.3's
  default maps) has **no `^`, `` ` ``, `|` or `~` keys**. A password that ends in a space or uses one of those
  characters can't be typed on the radio: set it in the Wi-Fi setup portal (or with `tools/lua_link.py` from a
  computer). While a save is in flight the fields and *Save* are inactive: the keyboard is not modal, and the reply
  rebuilds the page.
- **Portal password**: set (typed twice) or clear (with a warning: the next portal is open first setup).
- **Wipe**: with a confirmation.

The tool drains the AUX2 receive buffer when it starts (bytes that arrived while no script read them), polls
without blocking (each `run()` reads what has arrived and returns), and never calls `serialSetPower` (absent in the
simulator; the ESP32 is powered from AUX1 anyway).
