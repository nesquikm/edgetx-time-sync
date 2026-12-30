# Lua link: managing the ESP32 from the radio (protocol v1)

The **Lua link** is a serial connection between the ESP32 and the radio's **LUA port**: the serial port set to mode
*LUA* in *SYS → Hardware* (EdgeTX allows one). It runs over the same single connector as the GPS stream: the ESP32's
link TX pin sends NMEA until the radio's script talks (auto mode, §1.1), so the port the ESP32 is on can be in GPS
mode (switched to LUA while a tool runs) or in LUA mode (the tool, and the [LUA-only route](lua-only-route.md) with
`TIME`, §4). Which AUX port that is depends on the radio ([radios.md](radios.md)); an install with two connectors
(GPS on one AUX port, LUA on the other) works too. This page says "the LUA port" wherever any radio is meant. With
it, an EdgeTX tool script on the radio (*SYS → Apps → TimeSync*) shows the sync status and edits the saved Wi-Fi
networks, without opening the radio and without the Wi-Fi setup portal. The portal stays available; both edit the
same list.
Wiring: [install.md §3](install.md#3-the-wiring). Bench testing without a radio:
[README](../README.md#bench-test-before-installing-flipper-zero).

This page is the **specification**. Three implementations follow it and are tested against the same vectors,
[`test/vectors/lua_link.txt`](../test/vectors/lua_link.txt), so they cannot drift apart: the C++ unit tests, the
Lua tests and `tools/lua_link.py --self-test` each read every record of it (framing, values, exchanges with a
fixture, re-sends, firmware-update losses, and the reply pacing of §3.1: `pace` records), and each fails on a
record kind it doesn't know:

| Side | Code | Tests |
|---|---|---|
| ESP32 | `lib/tsync_core/src/lua_link.*` (framing), `link_handler.*` (commands), `link_pin.h` (auto mode, §1.1), glue in `src/main.cpp` | `test/test_lua_link`, `test/test_link_pin` (native) |
| Radio | `radio/SCRIPTS/TOOLS/TimeSync/main.lua`, a launcher: the colour tool `color.lua` (+ `link.lua`, `selftest.lua`, `update.lua`) or the monochrome tool `mono.lua` (+ `monostat.lua`, `monoclk.lua`, `monochk.lua`, `mononet.lua`, `monolate.lua`, `monohelp.lua`); the LUA-only route's background clock `radio/SCRIPTS/FUNCTIONS/tsync.lua` (`TIME` only); on the bench also in EdgeTX Companion's simulator, with its LUA port mapped to a USB-UART adapter wired to a real ESP32 ([bench-test.md (d)](bench-test.md)) | `test/lua/run.sh` (host Lua 5.3, mocked EdgeTX API); `tsync.lua` also inside EdgeTX 2.12.6's own test build (`test/edgetx/run.sh`, §6.3); on the bench against a real ESP32 (or `test/hw/esp32_emu.cpp`): `update.lua` + `link.lua` from a host Lua (`tools/lua_bench.py`) and from EdgeTX's own (`test/edgetx/bridge.sh`), `tsync.lua` too ([bench-test.md (f)](bench-test.md)) |
| Host | `tools/lua_link.py` (any serial port: USB-UART adapter, Flipper Zero), a client like the radio's tool: it needs a real ESP32 | `tools/lua_link.py --self-test`, `test/python/` |

## 1. Physical layer

- The LUA port: **115200 baud, 8N1**, 3.3 V TTL, no flow control (EdgeTX's default for LUA ports,
  `LUA_DEFAULT_BAUDRATE`; a script could change it with `setSerialBaudrate()`, and this one never does).
- The ESP32 uses its **UART0**, routed through the GPIO matrix to RX = GPIO20 (XIAO `D7`) and TX = GPIO6 (XIAO `D4`)
  ([install.md §3](install.md#3-the-wiring)). To the LUA port: GND; ESP32 TX → 1 kΩ → radio RX; radio TX → 1 kΩ →
  ESP32 RX; and the port's 5V where it powers the ESP32 (one connector), never a CS pin. A small-signal Schottky
  (band towards the radio) goes in the radio-TX wire only if the ESP32 can be unpowered while the radio is on
  ([electrical.md §1.3](electrical.md#13-when-the-radio-tx-line-needs-a-schottky-diode)): it stops the radio's
  idle-high TX from back-powering it. The internal pull-up on RX makes the high level, so an unconnected RX idles
  high and reads nothing.
- The link is **optional**: with nothing wired, the firmware behaves as before. The link itself only ever speaks in
  reply to a request; what an unconnected TX pin carries besides is the NMEA stream of auto mode (§1.1).
- Not in the CRSF builds (`-DTSYNC_MODE_CRSF`): the module bay has no second UART, so the link is compiled out.

### 1.1 Auto mode: NMEA on the link's TX pin until a link client talks

The ESP32-C3 has two UARTs: UART1 sends the NMEA stream (9600 baud, GPIO21), UART0 is the link (115200, TX GPIO6).
In **auto mode** the link's TX pin (GPIO6) carries **the same NMEA stream as GPIO21** whenever no link client is
there, so one wire serves either kind of radio: a port in mode *GPS* gets NMEA, a port in mode *LUA* gets the link.
Through the GPIO matrix one UART signal can drive both pins; the pin is switched between UART1's and UART0's TX
signal, never cut in the middle of a byte.

- **From power-up**, GPIO6 carries NMEA (sentence for sentence what GPIO21 carries, at 9600).
- **To the link:** the first **valid request** (a `TS1` frame with a correct CRC, §2; whatever its command, and
  even if its reply is an `ER`) moves the pin to the link. The NMEA task does it before its next sentence pair,
  after UART1 has sent its last byte, so no sentence is cut (≤ 100 ms, the NMEA period). The ESP32 then sends a lone
  **LF** at 115200 (it ends whatever NMEA junk the radio's line buffer holds), waits **100 ms** (the radio's script
  reads its buffer about every 50 ms), and sends one more **LF** and the reply. For `TIME` the reply is built again
  at that moment, so it carries the clock as it is when it goes out. The first reply of a session thus arrives
  within ~0.3 s, well within a client's 1 s timeout.
- **The settle LF is not a reply's bytes.** During the 100 ms wait the ESP32 reads nothing (a blocking `delay()`),
  so a line that arrives meanwhile is not a copy queued behind the request (§5) and gets a reply of its own, right
  behind the first. All four clients (`mono.lua`, `link.lua` and so the colour tool and its update, `tsync.lua`,
  `tools/lua_link.py`) therefore treat a read of a lone **LF** (CR/LF only, and not the LF of a CR LF line end) as
  "a reply is coming": it is not "bytes came" for the timeout rules (§6.2), not a reply for *busy?*, and a timeout
  less than **200 ms** after it waits until then instead of re-sending (the tools hold off once per line sent; `tsync.lua` has no such
  limit, so a stream of noise LFs can delay its retry by up to ~0.7 s). Before (bench, 2026-12-14), `mono.lua` took the LF for "bytes but no reply": whenever it came
  in the last ~100 ms before a 1 s timeout (power-up, the boot's backlog answered: 10 of 16 runs) the tool sent
  `RXWIN` again into the wait, and the two replies came as one 41-byte burst, an overrun of the 31-byte ring.
- **Only valid requests count.** Noise, damaged frames (`ER CRC`/`FORMAT`/`VERSION`) and `+` lines (§3.1) never
  move the pin; while it carries NMEA the ESP32 sends no reply to them at all. A radio whose port is in *GPS* mode
  sends UBX and `$PUBX` configuration messages (EdgeTX's GPS auto-detection, at each baud rate it tries): none of it
  is a `TS1` frame with a valid CRC, so a GPS-mode radio never takes the pin.
- **Back to NMEA:** after **90 s** without a valid request (`TSYNC_LINK_AUTO_HOLD_S`; the background `TIME` poll
  keeps the link only while it asks every ~65 s: once the radio's clock is right it asks hourly, and the pin goes
  back to NMEA in between), once the last reply is out the pin goes back to NMEA
  at the next sentence pair: whole sentences, with the stream's usual timing.
- **No gap over 200 ms** on the pin while it carries NMEA (EdgeTX's GPS driver changes its baud rate after 200 ms of
  silence): it is the 100 ms stream of GPIO21; the switch back starts with a whole pair.
- The ESP32's USB log reports every change: `[link] GPIO6: Lua link, 115200 baud (...)` and
  `[link] GPIO6: NMEA, 9600 baud (no valid link request for 90 s)`.
- On by default in the NMEA builds (`TSYNC_LINK_AUTO_NMEA`, default = `TSYNC_LUA_LINK`); `-DTSYNC_LINK_AUTO_NMEA=0`
  keeps GPIO6 idle until the first request, as before. The CRSF builds have neither.
- A radio's port in **LUA** mode receives the 9600-baud NMEA as noise at 115200 until it sends its first request.
  The clients drain their receive buffer before each request and ignore lines that aren't frames, so they need no
  change. `tools/check_nmea.py` reads the pin at 9600 like GPIO21 (bench test).
- ⚠️ **A risk only a real radio shows** (bench, 2026-12-13). A 9600 bit lasts 12 bit-times at
  115200, so each low run of the NMEA reads as a byte `0x00` with a framing error (a break), ~2400 a second, about
  120 between two reads of a script. The bench's Flipper bridge drops such bytes (bench, 2026-12-13: 0 bytes read from GPIO6
  at 115200); an STM32 USART under EdgeTX may hand them to the script. On a monochrome radio they fill the 31-byte
  ring until ~0.3 s after the first valid request, and the junk still in it when the switch's LFs and the first
  reply come can cut that reply: the client's re-send (RXWIN first, for `mono.lua`) gets it, the pin having
  switched. The bench can't reproduce it; `test/lua` feeds `mono.lua`, `link.lua` and `tsync.lua` such junk (runs
  of `0x00`, high-bit framing patterns, random bytes with LFs and `TS1 ` pieces) into a 32-byte ring and an
  unlimited one, and each takes the right reply, with one re-send at most and never *No answer* (bench, 2026-12-13). To see
  it on a radio: open the monochrome tool within ~3 s of powering the ESP32 (not yet done).
- Tested in `test/test_link_pin` (a timed model of both ESP32 tasks, a monochrome radio's 32-byte receive ring and
  EdgeTX's GPS auto-detection: the switch at every phase of the NMEA period, the hold time, a GPS-mode radio that
  locks and never moves the pin, random noise). 🟡 Not yet measured on hardware. ✅ It works on a colour radio: one
  connector, NMEA with the port in GPS mode, then the tool on the same port in LUA mode (TX16S MK3, 2026-12-14).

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
| `<field>` | 1–128 bytes from `0x21`–`0x7E` except `*`. One exception: the data field of `UDATA` (§7), 1–208 bytes. |
| separators | **Exactly one space** between parts; none before `*`, none at the end. |
| `*<crc>` | `*`, then **CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`, not reflected, no final XOR) of every byte from the `T` up to, not including, the `*`, as **4 uppercase hex digits**. Check value: `123456789` → `29B1`. |
| length | A request line is at most **240 bytes**, a reply line at most **200 bytes**, both counting the LF. At most 4 fields in a request, 12 in a reply. |

Why these choices:
- **LF only.** EdgeTX's `serialRead()` returns at the first `\n` *or* `\r` (`lua/api_general.cpp`); a CR would split
  a line in two. Receivers treat a CR like an LF (an empty line is ignored), senders never send one.
- **Replies ≤ 200 bytes, one request at a time.** The LUA port's receive buffer on the radio is a ring with no
  overflow detection, filled by circular DMA even while no script reads it (it is empty when its read and write
  positions meet, so it holds one byte less than its size: more are silently overwritten, `stm32_serial_driver.cpp`,
  [electrical.md §3.1](electrical.md#31-what-the-radio-offers)). Its size: **512 bytes on colour radios with SDRAM**
  (511 usable), **32 bytes on monochrome radios** (31 usable). A script reads it about every 50 ms. The link sends
  nothing unasked (only replies, pieces of replies when asked, §3.1, and in auto mode the NMEA stream before the
  first request, §1.1), so at most one reply is ever in flight; lists are read one entry per request. A 200-byte
  reply fits a 512-byte ring; on a 32-byte ring a client asks for replies in pieces (§3.1). `TIME`'s reply (≤ 30
  bytes) fits whole.
- **CRC-16, not CRC-32.** EdgeTX 2.12 runs Lua 5.3 with 32-bit integers and single-precision floats
  (`LUA_32BITS`); a 16-bit CRC needs no sign or precision tricks there.

### Values inside fields

| Type | Encoding |
|---|---|
| text (SSID, password) | **Uppercase hex** of the bytes, two digits per byte (`cafe` → `63616665`). The empty string is `-`. Hex keeps spaces, `*`, and non-ASCII bytes out of the frame. |
| integer | Decimal, optional leading `-`, no leading zeros (`0`, `-61`, `1765000000`); 32-bit signed (`-2147483648` … `2147483647`). |
| flag | `0` or `1`. |
| word | Uppercase letters as listed per command. |

A receiver rejects lowercase hex, odd-length hex, leading zeros and out-of-range numbers.

**Integer ranges in replies.** Only `utc`, `last` (`STATUS`, see *Year 2038* in §4) and `rssi` (`STATUS`, `SCANR`,
`DIAG`) are signed. Every other integer field of a reply (counts, indexes, slots, sizes, durations, codes, `proto`)
is **≥ 0**, and so is the detail of `ER GAP <next>`, `ER SIZE <max>` and `ER VERSION <v>`, which must be present. A
client refuses a reply that breaks this as malformed, as it refuses a word that isn't in the field's list (e.g. a
`board` other than `XIAO`, `SUPERMINI`, `OTHER`). A new word or a wider range needs a new protocol version.

## 3. The exchange

- The **radio is the master**: it sends one request, waits for its reply, and only then sends the next.
- The **ESP32 only ever sends replies**, and one reply per request at most (a paced reply comes in pieces, each one
  asked for, §3.1).
- Timeout: a client waits **1 s** for a reply, then re-sends the **same line** (same id). A changing command may take
  a few hundred ms when it writes flash. At times the ESP32 can't answer at all for several seconds (up to ~11 s while
  a sync attempt starts): see *When the ESP32 can't answer* in §5 for when, and what a client does then.
- **Re-sends.** A client re-sends the same line (same id), and only in these cases:
  - no reply within 1 s, or `ER CRC` / `ER FORMAT` (the line was damaged on the way): at once. Each of these sends
    counts as a **try**; after **3 tries** the client gives up and reports the last outcome (no reply, or the `ER CRC`
    / `ER FORMAT`). The exception is a paced client's one copy into a silence, which isn't a try (§5, §6.2).
  - `ER RATE` / `ER WAIT`: after 1 s / 0.5 s. The ESP32 executed nothing, so the send it answers is not a try; at most
    **5** such re-sends per request, then the client reports the `ER RATE` / `ER WAIT`.
  - Any other reply (`OK` or another `ER` code) ends the request.
- A send is a **re-send** in the sense of §4 (`PORTAL OPEN`) and §7.2 (`UAPPLY`) when an earlier send of the same
  line got no reply, `ER CRC` or `ER FORMAT`. After no reply, the earlier send may have run and its reply been lost.
  After `ER CRC`/`FORMAT` it didn't run, but the clients don't tell the cases apart: the portal is open either way,
  and after `UAPPLY` the version check of §7.3 rule 5 decides. A re-send that only follows `ER RATE`/`ER WAIT`
  answers is not one.
- A new request gets a new id. The Lua tool starts at a pseudo-random id (from `getTime()`) and counts up, wrapping
  `FFFF` → `0001`.

### What the ESP32 does with a line

1. A line that doesn't start with `TS`, a digit and a space, or that is longer than 240 bytes, is **ignored**
   (noise; e.g. a boot log). No reply. The one exception is a **`+<offset>` line** (§3.1): it asks for a piece of
   the pending paced reply, is not a request (no id, no CRC, no rate limit, doesn't move the auto-mode pin) and gets
   that piece or nothing. So is a line whose bytes stop for **1 s** or more before its LF: the bytes
   after the gap start a new line. A sender writes each line in one go, and a client re-sends the whole line after
   1 s without a reply anyway.
2. A line in that shape whose id isn't 4 hex digits is ignored. No reply.
3. A line without a well-formed CRC tail: `ER FORMAT` (the CRC is never computed). That is a line whose last five
   bytes aren't `*` and **4 uppercase hex digits**: no `*<crc>` at all (`TS1 0004 SYNC`), a lowercase CRC even with
   the right value (`*225f`), or more or fewer than 4 digits. Then a CRC that doesn't match: `ER CRC`.
4. Version other than `1` (CRC correct): `ER VERSION 1`.
5. Any other violation of §2 (CRC correct): `ER FORMAT`.
6. **Rate limit:** at most 10 requests get past this step in any 1 s span (a sliding window); one more gets
   `ER RATE` (nothing done). Lines refused in steps 1-5 and requests answered `ER RATE` don't count, so line noise
   can't lock the radio out, and a client that waits 1 s after an `ER RATE` gets through. `UDATA` (§7) is exempt:
   it neither counts nor gets `ER RATE` (a firmware update sends ~40 of them a second).
7. **While the Wi-Fi setup portal runs:** every request gets `ER PORTAL` (nothing done). The ESP32 restarts when the
   portal closes.
   Any request that gets past this step confirms a freshly updated firmware that is still on trial (§7.4).
8. **Repeats:** a request that **changes** something (`ADD`, `FORGET`, `UP`, `DOWN`, `PPWSET`, `PPWCLR`, `RETRYSET`,
   `WIPE`) with the same id and CRC as the previous executed one, within 5 s of it, is **not executed again**: the ESP32
   re-sends the reply it sent then. So a retry after a lost reply never moves a network twice. Every other command
   is naturally repeatable.
9. **Flash pacing:** a changing request less than 500 ms after the previous one gets `ER WAIT` (nothing done; retry
   after 0.5 s). Writes to flash briefly stop every task on the single-core ESP32-C3; this keeps them apart.
10. **During a firmware update** (from `UBEGIN` until the session ends, §7): `ADD`, `FORGET`, `UP`, `DOWN`, `PPWSET`,
    `PPWCLR`, `RETRYSET`, `WIPE`, `SYNC`, `SCAN` and `PORTAL` get `ER BUSY` (nothing done). The update commands themselves are
    not "changing" commands in the sense of steps 8 and 9: no replay cache, no flash pacing (§7 makes each of them
    safe to repeat).
11. Otherwise the command runs (§4, §7).

`ER` replies: `TS1 <id> ER <CODE> [<detail>]*<crc>`.

### 3.1 Reply pacing for small receive buffers: `RXWIN` and `+<offset>`

A monochrome radio's LUA port buffers only 31 bytes (§2), and its script reads them about every 50 ms; most replies
are longer. So a client may ask the ESP32 to hand replies out in pieces:

1. `RXWIN <w>` (§4) sets the **window** w: **16–200** bytes, or **0** = off (whole replies, the power-up state). The
   monochrome tool uses 24. The window is ESP32 RAM: a restart (power, portal, `UAPPLY`) forgets it. A client sends
   `RXWIN` **first, before `HELLO`**, and again, before re-sending, only after a timeout that **brought bytes but no
   whole reply** (noise, a cut line: the ESP32 may have restarted and forgotten the window), when a piece it asked
   for is **still missing 12 s** later, or after **80 s without a request** (below). After a timeout that brought
   **nothing** the ESP32 is busy, not restarted (§5): the client re-sends the same line only, once, and keeps
   waiting (§5, §6.2). An `RXWIN` sent into such a silence is answered after it, together with the request behind
   it: two replies in one burst, more than a 31-byte ring holds (bench, 2026-12-13: `tools/lua_link.py
   --rxwin` still did that and got 87–176 bytes at once). Firmware without pacing answers `ER UNKNOWN` (25 bytes: it fits a 32-byte ring), so the client can
   say "update the ESP32". The window also goes back to **0 when the link's TX pin returns to NMEA** (auto mode,
   §1.1: 90 s without a valid request), so a window an earlier client left can't outlive its session by much.
   A client that wants **whole replies** sends **`RXWIN 0`** first too (another client may have left a window
   set within the last 90 s); it ignores `ER UNKNOWN` (no pacing at all there) and `ER PORTAL`. `tools/lua_link.py`
   without `--rxwin` does so, and sends it again before a re-send whose timeout ended in a reply's first piece
   without its LF.
2. With a window set, a reply of **at most w bytes** goes out whole, and a longer one goes out as its **first w
   bytes at once**. The rest stays **pending**: a line **`+<offset>\n`** (offset decimal, no leading zeros, below
   the reply's length) gets bytes `[offset, offset + w)` of it, or fewer at its end. A `+` line is **idempotent**:
   a lost piece is asked for again with the same offset. A `+` line with nothing pending, a bad or too large offset,
   or any other form gets no reply.
3. Joined, the pieces are **byte for byte the reply without pacing** (same id, CRC and LF): the client's line
   parser and every rule of §2–3 stay as they are; reassembly is concatenation up to the LF.
4. A pending reply is kept until **1 s passes without a `+` line** (each `+` that gets a piece restarts the
   second) or the next request replaces it; after that a `+` gets nothing, and the client's normal timeout and
   re-send (same id, so the replay cache of step 8 holds) recover. The second counts only time the ESP32 could
   answer: when its loop was held up (a sync attempt's scan, up to ~7 s; §5), that hold-up is added to the
   pending reply's second, to the replay cache's 5 s and to the 1 s a partial line may wait for its end (a partial
   line that can't become a request, its bytes so far not starting `TS`, is dropped at the hold-up's end instead).
5. `+` lines are **exempt from the rate limit** (a 200-byte reply needs 8 more pieces at w = 24) and never count
   as requests (§1.1).
6. **Exempt from pacing:** every reply of **at most 30 bytes** (LF included) goes out whole, whatever the window:
   it fits a 31-byte ring. That covers the replies to `TIME`, `RXWIN`, `RETRY` and `RETRYSET` (always ≤ 30 bytes, `OK` or `ER`), and
   also the short replies of commands that start something or change the list (`SYNC`'s `OK STARTED`, `ADD`'s
   `OK ADDED 0`, ...) and most `ER` replies, damaged lines'
   included. Only longer replies follow the window. A client must take a whole reply after one request (this was
   always allowed: a reply of at most w bytes came whole); a `+` line that follows gets nothing. Firmware before
   2026-12 paced these too: a client that sends `+` after a short piece gets no reply and goes on as with any
   unanswered `+`, which the radio tools and `tools/lua_link.py` already did (they read to the LF).

A client reads a piece, and when no LF has come yet, sends `+<bytes so far>`, once per piece; with w = 24 a 90-byte
`STATUS` takes 4 pieces (~200 ms at one piece per 50 ms tick). The `pace` records of the vectors give replies with
their pieces. `tools/lua_link.py --rxwin W` emulates such a client from a computer, with the monochrome tool's
timeouts (§6.2; since 0.2.0).

| Code | Meaning | Retry? |
|---|---|---|
| `CRC`, `FORMAT` | The line was damaged or malformed | at once (a try, see above) |
| `VERSION` | Protocol version not spoken; detail = the version the ESP32 speaks | no |
| `UNKNOWN` | Unknown command | no |
| `ARGS` | Wrong number or form of fields | no |
| `RATE`, `WAIT` | Too many requests / too soon after a flash write | after 1 s / 0.5 s |
| `BUSY` | Wi-Fi is busy (a sync attempt or a scan runs) | later |
| `PORTAL` | The setup portal is open | after the ESP32 restarts |
| `RANGE` | Index past the end of the list; for `RETRYSET`, the interval or the hard cap outside its limits | no |
| `NOSCAN` / `SCAN` | No scan made yet / the scan failed | `SCAN` again |
| `NONETS` | No network known: nothing to sync with | no |
| `SSID` / `PASS` | SSID not 1–31 bytes / password not empty, 8–63 bytes or 64 hex digits | no |
| `FULL` | The portal list holds 5 networks: forget one first | no |
| `NOSUCH` | No such entry (index and SSID must both match) | re-read the list |
| `EDGE` | Can't move further up/down | no |
| `PPWLEN` / `PPWCHARS` | Portal password not 8–63 characters / not printable ASCII | no |
| `FIXED` | The portal password is compiled in (`TSYNC_PORTAL_PASSWORD`): can't be changed here | no |
| `STORE` | Flash write failed: nothing changed | maybe |
| `UNAVAIL` | Saved settings unreadable at boot: nothing can be changed (recovery: `WIPE`); also any list change while the stored list has an unknown (newer) format, until the portal's *Forget all* or `WIPE` (`RETRYSET` still works then). If only the late retry's settings are unreadable, only `RETRYSET` gets it | no |
| `NOPORTAL` | The setup portal can't run (stored portal password unusable, or a firmware self-check failed) | no |
| `INTERNAL` | A reply didn't fit (a bug) | no |
| `NOOTA`, `SIZE`, `NOSESS`, `GAP`, `IMAGE`, `FLASH`, `HASH`, `VERIFY`, `STATE` | Firmware update errors (§7.3) | see there |

## 4. Commands

`<slot>` is a position in the **portal list** (0 = its top), the list the portal, `ADD` and `FORGET` work on.
Networks compiled in from `secrets.h` are listed but read-only. Changes made while a sync attempt is running take
effect at the next attempt (`STATUS` `pend` = 1 until then).

### `HELLO`: who are you

`TS1 0001 HELLO*…` → `OK <proto> <fw> <board> <maxnets>`

| Field | Value |
|---|---|
| `proto` | `1` |
| `fw` | firmware version with its build, from the image descriptor (`TSYNC_FW_VERSION_FULL`, e.g. `0.2.0+1a2b3c4`), a field of `0x21`–`0x7E` |
| `board` | `XIAO`, `SUPERMINI` or `OTHER` (no other word) |
| `maxnets` | `5`, the portal list's size |

### `STATUS`

→ `OK <synced> <utc> <last> <state> <wifi> <ppw> <src> <rssi> <ssid> <ntp> <flash> <pend>`

| Field | Value |
|---|---|
| `synced` | `1` once NTP has set the ESP32's clock since power-up |
| `utc` | the ESP32's UTC time, Unix seconds; `0` until synced |
| `last` | when the last NTP sync happened, Unix seconds; `0` if never |
| `state` | the sync schedule: `IDLE` (an attempt is due), `CONNECT` (scan/join), `NTP` (waiting for NTP), `DONE`, `GAVEUP` (also while a late retry is scheduled, see `RETRY`), `NONETS` (no network known) |
| `wifi` | `OFF`, `SYNC` (on for a sync attempt) or `SCAN` (on for a `SCAN`) |
| `ppw` | portal password: `COMPILED`, `SET`, `OPEN` (none: the next portal is an **open** first setup), `LOCKED` (unreadable, or set once and since lost: the portal refuses to open) |
| `src` | the network of the last successful sync or the current join: `S` (secrets.h), `P` (portal list) or `-` |
| `rssi` | its signal at the scan, dBm; `0` if none |
| `ssid` | its SSID (hex), `-` if none |
| `ntp` | the NTP server that answered last (host name as configured, if it is 1–40 characters of `A-Z a-z 0-9 . -`; else `?`), `-` if none |
| `flash` | the longest flash write a link command caused since power-up, ms (the NMEA stall, see §5); for a `UDATA` that wrote a sector it includes the wait for the NMEA pair (§7.5) |
| `pend` | `1` while changes wait for a running sync attempt to end |

**Year 2038:** `utc` and `last` are 32-bit signed integers, like every integer field (and like the firmware's
`time_t` on Arduino-ESP32 2.x). The last time they can carry is `2147483647` = 2038-01-19 03:14:07 UTC; after it
they come out negative. That is also when this firmware stops syncing ([README](../README.md), limits: its year
guard then leaves the radio's clock alone). Both clients accept a negative `utc` or `last` and show it as
invalid (the radio tool's Status page too: the reply is not malformed); a firmware built on a 64-bit-`time_t` core
would need a new protocol version with wider fields.

### `TIME`: the clock, for the radio to set its own

→ `OK <utc> <age>`. Read-only, repeatable, allowed at any time (also during a firmware update; during the portal
it gets `ER PORTAL` like everything else).

| Field | Meaning |
|---|---|
| `utc` | the ESP32's UTC time, Unix seconds, **read from its clock as the reply goes out**, rounded to the nearest second; **`0` when it has none the radio may use**: no NTP sync since power-up, or a year outside 2024–2099 (the range in which the NMEA stream calls its time valid), or past 2038-01-19 (the 32-bit field) |
| `age` | with `utc` ≠ 0: whole hours since the last NTP sync, **0–9** (9 = nine or more). With `utc` = 0: **`0` = the ESP32 is still trying** (a sync window is open: an attempt runs or is due, `STATUS` `IDLE`, `CONNECT` or `NTP`; or it gave up but a late retry is scheduled, see `RETRY`: `STATUS` then says `GAVEUP`), **`1` = it gave up for this power-up** and nothing is due (`GAVEUP` with the late retry off, `NONETS`, or `DONE` with a time the radio may not use). Gave up ends with `SYNC` (§4), the late retry switched on (`RETRYSET`) after `GAVEUP`, a change to the network list after `GAVEUP` or `NONETS` that leaves a network on it (`ADD`, `FORGET`, `UP`, `DOWN`; see `ADD`), or a restart (the portal ends in one). Firmware before 0.2.0 (v0.1.0) always sends `0` with `utc` = 0 (as if still trying), so a client that follows this table asks as often as it always did there. |

The whole reply is at most **30 bytes** (`TS1 FFFF OK 2147483647 9*XXXX` and its LF), so it fits a monochrome
radio's 31-byte ring without pacing, and it is never paced (§3.1). `TIME` needs no `RXWIN` first.

**The radio's rule:** push the time into the radio's clock **only when `utc` ≠ 0**. With `utc` = 0 (the ESP32 is
not synced) the radio leaves its clock alone: never a stale or unsynced time. It asks again in ~20 s while `age`
is 0 (still trying, or a late retry is scheduled), and only at its hourly check when `age` is 1 (gave up). A decoder rejects `utc` = 0 with
`age` 2–9 as malformed. Otherwise it treats `utc` as it
would a GPS time (EdgeTX's `rtcAdjust` keeps the clock unless it is more than 20 s off, so the read's latency of
up to ~0.1 s does not matter). `age` is for display; the ESP32's clock drifts a few seconds a day, far inside
that threshold. A background script asks every ~65 s until the radio's clock is right, then hourly (§6.3), drains the receive buffer first, and reads the reply within
1 s (§3); the ESP32 may need up to ~0.3 s for its first reply after a pause (§1.1).

### `RXWIN <w>`: the reply window

`w` = `0` (whole replies) or `16`–`200` → `OK <w>`; anything else (missing, extra fields, not an integer of §2,
another value) → `ER ARGS` and the window stays. See §3.1. Read-only in the sense of steps 8–9 (no flash write,
no replay cache), allowed at any time (also during a firmware update; during the portal it gets `ER PORTAL` like
everything else, and the window stays). Its reply is never paced.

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

`SCAN` starts a Wi-Fi scan (Wi-Fi on at the capped transmit power; the sync attempt's scan, the same scan made
blocking, took 3.0–7.3 s on the bench with 31–42 networks in range and, in a later run, 6.8–7.8 s on all 29 sync
scans (26–51 networks); link scans took 6.2–7.2 s and 7.0–7.4 s; bench, 2026-12-13; the
firmware ends a link scan after **12 s** at most)
→ `OK RUN`, also when one already runs. The `OK` comes once Wi-Fi has started, up to ~1 s after the request (a
client's re-send then also gets `OK RUN`); the scan itself runs in the background, so `SCANR` is answered meanwhile.
`ER BUSY` while a sync is due or running (`state` `IDLE`, `CONNECT` or `NTP`). `ER SCAN` if the scan couldn't start
(Wi-Fi didn't start, the TX power cap failed, or the driver refused the scan); Wi-Fi is off again.

`SCANR <i>` reads it:
- `OK RUN` while the scan runs;
- `OK <n> <i> <rssi> <open> <ssid>` for entry `i < n`: unique SSIDs (the strongest access point of each), strongest
  first, at most 16, hidden networks left out, and so are 32-byte SSIDs (the list holds 31 bytes at most, so they
  couldn't be added);
- `OK <n>` for `i ≥ n`;
- `ER NOSCAN` before any scan, `ER SCAN` if it failed (no result within the 12 s, the TX power cap broke, or the
  Wi-Fi driver dropped it). The USB log says which, and how long it took (`[link] scan done after N ms ...` /
  `[link] scan failed after N ms: <why> ...`, with the driver's own scan-done time when it came). Every sync
  attempt's scan logs its time too (`[wifi] scan: ... N ms (...)`).
- Firmware before this change reported every scan that took over 6 s as failed (the Arduino core's own async-scan
  timeout, 300 ms × 20): on the bench that was every link scan, at 6.1 s (bench, 2026-12-13). It now waits for the
  core's scan-done mark, up to its own 10 s; since 0.2.0 up to 12 s (the slowest measured link scan took 7.2 s,
  and the core's own blocking scan waits 10 s).

### `ADD <ssid> <pass>`: add or update a portal-list network

Both hex; `pass` `-` = an open network. The password (the bytes the field decodes to) is 8–63 characters, or a
64-character key of hex digits in **either case** (`0-9 a-f A-F`, as WPA takes it; anything else of 64 characters:
`ER PASS`). Only the field's own encoding must be uppercase hex. No test join (the network may be out of range now). A known SSID keeps its
slot and gets the new password; a new one goes to the bottom.

→ `OK ADDED <slot>`, `OK UPDATED <slot>`, `OK SAME <slot>` (identical: nothing written); or `ER SSID`, `PASS`,
`FULL`, `STORE`, `UNAVAIL`.

When the list changes (`ADD`, `FORGET`, …), the firmware applies it once no sync attempt or scan is running (until
then `STATUS` shows `pend` = 1). If it knew no network before (state `NONETS`), the first network added starts a
sync window at once, as `SYNC` would; during a scan this happens as soon as the scan is over. The same goes for any
list change after the schedule gave up (state `GAVEUP`): a new or changed network gets a fresh window (before
2026-12-13 only `SYNC` or a restart reopened it). If the change leaves no network at all, the schedule parks in
`NONETS`: no sync and no radio until a network is added again.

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
if no network is known; `ER BUSY` during a `SCAN`. It also opens a fresh window when the clock has already synced:
that is how the radio tool's **Test** runs a sync on demand.

### `DIAG`: what the sync schedule is doing

Read-only, repeatable, allowed at any time (also during a firmware update). It tells a client what `STATUS` can't:
which attempt runs, which network is being joined, and why the newest window's latest attempt failed. A firmware
that predates it answers `ER UNKNOWN`.

→ `OK <win> <res> <att> <max> <cand> <ncand> <prio> <rssi> <ssid> <fail> <why> <code>`

| Field | Value |
|---|---|
| `win` | sync windows opened since power-up (power-up, `SYNC`, the periodic re-sync, the first network added, a list change after `GAVEUP`, each late retry); `0`: none yet |
| `res` | the newest window: `-` (none yet), `RUN` (open: an attempt runs or is due), `OK` (NTP set the clock in it), `FAIL` (it ended without a sync; also when the schedule parked because the last network was forgotten) |
| `att`, `max` | attempts started in the newest window, and the most that window makes: `TSYNC_MAX_ATTEMPTS`, or `1` for a late retry (`RETRY`). A window that synced keeps the attempt that did it |
| `cand`, `ncand` | the network being joined (or last joined) in the current attempt, counted from 1, and how many known networks its scan heard (at or above `TSYNC_WIFI_MIN_RSSI`); both `0` before the scan's result and when it heard none |
| `prio` | that network's place in the order the ESP32 tries (1 = top; the `NET` list with duplicates dropped); `0` if none |
| `rssi`, `ssid` | its signal at the scan (dBm) and SSID (hex); `0` and `-` if none |
| `fail` | why the newest window's latest failed attempt failed: `-` (none failed yet), `RADIO` (Wi-Fi didn't start, or the transmit power cap couldn't be set or confirmed: nothing was sent), `NONE` (the scan heard none of the known networks), `JOIN` (every network it heard failed to join), `NTP` (joined, but no NTP answer in time), `WINDOW` (the window's time ran out during the attempt; for a late retry that is its hard cap) |
| `why` | for `JOIN`, how the last failed join ended: `PASS` (the handshake failed: a wrong password, or with `code` 15 or 204 a handshake that timed out, which a weak signal also causes), `NOAP` (the access point was no longer found), `TIMEOUT` (no result within the join timeout), `OTHER`; `-` otherwise |
| `code` | the Wi-Fi driver's reason for that join's disconnect (ESP-IDF `wifi_err_reason_t`, e.g. `15` = 4-way handshake timeout), `0` if none |

`PASS` stands for the driver reasons 14, 15, 23, 202 and 204 (MIC failure, 4-way handshake timeout, 802.1X
authentication failed, authentication failed, handshake timeout), `NOAP` for 200 and 201 (beacon timeout, no access
point found); the numbers are ESP-IDF 4.4's `wifi_err_reason_t` (`esp_wifi_types.h`, checked by a `static_assert` in
`src/main.cpp`). They are hints, not proof. **15 and 204 say only that the handshake timed out**: a wrong password
ends that way, and so does a weak signal (bench, 2026-12-13: reason 15 at −66 dBm with the right
password). So the clients word `PASS` with `code` 15 or 204 as "didn't finish the login in time (weak signal, or a
wrong password)", and keep "wrong password?" for 14, 23 and 202; the USB log does the same ("handshake timed out
(weak signal, or a wrong password)"). The token stays `PASS` for both, so clients written before this split still
decode `DIAG` (they say "wrong password?" for 15 too). Before 0.2.0 the firmware log and both clients said
"wrong password?" for every `PASS`.

Reading the fields together:
- A scan that returns after the window's time ran out gives `fail` `WINDOW` with `ncand` set and `cand` `0`.
- A window that synced can still show an earlier attempt's `fail` (e.g. `RADIO` in attempt 1, `OK` in attempt 2):
  `res` decides, `fail` is history.
- `prio` counts in the list the ESP32 actually tries, so it can be lower than the entry's `NET` index when the `NET`
  list has entries marked `used` = `0`.
- `why` and `code` describe the attempt's last join only (earlier candidates that failed before it aren't kept).

The window counter lets a client tell its own window from an older one: read `DIAG`, send `SYNC`, and follow the
window whose `win` is higher. The ESP32 can't answer while a sync attempt starts (Wi-Fi on, then its scan, which
blocks its loop: ~7 s measured on the bench, up to ~11 s), so a client expects several timeouts in a row right after `SYNC`, and
again when the window's next attempt starts (§5, *When the ESP32 can't answer*).

### `PPWSET <pw>`, `PPWCLR`: the portal password

The wired link counts as physical access, so it may set or clear the setup portal's password without knowing the
old one (nothing reachable over Wi-Fi can).
- `PPWSET <pw>` (hex; 8–63 printable ASCII characters) → `OK`; `ER PPWLEN`, `PPWCHARS`, `FIXED`, `STORE`,
  `UNAVAIL`.
- `PPWCLR` → `OK`; `ER FIXED`, `STORE`, `UNAVAIL`. **After a clear the next portal session is an OPEN first setup**:
  anyone in range who saves a network first also chooses the new password. Set a new one instead when you can.

### `RETRY`, `RETRYSET <on> <min> <cap>`: the late retry

After the power-up window gave up (`GAVEUP`), the ESP32 can try again by itself every `min` minutes until the first
successful sync: the **late retry**. ⚠️ **A retry can switch Wi-Fi on in flight; a small telemetry loss is possible.**
It is **off by default**. 🟡 Unit-tested, not yet run on hardware.

- `RETRY` → `OK <on> <min> <cap>`: the settings. Read-only, repeatable, allowed at any time (also during a firmware
  update). Any field: `ER ARGS`.
- `RETRYSET <on> <min> <cap>` → `OK <on> <min> <cap>`, the new settings; or `ER ARGS`, `RANGE`, `STORE` (nothing
  changed), `UNAVAIL`. A changing command (§3 steps 8–10): replay cache, flash pacing, `ER BUSY` during a firmware
  update, the write timed as in §5. The settings it already has: `OK` without a flash write, and a running interval
  goes on.

| Field | Value | Compile-time default |
|---|---|---|
| `on` | `0` = off, `1` = on; anything else: `ER ARGS` | `0` (`TSYNC_LATE_RETRY`) |
| `min` | the interval, minutes, `5`–`240`; another number: `ER RANGE`, also with `on` = 0 | `30` (`TSYNC_LATE_RETRY_MIN`) |
| `cap` | the hard cap of one retry, seconds, `30`–`150`; another number: `ER RANGE`, also with `on` = 0 | `90` (`TSYNC_LATE_RETRY_CAP_S`) |

A wrong number of fields, or a `min` or `cap` that isn't a non-negative integer of §2 (`-30`, `030`), is `ER ARGS`.
A decoder rejects an `OK` whose fields break this table as malformed. A firmware that predates the late retry answers
both with `ER UNKNOWN`: a client then says that the ESP32's firmware needs an update.

What the schedule does with it:
- It applies only in the state `GAVEUP` and only while **no sync has succeeded since power-up**. The first success
  ends it until the next power-up; `NONETS` never retries.
- The interval counts from the moment the ESP32 gave up, or from a change of these settings made while it is in
  `GAVEUP` (any change, also of `cap` alone). A failed retry gives up again, and the next interval starts then.
- A retry is a window of its own with **one** attempt (`DIAG` `max` = 1). Wi-Fi is forced off `cap` seconds after it
  started, instead of `TSYNC_WIFI_WINDOW_S`; as with that limit, a scan still running then can take up to ~10 s more.
- `SYNC`, a list change after `GAVEUP` and the power-up window keep their full window and all their attempts. If such
  a window fails too, the interval starts again from there.
- Switching it off cancels a scheduled retry. A running one goes on as it started, whatever is changed.
- One that comes due during a `SCAN` or a firmware update waits for its end, then runs. None runs while the setup
  portal is open, and the portal ends in a restart (a new power-up window).
- Between retries `STATUS` says `GAVEUP`, and `TIME` with `utc` = 0 has `age` 0. While a retry starts, the ESP32
  can't answer (§5), as with any sync attempt.

The settings are kept in flash, with a version and a checksum. Never set: the compile-time defaults. Unreadable,
damaged, of another version or out of range: **off**; also off after a `WIPE` that failed (`ER STORE`). The setup portal edits the same settings
([wifi-setup.md](wifi-setup.md#late-retry)).

### `WIPE ERASE`: forget the portal list and the portal password

The same as holding BOOT for 10 s: the portal list and the portal password are erased (`secrets.h` and a compiled-in
password stay), and the late retry goes back to its compile-time defaults (`RETRY`); the next portal is an open first
setup. The literal `ERASE` is required (`ER ARGS` without it).
→ `OK`; `ER STORE`.

### `PORTAL OPEN`: open the Wi-Fi setup portal now

The wired link counts as physical access, so it can open the setup portal directly: no power-toggle trick, no BOOT
button. The literal `OPEN` is required (`ER ARGS` without it). → `OK`, sent before the portal starts; then the ESP32
runs the portal exactly as after the power trick (same access point, password, timeouts and TX power cap) and
restarts when it closes. Meanwhile every request gets `ER PORTAL`, so a client that re-sends after a lost `OK` sees
`ER PORTAL`: to a **re-send** (§3: an earlier send of the line got no reply, `ER CRC` or `ER FORMAT`) of this
command that means success, and both clients treat it so. Otherwise (the first send, or re-sends that only followed
`ER RATE`/`WAIT`, which weren't executed) it means the portal was already open: an error like for any other
request. `ER BUSY` while a sync window is open or a scan runs (Wi-Fi in
use: try again once `STATUS` shows `wifi` = `OFF`); `ER NOPORTAL` if the portal can't run (an unusable stored
password: recover with `WIPE ERASE` or the BOOT button). Not a changing command: no flash write, no pacing, no
replay cache.

## 5. Firmware behaviour

- **One task.** The link is read, parsed and answered in the Arduino `loop()` task, the same task that runs the sync
  schedule and the portal, so the network list is never touched by two tasks at once (no mutex needed). The NMEA
  output keeps its own higher-priority task.
- **Changes during a sync.** The sync attempt works on a copy of the priority list. Changes are applied to the copy
  only while no attempt runs (`pend` = 1 meanwhile).
- **Flash writes and the NMEA stream.** On the single-core ESP32-C3 a flash write disables the cache, so no task runs
  from flash until it ends; the UART keeps sending what is already in its 128-byte hardware FIFO. EdgeTX switches its
  GPS baud rate after ~200 ms without a byte. So a changing command waits for the NMEA task to queue a sentence pair
  (~100 ms, 120 ms at most) and starts writing right after it: the ~82 ms the pair takes on the wire then
  count towards the stall, and the line goes quiet only if the write takes more than ~280 ms. A typical NVS write
  takes a few ms; one that has to erase a 4 KB sector takes typically tens of ms, rarely more (flash datasheets allow
  a few hundred ms per sector erase). If it ever exceeds that, EdgeTX cycles its baud rates and re-locks within ~10 s
  (`test/test_edgetx_timing`); no wrong time results. Each write's duration is logged on USB
  (`[link] flash write: N ms`) and the longest is in `STATUS` (`flash`), so you can measure it on the bench. Both are
  **wall-clock** time from the write's start to its end, so they include time other tasks ran meanwhile: the 325 ms
  of an `ADD` that ran right as a join started (bench, 2026-12-13) is mostly the Wi-Fi tasks' work, not time with the
  cache off, and says nothing about the NMEA line by itself. The NMEA side is measured apart (next item).
- **Wi-Fi and the NMEA task.** The NMEA task runs at priority **24**, above the Wi-Fi task (23) (`TSYNC_NMEA_TASK_PRIORITY`;
  3 before 0.2.0). At 3, the Wi-Fi driver's CPU-bound work as a join starts (it holds `loop()` 0.32–0.38 s
  there, measured) could hold the task off too: on the bench the task didn't hand the link's pin over for more than
  300 ms during a join (after a trial confirmation's flash write), and with pairs 300+ ms apart the GPS line idles
  ~220+ ms, past EdgeTX's ~200 ms. Nobody captured GPIO21 then, so how often every join did this is unknown. The
  firmware now measures its own side: the USB log names every gap of more than **280 ms** between two pairs
  (`[nmea] two pairs N ms apart ...`, with what ran: a sync attempt, a link scan, an update) and each attempt's longest
  (`[nmea] longest pause between two pairs during the attempt: N ms`; 100 = none). A flash write still stops the task
  (cache off), whatever its priority.
- **Silent during the portal**: requests get `ER PORTAL` and nothing else happens. The portal ends in a restart.
- **The boot.** UART0 is started early in `setup()`, so its TX pin idles high from then on; replies only start once
  `loop()` runs. Before that the ESP32's ROM prints its boot banner on **GPIO21** (the NMEA line, as before), not on
  the link's TX. In auto mode (§1.1) the link's TX pin carries the NMEA stream from early in `setup()` on (the NMEA
task starts before the BOOT-button window: ~0.3–0.5 s after power-up, est. from the code; it does not wait for the
end of `setup()`). On a **trial boot** (a new image after `UAPPLY`, §7.4) the boot's sync attempt waits until the
first link request has confirmed the image and its reply is out, **2 s** after `setup()` at most, and then while the
radio goes on asking (until 1 s passes without a request, 3 s after the confirmation at most), so the confirmation
(a flash write) happens with Wi-Fi off and the tool's next question is answered before the scan. Off means the
driver stopped: since 0.2.0 a trial boot switches Wi-Fi off right after reading its network list (before, the
driver stayed started but idle in station mode until the confirmation, in 5 of 6 confirmations on the bench (2026-12-13),
and the log line `[ota] confirmed with Wi-Fi off` overstated it; it now says `off` or `on` as it was). The BOOT-button window (3 s, [wifi-setup.md](wifi-setup.md)) is skipped after a **software**
restart (`UAPPLY`, the portal's end), which nobody can time a button press to; power-up, the RESET button, a
USB port-open reset, a crash or a brownout still wait for it, and the quick-power-ups gesture is unchanged. A crash dump (panic handler) would come out on the link's TX: the radio's tool ignores such lines
  (no `TS` frame, no valid CRC).
- **NTP.** Once joined, the firmware's own NTP client (since 0.2.0; [`ntp_client.h`](../lib/tsync_core/src/ntp_client.h))
  looks up all three servers at once, `time.cloudflare.com`, `time.google.com`, `pool.ntp.org`
  (`TSYNC_NTP_SERVER_1..3`), then asks the first at once, the second from 1.333 s and the third from 2.667 s, and
  from then on sends one request every 0.667 s to the server asked least recently, never asking one address more
  often than every 2 s (ntpd's default rate-limit guard time; two names that share an address count as one), until
  a reply checks out (server mode, stratum 1–15, not unsynchronised, an answer to
  one of its own requests, which carry 64 random bits as their transmit time, read within 1 s of being asked for).
  That reply sets the clock, corrected for half the round trip, and the attempt ends at once. A reply read later
  than 1 s (held up on the way, or read late) is not used, as its time could be off by up to half its round trip;
  the server is just asked again; a lost exchange costs ~0.7–1.3 s. A kiss-o'-death reply stops
  that address being asked in this attempt; a failed DNS lookup is retried after 1 s. The attempt still ends at 30 s
  (`TSYNC_NTP_TIMEOUT_S`) without an answer. Before 0.2.0 lwIP's SNTP client asked one server at a time
  after a random 0–5 s start delay and waited 15 s before the next: on the bench (2026-12-13) about 1 exchange in 8
  with the first server was lost, each loss cost 15 s and two losses the whole 30 s attempt. The USB log names the
  server that answered (`[ntp] UTC … via <server>`); when that wasn't the first request's quick answer, an
  `[ntp] answered after N ms: …` line follows, and on `[ntp] timeout` the same list shows each server's address (if
  DNS gave one) and what it did, with when each request went out in ms after the `[wifi] connected` line
  (`answered (sent at 1333 ms)`, `asked, no answer (2 requests, sent at 0, 2000 ms)`, `no address (DNS failed N
  times)`, bad replies such as `round trip over 1 s`, a kiss-o'-death).
- **Wi-Fi.** `SCAN` and `SYNC` switch Wi-Fi on outside the power-up window, at the same capped transmit power, only
  when you ask for it from the radio. Don't run them in flight. The late retry (§4 `RETRY`), if you switch it on, does
  so by itself, possibly in flight; the periodic re-sync (`TSYNC_RESYNC_HOURS`) too. Both are off by default.

### When the ESP32 can't answer

The link is answered from `loop()`, so whatever blocks `loop()` delays every reply. A request that arrives meanwhile
isn't lost: it waits in the link's 2048-byte receive buffer and is answered, in order, when `loop()` runs again. A
client that re-sent the same line during the hold-up gets one reply for the copies that queued back to back (the
firmware skips a request identical to the one it just answered from the same backlog), and one reply per different
line. The boot counts as such a hold-up (the link's UART receives from early in `setup()`), and so does a reply held
for the pin (below): there the held reply is the answer, and copies of its request that queued behind it get none.
The exception is the 100 ms settle wait after the auto mode's pin switch (§1.1): a line that arrives during it was
not queued when the backlog was read and gets its own reply, so the clients send nothing into it (they wait for the
reply after its lone LF).
Before 0.2.0 every copy got its reply: a 68–88-byte burst after `SYNC`, more than a 31-byte ring holds
(bench, 2026-12-13). Measured on the bench (2026-12-13, XIAO ESP32-C3, 26–51 networks in range) where
marked, else from the code:

| When | Silent for | Why |
|---|---|---|
| **A sync attempt starts**: right after `SYNC`; after power-up and every restart (after `UAPPLY` only once the confirming request and the radio's follow-up are answered, or 2 s after `setup()` with no request); after the first network is added to an empty list (`NONETS`, see `ADD`) or any list change after `GAVEUP`; again for the window's next attempt, `TSYNC_RETRY_INTERVAL_S` (30 s) after a failed one; and at each late retry, if it is on (§4 `RETRY`) | **7.1–7.6 s** measured on the link after `SYNC` (bench, 2026-12-13: 7.09 / 7.57 s; an earlier run that day measured 3.1–4.4 s, when about half the scans were fast); up to **~8.2 s** with the slowest scan seen; at most **~11 s** | the attempt's start runs in one go: Wi-Fi on and the wait for the driver (≤ 1 s), the blocking scan (bench, 2026-12-13: **6.8–7.8 s** on all 29 sync scans and 3 link scans, in 0.2 s steps; bench, 2026-12-13: 3.0 s on 3 of 7 boots; the Arduino core waits ≤ 10 s for it), then the join's start, which holds `loop()` another **0.32–0.38 s** (bench, 2026-12-13) |
| After a restart | the boot: **~3.4 s** measured to the first reply after a USB port-open reset (3.39 s, twice). After a software restart (`UAPPLY`, the portal's end) the 3 s button window is skipped: **0.59 s** measured from `UAPPLY`'s `OK` to the first reply, for a request that came within ~0.5 s (bench, 2026-12-13); a request after that waited out the boot's sync attempt (above), so the radio tool, whose first `HELLO` went 1 s after the `OK`, had its answer (reboot → `UINFO`) 8.45–8.85 s after it (bench, 2026-12-13). Since 0.2.0 a trial boot holds that attempt until the confirming request is answered (2 s at most) and the radio's follow-up with it (1 s without a request ends it, 3 s at most), and the tool sends its first `HELLO` 0.2 s after the `OK`, then every second: reboot → `UINFO` within ~1.5 s is expected (est.: 1.35 s on the emulator with a 0.3 s boot; not yet measured on the board). A backlog queued during the boot is answered in order, at most **10 requests a second** (§3 step 6, counted when answered): the bench's port-open boot answered 13 queued `TIME`s with 10 `OK` and 3 `ER RATE` | `setup()` runs before `loop()`; at power-up it waits 3 s for the BOOT button |
| `SCAN`'s own reply | ≤ ~1 s | Wi-Fi start before the scan; the scan itself runs in the background |
| A join moving to the next candidate | ≤ 0.3 s | it waits for the previous join's disconnect |
| A changing command (`ADD` …) | ≤ 120 ms + the flash write (a few ms; 19–31 ms measured with a sector erase; once **325 ms**, wall-clock, as a join started: bench, 2026-12-13) | it waits for an NMEA pair first (§5, *Flash writes*) |
| A `UDATA` sector chunk (§7) | ≤ 100 ms + 19–31 ms measured | as above |
| The first request after ≥ 90 s without one (auto mode, §1.1) | the reply comes within ~0.3 s | the pin switch |
| A reply whose pin hand-over takes longer than 0.3 s (auto mode) | until the NMEA task hands the pin over; nothing more is read meanwhile and no sync attempt starts | the reply is held, not dropped (the bench dropped one on 2026-12-13: the hand-over took more than 300 ms during a join; the tool re-sent and recovered ~1 s later). Rare now that the task outranks Wi-Fi. The hold counts as one loop hold-up (the stamps of the replay cache and of a paced reply move on by it once the reply is out), so a re-send gets the cached reply and the next piece is still there |
| The Wi-Fi setup portal | answers `ER PORTAL`, with gaps while the portal scans (not measured) | WiFiManager's blocking scan |

What a client does:
- **No reply is "busy", not "gone", for 15 s.** It re-sends as §3 says; after 3 tries it may send the request again
  (a new id) if the command is safe to run twice (`HELLO`, `STATUS`, `DIAG`, `TIME`, `NET`, `SCANR`, `SYNC`, `SCAN`,
  `RETRY`, `UINFO`, `UBEGIN`), and only after **15 s without any reply** in a row does it report that the ESP32 doesn't answer
  (and show the wiring checklist). In particular after `SYNC`, after `ADD` to an empty list, and in the first ~15 s
  after the ESP32 was powered.
- A changing command whose tries all went unanswered may still have run (late, from the buffer; its own re-sends
  then hit the repeat cache, §3 step 8): read the list again before sending it again. A repeat is harmless anyway:
  `ADD` says `SAME`, `RETRYSET` sets the same values, and `FORGET`/`UP`/`DOWN` carry slot and SSID, so a stale one
  gets `ER NOSUCH`.
- **Ignore late replies** to earlier ids (§3: a reply whose id isn't the request's is not its answer), and lines
  that don't parse: after a silence, late replies to different lines can arrive back to back, more than a
  monochrome radio's 32-byte ring holds, and its next reply may arrive damaged (a re-send follows). A monochrome
  client waiting for a paced reply sends one `+` line and doesn't re-send during the silence: the pending reply
  survives the hold-up (§3.1 step 4).
- **A lone LF is the pin switch, not a reply's bytes** (§1.1): a timeout within 200 ms of one waits for the reply
  instead of re-sending.
- `tools/lua_link.py` does this in `sync`, `scan`, `test` and `update`; its one-shot commands (`hello`, `status`, …)
  give up after the 3 tries with a hint to try again. The radio tools do it too (§6.1, §6.2; since 0.2.0: before,
  the colour tool's Status page said *No answer* and opened *What to check* at the first request without a reply
  after 3 tries, e.g. right after *Sync now*, and the monochrome tool re-sent `RXWIN` and the request on every
  timeout, whose late replies then overflowed its 31-byte buffer).

## 6. The radio tool

`radio/SCRIPTS/TOOLS/TimeSync/` goes to the SD card as `/SCRIPTS/TOOLS/TimeSync/`; it shows up in *SYS → Apps* (colour)
or *Tools* (monochrome) as **TimeSync**. `main.lua` holds only the `-- TNS|TimeSync|TNE` header (EdgeTX lists a tool
by it) and a launcher: where the `lvgl` module exists (colour radios, `lua/CMakeLists.txt:45-49` @v2.12.6 ✅) it
loads `color.lua`, otherwise `mono.lua` (§6.2), with `loadScript`, and returns that tool's table. If the file is
missing it shows which one and waits for *RTN/EXIT*. Neither tool is compiled on the other kind of radio.

### 6.1 The colour tool

EdgeTX 2.12.6 or later (LVGL tool API, `useLvgl = true`), any colour screen: the layout follows `LCD_W` (800×480,
480×272, 480×320, 320×480 and 320×240 are tested; narrow screens wrap rows and stack fields). In *SYS → Hardware*,
set the AUX port the ESP32 is wired to to **LUA**: on a one-connector GPS port route that port is normally **GPS**,
so switch it for the visit and back afterwards; on the [LUA-only route](lua-only-route.md) it stays **LUA**; with two
connectors the link's port is **LUA** and the NMEA one **GPS** (only one port per mode). The tool reads which port
has which role from the radio's settings (below) and names the real ports; it assumes neither AUX1 nor AUX2.
Screens:

- **Status**: synced or not, the ESP32's UTC time and the last sync, the network and its signal, the NTP server,
  the Wi-Fi state, the portal-password state. Buttons: *Test*, *Sync now*, *Networks*, *Portal password*, *Open
  portal* (confirmation), *Late retry*, *Wipe*, *Update firmware*. When the schedule gave up without a sync it asks
  `RETRY` once and says whether a late retry is on, and how often.
- **Test**: runs a sync now (`SYNC`, then `DIAG` and `STATUS` about once a second) and shows each phase: scanning,
  joining a network (its place in the try order, its signal), waiting for NTP, an attempt that failed and why, then
  *synced* or *failed* with a reason and what to do. It then compares the clocks: the radio's clock is local time,
  so the tool reads the radio's *Time zone* (and *Adjust RTC*, and the serial ports' modes) from the saved settings
  file `/RADIO/radio.yml` (EdgeTX 2.12 has no Lua call for the time zone), converts, and shows the difference Δ in
  seconds (±2 s): **|Δ| ≤ 20 s** is fine, EdgeTX leaves its clock alone; **more than 20 s** and EdgeTX corrects it
  at its next once-a-minute check, from the GPS port. In that case the tool keeps watching for about two minutes
  and reports when EdgeTX corrected its clock: that proves the GPS wire, which nothing else can (EdgeTX's
  `getTxGPS()` takes the fix and satellite count from GGA, and this firmware's GGA always says "no fix", so it reads
  the same with or without a GPS stream). Without the time zone it shows both clocks. A GPS port seen while the
  tool talks on the LUA port means two connectors: separate wires, and the ESP32 keeps sending NMEA during the test.
  A GPS port and no AUX port in LUA mode while the tool talks means one connector switched to LUA before `radio.yml`
  caught up (it is written up to 15 s later): no watch, since EdgeTX reads no time there now; the page says to set
  the port back to GPS after the tool. It warns when no
  port is in GPS mode (whichever port that is). With a firmware that predates
  `DIAG` the test still runs, with the phases `STATUS` can tell.
- **Test in the LUA-only route** (a LUA port, no GPS port, and `radio.yml` read: with the settings unread, or lagging
  a port change, the tool doesn't assume this route): after the sync it reads `TIME` (`STATUS` on a firmware
  without it) and shows the difference with what `tsync.lua` will do: more than 20 s and EdgeTX corrects it when
  the Global Function next sends the time (it is paused while the tool is open). No GPS watch. **Set the clock
  now** (shown when the clock is more than 20 s off and the firmware has `TIME`): a fresh `TIME`, then the two
  values `tsync.lua` sends, on the same *Date* sensor (id `0x5453`, subId 0, instance 1; date then time,
  `UNIT_DATETIME`), skipped in the minutes EdgeTX skips; 1.5 s later another `TIME` and the page says whether EdgeTX
  took it (|Δ| ≤ 3 s). With a firmware without `TIME` (v0.1.0) it says that `tsync.lua` can't work until the
  firmware is updated, instead of the verdict. On a radio that has GPS mode (`getTxGPS()` returns a table; nil
  without `INTERNAL_GPS`, `lua/api_general.cpp:1464-1483` @v2.12.6 ✅) the page and *What to check* add that a
  one-connector GPS port route user switches the port back to GPS and needs neither the script nor the sensor. Pushing from the tool is safe: the background script is paused, so nothing else uses
  EdgeTX's once-a-minute window meanwhile, and EdgeTX's own rules still decide; a push that lands while the window is
  closed is ignored and the page says to try again in a minute. The warnings: *Adjust RTC* off; no Global Function
  running `tsync` (from `radio.yml`'s `customFn`: `func: PLAY_SCRIPT`, `def: "tsync,<enabled>,<repeat>"`, switch
  `ON`; or `radioGFDisabled: 1`); no *Date* sensor in the current model (`model.getSensor`, every slot: 60 on most colour radios, 75 on the STM32H7 ones such as the TX16S MK3).
- **What to check** (opens by itself the first time `HELLO` gets no answer for 15 s, and from the Status page while the
  ESP32 doesn't answer): a short checklist (the ESP32's port = LUA, its *Port power* ON, the wiring, an NMEA firmware
  build, the bench test), naming the ports as set. With a GPS port and no AUX port in LUA mode it takes the install
  for one connector on the GPS port route: switch **that** port to LUA for the tool, then back to GPS (and, for two
  connectors, the link's port to LUA instead); it never asks for a role on the other AUX port. With GPS on one AUX
  port and LUA on the other it shows the two-connector list (NMEA from GPIO21, the diode only where the ESP32 can be
  unpowered), with a note for a one-connector install that has a LUA port left over. What a script can find out is
  marked: the port modes from `/RADIO/radio.yml`, on EdgeTX 3.0 which port is in LUA mode (`serialGetLuaPort()`;
  EdgeTX 2.12 can't tell a script that), and the power of the port the ESP32 is on (the GPS port with two
  connectors) live from `serialGetPower` where it exists. Radios without a switchable AUX 5 V,
  and the simulator, have no `serialGetPower`: the mark then says "not switchable: check your wiring" (unless the
  saved setting says ON), never "OFF". EdgeTX writes a changed setting to `radio.yml` up to 15 s later, so after
  changing a port, reopen the page; where the live LUA port clashes with the file, the second mark says so. In the
  LUA-only route the list is that route's: the LUA port, its *Port power* (the ESP32 takes its power there), *Adjust
  RTC*, the Global Function, the *Date* sensor (with a **Create the Date sensor** button on EdgeTX 3.0, which has
  `model.setSensor`; on 2.12 how to discover it or add it by hand), the one-connector wiring, the firmware.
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
- **Late retry**: reads the settings with `RETRY`; a switch, and the interval and the hard cap picked from lists; *Save*
  sends `RETRYSET`; nothing changes before that. `ER UNKNOWN`: the firmware has no late retry, update it. A *Save*
  without a usable reply may have worked, so the page reads the settings again.
- **Update firmware**: the `*.bin` files in `/SCRIPTS/TOOLS/TimeSync/update/` with what they are, then the transfer
  with a progress bar and *Cancel*, and the result (§7).
- **Wipe**: with a confirmation.

The tool drains the LUA port's receive buffer when it starts (bytes that arrived while no script read them), polls
without blocking (each `run()` reads what has arrived and returns), and never calls `serialSetPower` (absent in the
simulator; the ESP32 is powered from the port it is on, which the user switches on).

The link (`link.lua`, §3): one request in flight, a 1 s timeout, 3 tries of the same line. On top of that the tool
follows §5 (*When the ESP32 can't answer*), since 0.2.0:
- **Whole replies.** `RXWIN 0` goes out before the first request, and again before the re-send after a timeout that
  ended in a cut reply (a line starting `TS` without its LF: the first piece of a reply paced by a window that a
  monochrome tool or a bench client left, §3.1); the cut piece is dropped so it can't spoil the next line. The tool
  doesn't wait for `RXWIN`'s reply (the ESP32 handles lines in order) and ignores it, so `ER UNKNOWN` (no pacing at
  all) and `ER PORTAL` change nothing.
- **The pin switch's LF.** A timeout less than 200 ms after a lone LF waits until then for the reply (once per send,
  `link.lua` `SETTLE`, §1.1); before (bench, 2026-12-14), the re-send went out during the switch's settle wait and
  got a reply of its own, a wasted try.
- **15 s of silence before "No answer".** Every reply, to any id, counts as heard. The silence counts from the
  last reply or from the first line sent after it, whichever is later, and also restarts with the first line sent
  after 5 s of sending nothing (`link.lua` `heard`, `IDLE_GAP`): a page that asked nothing for a minute has not
  heard a minute of silence. A request whose 3 tries go
  unanswered is a busy ESP32 until 15 s passed without any reply: the commands safe to run twice (`HELLO`, `STATUS`,
  `NET`, `RETRY`, `SCAN`, `SCANR`, `SYNC`, `UINFO`) are sent again with a new id, and the pages show *No reply yet: the ESP32
  may be busy*; a changing command (`ADD`, `FORGET`, `UP`, `DOWN`, `PPWSET`, `PPWCLR`, `RETRYSET`, `WIPE`, `PORTAL`) is not
  sent again and says *No reply yet: the ESP32 is busy ... and may still do it*. Only then does the tool say *No
  answer from the ESP32* (and open *What to check* once, if `HELLO` was the request). (2026-12-13: before,
  the count started at the last reply, so the first silence after a minute on a page that sends nothing, e.g. the
  window's next attempt meeting *Add from scan* or *Up*, said *No answer* at once; and a changing command said *No
  answer* after its 3 tries whatever the silence.) After `SYNC`'s `OK`, and after a list change while `STATUS` said `NONETS` or `GAVEUP` (or the
  list read empty), both of which start a sync attempt (§4 `ADD`), the text for those 15 s is *Sync attempt
  starting...*. The *Test* page has its own 15 s rule (`selftest.lua`, `STOPPED`).
- **Add from scan.** `SCAN`'s `OK` comes once Wi-Fi started (up to ~1 s) and a repeat gets `OK RUN`, so a timeout
  sends it again (above); `ER BUSY` (a sync is due or running) is retried every second for up to 15 s from the first
  `SCAN`. The give-up (15 s without a result) counts from `SCAN`'s `OK`, not from the button.
- **Update** (§7, `update.lua`): `UBEGIN` without any reply is retried for 15 s (a repeat restarts at chunk 0) before
  "No answer"; after the restart, a `UINFO` without reply is asked again past the 30 s while a reply came less than 15 s
  ago (the confirming `HELLO`, then the new firmware's first sync attempt silences it: bench, 2026-12-13), up to
  45 s after `UAPPLY`.

### 6.2 The monochrome tool

128×64 and 212×64 screens, EdgeTX 2.12: `lcd.*` drawing and `EVT_VIRTUAL_*` keys only, the standard 6×8 font (21 or
35 characters a line, 7 lines under the title). A menu: *Status*, *Test clock*, *Sync now*, *Networks*, *Setup
portal*, *Setup check*, *Late retry*, *Help*; *ENTER* opens or acts, *RTN/EXIT* goes back, *NEXT/PREV* scroll or move the cursor.

- **Memory.** `mono.lua` is the core (the link, the menu, drawing); each page group is its own file, loaded with
  `loadScript` when a page opens and dropped (and the heap collected) when the menu shows: `monostat.lua` (Status,
  Sync now), `monoclk.lua` (Test clock), `monochk.lua` (Setup check), `mononet.lua` (Networks, Setup portal),
  `monolate.lua` (Late retry), `monohelp.lua` (Help). It
  doesn't load `link.lua`: it checks a reply's CRC, id and field count, and the page reads the fields it shows. On
  the host (LUA_32BITS, 64-bit pointers: an upper bound) the launcher, the core and the largest page keep 38 KB from
  source and 28 KB from stripped bytecode; compiling a page peaks at 47 KB.
- **The link.** One request at a time. Before its first request it sends `RXWIN 24` (§3.1); `TIME` goes without
  (never paced; replies of up to 30 bytes never are). It drains the port before each request, drops noise in front
  of `TS1 `, and puts a paced reply together: each 24-byte piece is asked for **once**, with `+<bytes so far>`, as
  soon as it is complete; a reply that keeps coming in pieces extends the 1 s timeout. At the timeout (since
  2026-12-13, following §5):
  - **bytes came but no reply** (noise, a cut or garbled line, a restart that forgot the window): `RXWIN 24` again,
    then the request again (3 tries). The one copy sent into a silence (next item) is not one of them: it is a
    re-send (`PORTAL OPEN`'s `ER PORTAL` counts as done after it), but the backlog it waits for can overrun the
    31-byte ring once, and that must still leave two tries (bench, 2026-12-13: while the copy counted, an overrun and one more unmatched line ended in *No answer ... check the wiring*
    0.6 s before the next request worked). After the 3 tries the tool says *Garbled reply* if a reply's start
    (`TS1 `) came, and *No answer* only if nothing or noise alone did (since 0.2.0; before, *No answer* either way);
  - **nothing came** (the ESP32 is busy: a sync attempt's start, a scan): a hold-up, not a lost line. The firmware
    keeps the half-sent reply and answers a queued line after the silence, so the tool sends no `RXWIN`, no second
    `+` and never `SYNC` again; it sends the request once more (one copy that the firmware would drop as a repeat
    if the first is still queued) and keeps waiting; *No answer* comes only after 15 s without any reply. A cut
    `SYNC` reply from a firmware that still paced short replies counts as started. A piece still missing **12 s**
    after its `+` (longer than any hold-up, so it won't come: the `+` was damaged on the wire, or the piece expired
    on a firmware before the stall-safe timers) is treated like bytes without a reply: `RXWIN 24` and the request
    again (2026-12-13: before, it waited for the 15 s and said *No answer*).
  - **a lone LF** (a read of CR/LF only; not the LF of a CR LF line end) counts as neither: it is the auto mode's
    pin switch, and the reply follows 100 ms later (§1.1). A timeout less than 200 ms after it waits until then
    (once per send, `SETTLE`), with no `RXWIN`, no copy and no try. Before (bench, 2026-12-14) it counted as bytes:
    an LF in the last ~100 ms before a timeout made a try, sent into the firmware's settle wait, whose reply came
    right behind the first one, 41 bytes in one burst, an overrun (10 of 16 power-ups with the tool open; a try
    used up, no wrong data shown).
  - **80 s without a request** (the menu, a page that asks nothing): `RXWIN 24` again before the next one, because in
    auto mode the ESP32 hands its pin back to NMEA after 90 s and resets the window to 0 (§3.1 step 1); without it
    the next long reply came whole and overflowed the 31-byte buffer (2026-12-13).

  Before, it sent `RXWIN 24` and the request again on every timeout and asked for a piece again after 0.2 s without
  bytes: after a stall the firmware answered every one of those lines, and the replies overflowed the 31-byte
  buffer (bench, 2026-12-13). `ER CRC` and `ER FORMAT` re-send; `ER RATE`/`ER WAIT` wait 1 s/0.5 s and re-send.
  `ER UNKNOWN` to `RXWIN` (a firmware without it) is remembered and shown: update the firmware.
- **Status**: `HELLO` once, then `STATUS` every 2 s (*No reply yet: busy?* during a silence). **Sync now**: `SYNC`
  once, then `STATUS` every second until DONE, GAVEUP or NONETS after the window ran (the silence while the attempt
  starts is shown as *the ESP32 doesn't answer while it scans: waiting*; *stopped answering* only after 15 s without
  a reply; give-up after 190 s). *Status* also asks `RETRY` once when the schedule gave up without a
  sync, and names the interval if a late retry is on. **Late retry**: `RETRY`, then `RETRYSET` on *Save*. **Networks**: `NET 0, 1, ...`; on a portal entry *Up*, *Down*, *Forget* (asks first).
  **Setup portal**: `PORTAL OPEN` after a confirmation.
- **Test clock**: `TIME` against the radio's clock (`getRtcTime`, or `getDateTime`; local) minus the *Time zone*
  from `/RADIO/radio.yml`. *ENTER* with more than 20 s off: a fresh `TIME`, the two `tsync.lua` values (the *Date*
  sensor must exist), and a check 1.5 s later, as on the colour tool.
- **Setup check**: from `radio.yml` (a small reader of its own: top-level keys, `serialPort`'s modes and
  `customFn`'s entries) and the model: a port in LUA mode, *Adjust RTC*, the Global Function running `tsync` (switch
  `ON`, enabled; any enabled entry counts; not with `radioGFDisabled: 1`), the *Date* sensor (*ENTER* creates it with `model.setSensor` on EdgeTX 3.0). Nothing is sent.
- **No text entry** (`popupInput` is compiled out) and **no firmware update** (USB only): add networks in the setup
  portal.

### 6.3 The background clock (`tsync.lua`)

`radio/SCRIPTS/FUNCTIONS/tsync.lua`, run as a Global Function (*Lua Script* `tsync`) for the
[LUA-only route](lua-only-route.md); it uses only `TIME`. It does nothing for the first 61 s after power-on (EdgeTX
ignores clock updates then), then about every 65 s until the radio's clock is confirmed right, then once an hour
(below): drains the port, sends `TIME`, reads the reply for 1 s (one
re-send, held off until 200 ms after a lone LF, §1.1), accepting the auto mode's LF LF and noise in front of it, checks the CRC and the id, drops a reply read
more than 0.5 s after its deadline (it may have waited in the buffer while the script didn't run: the time pushed
is never more than ~2.5 s old), and with `utc` ≠ 0 hands the date and then the time to EdgeTX on the *Date* sensor id `0x5453` ("TS", outside the FrSky ranges),
subId 0, instance 1, as `UNIT_DATETIME`, built with integer operators only. It pushes nothing in the minutes EdgeTX
skips (00:00 and 23:59 UTC: it asks again at 00:01:01). `utc` = 0 with `age` 0 (the ESP32 still tries, or has a late retry scheduled): asks again in 20 s; with `age` 1 (it gave up for this
power-up, §4): in an hour. `ER`: 65 s. No answer: it
backs off (65, 130, ... s, at most 300 s). No serial port, or `serialRead` returning nothing: it just waits.
**Confirmed:** right after each push it takes `d` = `getRtcTime()` (the radio's local clock, whole seconds) −
(`utc` + the seconds since the request); the clock is right when −50420 ≤ `d` ≤ 50420 and (`d` + 20) mod 900 ≤ 40 (a time
zone, ±14 h in 15 min steps, ±20 s) and `model.getSensor` shows the *Date* sensor. Then it asks next an hour after
its last request (whatever the answer: a timeout, `ER` or `utc` 0 doesn't make the clock wrong); a push that fails
the check puts it back on the 65 s pace. Every load starts unconfirmed, so it always pushes once
([lua-only-route.md](lua-only-route.md#when-it-stops-asking)). EdgeTX 2.12.6's own test build runs it as a
Global Function on an X10 and a Boxer target (`test/edgetx/run.sh`, `test/edgetx/tsync_real.cpp`). Host
heap: 9 KB kept from source, 3 KB from stripped bytecode.

## 7. Firmware update over the link

The radio can install a new ESP32 firmware from its SD card: physical access to the radio is the authority, as for
the rest of the link. There is no Wi-Fi update of any kind (the portal's `/update` stays blocked). 🟡 Bench-tested on an
ESP32-C3, not yet in a radio.

### 7.1 The image

The file is the **app image** `firmware-<env>.bin` that CI and `tools/merge_bin.sh` publish (not `merged-*.bin`,
which starts with the bootloader, nor `update-*.bin`, which starts with the otadata: both are for USB, and both clients
recognise them by their content and say so). The ESP32 checks its first **352 bytes** before it writes anything to flash:

| Offset | Bytes | Must be |
|---|---|---|
| 0 | 1 | `0xE9`, the ESP image magic |
| 1 | 1 | segment count 1–16 |
| 12 | 2 | chip id `0x0005` (ESP32-C3), little-endian |
| 23 | 1 | `1`: a SHA-256 digest of the image is appended (its last 32 bytes) |
| 24 | 8 | the first segment: load address `0x3C000000`–`0x3C7FFFFF` (flash data), length ≥ 320; both unsigned 32-bit, little-endian (a length of 2³¹ or more passes) |
| 32 | 4 | `0xABCD5432` (the IDF's `esp_app_desc_t`), little-endian |
| 288 | 64 | the **TimeSync descriptor**: `TSYNC-IMAGE 1 <board> <variant> <version>`, NUL-padded |

The descriptor is a 64-byte string the firmware places right after the IDF's app descriptor (section
`.rodata_custom_desc`); the running firmware reads its own copy for `HELLO`/`UINFO`. `<board>` is `XIAO`,
`SUPERMINI` or `OTHER`, `<variant>` `NMEA`, `CRSF` or `NOLINK` (an NMEA build with `TSYNC_LUA_LINK` 0), `<version>` 1–32 bytes of `0x21`–`0x7E` except `*` (e.g.
`0.2.0+1a2b3c4`: the version in `config.h`, plus the git commit when the build had one, and `-dirty` if the work tree
had uncommitted changes). Single spaces, NUL after
the version, NULs to the end. The board and variant must equal the running firmware's: a XIAO image never goes onto
a SuperMini (the LED pin and the board identity differ), and a CRSF or NOLINK image would leave no Lua link to undo it
(nor to confirm it: such a build confirms itself at boot, §7.4).

The **announced hash** is the image's own appended digest: SHA-256 of every byte but the last 32, which are that
digest. The radio reads it from the end of the file (no hashing in Lua); `tools/lua_link.py` also recomputes it.

### 7.2 The exchange

```
UINFO                         -> OK <fw> <board> <variant> <max> <boot> <sess>
UBEGIN <size> <sha256>        -> OK <chunk> <count>
UDATA <seq> <base64>   (xN)   -> OK <next>          or ER GAP <next>
UEND                          -> OK                 (received, hashed, verified)
UAPPLY                        -> OK, then the ESP32 restarts into the new firmware
UABORT                        -> OK                 (discard, any time)
```

- **`UINFO`**: `fw`, `board` as in `HELLO`; `variant` `NMEA` (the only build with the link: no other word); `max` the largest image the inactive slot holds, bytes
  (`0`: no update possible); `boot` `NEW` (this boot confirmed a freshly installed firmware, §7.4), `RB` (an update
  was rolled back: the slot it went to is marked invalid; it stays so on every boot until a later update rewrites
  that slot) or `-`; `sess` `IDLE`, `RECV` (receiving) or `READY`
  (verified, waiting for `UAPPLY`).
- **`UBEGIN <size> <sha256>`**: `size` in bytes (≥ 384, ≤ `max`), `sha256` the announced hash as a text field
  (64 uppercase hex digits = 32 bytes). `max` is the slot size, but at most 9999 × 156 bytes (`seq` has at most four
  digits; the default slot, 1310720 bytes, is below that). Starts a new session (an old one is discarded first). No flash write yet.
  Reply: the chunk size, **156**, and the number of chunks, ⌈size / 156⌉. `ER BUSY` while Wi-Fi is in use (a sync
  window is open or a scan runs: retry once `STATUS` shows `wifi` = `OFF` and `state` isn't `IDLE`/`CONNECT`/`NTP`),
  `ER SIZE <max>`, `ER NOOTA` (no inactive OTA slot), `ER FLASH` (the slot couldn't be opened).
- **`UDATA <seq> <base64>`**: chunk `seq` (decimal, 0 … count − 1): bytes `156·seq` up to 156 of them (the last
  chunk is shorter), **base64** (RFC 4648 alphabet `A–Z a–z 0–9 + /`, `=` padding, no line breaks; unused bits zero)
  — at most 208 characters, so the longest line is 234 bytes. Chunks must arrive in order:
  - `seq` = `next`: taken; reply `OK <next>` with `next` one higher.
  - `seq` < `next`: a repeat; nothing done; `OK <next>`.
  - `seq` > `next`: a gap (a line was lost); nothing done; `ER GAP <next>`: send again from `next`.
  - Once 352 bytes are in, the head is checked (§7.1): `ER IMAGE <why>` (`MAGIC`, `CHIP`, `NOHASH`, `SEGMENT`,
    `APPDESC`, `DESC`, `BOARD`, `VARIANT`) ends the session before any flash write.
  - The ESP32 collects a 4 KB flash sector in RAM and writes it when the chunk that fills it arrives (and the last
    chunk): it erases the sector and programs it before it replies (`ER FLASH`: write failed, session ended).
  - Wrong length after decoding, bad base64, `seq` ≥ count: `ER ARGS`. No session: `ER NOSESS`.
- **`UEND`**: all chunks in (`ER GAP <next>` if not), the SHA-256 of the received bytes but the last 32 equals the
  announced hash and the last 32 bytes are that hash (`ER HASH`), and the IDF's own check of the slot passes
  (`esp_ota_end`: it reads the whole image back from flash and checks its segments and appended digest; `ER
  VERIFY`). `OK`: the session is `READY`. Again in `READY`: `OK`. `ER HASH`/`VERIFY` end the session.
- **`UAPPLY`**: in `READY` only (`ER STATE`; `ER NOSESS` without a session): marks the new slot as the boot slot
  (`esp_ota_set_boot_partition`, which checks the image once more) and replies `OK`; the ESP32 then restarts once
  the reply is out. `ER STORE`: the boot slot couldn't be set (session ended, old firmware stays).
- **`UABORT`**: ends any session → `OK`. The partly written slot is never made bootable.
- A session with no `UBEGIN`, well-formed `UDATA`, `UEND` or `UAPPLY` for **15 s** ends by itself (the same as `UABORT`).
- The update commands are repeatable: a re-sent `UBEGIN` restarts at chunk 0, `UDATA` below `next` is ignored,
  `UEND` in `READY` is `OK` again, and a re-sent `UAPPLY` reaches the restarted ESP32, which has no session: to a
  **re-send** of `UAPPLY` (§3: an earlier send got no reply, `ER CRC` or `ER FORMAT`), `ER NOSESS` means the first
  one worked; both clients treat it so.

### 7.3 The sender's rules (radio tool and `tools/lua_link.py`)

1. `HELLO`, then `UINFO` (`ER UNKNOWN`: the firmware predates updates over the link: flash it over USB once).
   Read the file's head and check it as in §7.1 before anything is sent; show old → new version; the same version
   asks "reinstall?".
2. `UBEGIN`; then `UDATA` with **at most 4 unanswered**, and never anything after a **sector chunk** before its
   reply. Chunk `k` is a sector chunk if it is the last one or if ⌊156(k+1)/4096⌋ > ⌊156k/4096⌋: the ESP32 writes
   flash while handling it, and its receive FIFO (128 bytes) can't take a 234-byte line while flash is busy.
3. On `OK <n>`: everything below `n` is done. An `OK <n>` or `ER GAP <n>` whose `n` is above the number of chunks sent
   so far isn't a reply to this transfer: ignored. On `ER GAP <n>` or 1 s without the reply to the oldest unanswered chunk:
   send again from the oldest not done (`n`), forgetting the others in flight (their late replies are ignored).
   `ER CRC`/`ER FORMAT` to a `UDATA` counts as a lost reply (wait for `ER GAP` or the timeout): if the damaged line was
   a repeat, a later line in flight may be the sector chunk the ESP32 is writing just then. So does a reply with a valid
   CRC that doesn't decode as a reply to `UDATA` (e.g. `ER GAP -1`, `OK` without its number; the ESP32 never sends
   one): a chunk's data depend only on its `seq`, and the ESP32 takes only `seq` = `next`, so the re-send this may lead
   to can't write anything wrong; at worst it costs a restart. `UEND` reads the whole slot
   back (well under 1 s): the radio tool allows 3 × 1 s, `tools/lua_link.py` 3 × 5 s. Five restarts in a row without
   progress: give up (`UABORT`).
4. **The radio's TX FIFO**: EdgeTX's LUA-port transmit FIFO (on the colour radios) is a 512-byte ring that holds 511 and drops what doesn't fit.
   The tool keeps an estimate (bytes written minus 11 bytes/ms since the last write, counting only d − 1 of the d
   10 ms ticks `getTime()` moved: a reading can be up to one tick ahead of real time) and writes a line only if the
   estimate plus the line stays ≤ 480 bytes: in practice two, then one `UDATA` line per `run()` (~50 ms), alternating.
   Only `UDATA` and `UABORT` check the estimate: `UBEGIN`, `UEND`, `UAPPLY`, `HELLO` and `UINFO` go out alone, with
   nothing else queued (the last chunk is a sector chunk, so the FIFO has drained before `UEND`). (The spec's first
   draft, 11.5 bytes/ms over all d ticks, overflowed the FIFO in a jittered-timing test.)
5. `UEND`, `UAPPLY` (no reply after 3 tries is not a failure: the first may have worked; the next step decides);
   then `HELLO` every second (up to 30 s) until the ESP32 answers, then `UINFO`. The radio tool sends its first
   `HELLO` **0.2 s** after `UAPPLY`'s `OK` (since 0.2.0; 1 s before), `tools/lua_link.py` 1 s after it; the old
   firmware reads nothing after its `OK`, so it can't answer either. The early `HELLO` usually falls into the boot
   and is lost; the next, 1 s later, lands inside the 2 s that a trial boot holds its sync attempt for (§7.4).
   `UINFO`: **updated** = the new version and `boot` = `NEW`; **rolled back** =
   `boot` = `RB` and the old version (the new firmware crashed or was reset before it was confirmed; an `RB` from an
   earlier failed update reads the same, and the old firmware runs either way); anything else = the update didn't
   take (e.g. every `UAPPLY` was lost): the ESP32 still runs what `UINFO` says. An `ER` reply to that `HELLO` or
   `UINFO` (e.g. `ER CRC`: the line arrived damaged, so it confirmed nothing) doesn't end the wait: the radio tool
   goes on with `UINFO` after an `ER` to `HELLO`; after an `ER` to `UINFO` both clients send `HELLO` again a second
   later (`tools/lua_link.py` after any `ER`), until the 30 s are over. Giving up early would leave a firmware nothing
   confirmed, which rolls back after 5 minutes.
6. Cancel = `UABORT`, at any point before `UAPPLY`.

Where the two clients differ, harmlessly (the ESP32 never gives them a reason to):
- A `UINFO` after the restart that is neither *updated* nor *rolled back*: the radio tool ends at the first one,
  `tools/lua_link.py` polls on until 30 s. After the `OK` to `UAPPLY` the old firmware reads no more requests, so
  such an answer means every `UAPPLY` was lost, and both end with "the update didn't take".
- The 30 s end: an ESP32 that first answers within the last second can be *updated* in one client and *no answer*
  in the other. Both are safe: at worst, a firmware no request reached rolls back.
- `ER GAP <n>` with `n` below what an `OK` already confirmed (the ESP32 never sends one): the radio tool sends again
  from `n`, `tools/lua_link.py` from what was confirmed.
- A file that isn't a usable app image (truncated, a merged or an `update-*.bin` image): both refuse it before
  anything is sent, sometimes naming different reasons.
- `tools/lua_link.py` stopped after `UAPPLY` (Ctrl-C, the adapter unplugged) says that the new firmware is on trial
  and needs a `hello` within the trial window.

### 7.4 Trial boot and rollback

The ESP32-C3's bootloader (arduino-esp32 2.0.17 ships it with `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`) boots a newly
activated slot in the state *pending verify*; if that boot ends (reset, crash, power loss) before the app confirms
it, the next boot marks it aborted and starts the previous firmware again. This firmware confirms a new image only
when the **Lua link proves to work**: the first request that gets past step 7 of §3 (the radio tool's `HELLO`
after the restart). Not confirmed within **5 minutes** (`TSYNC_UPDATE_TRIAL_S`): the ESP32 rolls back itself. So:
**keep the tool open after an update until it shows the new version**; switching the radio off before that brings
back the old firmware (harmless: update again).

`loop()` keeps that deadline. In case a new firmware's `loop()` hangs without crashing (the loop task isn't on the
task watchdog), a one-shot timer outside it restarts the ESP32 30 s after the deadline if the trial is still on
(since 0.2.0); the restart is the rollback, as above. When the IDF sees nothing to roll back to
(`esp_ota_check_rollback_is_possible()`: the other slot has no valid otadata entry, as on a board whose otadata was
erased and that got only `firmware.bin`, without `boot_app0.bin`), the firmware restarts unconfirmed too (until
0.2.0 it confirmed itself then, so a new firmware with a dead link stayed): the bootloader marks the image aborted
and boots the first valid image it finds (no valid otadata and no factory app: `ota_0` first, then every slot in
turn; ESP-IDF v4.4.7 `bootloader_utility.c`), which after such an install is the previous firmware in `ota_0`, or
else this one again, no longer on trial. There is always a firmware to boot. The normal installs (`pio run -t
upload`, `merged-<env>.bin`, `update-<env>.bin`) write `boot_app0`.

The confirmation is a flash write (the otadata). So that it never lands in a Wi-Fi join (bench, 2026-12-13, 3 of 4
updates: the confirming reply came after the boot's 7 s scan, the write happened as the join started, the first NTP
after it was slow or failed, and once the reply was dropped), a trial boot holds its first sync attempt until the
confirming request has been answered, or **2 s** after `setup()` at most (`kTrialSyncHoldMs`, lib/tsync_core
`trial_hold.h`, which gives the arithmetic: the radio tool's `HELLO`s at ~0.2 s and ~1.2 s, an older tool's at
~1 s, ~0.8 s to spare). Once confirmed it waits on while the radio keeps asking: until **1 s** passes without a
request (`kTrialFollowUpMs`), **3 s** after the confirmation at most (`kTrialFollowUpMaxMs`), so the tool's
`UINFO` right after the confirming `HELLO` is answered before the scan, not ~8 s later (the emulator,
`lua_bench.py run --emu --scenario normal --nets home --boot-sync 1 --boot-ms 300`: reboot → `UINFO` 1.35 s, and
7.85 s with `--hold 0`). A radio that asks later confirms it during or after that attempt, as before.

A Wi-Fi setup portal opened during the trial (BOOT button, power trick) ends in a restart that nothing confirmed:
that rolls the update back too. A firmware flashed over USB is never on trial. While a new one is on trial it can't be updated again (the first
request confirms it anyway).

### 7.5 What can't go wrong, and what can

- **Power loss or cancel during the transfer**: the running firmware never changes; the partly written inactive slot
  is never made bootable.
- **Power loss during `UAPPLY`**: the boot slot record (`otadata`) has two copies with a CRC each; the bootloader
  takes the newest valid one, so the result is the old or the new firmware, both complete and checked.
- **A damaged file**: `ER HASH` at `UEND`. **The wrong board or variant**: `ER IMAGE BOARD`/`VARIANT` after the
  first three chunks.
- **A new firmware that boots but whose link doesn't work** (e.g. a build with different link pins): it is never
  confirmed and rolls back after 5 minutes (5.5 minutes at most if its `loop()` hangs: the backstop timer, §7.4), or
  at the next power cycle.
- **A new firmware whose link works but that is broken otherwise**: confirmed, so it stays. Recovery: flash over USB
  (the radio open, as for the first install).
- **NMEA during the update**: the NMEA task keeps sending. Each 4 KB sector write (~229 for a 900 KB image) starts
  right after a sentence pair is queued (as in §5): a typical erase (~45 ms) and program (~10 ms) fit in the gap; a
  rare slow erase (datasheets allow a few hundred ms) can make EdgeTX re-lock its GPS port (~10 s), with no wrong
  time. Wi-Fi stays off for the whole session (`UBEGIN` needs it off; no sync or scan can start).
- **Time**: two, then one 156-byte chunk per ~50 ms `run()` (the conservative FIFO estimate), and per sector the NMEA
  wait (~100 ms, 120 ms at most; ~50 ms on average) plus the flash write: ~4.1 KB/s, **~4 minutes** for a
  ~935 KB image (the Lua tests' model of the radio and the ESP32: 235 s; 🟡 not measured; slower if the radio's GUI
  loop runs slower). Over a USB-UART adapter `tools/lua_link.py` has no 511-byte FIFO in the way.

### 7.6 Why not faster

The bottleneck is the radio, not the baud rate: EdgeTX's LUA-port transmit FIFO holds 511 bytes and a tool runs about
every 50 ms, so a script can hand over at most ~10 KB/s whatever the baud rate; at 115200 baud the UART already
drains 576 bytes per 50 ms. A higher baud rate (`setSerialBaudrate()` plus a matching switch on the ESP32) would
mostly let the tool's cautious FIFO estimate send two lines every tick instead of 1.5: ~30 % at most, for a second
baud rate that needs a fallback should the switch get lost; not worth it. Binary frames would win ~35 % more but
give up the line framing's resynchronisation and CRC; base64 inside the usual lines keeps every rule of §2–3.
