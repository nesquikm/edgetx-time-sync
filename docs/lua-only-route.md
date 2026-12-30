# The LUA-only route

For radios that have an AUX port but **no free GPS port**: the monochrome radios with an AUX port, and the colour GX10,
T15 H7, V12 and X12S (through AUX1). Still ❓ on the MT12 (one signal pin) and the V15 (its EXT port carries only
the radio's TX). Which radios: [radios.md](radios.md). It also works on the radios that do
have GPS mode, but there the [GPS port route](../README.md#the-routes) is simpler.

> ⚠️ **Simulated, not yet tested on a radio.** EdgeTX 2.12.6's own test build runs the real script,
> `/SCRIPTS/FUNCTIONS/tsync.lua`, as a Global Function on an X10 and a Boxer target: it reads a `TIME` reply through
> EdgeTX's Lua serial path, and EdgeTX's clock ends at the ESP32's UTC plus the time zone (✅ simulated, 2026-12-13;
> with `utc` 0 the clock stays as it was (asked again in 20 s, or hourly once the ESP32 gave up with no late retry due), and a reply that waited in the buffer while the script didn't run is
> dropped, not pushed; once the clock is right it asks again only an hour later, a model without the sensor keeps
> it asking every 65 s, a clock exactly an hour off is still corrected, :30 and :45 time zones confirm, and a reload
> starts it over). Rerun it with `test/edgetx/run.sh` (it fetches EdgeTX v2.12.6 and builds both targets). Its
> logic is also tested on a host Lua (`test/lua/test_tsync.lua`).

## How it works

A small background Lua script, `tsync.lua`, runs on the radio as a *Global Function*. From 61 s after power-on it
asks the ESP32 for the time (`TIME`, [lua-link.md §6.3](lua-link.md)) over the port in **LUA** mode, about every
65 s until the radio's clock is confirmed right, then once an hour ([when it stops asking](#when-it-stops-asking)).
It hands the answer to EdgeTX as the value of a *Date* telemetry sensor. When
*Adjust RTC* is on, EdgeTX sets its clock from that sensor, exactly as it does from a GPS or a CRSF module.

The path in EdgeTX 2.12.6 (✅ source, `radio/src/`):
- `setTelemetryValue()` from Lua keeps the unit it is given, up to `UNIT_TEXT` (`lua/api_general.cpp:2071-2109`);
  `UNIT_DATETIME` is below it (`dataconstants.h:339`);
- a `UNIT_DATETIME` value calls `rtcAdjust()` when the radio has a real-time clock and *Adjust RTC* is on
  (`telemetry/telemetry_sensors.cpp:139-158`);
- `rtcAdjust()` corrects the clock (`rtc.cpp:450-495`).

No receiver and no telemetry link are needed: nothing in that path checks for one.

The same code exists at v2.11.9 (`lua/api_general.cpp:1999-2019`, `telemetry/telemetry_sensors.cpp:139-152`
@v2.11.9, checked 2026-12-13), so the route may also work on EdgeTX 2.11 radios. ❓ Untested.

## What you need

- A radio with an AUX port, a real-time clock and EdgeTX 2.12 ([radios.md](radios.md)). Every target has the clock
  except the iFlight Commando 8 (`targets/taranis/CMakeLists.txt:379` ✅).
- The ESP32 wired to that port with the [one-connector wiring](install.md#3-the-wiring): GND, power, and both signal
  wires. This route needs both directions.
- An NMEA build of the firmware (`xiao_esp32c3` or `supermini_esp32c3`, [firmware.md](firmware.md)) **newer than
  v0.1.0**: the script asks with the `TIME` command, which v0.1.0 lacks (it answers `ER UNKNOWN`, and the clock is
  never set; the radio tool's Test page says so). The CRSF builds have no Lua link.
- The script on the SD card: `/SCRIPTS/FUNCTIONS/tsync.lua`, in every release's `TimeSync-lua-<version>.zip`
  ([radio-tools.md](radio-tools.md#install-the-scripts)). It is small (about 3 KB of Lua heap once compiled) and runs
  on monochrome radios too.

## Setup

Once for the radio:
1. **SYS → Hardware** (the hardware page of the radio setup): set the AUX port to **`LUA`**.
2. **Adjust RTC: ON** (SYS → Radio Settings → GPS on colour radios; the radio setup page on monochrome radios). It is
   **off by default** (`edgetx.cpp:330` ✅), and no Lua call can switch it on. Set your **Time zone** there too: the
   ESP32 sends UTC and the radio adds the offset (`rtc.cpp:474` ✅).
3. Add a **Global Function** (SYS → Global Functions): switch **ON**, action **Lua Script**, file
   **`tsync`** (from `/SCRIPTS/FUNCTIONS/`). The script runs whatever the *repeat* setting (it has both `run` and
   `background`, `lua/interface.cpp:1144-1153` ✅).

Once for **each model** (sensors are stored per model ✅):
4. Make sure the model does not disable Global Functions (it can override them, `edgetx.cpp:2024-2026` ✅).
5. Create the **Date** sensor. Either:
   - with the script running and the ESP32 synced, open the model's telemetry page, press **Discover new sensors**,
     wait until a sensor appears, then **Stop**. EdgeTX creates a sensor from Lua only while discovery runs
     (`telemetry/telemetry_sensors.cpp:527` ✅); the first value is dropped, the next one counts; or
   - add it by hand: *Add new sensor*, type **Custom**, **ID `5453`** (hex), **instance 1** (the script's sensor:
     id `0x5453` = "TS", subId 0, instance 1, outside every FrSky ID range). A sensor added by hand works even with the unit left at *Raw*, because EdgeTX
     looks at the unit the script passes, not the stored one (✅ simulated).

The TimeSync tool checks all of this for you: *What to check* on a colour radio (with a **Create the Date sensor**
button on EdgeTX 3.0), *Setup check* on a monochrome one. Its Test page can also set the clock at once, the same way
the script does ([radio-tools.md](radio-tools.md)).

## When the clock gets corrected

EdgeTX's `rtcAdjust()` decides, not the script (`rtc.cpp:450-495` ✅; the same in 3.0.0-rc1 and main at `29673f6`,
checked 2026-12-16):
- **Only when the clock is more than 20 s off** (`diff > 20`, whole seconds, either way). 21 s is the smallest
  offset it fixes; a drift of 20 s or less is never corrected. After a correction the
  error is the link's delay plus up to a second of truncation.
- **At most once a minute.** Each evaluated push uses up the 60 s window, even one that changes nothing.
- **Never in the first 60 s after the radio powers on.** The window starts closed at boot.
- **Not at 00:00 or 23:59 UTC.** Those minutes are skipped.
- Every time source shares the same window (GPS, CRSF, this script).

So after power-on the clock can take **a few minutes**: the first 60 s are dead; the ESP32 needs Wi-Fi and NTP
first (normally seconds, at worst about 3 minutes; if that fails, it has the time only after a *Sync now*, a
restart or, if you switched it on, a [late retry](wifi-setup.md#late-retry)); and the script asks only about every 65 s. On a radio without an
RTC backup cell the clock is lost at every power-off, and this happens at every power-on.

## When it stops asking

Once the clock is right there is nothing to do, so the script goes quiet: it asks every 65 s (with the same retry,
back-off and skipped minutes as before) **only until the clock is confirmed right**, then **once an hour** (one
`TIME`, one push, the same check). The script cannot read the *Time zone* (EdgeTX 2.12 has no Lua call for it), so
"right" is judged without it:

- after each push, in the same run, it reads the radio's clock with `getRtcTime()` (`lua/api_general.cpp:259-274`,
  registered only with `RTCLOCK`, line 3180-3182 ✅: EdgeTX's `g_rtcTime`, local time in whole seconds, the same value `rtcAdjust()` compares and sets; cheaper
  than `getDateTime()`, which builds a table from it) and subtracts the ESP32's UTC plus the seconds since the
  request: `d`;
- the clock is right when `d` is a time zone: **within 14 h and within 20 s of a multiple of 15 min** (EdgeTX's
  zones are −12:00 … +14:00 in 15 min steps, `strhelpers.cpp:1313-1338` ✅; the 20 s is what EdgeTX leaves alone,
  so |d| may reach 14 h + 20 s);
- **and** this model has the *Date* sensor (`model.getSensor`, only then: without it EdgeTX ignores the push).

The check comes only **after** a push. A clock exactly an hour off (daylight saving, a changed zone) also looks like
a time zone, but by then EdgeTX has had the push and corrected it: more than 20 s off is corrected, unless its
once-a-minute window was used up in the last 60 s. The script's own pushes are 65 s apart; a reload within a minute
of a push follows a push that was itself judged; another time source (a GPS sensor) sets the clock itself. Every
load pushes at least once: the script starts unconfirmed.

- **A reload starts it over**: every model load reloads the Global Function scripts (`storage/storage_common.cpp:310`
  `LUA_LOAD_MODEL_SCRIPTS()` → `lua/interface.cpp:1283-1289` → `luaLoadScripts(true)` → `luaInit()`, line 875-876;
  ✅ source and simulated), and so does leaving a monochrome tool (`lua/interface.cpp:1209`, 1236 ✅). A colour tool only pauses the script
  (`gui/colorlcd/standalone_lua.cpp:169-170`, 230 ✅): it carries on where it was.
- **Unconfirmed, it keeps the 65 s pace**: no sensor in this model, *Adjust RTC* off with a clock not a whole
  time zone off, no RTC at all (`getRtcTime` exists only with `RTCLOCK`), or the push not taken for any other reason.
- **Confirmed and the ESP32 doesn't answer** (or has no time, or the portal is open): the clock is still right, so it
  asks again an hour later rather than backing off.
- **The ESP32 has no time** (`TIME` answers `utc` 0, [lua-link.md §4](lua-link.md)): while it is still trying (`age`
  0) the script asks again in 20 s; once it gave up for this power-up (`age` 1: every attempt of its window failed
  and the late retry is off, or no network is known) only at the hourly check, so it never stops for good. A *Sync now*, a
  network change or the late retry switched on in a tool makes the ESP32 try again, but the script learns of it at
  that hourly check, or sooner when it is reloaded: leaving a **monochrome** tool reloads it (above); a **colour**
  tool only pauses it, so there use the tool's *Set the clock now* once the sync is done. Firmware before 0.2.0 (v0.1.0) always says "still trying" (20 s).
  With the ESP32's [late retry](wifi-setup.md#late-retry) already on when it gives up (off by default), it says "still
  trying" between the retries too, so the script keeps asking every 20 s and passes the time on soon after a retry
  got it.
- Not caught: with *Adjust RTC* **off** and the clock a whole number of 15 min off, the push changes nothing and the
  check passes; turning *Adjust RTC* on later is corrected at the next hourly check or reload. A clock changed by hand
  while the script is confirmed is corrected at the next hourly check (or a model change, a power-on, or the tool's
  *Set the clock now*).
- The sensor check sees only the id and the instance (`model.getSensor`, `lua/api_model.cpp:1751-1773` ✅), while
  EdgeTX matches id, subId and instance (or any instance with the model's *Ignore instance* on,
  `telemetry/telemetry_sensors.cpp:515-518` ✅). A hand-made sensor with id `5453` and instance 1 but a subId other
  than 0 gets no pushes, yet a clock a whole number of 15 min off would confirm; one with another instance under
  *Ignore instance* gets the pushes but never confirms (it just keeps the 65 s pace). Make the sensor as in step 5.
- In auto mode the ESP32's pin goes back to NMEA 90 s after a request ([lua-link.md §1.1](lua-link.md)); the hourly
  request takes it back, like the first one after power-on.

## Limits

- **It pauses while any Lua tool is open.** A monochrome tool runs alone (`lua/interface.cpp:1031-1034` ✅); a colour
  tool pauses the other scripts (`gui/colorlcd/standalone_lua.cpp:169-170` ✅). It resumes when the tool closes.
- **Each model needs the sensor.** A new model without it gets no clock updates until you add it (the script keeps
  asking every 65 s meanwhile, so *Discover new sensors* finds it).
- **Sensor slots:** if a model's sensor list is full, discovery stops and, on monochrome radios, EdgeTX shows a
  "telemetry full" message (`telemetry/telemetry_sensors.cpp:606-610` ✅). Delete an unused sensor.
- **Global Functions disabled** (radio-wide, or for a model), the function itself disabled, or its switch left at
  `---`: no updates there. A switch that is merely *off* does **not** stop it: EdgeTX then calls the script's
  `background` part instead of `run`, and `tsync` does the same work in both (✅ `lua/interface.cpp` L1145-1153,
  v2.12.6, checked 2026-12-13). Earlier versions of this page said the switch off stopped it; that was wrong.
- **One port in LUA mode.** The radio tool uses the same port and the same ESP32, so they share it; the script
  pauses while the tool is open anyway.
- Monochrome radios read the port through a 32-byte buffer. The time request is designed to fit
  ([electrical.md §1.10](electrical.md#110-monochrome-radios-the-32-byte-receive-buffer)).

## For script authors

The *Date* sensor takes two values on the **same** sensor, date first, then time (`telemetry_sensors.cpp:139-149` ✅):
- date: `(yy << 24) | (mm << 16) | (dd << 8) | 0xFF`, with `yy` = year − 2000;
- time: `(hh << 24) | (mi << 16) | (ss << 8)`, low byte zero.

Build them with **integer operators only**. EdgeTX's Lua uses 32-bit floats, and it floors floats silently instead
of rejecting them: `26*2^24 + ...` turns the date 2026-12-13 into the time 26:12:14 (✅ checked with EdgeTX's own
Lua core). Pass `UNIT_DATETIME` every time: without a unit the clock is never touched. Do not rely on
`setTelemetryValue`'s return value: it is `true` only when a sensor was just created. Protocol: [lua-link.md](lua-link.md).

On EdgeTX 3.0 (main), `model.setSensor()` can create the sensor without discovery (main `lua/api_model.cpp:1912`).
