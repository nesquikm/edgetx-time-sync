-- TimeSync self-test (docs/lua-link.md §6, the Test and What-to-check pages): the radio's saved
-- settings from /RADIO/radio.yml, the radio clock against the ESP32's, a Test run that follows a
-- sync window with SYNC/DIAG/STATUS, the GPS-port proof, and the what-to-check list. Pure Lua 5.3:
-- no EdgeTX call is made here; the file system, the request sender, the clock and the EdgeTX APIs
-- are injected, so test/lua can run it on a host Lua.
--
-- Port roles come from the radio's settings, never from a fixed AUX1/AUX2: the GPS port is the one
-- whose radio.yml mode is GPS, the LUA port the one in LUA mode (live from serialGetLuaPort() on
-- EdgeTX 3.0+). EdgeTX allows one port per mode (serial.cpp:422-428 serialGetModePort,
-- gui/gui_common.cpp:569-571), GPS never on USB-VCP (gui_common.cpp:529-532). M.plan decides what
-- to recommend from the two roles: with a LUA port and no GPS port the clock comes over the link
-- itself (the LUA-only route, docs/lua-only-route.md: /SCRIPTS/FUNCTIONS/tsync.lua as a Global
-- Function, Adjust RTC, a Date sensor in each model).
--
-- Written for EdgeTX 2.12.6's Lua: 5.3.6 with LUA_32BITS (32-bit integers), integer maths only,
-- no string metatable (string.sub(s, ...), never s:sub()). The screen font (Roboto + a few
-- symbols) has ASCII and Latin-1 letters but no arrows, Greek letters, '±' or check marks:
-- texts use '>' and '->', "kOhm", "+/-"; the marks are LVGL's OK/CLOSE symbols, which EdgeTX's
-- standard font carries (radio/src/fonts/lvgl/make_fonts.sh, SYMBOLS 61452/61453).
--
-- Loaded by color.lua: local st = loadScript("/SCRIPTS/TOOLS/TimeSync/selftest.lua")()
-- then st.use(link) once (fmt_utc, dec_int).

local M = {}

local sub, find, format, match, gsub, byte = string.sub, string.find, string.format, string.match,
  string.gsub, string.byte

local L -- link.lua, from M.use

function M.use(link) L = link end

M.YML = "/RADIO/radio.yml"
M.READ_CHUNK = 512    -- bytes per io.read
M.READ_CAP = 65536    -- bytes read at most (radio.yml is a few KB)
M.MAX_LINE = 200      -- longer lines are skipped (no setting we read is that long)
M.FINE = 20           -- s: EdgeTX corrects its clock only beyond this (rtc.cpp RTC_ADJUST_TRESHOLD)
M.ERROR_S = 2         -- s: the measurement's error (two clocks read in whole seconds)
M.POLL = 100          -- ticks between DIAG/STATUS while the sync runs
M.WATCH_POLL = 200    -- ticks between STATUS while watching for EdgeTX's correction
M.WATCH_FOR = 13000   -- ticks: EdgeTX checks once a minute: two checks and a margin
M.STOPPED = 1500      -- ticks of TIMEOUTs in a row, then give up
M.GIVEUP = 19000      -- ticks after SYNC (a window lasts 150 s), then give up
M.JUMP = 10           -- s: a step of the offset this big between two readings is a correction
M.LANDED = 3          -- s: ... that lands within this of the ESP32's time

M.MARK = { ok = "\xEF\x80\x8C", bad = "\xEF\x80\x8D", unknown = "?" } -- LV_SYMBOL_OK, LV_SYMBOL_CLOSE

-- ---------------------------------------------------------------------------------------------
-- Every text the module shows, in one place (test/lua checks them).

local T = {
  hello = "Asking the ESP32...",
  diag0 = "Reading the sync schedule...",
  sync = "Starting a sync...",
  starting = "The ESP32 is opening a sync window...",
  due = "A sync attempt is due: starting it...",
  scanning = "Scanning for your networks...",
  blind = "The ESP32 doesn't answer while it scans (up to ~10 s): waiting.",
  joining = "Joining \"%s\" (#%d in the try order, %d dBm): network %d of %d heard.",
  joining_old = "Scanning and joining Wi-Fi...",
  ntp = "Joined \"%s\": waiting for NTP...",
  ntp_old = "Joined: waiting for NTP...",
  attempt_failed = "Attempt %d failed: %s",
  next_attempt = "Next attempt in about 30 s (%d of %d).",
  synced = "Synced: NTP set the ESP32's clock (via \"%s\").",
  synced_old = "Synced: NTP set the ESP32's clock.",
  failed = "Sync failed: %s",
  failed_old = "Sync failed (this firmware doesn't say why: update it for details).",
  old_fw = "This firmware has no DIAG: STATUS only (update the firmware for details).",
  nonets = "No network saved: add one (Networks).",
  busy = "Wi-Fi is busy with a scan: try again.",
  portal = "The Wi-Fi setup portal is open: nothing works here until it closes (the ESP32 restarts then).",
  noanswer = "The ESP32 doesn't answer: see What to check.",
  stopped = "The ESP32 stopped answering.",
  too_long = "No result after about 3 minutes: the test stopped waiting.",
  er = "The ESP32 answered error %s.",
  garbled = "Something answers, but garbled: check the wiring and the baud rate.",
  -- why the newest window's latest attempt failed (DIAG fail/why)
  RADIO = "Wi-Fi didn't start or its transmit-power cap couldn't be confirmed, so nothing was sent: " ..
    "power-cycle the radio; report it if it repeats.",
  NONE = "none of your saved networks was heard: in range? 2.4 GHz? (hidden networks are never joined)",
  PASS = "\"%s\" refused the login: wrong password? Add it again with the right one (Networks).",
  -- PASS with driver reason 15 or 204: the handshake timed out, which a weak signal does too
  HSTO = "\"%s\" didn't finish the login in time: weak signal, or a wrong password? Move closer; if it " ..
    "repeats, add it again with the right password (Networks).",
  NOAP = "\"%s\" disappeared during the join.",
  TIMEOUT = "\"%s\" didn't answer in time: weak signal?",
  OTHER = "joining \"%s\" failed (Wi-Fi driver reason %d).",
  NTP = "joined \"%s\", but no NTP server answered: no internet there, or NTP (UDP 123) blocked.",
  WINDOW = "the sync window's time ran out.",
  unknown_fail = "the window ended without a sync (no network left?).",
  -- the clocks
  radio_local = "Radio clock (local): %s",
  radio_utc = "Radio clock in UTC: %s (Time zone %s%s)",
  esp_utc = "ESP32 clock (UTC):  %s",
  delta = "Difference: %s (radio minus ESP32, +/-%d s)",
  tz_default = ", EdgeTX's default",
  tz_unknown = "Time zone unknown (%s): the difference between them should be your Time zone setting.",
  fine = "Fine: EdgeTX leaves it alone (it only corrects more than 20 s).",
  -- texts with a %s for the GPS port: shown through M.say
  corrects = "EdgeTX corrects this at its next once-a-minute check once the GPS stream on %s sends a " ..
    "valid time (Adjust RTC on).",
  before_sync = "(read before this sync)",
  no_esp_time = "The ESP32 has no time yet: nothing to compare.",
  -- the GPS-port proof
  watching = "Watching for EdgeTX to correct its clock from %s... (%d s)",
  corrected = "EdgeTX just corrected its clock from the GPS stream on %s: that wire works.",
  was = "(It was %s off before.)",
  not_corrected = "EdgeTX didn't correct its clock: check %s, Adjust RTC ON (SYS > Radio " ..
    "Settings > GPS), and the ESP32 TX (GPIO21, XIAO D6) -> 1 kOhm -> %s RX wire.",
  prove_hint = "To prove the %s wire: set the radio's Time a minute or more wrong (SYS > Radio " ..
    "Settings: Date / Time), then run the test again: it watches EdgeTX correct it.",
  -- one connector on the GPS port, switched to LUA for the tool (the saved settings lag): no watch
  visit = "One connector: %s is in LUA mode for this tool, so EdgeTX reads no time from it now. " ..
    "Set it back to GPS after this tool: EdgeTX then corrects its clock from it (Adjust RTC on).",
  -- the LUA-only route (clock = "link"): tsync.lua sets the clock
  corrects_link = "EdgeTX corrects this when tsync (the Global Function) next sends the time, once no tool " ..
    "runs: every 65 s until the clock is right, then once an hour, and at every power-on or model change.",
  fine_link = "Fine: EdgeTX leaves it alone (it only corrects more than 20 s).",
  no_time_link = "This ESP32 firmware has no TIME command, which tsync needs: EdgeTX never gets the time " ..
    "until you update it (Update firmware; v0.1.0 lacks it).",
  -- a radio that also has GPS mode (getTxGPS() not nil), a LUA port and no GPS port: most likely one
  -- connector on the GPS port route, switched to LUA for this tool (the TX16S MK3's recommended
  -- install). That leads; what the LUA-only route alone needs is a note, never an error.
  one_connector = "One connector, normally on GPS (the usual install)? Set %s back to GPS after this " ..
    "tool: EdgeTX takes the time from it (Adjust RTC on), and nothing else is needed.",
  lua_only_needs = "Only needed for the LUA-only route (radios without GPS mode, or if you chose it):",
  corrects_either = "EdgeTX corrects this once %s is back to GPS; on the LUA-only route, when tsync next " ..
    "sends the time, once no tool runs.",
  can_push = "Or set it now (below).",
  pushing = "Sending the ESP32's time to EdgeTX...",
  pushed = "EdgeTX set its clock: the Date sensor, Adjust RTC and the time zone work.",
  not_pushed = "EdgeTX didn't take it: is Adjust RTC on? It takes one time a minute (not in its first " ..
    "minute after power-on, not at 00:00 or 23:59 UTC): try again in a minute.",
  push_skip = "Not now: EdgeTX skips 00:00 and 23:59 UTC. Try again in a minute.",
  no_sensor = "This model has no Date sensor (id 5453, instance 1): see What to check.",
  -- the saved settings
  adjust_off = "Adjust RTC is OFF (SYS > Radio Settings > GPS): EdgeTX never takes the time from the GPS.",
  adjust_off_link = "Adjust RTC is OFF (SYS > Radio Settings > GPS): EdgeTX ignores the time tsync sends.",
  adjust_off_any = "Adjust RTC is OFF (SYS > Radio Settings > GPS): EdgeTX takes no time from the GPS port, " ..
    "nor from tsync.",
  no_gf = "No Global Function runs tsync (SYS > Global Functions: switch ON, Lua Script, tsync): %s.",
  no_sensor_warn = "This model has no Date sensor (id 5453, instance 1): EdgeTX takes no time from tsync here.",
  no_gps = "No port is set to GPS (%s; SYS > Hardware > Serial port): EdgeTX doesn't read the ESP32's time.",
  no_yml = "Can't read %s (%s): Time zone, Adjust RTC and the ports are unknown.",
}
M.TEXT = T

-- A text of T that names the GPS port (gps: "AUX1", "AUX2" or nil when no port is GPS).
function M.say(key, gps, n)
  local s = T[key]
  if key == "not_corrected" then return format(s, gps and (gps .. " = GPS") or "that a port is GPS", gps or "GPS port") end
  if key == "prove_hint" then return format(s, gps or "GPS") end
  if key == "watching" then return format(s, gps or "the GPS port", n or 0) end
  return format(s, gps or "the GPS port")
end

-- SSIDs may hold any byte: printable ASCII, '?' for the rest.
function M.shown(s)
  return (gsub(s or "", "[^\32-\126]", "?"))
end

-- ---------------------------------------------------------------------------------------------
-- /RADIO/radio.yml: the top-level timezone, timezoneMinutes, adjustRTC and the serialPort block.
-- EdgeTX writes it with CRLF and 3 spaces per level (storage/yaml/yaml_tree_walker.cpp); this
-- reader takes any line end and indentation, comments and quoted values, and reads it in chunks
-- (a line at a time is kept), at most READ_CAP bytes.

local function small_int(v, lo, hi)
  if not v or not match(v, "^%-?%d%d?$") then return nil end
  local n = tonumber(v)
  if n < lo or n > hi then return nil end
  return n
end

-- "key: value" -> indent, key, value ("" for a block); nil for anything else
local function split(line)
  local ind, key, rest = match(line, "^([ \t]*)([%w_]+)%s*:(.*)$")
  if not key then return nil end
  rest = match(rest, "^%s*(.-)%s*$")
  local q = sub(rest, 1, 1)
  if q == "\"" or q == "'" then
    local e = find(rest, q, 2, true)
    rest = e and sub(rest, 2, e - 1) or sub(rest, 2)
  else
    rest = gsub(rest, "%s+#.*$", "")
    if sub(rest, 1, 1) == "#" then rest = "" end
  end
  return #ind, key, rest
end

local function new_parser()
  local p = { base = nil, in_sp = false, port = nil, port_ind = nil, ports = {}, fns = {} }
  function p.line(line)
    local ind, key, val = split(line)
    if not ind then return end
    if not p.base then p.base = ind end
    if ind <= p.base then -- top level
      p.in_sp, p.port, p.port_ind = key == "serialPort" and val == "", nil, nil
      p.in_cf, p.fn, p.fn_ind = key == "customFn" and val == "", nil, nil
      if key == "timezone" then p.tz_h = val
      elseif key == "timezoneMinutes" then p.tz_m = val
      elseif key == "adjustRTC" then p.adj = val
      elseif key == "radioGFDisabled" then p.gf_off = val end
      return
    end
    if p.in_cf then -- customFn: "   <n>:" then "      swtch:", "func:", "def:"
      if val == "" and (not p.fn_ind or ind <= p.fn_ind) then
        p.fn, p.fn_ind = {}, ind
        p.fns[#p.fns + 1] = p.fn
      elseif p.fn and ind > p.fn_ind then
        p.fn[key] = val
      end
      return
    end
    if not p.in_sp then return end
    if val == "" and (not p.port_ind or ind <= p.port_ind) then
      p.port, p.port_ind = key, ind
      p.ports[key] = p.ports[key] or { mode = "NONE", power = 0 }
    elseif p.port and ind > p.port_ind then
      if key == "mode" then if val ~= "" then p.ports[p.port].mode = val end
      elseif key == "power" then p.ports[p.port].power = (val == "1") and 1 or 0 end
    elseif ind <= p.port_ind then
      p.port = nil -- some other key at the ports' level
    end
  end
  return p
end

-- Offset in seconds -> "+5:45", "-3:30", "+0:00"
function M.tz_text(secs)
  local sign = secs < 0 and "-" or "+"
  local a = secs < 0 and -secs or secs
  return format("%s%d:%02d", sign, a // 3600, a % 3600 // 60)
end

-- fs = { open, read, close } with EdgeTX's semantics (io.read(f, n): up to n bytes, "" at EOF).
-- -> { ok = true, tz, tz_text, tz_default, adjust_rtc, ports = { AUX1 = { mode, power }, ... },
--      gf = M.tsync_gf's answer, truncated } or { ok = false, why }. ports has AUX1, AUX2 and VCP: enum_SerialPort is exactly
-- these on every target (yaml_datastructs_funcs.cpp:2571-2576).
function M.read_settings(fs, path)
  path = path or M.YML
  local f, err = fs.open(path, "r")
  if not f then return { ok = false, why = tostring(err or "can't open") } end
  local p = new_parser()
  local buf, skipping, total, eof = "", false, 0, false
  while total < M.READ_CAP do
    local n = M.READ_CHUNK
    if total + n > M.READ_CAP then n = M.READ_CAP - total end
    local s = fs.read(f, n)
    if s == nil or s == "" then eof = true break end
    total = total + #s
    local pos = 1
    while true do
      local e = find(s, "[\r\n]", pos)
      if not e then
        if not skipping then
          buf = buf .. sub(s, pos)
          if #buf > M.MAX_LINE then buf, skipping = "", true end
        end
        break
      end
      if not skipping and #buf + e - pos <= M.MAX_LINE then p.line(buf .. sub(s, pos, e - 1)) end
      buf, skipping, pos = "", false, e + 1
    end
  end
  fs.close(f)
  if eof and not skipping and buf ~= "" then p.line(buf) end -- buf is never over MAX_LINE
  local r = { ok = true, truncated = not eof, ports = {} }
  for _, name in ipairs({ "AUX1", "AUX2", "VCP" }) do
    r.ports[name] = p.ports[name] or { mode = "NONE", power = 0 }
  end
  if p.adj == "0" or p.adj == "1" then r.adjust_rtc = tonumber(p.adj) end
  if p.tz_h == nil and p.tz_m == nil then
    r.tz, r.tz_default = 0, true
  else
    local h = p.tz_h == nil and 0 or small_int(p.tz_h, -12, 14)
    local m = p.tz_m == nil and 0 or small_int(p.tz_m, -3, 3)
    if h and m then r.tz = h * 3600 + m * 900 end -- strhelpers.cpp timezoneOffsetSeconds
  end
  if r.tz then r.tz_text = M.tz_text(r.tz) end
  r.gf = M.tsync_gf(p.fns, p.gf_off)
  return r
end

-- The radio's Global Functions (radio.yml customFn) against what tsync.lua needs: func PLAY_SCRIPT,
-- def "tsync,<enabled 0|1>,<repeat>" (yaml_datastructs_funcs.cpp r_customFn: name, enable flag,
-- repeat), switch ON. -> "ok" | "off" (disabled) | "switch" (another switch: it may be off) |
-- "missing" | "disabled" (radioGFDisabled: every radio Global Function off)
function M.tsync_gf(fns, gf_off)
  if gf_off == "1" then return "disabled" end
  local best = "missing"
  for _, f in ipairs(fns or {}) do
    local on = f.func == "PLAY_SCRIPT" and match(f.def or "", "^tsync,([01])")
    if on == "1" and f.swtch == "ON" then return "ok" end
    if on == "1" then best = "switch" elseif on and best == "missing" then best = "off" end
  end
  return best
end

-- The Date sensor tsync.lua sends to (its header): a Custom sensor, id 0x5453, subId 0, instance 1.
M.SENSOR = { id = 0x5453, subId = 0, instance = 1 }

-- get_sensor = model.getSensor -> the sensor's slot or nil, and the first free slot (or nil).
-- 2.12.6's getSensor gives type, name, id, instance (no subId) for a Custom sensor
-- (lua/api_model.cpp luaModelGetSensor); an unused slot has the name "". It returns nil at
-- MAX_TELEMETRY_SENSORS and past it, which is 60 on most colour radios and 75 on the STM32H7 ones
-- (radio/src/dataconstants.h: TX16S MK3, TX15, PA01, ...): every slot up to that nil, as tsync.lua.
function M.find_sensor(get_sensor)
  local free
  for i = 0, 99 do
    local s = get_sensor(i)
    if not s then break end
    if s.type == 0 and s.id == M.SENSOR.id and s.instance == M.SENSOR.instance and (s.subId or 0) == 0 then
      return i, free
    end
    if not free and (s.name or "") == "" then free = i end
  end
  return nil, free
end

-- What the LUA-only route needs, as three booleans (the monochrome tool's Setup check agrees).
-- slot: find_sensor's answer (nil: no sensor).
function M.link_checks(yml, slot)
  local ok = yml and yml.ok
  return { adjust = (ok and yml.adjust_rtc == 1) and true or false, gf = (ok and yml.gf == "ok") and true or false,
    sensor = slot ~= nil }
end

-- tsync.lua's two values for Unix time u: date, time; nil in EdgeTX's skipped minutes (00:00 and
-- 23:59 UTC, rtc.cpp) and outside 2024-2099. Integer maths only (the radio's floats are 32-bit).
function M.date_values(u)
  local s = u % 86400
  local h, mi = s // 3600, s % 3600 // 60
  if (h == 0 and mi == 0) or (h == 23 and mi == 59) then return nil end
  local y, m, d = L.civil(u)
  if y < 2024 or y > 2099 then return nil end
  return ((y - 2000) << 24) | (m << 16) | (d << 8) | 0xFF, (h << 24) | (mi << 16) | (s % 60 << 8)
end

-- ---------------------------------------------------------------------------------------------
-- Port roles. serialGetLuaPort() (3.0+) returns 0 AUX1 / 1 AUX2 / 2 USB-VCP and a name, or nil
-- (main lua/api_general.cpp:2574-2600); serialGetPower(nr) takes the same 0/1.

local PORT_NAMES = { [0] = "AUX1", [1] = "AUX2", [2] = "USB-VCP" }
local PORT_NR = { AUX1 = 0, AUX2 = 1 }
local OTHER = { AUX1 = "AUX2", AUX2 = "AUX1" }

-- "AUX1: TELEMETRY_IN, AUX2: LUA" (the AUX ports' saved modes)
local function mode_of(yml, k)
  local pt = yml and yml.ok and yml.ports and yml.ports[k]
  return pt and pt.mode or "NONE"
end

local function modes(yml)
  return "AUX1: " .. mode_of(yml, "AUX1") .. ", AUX2: " .. mode_of(yml, "AUX2")
end

-- yml: read_settings() result or nil; lua_port: serialGetLuaPort or nil.
-- -> { gps = "AUX1" | "AUX2" | nil, lua = "AUX1" | "AUX2" | "USB-VCP" | nil,
--      live = true when lua came from serialGetLuaPort, known = radio.yml was read,
--      stale = radio.yml still has the live LUA port in GPS mode }
function M.roles(yml, lua_port)
  local r = { known = (yml and yml.ok) and true or false }
  for _, k in ipairs({ "AUX1", "AUX2" }) do
    if not r.gps and mode_of(yml, k) == "GPS" then r.gps = k end
  end
  for _, k in ipairs({ "AUX1", "AUX2", "VCP" }) do
    if not r.lua and mode_of(yml, k) == "LUA" then r.lua = PORT_NAMES[PORT_NR[k] or 2] end
  end
  if lua_port then
    local nr, name = lua_port()
    r.live = true
    r.lua = nil
    if nr ~= nil then r.lua = PORT_NAMES[nr] or tostring(name or nr) end
    -- The live LUA port can't be the GPS port too (one mode per port): radio.yml lags a change
    -- just made (written up to 15 s later, storage/storage.h:28-29 WRITE_DELAY_10MS). Then only
    -- the other AUX port can be GPS.
    if r.gps and r.gps == r.lua then
      local o = OTHER[r.gps]
      r.gps, r.stale = (mode_of(yml, o) == "GPS") and o or nil, true
    end
  end
  return r
end

-- What to recommend from the port roles (gps, lua: port names or nil). The one place that decides
-- it: the Test page's warnings and the checklist both ask here. One connector on one AUX port is the
-- design (docs/install.md): the ESP32 sends NMEA on its link pin until the tool talks, so the port it
-- is on may be GPS (the GPS port route) or LUA (the tool, or the LUA-only route). Two connectors (GPS
-- on one AUX port, LUA on the other, NMEA on GPIO21) still work.
-- -> { gps = the port in GPS mode or nil,
--      lua = the port the tool talks over: the LUA port, or, while GPS is on an AUX port and no AUX
--            port is LUA, the GPS port itself (one connector: LUA while the tool runs, then back),
--      gps_ok, lua_ok = that role is set to an AUX port,
--      two = GPS and LUA on two AUX ports (two connectors),
--      visit = GPS on an AUX port and no AUX port in LUA mode,
--      clock = "gps" (EdgeTX takes the time from the GPS port) | "none" (nothing sets it)
--              | "link" (a LUA port and no GPS port: tsync.lua sets the clock over the link; nothing
--              then asks for a GPS port) }
-- unsure: the GPS role isn't known (radio.yml unread, or it lags a change): never "link" then.
function M.plan(gps, lua, unsure)
  local p = { gps_ok = gps ~= nil, lua_ok = PORT_NR[lua or ""] ~= nil }
  p.clock = gps and "gps" or (p.lua_ok and not unsure and "link") or "none"
  p.gps = gps
  p.two = gps ~= nil and p.lua_ok
  p.visit = gps ~= nil and not p.lua_ok
  p.lua = (p.lua_ok and lua) or gps
  return p
end

local GF_WHY = { off = "it is disabled", switch = "its switch isn't ON", missing = "none found",
  disabled = "the radio's Global Functions are off" }

-- From the saved settings, for the Test page: warnings (shown as errors), notes (grey) and the lead
-- (neutral, shown before both). sensor: in the LUA-only route, the Date sensor's slot (find_sensor),
-- false when the model has none, nil when unknown. gps_mode: true when the radio also has GPS mode.
-- A LUA port and no GPS port on a radio with GPS mode is ambiguous: one connector on the GPS port
-- route, switched to LUA for this tool, or the LUA-only route. The first is the recommended install
-- (TX16S MK3), so it leads, and the Global Function and the Date sensor, which only the LUA-only
-- route needs, are notes. Adjust RTC OFF stays a warning: neither route sets the clock without it.
-- -> warnings, notes, lead (lists of lines)
function M.settings_warnings(yml, path, sensor, gps_mode)
  local w, n, lead = {}, {}, {}
  if not yml or not yml.ok then
    w[#w + 1] = format(T.no_yml, path or M.YML, yml and yml.why or "not read")
    return w, n, lead
  end
  local r = M.roles(yml)
  local p = M.plan(r.gps, r.lua, r.stale or not r.known)
  local clock = p.clock
  local either = clock == "link" and gps_mode == true
  if yml.adjust_rtc == 0 then
    w[#w + 1] = (either and T.adjust_off_any) or (clock == "link" and T.adjust_off_link) or T.adjust_off
  end
  if clock == "none" then w[#w + 1] = format(T.no_gps, modes(yml)) end
  if clock == "link" then
    local l = either and n or w
    if yml.gf ~= "ok" then l[#l + 1] = format(T.no_gf, GF_WHY[yml.gf] or "unknown") end
    if sensor == false then l[#l + 1] = T.no_sensor_warn end
    if either then
      lead[1] = format(T.one_connector, p.lua)
      if #n > 0 then table.insert(n, 1, T.lua_only_needs) end
    end
  end
  return w, n, lead
end

-- ---------------------------------------------------------------------------------------------
-- Clocks. EdgeTX's RTC holds LOCAL time: getRtcTime() returns local seconds since 1970 (not UTC,
-- whatever its doc says), getDateTime() the same as a date; radio UTC = local - Time zone.

-- days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant); every value fits 32 bits
function M.days_from_civil(y, m, d)
  if m <= 2 then y = y - 1 end
  local era = y // 400
  local yoe = y - era * 400
  local mp = m > 2 and m - 3 or m + 9
  local doy = (153 * mp + 2) // 5 + d - 1
  local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
  return era * 146097 + doe - 719468
end

-- api = { rtc = getRtcTime or nil, dt = getDateTime }
function M.radio_local_secs(api)
  if api.rtc then
    local t = api.rtc()
    if math.type(t) == "integer" then return t end
  end
  local d = api.dt()
  return M.days_from_civil(d.year, d.mon, d.day) * 86400 + d.hour * 3600 + d.min * 60 + d.sec
end

local function abs(v) return v < 0 and -v or v end

-- "+3 s", "-1 min 05 s", "-1 h 02 min 05 s", "+2 d 03 h 00 min 10 s", "0 s"
function M.fmt_delta(d)
  if d == 0 then return "0 s" end
  local sign = d < 0 and "-" or "+"
  local a = abs(d)
  local days, h, m, s = a // 86400, a % 86400 // 3600, a % 3600 // 60, a % 60
  if days > 0 then return format("%s%d d %02d h %02d min %02d s", sign, days, h, m, s) end
  if h > 0 then return format("%s%d h %02d min %02d s", sign, h, m, s) end
  if m > 0 then return format("%s%d min %02d s", sign, m, s) end
  return format("%s%d s", sign, s)
end

-- "fine" (EdgeTX leaves it) or "corrects"
function M.verdict(d)
  return abs(d) <= M.FINE and "fine" or "corrects"
end

-- One reading. radio_local: seconds; tz: seconds or nil; esp_utc: seconds.
function M.compare(radio_local, tz, esp_utc)
  local c = { radio_local = radio_local, tz = tz, esp_utc = esp_utc }
  if tz then
    c.radio_utc = radio_local - tz
    c.delta = c.radio_utc - esp_utc
  end
  return c
end

-- The clock block's lines for a reading c (yml: for the time zone's source).
function M.delta_lines(c, yml)
  local t = {}
  if not c then return t end
  t[#t + 1] = format(T.radio_local, L.fmt_utc(c.radio_local))
  if c.delta then
    t[#t + 1] = format(T.radio_utc, L.fmt_utc(c.radio_utc), M.tz_text(c.tz),
      (yml and yml.tz_default) and T.tz_default or "")
  end
  t[#t + 1] = format(T.esp_utc, L.fmt_utc(c.esp_utc))
  if c.delta then
    t[#t + 1] = format(T.delta, M.fmt_delta(c.delta), M.ERROR_S)
    if c.link and c.no_time then
      t[#t + 1] = T.no_time_link
    elseif c.link then
      t[#t + 1] = M.verdict(c.delta) == "fine" and T.fine_link or
        (c.either and format(T.corrects_either, c.either)) or T.corrects_link
    else
      t[#t + 1] = M.say(M.verdict(c.delta), M.roles(yml).gps)
    end
  else
    local why = "radio.yml unreadable"
    if yml and yml.ok then why = "radio.yml's value is out of range" end
    t[#t + 1] = format(T.tz_unknown, why)
  end
  return t
end

-- ---------------------------------------------------------------------------------------------
-- What the sync is doing: one phase from the newest DIAG and STATUS.

local function num(s) return (s and L.dec_int(s)) or 0 end

-- Why an attempt failed (DIAG fail, why, ssid, code), as a sentence.
function M.reason(fail, why, ssid, code)
  local name = M.shown(ssid)
  if fail == "JOIN" then
    local c = num(code)
    if why == "PASS" and (c == 15 or c == 204) then return format(T.HSTO, name) end
    if why == "PASS" or why == "NOAP" or why == "TIMEOUT" then return format(T[why], name) end
    return format(T.OTHER, name, num(code))
  end
  if fail == "NTP" then return format(T.NTP, name) end
  if fail == "RADIO" or fail == "NONE" or fail == "WINDOW" then return T[fail] end
  return T.unknown_fail
end

-- Is this DIAG about the window our SYNC opened?
function M.mine(diag, base, running)
  if not diag then return false end
  local w = num(diag.win)
  return w > base or (running and w == base)
end

-- -> phase table { key = ..., lines = { ... }, final = "ok" | "fail" | nil }, or nil when the
-- readings disagree (a DIAG of the running window with a STATUS read before or after it): the
-- caller keeps the phase it shows.
-- t: { diag, status, base, running, old, last0, seen, blind }
function M.derive(t)
  local st = t.status and t.status.state
  if t.old then
    local last = t.status and num(t.status.last) or 0
    if st == "DONE" and (last > (t.last0 or 0) or t.seen) then
      return { key = "synced", lines = { T.synced_old }, final = "ok" }
    end
    if st == "GAVEUP" and t.seen then return { key = "failed", lines = { T.failed_old }, final = "fail" } end
    if st == "NONETS" then return { key = "nonets", lines = { T.nonets }, final = "fail" } end
    if t.blind then return { key = "scanning", lines = { T.blind } } end
    if st == "CONNECT" then return { key = "joining", lines = { T.joining_old } } end
    if st == "NTP" then return { key = "ntp", lines = { T.ntp_old } } end
    if st == "IDLE" then return { key = "due", lines = { T.due } } end
    return { key = "starting", lines = { T.starting } }
  end
  local d = t.diag
  if not M.mine(d, t.base or 0, t.running) then
    -- no DIAG of our window yet; STATUS (read after SYNC) already tells the schedule's state
    if t.blind then return { key = "scanning", lines = { T.blind } } end
    if st == "CONNECT" then return { key = "joining", lines = { T.joining_old } } end
    if st == "NTP" then return { key = "ntp", lines = { T.ntp_old } } end
    return { key = "starting", lines = { T.starting } }
  end
  local name = M.shown(d.ssid)
  if d.res == "OK" then return { key = "synced", lines = { format(T.synced, name) }, final = "ok" } end
  if d.res == "FAIL" then
    return { key = "failed", lines = { format(T.failed, M.reason(d.fail, d.why, d.ssid, d.code)) }, final = "fail" }
  end
  if t.blind then return { key = "scanning", lines = { T.blind } } end
  if st == "NTP" then return { key = "ntp", lines = { format(T.ntp, name) } } end
  if st == "CONNECT" then
    if num(d.ncand) == 0 then return { key = "scanning", lines = { T.scanning } } end
    return { key = "joining", lines = {
      format(T.joining, name, num(d.prio), num(d.rssi), num(d.cand), num(d.ncand)) } }
  end
  local att = num(d.att)
  if st == "IDLE" and att >= 1 and d.fail ~= "-" then
    -- (a late retry's window has max 1) no attempt is left: STATUS is older than this DIAG
    if att >= num(d.max) then return nil end
    return { key = "retry", lines = {
      format(T.attempt_failed, att, M.reason(d.fail, d.why, d.ssid, d.code)),
      format(T.next_attempt, att + 1, num(d.max)) } }
  end
  if st == "IDLE" then return { key = "due", lines = { T.due } } end
  if st == nil then return { key = "starting", lines = { T.starting } } end
  return nil -- RUN, but STATUS says DONE/GAVEUP/NONETS: one of them is older than the other
end

-- ---------------------------------------------------------------------------------------------
-- The Test run: a state machine driven from run() through step(now). One request at a time.
--
--   o = { send = function(cmd, fields, cb) -> true|nil,  -- color.lua's send (the client queues)
--         idle = function() -> bool,                      -- nothing in flight in the client
--         time = getTime, clock = function() -> radio local seconds,
--         settings = read_settings() result, hello = true if HELLO already answered,
--         sensor = function() -> the Date sensor's slot or nil (find_sensor; nil function: unknown),
--         push = function(date, time): hands tsync's two values to EdgeTX (setTelemetryValue),
--         gps_mode = true when the radio also has GPS mode (getTxGPS() not nil) }
--
-- States: hello -> diag0 -> status0 -> sync -> poll -> delta -> (watch) -> done. In the LUA-only
-- route (plan clock "link") delta reads TIME (STATUS on a firmware without it) and there is no
-- watch: tsync.lua, paused while a tool runs, is what sets the clock. There t.can_push offers
-- t.push(): push -> push_check -> done (a fresh TIME, the two values, TIME again 1.5 s later).

function M.new_test(o)
  local t = {
    state = o.hello and "diag0" or "hello", inflight = false, next_at = 0, rev = 1,
    yml = o.settings, base = 0, running = false, old = false, seen = false,
    phase = { key = "hello", lines = { o.hello and T.diag0 or T.hello } },
    cache = {},
  }
  local roles = M.roles(o.settings)
  local gps = roles.gps -- names the port in the watch's texts (nil: none is GPS)
  local plan = M.plan(roles.gps, roles.lua, roles.stale or not roles.known)
  t.link = plan.clock == "link"
  -- The tool talks, yet the saved settings show a GPS port and no AUX port in LUA mode: one
  -- connector, its port switched to LUA for this tool, radio.yml not written yet (up to 15 s).
  -- EdgeTX reads no time from that port now, so there is nothing to watch.
  if plan.visit then t.visit = gps end
  local function sensor_state()
    if not o.sensor then return nil end
    return o.sensor() or false
  end
  local ss
  if t.link then ss = sensor_state() end
  t.warnings, t.notes, t.lead = M.settings_warnings(o.settings, nil, ss, o.gps_mode)
  -- a LUA port, no GPS port, a radio with GPS mode: maybe one connector on the GPS port route (the port
  -- named in the clock's verdict)
  t.either = t.link and o.gps_mode == true and plan.lua or nil

  local function changed() t.rev = t.rev + 1 end

  local function set_phase(ph) t.phase = ph changed() end

  -- the clock block from a STATUS reply read just now
  local function reading(res)
    -- a negative utc: the ESP32's 32-bit clock wrapped after 2038 (spec §4): nothing to compare
    if (res.synced or (num(res.utc) > 0 and "1")) ~= "1" or num(res.utc) <= 0 then return nil end
    local tz = t.yml and t.yml.ok and t.yml.tz or nil
    local c = M.compare(o.clock(), tz, num(res.utc))
    c.link, c.no_time, c.either = t.link, t.no_time, t.either
    return c
  end

  local function finish()
    t.state = "done"
    changed()
  end

  -- after the sync (whatever its outcome): the clocks, then maybe the GPS-port watch
  local function to_delta()
    t.state, t.next_at = "delta", 0
    changed()
  end

  local function fail_now(lines)
    set_phase({ key = "failed", lines = lines, final = "fail" })
    finish()
  end

  -- TIMEOUT (and a garbled reply): tolerated for STOPPED ticks in a row; true = gave up
  local function bad_reply(res, now)
    if res.err == "BADREPLY" or res.err == "CRC" or res.err == "FORMAT" then t.garbled = true end
    t.to_since = t.to_since or now
    t.blind = true
    if now - t.to_since >= M.STOPPED then
      if t.state == "hello" then
        fail_now({ t.garbled and T.garbled or T.noanswer })
      elseif t.state == "watch" or t.state == "delta" or t.state == "push" or t.state == "push_check" then
        t.gps = { T.stopped }
        finish()
      else
        fail_now({ T.stopped })
      end
      return true
    end
    if t.state == "poll" then set_phase(M.derive(t) or t.phase) else changed() end
    return false
  end

  local function er_text(res)
    if res.err == "PORTAL" then return T.portal end
    return format(T.er, tostring(res.err))
  end

  local function poll_reply(cmd, res, now)
    if cmd == "DIAG" then t.diag = res else t.status = res end
    if t.old and res.state and res.state ~= "DONE" and res.state ~= "GAVEUP" then t.seen = true end
    local ph = M.derive(t) or t.phase
    set_phase(ph)
    if ph.final then
      t.outcome = ph.final
      to_delta()
    elseif now - t.sync_t >= M.GIVEUP then
      set_phase({ key = "too_long", lines = { T.too_long }, final = "fail" })
      t.outcome = "fail"
      to_delta()
    else
      t.next_at = now + M.POLL
    end
  end

  local function watch_reply(res, now)
    local c = reading(res)
    if not c then t.gps = { T.no_esp_time } finish() return end
    t.clock = c
    if not c.delta then finish() return end
    if t.link then -- no watch: say what tsync will do, offer to set it now
      t.can_push = M.verdict(c.delta) ~= "fine" and not t.no_time and o.push ~= nil
      t.gps = t.can_push and { T.can_push } or nil
      finish()
      return
    end
    if t.visit then t.gps = { format(T.visit, t.visit) } finish() return end
    if t.state == "delta" then
      if M.verdict(c.delta) == "fine" then
        t.gps = { M.say("prove_hint", gps) }
        finish()
        return
      end
      t.state, t.watch_t0, t.prev = "watch", now, c.delta
      t.gps = { M.say("watching", gps, 0) }
    else
      local prev = t.prev
      if abs(prev) > M.FINE and abs(c.delta) <= M.LANDED and abs(c.delta - prev) > M.JUMP then
        t.gps = { M.say("corrected", gps), format(T.was, M.fmt_delta(prev)) }
        t.corrected = true
        finish()
        return
      end
      t.prev = c.delta
      if now - t.watch_t0 >= M.WATCH_FOR then
        t.gps = { M.say("not_corrected", gps) }
        finish()
        return
      end
      t.gps = { M.say("watching", gps, (now - t.watch_t0) // 100) }
    end
    t.next_at = now + M.WATCH_POLL
    changed()
  end

  local function on_reply(cmd, res)
    local now = o.time()
    t.inflight = false
    if res.err == "TIMEOUT" or res.err == "BADREPLY" or res.err == "CRC" or res.err == "FORMAT" then
      if not bad_reply(res, now) then t.next_at = now end
      return
    end
    t.to_since, t.blind = nil, false
    if res.err == "PORTAL" then fail_now({ T.portal }) return end
    local s = t.state
    if s == "hello" then
      if res.ok ~= "1" then fail_now({ er_text(res) }) return end
      t.state = "diag0"
      set_phase({ key = "hello", lines = { T.diag0 } })
    elseif s == "diag0" then
      if res.ok == "1" then
        t.base = num(res.win)
        t.diag0 = res
      elseif res.err == "UNKNOWN" then
        t.old = true
        t.old_note = T.old_fw
      else
        fail_now({ er_text(res) }) return
      end
      t.state = "status0"
      changed()
    elseif s == "status0" then
      if res.ok ~= "1" then fail_now({ er_text(res) }) return end
      t.status, t.last0 = res, num(res.last)
      local c = reading(res)
      if c then t.clock, t.clock_pre = c, true end
      t.state = "sync"
      set_phase({ key = "sync", lines = { T.sync } })
    elseif s == "sync" then
      if res.ok == "1" then
        t.running = res.result == "RUNNING"
        t.status = nil -- read before SYNC: not about this window
        t.sync_t, t.state, t.next_at = now, "poll", now + M.POLL // 2
        t.poll_diag = not t.old
        set_phase(M.derive(t))
      elseif res.err == "NONETS" then fail_now({ T.nonets })
      elseif res.err == "BUSY" then fail_now({ T.busy })
      else fail_now({ er_text(res) }) end
    elseif s == "poll" then
      if res.ok ~= "1" then -- DIAG/STATUS refused: not expected; say it, keep the run going
        t.note = er_text(res)
        t.next_at = now + M.POLL
        changed()
        return
      end
      poll_reply(cmd, res, now)
    elseif s == "delta" or s == "watch" then
      if res.ok ~= "1" then
        if t.link and res.err == "UNKNOWN" and not t.no_time then t.no_time, t.next_at = true, now return end
        t.gps = { er_text(res) } finish() return
      end
      t.clock_pre = false
      watch_reply(res, now)
    elseif s == "push" then
      if res.ok ~= "1" then t.gps = { er_text(res) } finish() return end
      local u = num(res.utc)
      if u <= 0 then t.gps = { T.no_esp_time } finish() return end
      if o.sensor and not o.sensor() then t.gps = { T.no_sensor } finish() return end
      local d, tm = M.date_values(u)
      if not d then t.gps = { T.push_skip } finish() return end
      o.push(d, tm)
      t.state, t.next_at = "push_check", now + 150
      changed()
    elseif s == "push_check" then
      if res.ok ~= "1" then t.gps = { er_text(res) } finish() return end
      local c = reading(res)
      if c then t.clock = c end
      local ok = c and c.delta and abs(c.delta) <= M.LANDED
      t.gps = { ok and T.pushed or T.not_pushed }
      if ok then t.can_push = false end
      finish()
    end
  end

  -- Sets the radio's clock now (link mode, after the delta, when t.can_push).
  function t.push()
    if t.state ~= "done" or not t.can_push then return false end
    t.state, t.next_at, t.gps = "push", 0, { T.pushing }
    changed()
    return true
  end

  local function request(cmd)
    local ok = o.send(cmd, {}, function(res) on_reply(cmd, res) end)
    if ok then t.inflight = true else fail_now({ format(T.er, "SEND") }) end
  end

  -- From run(): sends the next request when it is due and the line is free. Never blocks.
  function t.step(now)
    if t.state == "done" or t.inflight or not o.idle() then return end
    if now < t.next_at then return end
    local s = t.state
    if s == "hello" then request("HELLO")
    elseif s == "diag0" then request("DIAG")
    elseif s == "status0" then request("STATUS")
    elseif s == "sync" then request("SYNC")
    elseif s == "poll" then
      local cmd = t.poll_diag and "DIAG" or "STATUS"
      if not t.old then t.poll_diag = not t.poll_diag end
      request(cmd)
    elseif s == "delta" or s == "watch" then request((t.link and not t.no_time) and "TIME" or "STATUS")
    elseif s == "push" or s == "push_check" then request("TIME")
    end
  end

  function t.busy() return t.state ~= "done" end

  -- The page's blocks as text (cached per change: the param functions ask every run()).
  local function lines_of(block)
    local out = {}
    local function add(list) for _, l in ipairs(list or {}) do out[#out + 1] = l end end
    if block == "phase" then
      if t.old_note then out[1] = t.old_note end
      add(t.phase.lines)
      if t.note then out[#out + 1] = t.note end
    elseif block == "clock" then
      if t.clock then
        add(M.delta_lines(t.clock, t.yml))
        if t.clock_pre then out[#out + 1] = T.before_sync end
      end
    elseif block == "gps" then
      add(t.gps)
    elseif block == "warn" then
      add(t.warnings)
    elseif block == "lead" then
      add(t.lead)
    elseif block == "note" then
      add(t.notes)
    end
    return out
  end

  function t.text(block)
    local c = t.cache[block]
    if c and c.rev == t.rev then return c.s end
    local s = table.concat(lines_of(block), "\n")
    t.cache[block] = { rev = t.rev, s = s }
    return s
  end

  return t
end

-- ---------------------------------------------------------------------------------------------
-- What to check when the ESP32 doesn't answer: the checklist with marks where EdgeTX lets a
-- script look. info = { yml = read_settings() result, lua_port = serialGetLuaPort or nil (3.0+),
-- get_power = serialGetPower or nil }. serialGetPower is registered only where a port has a
-- switchable 5 V (SWSERIALPOWER: hal/serial_port.h:26-28) and never in the simulator
-- (api_general.cpp:3241-3244); it returns nothing for a port without one (api_general.cpp:2480-2505).
-- The ESP32 is assumed to take its power from the port it is on: the GPS port (one connector on a
-- GPS port, or two connectors), else the LUA port; in the LUA-only route (plan clock "link") the
-- list is that route's: Adjust RTC, the Global Function, the
-- Date sensor (info.sensor: find_sensor's slot, false when the model has none, nil unknown;
-- info.can_create: model.setSensor exists, EdgeTX 3.0; info.gps_mode: true when the radio also has GPS
-- mode, so the port may be in LUA mode only while the tool is used: the GPS port route on one
-- connector; false when it has none, nil unknown).
-- -> list of { mark = "ok" | "bad" | "unknown" | nil, text = ... }

local CANT = "can't check from here"
local LUA_ONLY = ": only needed for the LUA-only route"

function M.howto(info)
  local out = {}
  local function line(text, mark) out[#out + 1] = { text = text, mark = mark } end
  local function detail(text) out[#out + 1] = { text = "      " .. text } end
  local yml = info.yml
  local have = yml and yml.ok
  local r = M.roles(yml, info.lua_port)
  local p = M.plan(r.gps, r.lua, r.stale or not r.known)
  local lua = p.lua or "the LUA port"
  local Lua = p.lua or "The LUA port" -- at the start of a line
  local function footer()
    if r.live then
      line("The LUA mark is live from EdgeTX; the others come from the saved settings.")
    else
      line("EdgeTX 2.12 can't tell a script which port is in LUA mode; these marks")
      line("come from the saved settings (" .. M.YML .. ").")
    end
    line("EdgeTX saves a changed setting up to 15 s later: then reopen this page.")
    if not have then line("Can't read " .. M.YML .. ": " .. tostring(yml and yml.why or "not read") .. ".") end
    return out
  end
  local function firmware(n, link)
    line(n .. ". Firmware: an NMEA build (the *_crsf and NOLINK builds have no link);")
    line("   the board runs (the SuperMini's LED blips every 3 s).")
    if link then line("   tsync asks with TIME: a firmware newer than v0.1.0 (Test says if not).") end
    line(n + 1 .. ". 115200 baud 8N1: EdgeTX's default for a LUA port (nothing to set).")
    line(n + 2 .. ". Still nothing? README \"Bench test before installing\" checks the")
    line("   link from a computer: tools/lua_link.py hello")
  end
  local mark, why
  if p.clock == "link" then -- the LUA-only route (docs/lua-only-route.md)
    -- a radio that also has GPS mode: most likely one connector on the GPS port route, switched to LUA
    -- for this tool (the recommended install): that leads, and 4 and 5 are notes, never "bad"
    local either = info.gps_mode == true
    line("1. SYS > Hardware > Serial port: " .. lua .. " = LUA", "ok")
    if either then
      line("   One connector, normally on GPS (the usual install)? Set " .. lua .. " back")
      line("   to GPS after this tool: EdgeTX then reads the time there (with 3),")
      line("   and nothing else is needed. Else: the LUA-only route (tsync.lua")
      line("   sets the clock), which needs 4 and 5 too.")
    else
      line("   No port is GPS: the LUA-only route (tsync.lua sets the clock).")
    end
    local pw
    if info.get_power then pw = info.get_power(PORT_NR[lua])
    elseif have and (yml.ports[lua] or {}).power == 1 then pw = true end
    mark = pw == true and "ok" or (pw == false and "bad") or "unknown"
    line("2. " .. lua .. " Port power ON: the ESP32 takes its power from " .. lua .. ".", mark)
    if pw == nil then detail("can't check from here: check your wiring") end
    mark = (not have or yml.adjust_rtc == nil) and "unknown" or (yml.adjust_rtc == 1 and "ok") or "bad"
    line("3. SYS > Radio Settings > GPS: Adjust RTC ON (off by default).", mark)
    line("   Set your Time zone there too: the ESP32 sends UTC.")
    local bad = not either and "bad" or nil -- with GPS mode: a note (no mark), not an error
    mark = not have and "unknown" or (yml.gf == "ok" and "ok") or bad
    line("4. SYS > Global Functions: switch ON, Lua Script, tsync.", mark)
    if have and yml.gf ~= "ok" then detail((GF_WHY[yml.gf] or "unknown") .. (either and LUA_ONLY or "")) end
    if info.sensor then mark = "ok" elseif info.sensor == false then mark = bad else mark = "unknown" end
    line("5. This model: a Date sensor (Custom, id 5453, instance 1).", mark)
    if either and info.sensor == false then detail("none in this model" .. LUA_ONLY) end
    if info.sensor == false then
      if info.can_create then detail("create it with the button below")
      else
        detail("Telemetry > Discover new sensors while tsync runs (close")
        detail("this tool first), or add it by hand")
      end
    end
    line("   Each model needs its own; a model must not turn Global Functions off.")
    line("6. Wiring (one connector), at the ESP32 end:")
    line("   ESP32 TX (GPIO6, XIAO D4) -> 1 kOhm -> " .. lua .. " RX")
    line("   " .. lua .. " TX -> 1 kOhm -> ESP32 RX (GPIO20, XIAO D7)")
    line("   GND to GND; " .. lua .. "'s 5V to the ESP32's 5V (4.75-5.25 V only).")
    firmware(7, true)
    return footer()
  end
  -- 1. the LUA port: the one the tool talks over (M.plan; the GPS port itself on a visit)
  if p.lua_ok then mark = "ok"
  elseif r.lua then -- EdgeTX lists LUA for no other port meanwhile (gui/gui_common.cpp:569-571)
    mark, why = "bad", "LUA is on " .. r.lua .. ": change that first (the link needs an AUX port)"
  elseif r.live then mark, why = "bad", "no port is in LUA mode"
  elseif have then mark, why = "bad", "no port is set to LUA (" .. modes(yml) .. ")"
  else mark, why = "unknown", CANT end
  local g = p.gps
  if p.visit then
    line("1. SYS > Hardware > Serial port: " .. g .. " = LUA while this tool runs", mark)
  else
    line("1. SYS > Hardware > Serial port: " .. (p.lua or "the ESP32's AUX port") .. " = LUA", mark)
  end
  if why then detail(why) end
  if p.visit then -- one connector on the GPS port: switch it for the tool, then back
    line("   One connector: the ESP32 is on " .. g .. " (GPS now) and answers there")
    line("   once " .. g .. " is LUA. Set " .. g .. " back to GPS after this tool:")
    line("   EdgeTX takes the time from it.")
    line("   Two connectors: set the link's AUX port (not " .. g .. ") to LUA instead.")
  elseif p.two then -- maybe one connector on the GPS port, with a LUA port left over
    line("   One connector, on " .. g .. "? Then set " .. lua .. " to OFF, and " .. g .. " to")
    line("   LUA for this tool, then back to GPS.")
  end
  line("   Only one port can be LUA; the change applies at once.")
  -- 2. the GPS port (two connectors), or what the port goes back to; the power of the ESP32's port
  why = nil
  if p.two then
    line("2. " .. g .. " = GPS: the ESP32 sends the time there.", "ok")
  elseif not p.visit then
    if r.stale then mark, why = "unknown", "not saved yet (still " .. modes(yml) .. "): reopen soon"
    else mark = nil end
    if info.gps_mode == false then
      line("2. This radio has no GPS mode: the port stays LUA (LUA-only route).", mark)
      if why then detail(why) end
    else
      line("2. After this tool: " .. (p.lua or "that port") .. " = GPS where the radio offers it", mark)
      if why then detail(why) end
      line("   (the GPS port route); else it stays LUA: the LUA-only route.")
    end
  end
  local pp = p.gps or p.lua -- the port whose 5V the ESP32 takes
  why = nil
  local pw
  if pp and info.get_power then
    pw = info.get_power(PORT_NR[pp])
    if pw == nil then mark, why = "unknown", pp .. " has no switchable power here: check your wiring" end
  elseif pp and have and yml.ports and (yml.ports[pp] or {}).power == 1 then
    pw = true -- saved ON; without serialGetPower that is all a script can see
  elseif pp then
    mark, why = "unknown", "not switchable on this radio (or the simulator): check your wiring"
  else
    mark, why = "unknown", CANT
  end
  if pw == true then mark = "ok" elseif pw == false then mark, why = "bad", pp .. "'s Port power is OFF" end
  local n = p.visit and "2. " or "   "
  if pp then
    line(n .. pp .. " Port power ON: the ESP32 takes its power from " .. pp .. ".", mark)
  else
    line(n .. "Port power ON on the ESP32's port: it takes its power there.", mark)
  end
  if why then detail(why) end
  -- 3.-6. what no script can see
  if p.two then
    line("   " .. lua .. "'s Port power doesn't matter: its 5V pin isn't wired.")
    line("3. Wiring (two connectors), at the ESP32 end:")
    line("   ESP32 TX (GPIO6, XIAO D4) -> 1 kOhm -> " .. lua .. " RX")
    line("   " .. lua .. " TX -> 1 kOhm -> ESP32 RX (GPIO20, XIAO D7)")
    line("   ESP32 GPIO21 (XIAO D6) -> 1 kOhm -> " .. g .. " RX")
    line("   GND to GND on both; " .. g .. "'s 5V to the ESP32's 5V (4.75-5.25 V);")
    line("   " .. lua .. "'s 5V (and CS, if any) stay unconnected.")
    line("   A small Schottky in " .. lua .. "'s TX wire (band towards the radio)")
    line("   only if the ESP32 can be off while the radio is on.")
  else
    line("3. Wiring (one connector), at the ESP32 end:")
    line("   ESP32 TX (GPIO6, XIAO D4) -> 1 kOhm -> " .. lua .. " RX")
    line("   " .. Lua .. " TX -> 1 kOhm -> ESP32 RX (GPIO20, XIAO D7)")
    line("   GND to GND; " .. lua .. "'s 5V to the ESP32's 5V (4.75-5.25 V only).")
  end
  firmware(4)
  return footer()
end

return M
