-- TimeSync self-test (docs/lua-link.md §6, the Test and What-to-check pages): the radio's saved
-- settings from /RADIO/radio.yml, the radio clock against the ESP32's, a Test run that follows a
-- sync window with SYNC/DIAG/STATUS, the AUX1 proof, and the what-to-check list. Pure Lua 5.3: no
-- EdgeTX call is made here; the file system, the request sender, the clock and the EdgeTX APIs
-- are injected, so test/lua can run it on a host Lua.
--
-- Written for EdgeTX 2.12.6's Lua: 5.3.6 with LUA_32BITS (32-bit integers), integer maths only,
-- no string metatable (string.sub(s, ...), never s:sub()). The screen font (Roboto + a few
-- symbols) has ASCII and Latin-1 letters but no arrows, Greek letters, '±' or check marks:
-- texts use '>' and '->', "kOhm", "+/-"; the marks are LVGL's OK/CLOSE symbols, which EdgeTX's
-- standard font carries (radio/src/fonts/lvgl/make_fonts.sh, SYMBOLS 61452/61453).
--
-- Loaded by main.lua: local st = loadScript("/SCRIPTS/TOOLS/TimeSync/selftest.lua")()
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
  blind = "The ESP32 doesn't answer while it scans (2-4 s): waiting.",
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
  corrects = "EdgeTX corrects this at its next once-a-minute check once the GPS on AUX1 sends a valid " ..
    "time (Adjust RTC on).",
  before_sync = "(read before this sync)",
  no_esp_time = "The ESP32 has no time yet: nothing to compare.",
  -- the AUX1 proof
  watching = "Watching for EdgeTX to correct its clock from AUX1... (%d s)",
  corrected = "EdgeTX just corrected its clock from the GPS on AUX1: that wire works.",
  was = "(It was %s off before.)",
  not_corrected = "EdgeTX didn't correct its clock: check AUX1 = GPS, Adjust RTC ON (SYS > Radio " ..
    "Settings > GPS), and the ESP32 TX (GPIO21, XIAO D6) -> 1 kOhm -> AUX1 RX wire.",
  prove_hint = "To prove the AUX1 wire: set the radio's Time a minute or more wrong (SYS > Radio " ..
    "Settings: Date / Time), then run the test again: it watches EdgeTX correct it.",
  -- the saved settings
  adjust_off = "Adjust RTC is OFF (SYS > Radio Settings > GPS): EdgeTX never takes the time from the GPS.",
  aux1_not_gps = "AUX1 is set to %s, not GPS (SYS > Hardware > Serial port): EdgeTX doesn't read the ESP32.",
  no_yml = "Can't read %s (%s): Time zone, Adjust RTC and the ports are unknown.",
}
M.TEXT = T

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
  local p = { base = nil, in_sp = false, port = nil, port_ind = nil, ports = {} }
  function p.line(line)
    local ind, key, val = split(line)
    if not ind then return end
    if not p.base then p.base = ind end
    if ind <= p.base then -- top level
      p.in_sp, p.port, p.port_ind = key == "serialPort" and val == "", nil, nil
      if key == "timezone" then p.tz_h = val
      elseif key == "timezoneMinutes" then p.tz_m = val
      elseif key == "adjustRTC" then p.adj = val end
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
--      truncated } or { ok = false, why }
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
  for _, name in ipairs({ "AUX1", "AUX2" }) do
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
  return r
end

-- Warnings from the saved settings, for the Test page.
function M.settings_warnings(yml, path)
  local w = {}
  if not yml or not yml.ok then
    w[#w + 1] = format(T.no_yml, path or M.YML, yml and yml.why or "not read")
    return w
  end
  if yml.adjust_rtc == 0 then w[#w + 1] = T.adjust_off end
  local m = yml.ports.AUX1.mode
  if m ~= "GPS" then w[#w + 1] = format(T.aux1_not_gps, m) end
  return w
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
    t[#t + 1] = T[M.verdict(c.delta)]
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
--   o = { send = function(cmd, fields, cb) -> true|nil,  -- main.lua's send (the client queues)
--         idle = function() -> bool,                      -- nothing in flight in the client
--         time = getTime, clock = function() -> radio local seconds,
--         settings = read_settings() result, hello = true if HELLO already answered }
--
-- States: hello -> diag0 -> status0 -> sync -> poll -> delta -> (watch) -> done.

function M.new_test(o)
  local t = {
    state = o.hello and "diag0" or "hello", inflight = false, next_at = 0, rev = 1,
    yml = o.settings, base = 0, running = false, old = false, seen = false,
    phase = { key = "hello", lines = { o.hello and T.diag0 or T.hello } },
    warnings = M.settings_warnings(o.settings), cache = {},
  }

  local function changed() t.rev = t.rev + 1 end

  local function set_phase(ph) t.phase = ph changed() end

  -- the clock block from a STATUS reply read just now
  local function reading(res)
    -- a negative utc: the ESP32's 32-bit clock wrapped after 2038 (spec §4): nothing to compare
    if res.synced ~= "1" or num(res.utc) < 0 then return nil end
    local tz = t.yml and t.yml.ok and t.yml.tz or nil
    return M.compare(o.clock(), tz, num(res.utc))
  end

  local function finish()
    t.state = "done"
    changed()
  end

  -- after the sync (whatever its outcome): the clocks, then maybe the AUX1 watch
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
      elseif t.state == "watch" or t.state == "delta" then
        t.aux1 = { T.stopped }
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
    if not c then t.aux1 = { T.no_esp_time } finish() return end
    t.clock = c
    if not c.delta then finish() return end
    if t.state == "delta" then
      if M.verdict(c.delta) == "fine" then
        t.aux1 = { T.prove_hint }
        finish()
        return
      end
      t.state, t.watch_t0, t.prev = "watch", now, c.delta
      t.aux1 = { format(T.watching, 0) }
    else
      local prev = t.prev
      if abs(prev) > M.FINE and abs(c.delta) <= M.LANDED and abs(c.delta - prev) > M.JUMP then
        t.aux1 = { T.corrected, format(T.was, M.fmt_delta(prev)) }
        t.corrected = true
        finish()
        return
      end
      t.prev = c.delta
      if now - t.watch_t0 >= M.WATCH_FOR then
        t.aux1 = { T.not_corrected }
        finish()
        return
      end
      t.aux1 = { format(T.watching, (now - t.watch_t0) // 100) }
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
      if res.ok ~= "1" then t.aux1 = { er_text(res) } finish() return end
      t.clock_pre = false
      watch_reply(res, now)
    end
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
    elseif s == "delta" or s == "watch" then request("STATUS")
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
    elseif block == "aux1" then
      add(t.aux1)
    elseif block == "warn" then
      add(t.warnings)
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
-- get_power = serialGetPower or nil (absent in the simulator) }.
-- -> list of { mark = "ok" | "bad" | "unknown" | nil, text = ... }

local PORT_NAMES = { [0] = "AUX1", [1] = "AUX2", [2] = "USB-VCP" }
local CANT = "can't check from here"

function M.howto(info)
  local out = {}
  local function line(text, mark) out[#out + 1] = { text = text, mark = mark } end
  local function detail(text) out[#out + 1] = { text = "      " .. text } end
  local yml = info.yml
  local have = yml and yml.ok
  -- 1. AUX2 = LUA
  local mark, why
  if info.lua_port then
    local nr, name = info.lua_port()
    if nr == nil then mark, why = "bad", "no port is in LUA mode"
    elseif nr == 1 then mark = "ok"
    else mark, why = "bad", "LUA is on " .. tostring(name or PORT_NAMES[nr] or nr) .. ", not AUX2" end
  elseif have then
    local m = yml.ports.AUX2.mode
    if m == "LUA" then mark = "ok" else mark, why = "bad", "AUX2 is set to " .. m end
  else
    mark, why = "unknown", CANT
  end
  line("1. SYS > Hardware > Serial port: AUX2 = LUA", mark)
  if why then detail(why) end
  line("   Only one port can be LUA; the change applies at once.")
  -- 2. AUX1 = GPS, Port power ON
  why = nil
  if have then
    local m = yml.ports.AUX1.mode
    if m == "GPS" then mark = "ok" else mark, why = "bad", "AUX1 is set to " .. m end
  else
    mark, why = "unknown", CANT
  end
  line("2. AUX1 = GPS: the ESP32 sends the time there.", mark)
  if why then detail(why) end
  why = nil
  local pw
  if info.get_power then pw = info.get_power(0) end
  if pw == nil and have then pw = yml.ports.AUX1.power == 1 end
  if pw == nil then mark, why = "unknown", CANT
  elseif pw then mark = "ok"
  else mark, why = "bad", "AUX1's Port power is OFF" end
  line("   AUX1 Port power ON: the ESP32 takes its power from AUX1.", mark)
  if why then detail(why) end
  line("   AUX2's Port power doesn't matter: its 5V pin isn't wired.")
  -- 3.-6. what no script can see
  line("3. Wiring, at the ESP32 end:")
  line("   ESP32 TX (GPIO6, XIAO D4) -> 1 kOhm -> AUX2 RX")
  line("   AUX2 TX -> 1 kOhm -> small-signal Schottky (band towards the radio)")
  line("      -> ESP32 RX (GPIO20, XIAO D7)")
  line("   GND to GND; AUX2's 5V and CS stay unconnected.")
  line("4. Firmware: an NMEA build (the *_crsf and NOLINK builds have no link);")
  line("   the board runs (the SuperMini's LED blips every 3 s).")
  line("5. 115200 baud 8N1: EdgeTX's default for a LUA port (nothing to set).")
  line("6. Still nothing? README \"Bench test before installing\" checks the")
  line("   link from a computer: tools/lua_link.py hello")
  if info.lua_port then
    line("The LUA mark is live from EdgeTX; the others come from the saved settings.")
  else
    line("EdgeTX 2.12 can't tell a script which port is in LUA mode; these marks")
    line("come from the saved settings (" .. M.YML .. ").")
  end
  if not have then line("Can't read " .. M.YML .. ": " .. tostring(yml and yml.why or "not read") .. ".") end
  return out
end

return M
