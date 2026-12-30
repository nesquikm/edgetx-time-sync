-- test/lua/test_selftest.lua: radio/SCRIPTS/TOOLS/TimeSync/selftest.lua (the Test and What-to-check
-- pages' logic) on a host Lua 5.3 with LUA_32BITS: radio.yml parsing, the clock maths, the phase of
-- a sync from DIAG/STATUS, the Test run against a scripted ESP32, the GPS-port watch, the port
-- roles and the checklist.
-- Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local SRC = C.read_file(C.selftest_path)
local L = C.load_link()
local ST = C.load_selftest()
ST.use(L)
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count
local T = ST.TEXT

local function has(s, needle) return type(s) == "string" and string.find(s, needle, 1, true) ~= nil end
local YML = "/RADIO/radio.yml"

do -- the source: nothing EdgeTX lacks, no EdgeTX global (everything is injected)
  local code = string.gsub(SRC, "%-%-[^\n]*", "")
  check(not string.find(code, "%)%s*:%s*%a+%(") and not string.find(code, "\"%s*:%a+%("), "selftest: no s:method()")
  check(not string.find(code, "%f[%w_]os%.") and not string.find(code, "%f[%w_]io%.") and
    not string.find(code, "utf8%.") and not string.find(code, "coroutine%.") and not string.find(code, "debug%."),
    "selftest: no os/io/utf8/coroutine/debug")
  for _, g in ipairs({ "getTime", "getDateTime", "getRtcTime", "serialGetPower", "serialGetLuaPort", "lvgl", "serialWrite" }) do
    check(not string.find(code, "%f[%w_]" .. g .. "%f[^%w_]"), "selftest: no global " .. g)
  end
  count("source")
end

-- ---------------------------------------------------------------------------------------------
-- 1. radio.yml

-- A radio.yml as EdgeTX 2.12.6 writes it (CRLF, 3 spaces a level), with the values of o.
local function yml(o)
  o = o or {}
  local t = {
    "semver: 2.12.6", "board: tx16smk3", "calib: ", "   0:", "      mid: 0", "      spanNeg: 0",
    "currModelFilename: \"model1.yml\"",
    "trainer: ", "   mix: ", "      0:", "         srcChn: 0", "         mode: ADD", "         studWeight: 100",
  }
  if o.tzm ~= nil then t[#t + 1] = "timezoneMinutes: " .. o.tzm end
  t[#t + 1] = "hapticMode: 0"
  if o.tz ~= nil then t[#t + 1] = "timezone: " .. o.tz end
  if o.adj ~= nil then t[#t + 1] = "adjustRTC: " .. o.adj end
  if o.ports then
    t[#t + 1] = "serialPort: "
    for _, p in ipairs(o.ports) do
      t[#t + 1] = "   " .. p[1] .. ":"
      t[#t + 1] = "      mode: " .. p[2]
      t[#t + 1] = "      power: " .. p[3]
    end
  end
  t[#t + 1] = "antennaMode: INTERNAL"
  for _, l in ipairs(o.extra or {}) do t[#t + 1] = l end
  local eol = o.eol or "\r\n"
  return table.concat(t, eol) .. eol
end

local function read(content, path)
  local F = C.new_fs({ [YML] = content })
  local r = ST.read_settings(F.fs, path)
  eq(F.open_handles, 0, "radio.yml closed after reading")
  check(F.max_read <= ST.READ_CHUNK, "radio.yml read in chunks of at most " .. ST.READ_CHUNK)
  return r, F
end

local STD_PORTS = { { "AUX1", "GPS", 1 }, { "AUX2", "LUA", 0 } }
-- radio.yml's Global Function that runs tsync.lua as EdgeTX 2.12.6 writes it
-- (yaml_datastructs_funcs.cpp r_customFn/w_customFn: def = name,enabled,repeat)
local function gf(def, swtch, func, n)
  return { "customFn: ", "   " .. (n or 0) .. ": ", "      swtch: \"" .. (swtch or "ON") .. "\"",
    "      func: " .. (func or "PLAY_SCRIPT"), "      def: \"" .. def .. "\"" }
end
local GF_OK = gf("tsync,1,On")

do -- normal
  local r = read(yml({ tz = 1, tzm = 0, adj = 1, ports = STD_PORTS }))
  eq(r.ok, true, "yml: ok")
  eq(r.tz, 3600, "yml: tz +1")
  eq(r.tz_text, "+1:00", "yml: tz text")
  eq(r.tz_default, nil, "yml: tz not default")
  eq(r.adjust_rtc, 1, "yml: adjustRTC 1")
  eq(r.ports.AUX1.mode, "GPS", "yml: AUX1 GPS")
  eq(r.ports.AUX1.power, 1, "yml: AUX1 power 1")
  eq(r.ports.AUX2.mode, "LUA", "yml: AUX2 LUA")
  eq(r.ports.AUX2.power, 0, "yml: AUX2 power 0")
  eq(r.truncated, false, "yml: not truncated")
  count("yml: normal")
end

do -- line ends: LF only, CR only; the same result
  for _, eol in ipairs({ "\n", "\r", "\r\n" }) do
    local r = read(yml({ tz = -3, tzm = -2, adj = 0, ports = STD_PORTS, eol = eol }))
    eq(r.tz_text, "-3:30", "yml eol " .. #eol .. ": tz")
    eq(r.adjust_rtc, 0, "yml eol: adjustRTC 0")
    eq(r.ports.AUX2.mode, "LUA", "yml eol: AUX2")
  end
  count("yml: line ends")
end

do -- time zones: signs, minutes, limits
  local cases = {
    { -5, -3, -20700, "-5:45" }, { -3, -2, -12600, "-3:30" }, { 5, 3, 20700, "+5:45" }, { 14, 0, 50400, "+14:00" },
    { -12, 0, -43200, "-12:00" }, { 0, -2, -1800, "-0:30" }, { 0, 0, 0, "+0:00" }, { 9, 2, 34200, "+9:30" },
  }
  for _, c in ipairs(cases) do
    local r = read(yml({ tz = c[1], tzm = c[2] }))
    eq(r.tz, c[3], "yml tz " .. c[4])
    eq(r.tz_text, c[4], "yml tz text " .. c[4])
  end
  -- only the hours written
  eq(read(yml({ tz = 2 })).tz, 7200, "yml: hours without minutes")
  eq(read(yml({ tzm = 1 })).tz, 900, "yml: minutes without hours")
  -- no timezone lines: EdgeTX's default
  local r = read(yml({ adj = 1 }))
  eq(r.tz, 0, "yml no tz: 0")
  eq(r.tz_default, true, "yml no tz: default")
  eq(r.tz_text, "+0:00", "yml no tz: text")
  -- out of range or malformed: unknown, not 0
  for _, bad in ipairs({ { 15, 0 }, { -13, 0 }, { 1, 4 }, { 1, -4 }, { "x", 0 }, { "1.5", 0 }, { "100", 0 } }) do
    local rb = read(yml({ tz = bad[1], tzm = bad[2] }))
    eq(rb.ok, true, "yml bad tz: still ok")
    eq(rb.tz, nil, "yml bad tz " .. tostring(bad[1]) .. "/" .. tostring(bad[2]) .. ": unknown")
    eq(rb.tz_default, nil, "yml bad tz: not the default")
  end
  eq(read(yml({ adj = 7 })).adjust_rtc, nil, "yml: adjustRTC other than 0/1 unknown")
  eq(read(yml({})).adjust_rtc, nil, "yml: adjustRTC absent")
  count("yml: time zones")
end

do -- serialPort block: ports missing, other blocks with mode:, VCP, comments, quotes, indentation
  local r = read(yml({ tz = 1 }))
  eq(r.ports.AUX1.mode, "NONE", "yml no serialPort: AUX1 NONE")
  eq(r.ports.AUX1.power, 0, "yml no serialPort: AUX1 power 0")
  eq(r.ports.AUX2.mode, "NONE", "yml no serialPort: AUX2 NONE")
  r = read(yml({ ports = { { "AUX2", "LUA", 0 } } }))
  eq(r.ports.AUX1.mode, "NONE", "yml AUX1 left out: NONE")
  eq(r.ports.AUX2.mode, "LUA", "yml AUX1 left out: AUX2 read")
  r = read(yml({ ports = { { "AUX1", "GPS", 1 }, { "VCP", "CLI", 0 } } }))
  eq(r.ports.AUX2.mode, "NONE", "yml VCP only: AUX2 NONE")
  eq(r.ports.AUX1.mode, "GPS", "yml VCP: AUX1")
  -- a mode: key in another block after the serialPort block, at the same depths
  r = read(yml({ ports = STD_PORTS, extra = { "trainer: ", "   AUX1:", "      mode: SBUS_TRAINER", "      power: 0",
    "   mix: ", "      0:", "         mode: REPL" } }))
  eq(r.ports.AUX1.mode, "GPS", "yml: mode in another block ignored")
  eq(r.ports.AUX1.power, 1, "yml: power in another block ignored")
  -- a key at the ports' level inside serialPort that isn't a port
  r = read("serialPort: \r\n   AUX1:\r\n      mode: GPS\r\n   other: 3\r\n      mode: CLI\r\n   AUX2:\r\n      mode: LUA\r\n")
  eq(r.ports.AUX1.mode, "GPS", "yml: a deeper mode after a non-port key doesn't land on AUX1")
  eq(r.ports.AUX2.mode, "LUA", "yml: AUX2 after it")
  -- 2-space indentation, tabs, comments, quoted values, trailing spaces
  r = read("# radio settings\n" ..
    "timezone: '-5'   \n" ..
    "timezoneMinutes: \"-3\" # quarter hours\n" ..
    "adjustRTC: 1 # on\n" ..
    "serialPort:\n" ..
    "  AUX1:\n" ..
    "    mode: \"GPS\"\n" ..
    "    power: 1  # on\n" ..
    "  # AUX2: a comment\n" ..
    "\tAUX2:\n" ..
    "\t\tmode: LUA\n")
  eq(r.tz_text, "-5:45", "yml: quoted tz values, comments")
  eq(r.adjust_rtc, 1, "yml: comment after a value")
  eq(r.ports.AUX1.mode, "GPS", "yml: quoted mode, 2-space indent")
  eq(r.ports.AUX1.power, 1, "yml: power with a comment")
  eq(r.ports.AUX2.mode, "LUA", "yml: tab indentation")
  -- an empty mode keeps NONE
  r = read("serialPort: \n   AUX1:\n      mode: \n      power: 1\n")
  eq(r.ports.AUX1.mode, "NONE", "yml: empty mode stays NONE")
  -- the last line without a line end
  r = read("adjustRTC: 0\ntimezone: 3")
  eq(r.tz, 10800, "yml: last line without LF")
  -- a serialPort line with a value is not the block
  r = read("serialPort: 0\n   AUX1:\n      mode: GPS\n")
  eq(r.ports.AUX1.mode, "NONE", "yml: serialPort with a value is no block")
  -- the whole file indented: the first key's indentation is the top level
  r = read("  timezone: 2\n  serialPort:\n     AUX2:\n        mode: LUA\n  adjustRTC: 1\n")
  eq(r.tz, 7200, "yml indented: tz")
  eq(r.ports.AUX2.mode, "LUA", "yml indented: AUX2")
  eq(r.adjust_rtc, 1, "yml indented: after the block")
  -- a timezone key inside a block is not the top-level one
  r = read("timezone: 2\nfoo: \n   timezone: 7\n")
  eq(r.tz, 7200, "yml: nested timezone ignored")
  count("yml: serialPort")
end

do -- long lines skipped, the rest read; a huge file capped
  local long = "comment: " .. string.rep("x", 5000)
  local r = read(long .. "\r\ntimezone: 6\r\n" .. string.rep("y", 300) .. "\r\nadjustRTC: 1\r\n")
  eq(r.tz, 21600, "yml: a 5000-byte line skipped, the next read")
  eq(r.adjust_rtc, 1, "yml: a 300-byte line skipped, the next read")
  local filler = string.rep("pad: 0123456789012345678901234567890123456789\r\n", 6000) -- ~276 KB
  local r2, F = read("timezone: 3\r\n" .. filler .. "timezone: 9\r\nadjustRTC: 0\r\n")
  eq(r2.truncated, true, "yml huge: truncated")
  eq(r2.tz, 10800, "yml huge: what came before the cap counts")
  eq(r2.adjust_rtc, nil, "yml huge: what is past the cap isn't read")
  check(F.bytes_read <= ST.READ_CAP, "yml huge: at most READ_CAP bytes read (" .. F.bytes_read .. ")")
  eq(F.reads, ST.READ_CAP // ST.READ_CHUNK, "yml huge: READ_CAP / READ_CHUNK reads")
  -- a line longer than MAX_LINE is skipped even if it would parse (nothing longer is kept)
  r = read("timezone: 5" .. string.rep(" ", ST.MAX_LINE) .. "\nadjustRTC: 1\n")
  eq(r.tz_default, true, "yml: an over-long line isn't parsed")
  eq(r.adjust_rtc, 1, "yml: the line after it is")
  -- the cap holds when it isn't a multiple of the chunk size
  local cap = ST.READ_CAP
  ST.READ_CAP = 1000
  local _, F2 = read(filler)
  eq(F2.bytes_read, 1000, "yml: READ_CAP 1000: exactly 1000 bytes read")
  ST.READ_CAP = cap
  -- exactly a chunk boundary inside a line
  local pre = string.rep("a", ST.READ_CHUNK - 5)
  r = read("k: " .. pre .. "\ntimezone: -2\n")
  eq(r.tz, -7200, "yml: a line across a chunk boundary")
  count("yml: caps")
end

do -- unreadable, empty
  local F = C.new_fs({})
  local r = ST.read_settings(F.fs)
  eq(r.ok, false, "yml missing: not ok")
  check(has(r.why, "No such file"), "yml missing: why")
  eq(F.open_handles, 0, "yml missing: nothing open")
  r = read("")
  eq(r.ok, true, "yml empty: ok")
  eq(r.tz_default, true, "yml empty: default tz")
  eq(r.ports.AUX2.mode, "NONE", "yml empty: ports NONE")
  r = read(yml({ tz = 1 }), "/RADIO/other.yml")
  eq(r.ok, false, "yml: the path is used")
  count("yml: unreadable")
end

do -- warnings for the Test page
  local w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = STD_PORTS })))
  eq(#w, 0, "warnings: none when all is set")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 0, ports = STD_PORTS })))
  eq(w[1], T.adjust_off, "warnings: Adjust RTC off")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "TELEMETRY_IN", 1 } } })))
  eq(w[1], "No port is set to GPS (AUX1: TELEMETRY_IN, AUX2: NONE; SYS > Hardware > Serial port): EdgeTX doesn't " ..
    "read the ESP32's time.", "warnings: no GPS port, the modes said")
  w = ST.settings_warnings(read(yml({ tz = 1 })))
  eq(w[1], "No port is set to GPS (AUX1: NONE, AUX2: NONE; SYS > Hardware > Serial port): EdgeTX doesn't " ..
    "read the ESP32's time.", "warnings: no port set")
  eq(#w, 1, "warnings: adjustRTC absent is no warning")
  -- the GPS port is whichever port is GPS: no false alarm when it is AUX2 and LUA is on AUX1
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "LUA", 0 }, { "AUX2", "GPS", 1 } } })))
  eq(#w, 0, "warnings: GPS on AUX2, LUA on AUX1: none")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX2", "GPS", 0 } } })))
  eq(#w, 0, "warnings: GPS only, on AUX2: none")
  -- LUA only: the LUA-only route (tsync.lua sets the clock): no GPS port asked; its own needs said
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "NONE", 0 }, { "AUX2", "LUA", 0 } } })))
  eq(table.concat(w, "|"), string.format(T.no_gf, "none found"), "warnings: LUA only: the Global Function")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 0, ports = { { "AUX2", "LUA", 0 } }, extra = GF_OK })), nil, false)
  eq(table.concat(w, "|"), T.adjust_off_link .. "|" .. T.no_sensor_warn, "warnings: LUA only: Adjust RTC, the sensor")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX2", "LUA", 0 } }, extra = GF_OK })), nil, 3)
  eq(#w, 0, "warnings: LUA only, all set: none")
  w = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX2", "LUA", 0 } }, extra = GF_OK })))
  eq(#w, 0, "warnings: LUA only, the sensor unknown: no warning")
  -- a radio with GPS mode, a LUA port, no GPS port: one connector on the GPS port route, most likely (the
  -- TX16S MK3's recommended install): it leads; the Global Function and the sensor are notes, not warnings
  local n, lead
  local Y = read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "LUA", 1 }, { "AUX2", "NONE", 0 } } }))
  w, n, lead = ST.settings_warnings(Y, nil, false, true)
  eq(#w, 0, "warnings: GPS mode, LUA port: no warning")
  eq(table.concat(n, "|"), T.lua_only_needs .. "|" .. string.format(T.no_gf, "none found") .. "|" .. T.no_sensor_warn,
    "warnings: GPS mode, LUA port: the LUA-only route's needs as notes")
  eq(table.concat(lead, "|"), string.format(T.one_connector, "AUX1"), "warnings: GPS mode, LUA port: the GPS route leads")
  w, n, lead = ST.settings_warnings(read(yml({ tz = 1, adj = 0, ports = { { "AUX1", "LUA", 1 } } })), nil, false, true)
  eq(table.concat(w, "|"), T.adjust_off_any, "warnings: GPS mode, LUA port, Adjust RTC off: still a warning")
  eq(#n, 3, "warnings: GPS mode, LUA port, Adjust RTC off: the notes")
  w, n, lead = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "LUA", 1 } }, extra = GF_OK })), nil, 3, true)
  check(#w == 0 and #n == 0 and lead[1] == string.format(T.one_connector, "AUX1"), "warnings: GPS mode, all set: the lead only")
  -- without GPS mode: the LUA-only route is the only one: errors, no lead
  w, n, lead = ST.settings_warnings(Y, nil, false, false)
  eq(table.concat(w, "|"), string.format(T.no_gf, "none found") .. "|" .. T.no_sensor_warn, "warnings: no GPS mode: errors")
  check(#n == 0 and #lead == 0, "warnings: no GPS mode: no notes, no lead")
  -- a GPS port saved: no route question, GPS mode or not
  w, n, lead = ST.settings_warnings(read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "GPS", 1 } } })), nil, false, true)
  check(#w == 0 and #n == 0 and #lead == 0, "warnings: GPS mode, GPS port: nothing")
  w = ST.settings_warnings({ ok = false, why = "gone" })
  check(has(w[1], "Can't read /RADIO/radio.yml (gone)"), "warnings: unreadable")
  w = ST.settings_warnings(nil)
  check(has(w[1], "not read"), "warnings: not read")
  count("yml: warnings")
end

-- ---------------------------------------------------------------------------------------------
-- 2. clocks

local function secs(y, mo, d, h, mi, s) return ST.days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s end

do -- days_from_civil against link.lua's civil(), every 13 days 1970..2037 (32-bit safe)
  local bad = 0
  for day = 0, 24836, 13 do
    local y, m, d = L.civil(day * 86400)
    if ST.days_from_civil(y, m, d) ~= day then bad = bad + 1 end
  end
  eq(bad, 0, "days_from_civil = civil^-1, 1970..2037")
  eq(ST.days_from_civil(1970, 1, 1), 0, "epoch")
  eq(ST.days_from_civil(2000, 3, 1), 11017, "2000-03-01")
  eq(ST.days_from_civil(2024, 2, 29), 19782, "2024-02-29")
  eq(secs(2038, 1, 19, 3, 14, 7), 2147483647, "2038 limit fits")
  eq(math.type(secs(2025, 12, 6, 5, 46, 40)), "integer", "integer maths")
  eq(secs(2025, 12, 6, 5, 46, 40), 1765000000, "fixture utc")
  count("clock: civil")
end

do -- radio_local_secs: getRtcTime when present, else getDateTime; the same result
  local t = secs(2026, 1, 1, 0, 0, 10)
  local function dt()
    local y, mo, d, h, mi, s = L.civil(t)
    return { year = y, mon = mo, day = d, hour = h, min = mi, sec = s }
  end
  eq(ST.radio_local_secs({ rtc = function() return t end, dt = dt }), t, "getRtcTime used")
  eq(ST.radio_local_secs({ dt = dt }), t, "getDateTime fallback")
  eq(ST.radio_local_secs({ rtc = function() return nil end, dt = dt }), t, "getRtcTime nil: fallback")
  local used = false
  ST.radio_local_secs({ rtc = function() return t end, dt = function() used = true return dt() end })
  eq(used, false, "getDateTime not called when getRtcTime works")
  -- the day/month/year wrap: radio local 00:00:10 on Jan 1 at +1:00 vs ESP32 UTC Dec 31 23:00:10
  local esp = secs(2025, 12, 31, 23, 0, 10)
  for _, api in ipairs({ { rtc = function() return t end, dt = dt }, { dt = dt } }) do
    local c = ST.compare(ST.radio_local_secs(api), 3600, esp)
    eq(c.delta, 0, "wrap: delta 0")
    eq(L.fmt_utc(c.radio_utc), "2025-12-31 23:00:10", "wrap: radio UTC")
  end
  -- negative time zone: radio local 18:15:10 at -5:45 = 00:00:10 UTC next day
  local c = ST.compare(secs(2026, 2, 28, 18, 15, 10), -20700, secs(2026, 3, 1, 0, 0, 7))
  eq(c.delta, 3, "-5:45: delta +3")
  -- leap day
  c = ST.compare(secs(2024, 3, 1, 0, 30, 0), 3600, secs(2024, 2, 29, 23, 30, 0))
  eq(c.delta, 0, "leap day wrap")
  -- unknown time zone: no delta
  c = ST.compare(t, nil, esp)
  eq(c.delta, nil, "unknown tz: no delta")
  eq(c.radio_utc, nil, "unknown tz: no radio UTC")
  count("clock: compare")
end

do -- formatting, verdict
  local F = {
    { 0, "0 s" }, { 3, "+3 s" }, { -1, "-1 s" }, { 59, "+59 s" }, { 60, "+1 min 00 s" }, { -65, "-1 min 05 s" },
    { 3599, "+59 min 59 s" }, { 3600, "+1 h 00 min 00 s" }, { -3725, "-1 h 02 min 05 s" },
    { 86399, "+23 h 59 min 59 s" }, { 86400, "+1 d 00 h 00 min 00 s" }, { -183610, "-2 d 03 h 00 min 10 s" },
  }
  for _, f in ipairs(F) do eq(ST.fmt_delta(f[1]), f[2], "fmt_delta " .. f[1]) end
  for _, v in ipairs({ { 20, "fine" }, { 21, "corrects" }, { -20, "fine" }, { -21, "corrects" }, { 0, "fine" } }) do
    eq(ST.verdict(v[1]), v[2], "verdict " .. v[1])
  end
  eq(ST.tz_text(-20700), "-5:45", "tz_text -5:45")
  eq(ST.tz_text(0), "+0:00", "tz_text 0")
  eq(ST.tz_text(50400), "+14:00", "tz_text +14")
  -- the block
  local yml1 = { ok = true, tz = 3600 }
  local lines = ST.delta_lines(ST.compare(1765003600 + 3, 3600, 1765000000), yml1)
  eq(lines[1], "Radio clock (local): 2025-12-06 06:46:43", "block: local")
  eq(lines[2], "Radio clock in UTC: 2025-12-06 05:46:43 (Time zone +1:00)", "block: radio UTC")
  eq(lines[3], "ESP32 clock (UTC):  2025-12-06 05:46:40", "block: ESP32")
  eq(lines[4], "Difference: +3 s (radio minus ESP32, +/-2 s)", "block: delta with its error")
  eq(lines[5], T.fine, "block: verdict fine")
  lines = ST.delta_lines(ST.compare(1765003600 - 125, 3600, 1765000000), { ok = true, tz = 3600, tz_default = false })
  eq(lines[5], ST.say("corrects", nil), "block: verdict corrects (no ports known: 'the GPS port')")
  eq(lines[5], "EdgeTX corrects this at its next once-a-minute check once the GPS stream on the GPS port sends a " ..
    "valid time (Adjust RTC on).", "block: verdict corrects, spelled out")
  lines = ST.delta_lines(ST.compare(1765003600 - 125, 3600, 1765000000), read(yml({ tz = 1, ports = { { "AUX2", "GPS", 1 } } })))
  eq(lines[5], ST.say("corrects", "AUX2"), "block: verdict corrects names the GPS port")
  check(has(lines[5], "the GPS stream on AUX2"), "block: ... AUX2")
  lines = ST.delta_lines(ST.compare(1765000000, 0, 1765000000), { ok = true, tz = 0, tz_default = true })
  eq(lines[2], "Radio clock in UTC: 2025-12-06 05:46:40 (Time zone +0:00, EdgeTX's default)", "block: default tz said")
  lines = ST.delta_lines(ST.compare(1765003600, nil, 1765000000), { ok = false })
  eq(#lines, 3, "block unknown tz: 3 lines")
  eq(lines[2], "ESP32 clock (UTC):  2025-12-06 05:46:40", "block unknown tz: both clocks")
  eq(lines[3], "Time zone unknown (radio.yml unreadable): the difference between them should be your Time zone setting.",
    "block unknown tz: what to compare")
  lines = ST.delta_lines(ST.compare(1765003600, nil, 1765000000), { ok = true })
  check(has(lines[3], "out of range"), "block: tz out of range said")
  eq(#ST.delta_lines(nil), 0, "block: nothing without a reading")
  count("clock: format")
end

-- ---------------------------------------------------------------------------------------------
-- 3. the phase from DIAG/STATUS

local function D(o)
  local d = { ok = "1", win = "3", res = "RUN", att = "1", max = "2", cand = "0", ncand = "0", prio = "0", rssi = "0",
    ssid = "", fail = "-", why = "-", code = "0" }
  for k, v in pairs(o or {}) do d[k] = v end
  return d
end
local function S(state, o)
  local s = { ok = "1", synced = "0", utc = "0", last = "0", state = state }
  for k, v in pairs(o or {}) do s[k] = v end
  return s
end
local function derive(diag, status, extra)
  local t = { diag = diag, status = status, base = 2, running = false }
  for k, v in pairs(extra or {}) do t[k] = v end
  return ST.derive(t)
end

do
  local p = derive(D({ win = "2", cand = "1", ncand = "1", ssid = "x" }), S("IDLE"))
  eq(p.key, "starting", "phase: an older window ignored")
  p = derive(D({ win = "2", res = "OK" }), S("DONE"))
  eq(p.key, "starting", "phase: an older window's OK ignored")
  eq(p.final, nil, "phase: not final")
  p = derive(D({ win = "1", res = "FAIL", fail = "NONE" }), S("GAVEUP"))
  eq(p.key, "starting", "phase: an older FAIL ignored")
  p = derive(D({ win = "2", res = "RUN" }), S("CONNECT"), { running = true })
  eq(p.key, "scanning", "phase: SYNC RUNNING follows the window == baseline")
  p = derive(D({ win = "2", res = "OK", ssid = "home" }), S("DONE"), { running = true })
  eq(p.key, "synced", "phase: RUNNING: its OK counts")
  p = derive(nil, S("IDLE"))
  eq(p.key, "starting", "phase: no DIAG yet")
  p = derive(nil, nil, { blind = true })
  eq(p.key, "scanning", "phase: timeouts right after SYNC = scanning")
  eq(p.lines[1], T.blind, "phase: blind text")
  p = derive(D(), S("CONNECT"))
  eq(p.key, "scanning", "phase: CONNECT and ncand 0 = scanning")
  eq(p.lines[1], T.scanning, "phase: scanning text")
  p = derive(D({ cand = "2", ncand = "3", prio = "4", rssi = "-67", ssid = "Caf\xC3\xA9" }), S("CONNECT"))
  eq(p.key, "joining", "phase: joining")
  eq(p.lines[1], "Joining \"Caf??\" (#4 in the try order, -67 dBm): network 2 of 3 heard.", "phase: joining text")
  p = derive(D({ cand = "1", ncand = "1", prio = "1", rssi = "-50", ssid = "home" }), S("NTP"))
  eq(p.key, "ntp", "phase: NTP")
  eq(p.lines[1], "Joined \"home\": waiting for NTP...", "phase: ntp text")
  p = derive(D({ cand = "1", ncand = "1", ssid = "home" }), S("CONNECT"), { blind = true })
  eq(p.key, "scanning", "phase: a timeout during the attempt = the scan")
  p = derive(D({ att = "1", fail = "JOIN", why = "PASS", ssid = "home" }), S("IDLE"))
  eq(p.key, "retry", "phase: attempt failed, waiting")
  eq(p.lines[1], "Attempt 1 failed: \"home\" refused the login: wrong password? Add it again with the right one (Networks).",
    "phase: retry reason")
  eq(p.lines[2], "Next attempt in about 30 s (2 of 2).", "phase: next attempt")
  -- a late retry's window (max 1; SYNC joined it: RUNNING), or the last attempt: never "2 of 1"
  eq(derive(D({ win = "2", att = "1", max = "1", fail = "JOIN", why = "PASS", ssid = "home" }), S("IDLE"), { running = true }),
    nil, "phase: no attempt left after a late retry's: keep the phase")
  eq(derive(D({ att = "2", fail = "NONE" }), S("IDLE")), nil, "phase: no attempt left after the last: keep the phase")
  p = derive(D({ win = "2", res = "FAIL", att = "1", max = "1", fail = "NONE" }), S("GAVEUP"), { running = true })
  eq(p.final, "fail", "phase: a late retry's FAIL is final")
  p = derive(D({ att = "0" }), S("IDLE"))
  eq(p.key, "due", "phase: IDLE, no attempt yet")
  p = derive(D({ att = "1", fail = "-" }), S("IDLE"))
  eq(p.key, "due", "phase: IDLE after an attempt without a failure")
  for _, stale in ipairs({ "DONE", "GAVEUP", "NONETS" }) do
    eq(derive(D(), S(stale)), nil, "phase: RUN but STATUS " .. stale .. " (one reading older): keep the phase")
  end
  eq(derive(D(), nil).key, "starting", "phase: RUN, no STATUS since SYNC")
  eq(derive(nil, S("CONNECT")).lines[1], T.joining_old, "phase: no DIAG of the window yet, STATUS CONNECT")
  eq(derive(D({ win = "1" }), S("NTP")).lines[1], T.ntp_old, "phase: no DIAG of the window yet, STATUS NTP")
  p = derive(D({ res = "OK", cand = "1", ncand = "1", ssid = "home" }), S("DONE"))
  eq(p.key, "synced", "phase: OK")
  eq(p.final, "ok", "phase: OK is final")
  eq(p.lines[1], "Synced: NTP set the ESP32's clock (via \"home\").", "phase: synced text")
  p = derive(D({ res = "FAIL", att = "2", fail = "NONE" }), S("GAVEUP"))
  eq(p.final, "fail", "phase: FAIL is final")
  eq(p.lines[1], "Sync failed: " .. T.NONE, "phase: failed text")
  count("phase: derive")
end

do -- every fail/why
  local R = {
    { "RADIO", "-", T.RADIO }, { "NONE", "-", T.NONE },
    { "JOIN", "PASS", "\"home\" refused the login: wrong password? Add it again with the right one (Networks)." },
    { "JOIN", "NOAP", "\"home\" disappeared during the join." },
    { "JOIN", "PASS", "\"home\" didn't finish the login in time: weak signal, or a wrong password? Move closer; if it " ..
      "repeats, add it again with the right password (Networks).", 15 },
    { "JOIN", "PASS", "\"home\" didn't finish the login in time: weak signal, or a wrong password? Move closer; if it " ..
      "repeats, add it again with the right password (Networks).", 204 },
    { "JOIN", "PASS", "\"home\" refused the login: wrong password? Add it again with the right one (Networks).", 202 },
    { "JOIN", "TIMEOUT", "\"home\" didn't answer in time: weak signal?" },
    { "JOIN", "OTHER", "joining \"home\" failed (Wi-Fi driver reason 203)." },
    { "JOIN", "-", "joining \"home\" failed (Wi-Fi driver reason 203)." },
    { "NTP", "-", "joined \"home\", but no NTP server answered: no internet there, or NTP (UDP 123) blocked." },
    { "WINDOW", "-", "the sync window's time ran out." },
    { "-", "-", T.unknown_fail },
  }
  for _, r in ipairs(R) do
    local code = tostring(r[4] or 203)
    eq(ST.reason(r[1], r[2], "home", code), r[3], "reason " .. r[1] .. "/" .. r[2] .. " " .. code)
    local p = derive(D({ res = "FAIL", fail = r[1], why = r[2], ssid = "home", code = code }), S("GAVEUP"))
    eq(p.lines[1], "Sync failed: " .. r[3], "failed text " .. r[1] .. "/" .. r[2])
  end
  check(has(T.RADIO, "power-cycle the radio"), "RADIO advice")
  check(has(T.NONE, "2.4 GHz") and has(T.NONE, "hidden networks are never joined"), "NONE advice")
  count("phase: reasons")
end

do -- old firmware: STATUS only
  local function old(status, extra)
    local t = { status = status, old = true, last0 = 100 }
    for k, v in pairs(extra or {}) do t[k] = v end
    return ST.derive(t)
  end
  eq(old(S("IDLE")).key, "due", "old: IDLE")
  eq(old(S("CONNECT")).key, "joining", "old: CONNECT")
  eq(old(S("CONNECT")).lines[1], T.joining_old, "old: CONNECT text")
  eq(old(S("NTP")).lines[1], T.ntp_old, "old: NTP")
  eq(old(S("DONE", { last = "100" })).key, "starting", "old: DONE before anything happened")
  eq(old(S("DONE", { last = "200" })).key, "synced", "old: DONE with a newer last sync")
  eq(old(S("DONE", { last = "100" }), { seen = true }).final, "ok", "old: DONE after an attempt")
  eq(old(S("GAVEUP")).key, "starting", "old: GAVEUP before anything happened")
  local g = old(S("GAVEUP"), { seen = true })
  eq(g.final, "fail", "old: GAVEUP after an attempt")
  eq(g.lines[1], T.failed_old, "old: GAVEUP text says to update")
  eq(old(S("NONETS")).lines[1], T.nonets, "old: NONETS")
  eq(old(nil, { blind = true }).key, "scanning", "old: timeouts = scanning")
  count("phase: old firmware")
end

-- ---------------------------------------------------------------------------------------------
-- 4. the Test run against a scripted ESP32 and a client model (1 s timeout, 3 sends)

-- E: the ESP32's state. E.at = { {dt, function(E)} ... } applied dt ticks after SYNC;
-- E.blind = { {from, to} ... } ticks after SYNC when it doesn't answer (the scan).
local function new_esp(o)
  local E = { win = 2, res = "OK", att = 1, max = 2, cand = 1, ncand = 1, prio = 1, rssi = -61, ssid = "home",
    fail = "-", why = "-", code = 0, state = "DONE", synced = "1", last = 0, at = {}, blind = {}, log = {},
    online = true, nodiag = false, sync_reply = { "OK", "STARTED" } }
  for k, v in pairs(o or {}) do E[k] = v end
  return E
end

local function world(o)
  o = o or {}
  local Wd = { now = 10000, pending = nil, sends = 0, max_inflight = 0, errors = {} }
  local E = new_esp(o.esp)
  Wd.E = E
  Wd.utc0 = o.utc0 or 1765000000
  Wd.radio0 = o.radio0 or (Wd.utc0 + 3600) -- local, +1:00
  Wd.adj = 0
  local t0 = Wd.now
  function Wd.esp_utc() return Wd.utc0 + (Wd.now - t0) // 100 end
  function Wd.radio_local() return Wd.radio0 + (Wd.now - t0) // 100 + Wd.adj end
  local function blind()
    if not E.sync_at then return false end
    local dt = Wd.now - E.sync_at
    for _, b in ipairs(E.blind) do if dt >= b[1] and dt < b[2] then return true end end
    return false
  end
  local function apply()
    if not E.sync_at then return end
    while E.at[1] and Wd.now - E.sync_at >= E.at[1][1] do
      table.remove(E.at, 1)[2](E)
    end
  end
  local function answer(cmd)
    if not E.online or blind() then return nil end
    E.log[#E.log + 1] = cmd
    if E.force and E.force[cmd] then return E.force[cmd] end
    if cmd == "HELLO" then return { ok = "1", proto = "1", fw = "1.0.0", board = "XIAO", maxnets = "5" } end
    if cmd == "DIAG" then
      if E.nodiag then return { ok = "0", err = "UNKNOWN" } end
      return { ok = "1", win = tostring(E.win), res = E.res, att = tostring(E.att), max = tostring(E.max),
        cand = tostring(E.cand), ncand = tostring(E.ncand), prio = tostring(E.prio), rssi = tostring(E.rssi),
        ssid = E.ssid, fail = E.fail, why = E.why, code = tostring(E.code) }
    end
    if cmd == "STATUS" then
      local synced = E.synced
      return { ok = "1", synced = synced, utc = synced == "1" and tostring(Wd.esp_utc()) or "0",
        last = tostring(E.last), state = E.state }
    end
    if cmd == "TIME" then
      if E.notime then return { ok = "0", err = "UNKNOWN" } end
      return { ok = "1", utc = E.synced == "1" and tostring(Wd.esp_utc()) or "0", age = "0" }
    end
    if cmd == "SYNC" then
      local r = E.sync_reply
      if r[1] == "ER" then return { ok = "0", err = r[2] } end
      if r[2] == "STARTED" then
        E.win, E.res, E.att, E.cand, E.ncand, E.prio, E.rssi, E.ssid, E.fail, E.why, E.code =
          E.win + 1, "RUN", 0, 0, 0, 0, 0, "", "-", "-", 0
        E.state = "IDLE"
      end
      E.sync_at = Wd.now
      return { ok = "1", result = r[2] }
    end
    return { ok = "0", err = "UNKNOWN" }
  end
  Wd.send = function(cmd, fields, cb)
    if Wd.pending then Wd.errors[#Wd.errors + 1] = "two requests in flight" end
    Wd.sends = Wd.sends + 1
    Wd.pending = { cmd = cmd, cb = cb, t = Wd.now, tries = 0 }
    return true
  end
  Wd.idle = function() return Wd.pending == nil end
  function Wd.tick(n)
    for _ = 1, n or 1 do
      C.mem_guard()
      Wd.now = Wd.now + 5
      apply()
      local p = Wd.pending
      if p then
        -- the client: a send at t, t+100, t+200; the reply 5 ticks after a send that got one
        local k = (Wd.now - p.t - 5) // 100
        if (Wd.now - p.t - 5) % 100 == 0 and k >= 0 and k <= 2 then
          local res = answer(p.cmd)
          if res then Wd.pending = nil p.cb(res) end
        elseif Wd.now - p.t >= 300 then
          Wd.pending = nil
          p.cb({ ok = "0", err = "TIMEOUT" })
        end
      end
      if Wd.test then Wd.test.step(Wd.now) end
    end
  end
  function Wd.start(settings, hello, extra)
    local o = { send = Wd.send, idle = Wd.idle, time = function() return Wd.now end,
      clock = Wd.radio_local, settings = settings or { ok = true, tz = 3600, tz_text = "+1:00", adjust_rtc = 1,
      ports = { AUX1 = { mode = "GPS", power = 1 }, AUX2 = { mode = "LUA", power = 0 } } }, hello = hello }
    for k, v in pairs(extra or {}) do o[k] = v end
    Wd.test = ST.new_test(o)
    return Wd.test
  end
  function Wd.run_until(pred, max)
    for _ = 1, max or 60000 do
      if pred() then return true end
      Wd.tick(1)
    end
    return pred()
  end
  function Wd.sent(cmd)
    local n = 0
    for _, c in ipairs(E.log) do if c == cmd then n = n + 1 end end
    return n
  end
  return Wd
end

-- a typical success: scan (blind 0-3.5 s), join, NTP, OK
local function success_script(E)
  E.blind = { { 50, 400 } }
  E.at = {
    { 0, function(e) e.state = "CONNECT" end },
    { 400, function(e) e.att, e.cand, e.ncand, e.prio, e.rssi, e.ssid = 1, 1, 2, 1, -58, "home" end },
    { 700, function(e) e.state = "NTP" end },
    { 1000, function(e) e.state, e.res, e.synced, e.last = "DONE", "OK", "1", 1765000010 end },
  }
end

do -- success: phases in order, the clock block, |delta| <= 20: fine and the hint
  local Wd = world({ esp = { synced = "0", state = "DONE", win = 1, res = "FAIL", fail = "NONE" } })
  success_script(Wd.E)
  local t = Wd.start()
  local seen = {}
  local texts = {}
  Wd.run_until(function()
    seen[t.phase.key] = true
    texts[#texts + 1] = t.text("phase")
    return not t.busy()
  end)
  for _, k in ipairs({ "hello", "sync", "scanning", "joining", "ntp", "synced" }) do check(seen[k], "success: phase " .. k .. " seen") end
  eq(seen.failed, nil, "success: the old window's FAIL never shown")
  local joined
  for _, s in ipairs(texts) do if has(s, "Joining \"home\" (#1 in the try order, -58 dBm): network 1 of 2 heard.") then joined = true end end
  check(joined, "success: joining text")
  local blindseen
  for _, s in ipairs(texts) do if s == T.blind then blindseen = true end end
  check(blindseen, "success: the scan's silence explained")
  eq(Wd.sent("HELLO"), 1, "success: HELLO first")
  eq(Wd.sent("SYNC"), 1, "success: one SYNC")
  check(Wd.sent("DIAG") >= 3 and Wd.sent("STATUS") >= 3, "success: DIAG and STATUS polled")
  eq(#Wd.errors, 0, "success: never two requests in flight")
  eq(t.outcome, "ok", "success: outcome")
  local clock = t.text("clock")
  check(has(clock, "Difference: 0 s (radio minus ESP32, +/-2 s)"), "success: delta 0 (" .. clock .. ")")
  check(has(clock, T.fine), "success: verdict fine")
  eq(t.text("gps"), ST.say("prove_hint", "AUX1"), "success: the hint how to prove the GPS port")
  check(has(t.text("gps"), "To prove the AUX1 wire:"), "success: ... names AUX1")
  eq(t.text("warn"), "", "success: no settings warnings")
  check(not has(clock, T.before_sync), "success: the reading is from after the sync")
  count("run: success")
end

do -- already synced at the start: the delta shows before the sync is done
  local Wd = world({ radio0 = 1765000000 + 3600 + 5 })
  success_script(Wd.E)
  local t = Wd.start(nil, true)
  Wd.run_until(function() return t.state == "poll" end)
  eq(Wd.sent("HELLO"), 0, "known HELLO: not asked again")
  local c = t.text("clock")
  check(has(c, "Difference: +5 s") and has(c, T.before_sync), "pre-sync delta shown (" .. c .. ")")
  Wd.run_until(function() return not t.busy() end)
  check(not has(t.text("clock"), T.before_sync), "pre-sync note gone after the sync")
  count("run: early delta")
end

do -- JOIN/PASS failure on both attempts, with the retry wait between
  local Wd = world({ esp = { synced = "0" } })
  Wd.E.blind = { { 50, 400 }, { 3500, 3800 } }
  Wd.E.at = {
    { 0, function(e) e.state = "CONNECT" end },
    { 400, function(e) e.att, e.cand, e.ncand, e.prio, e.rssi, e.ssid = 1, 1, 1, 2, -70, "home" end },
    { 1400, function(e) e.state, e.fail, e.why, e.code = "IDLE", "JOIN", "PASS", 15 end },
    { 3450, function(e) e.state, e.att, e.cand, e.ncand = "CONNECT", 2, 0, 0 end },
    { 3800, function(e) e.cand, e.ncand = 1, 1 end },
    { 4800, function(e) e.state, e.res = "GAVEUP", "FAIL" end },
  }
  local t = Wd.start()
  local retry
  Wd.run_until(function()
    if t.phase.key == "retry" then retry = t.text("phase") end
    return not t.busy()
  end)
  check(retry and has(retry, "Attempt 1 failed: \"home\" didn't finish the login in time: weak signal, or a wrong password?") and
    has(retry, "Next attempt in about 30 s (2 of 2)."), "join/pass: retry wait shown (" .. tostring(retry) .. ")")
  eq(t.outcome, "fail", "join/pass: outcome")
  eq(t.text("phase"), "Sync failed: \"home\" didn't finish the login in time: weak signal, or a wrong password? Move " ..
    "closer; if it repeats, add it again with the right password (Networks).", "join/pass (reason 15): final text")
  eq(t.text("gps"), T.no_esp_time, "join/pass: no ESP32 time to compare")
  eq(#Wd.errors, 0, "join/pass: one request at a time")
  count("run: join/pass")
end

do -- timeouts during the scan are tolerated; 15 s of them in a row: the ESP32 stopped answering
  local Wd = world()
  Wd.E.blind = { { 50, 1300 } } -- 12.5 s of silence: tolerated
  Wd.E.at = { { 0, function(e) e.state = "CONNECT" end },
    { 1300, function(e) e.state, e.res, e.last = "DONE", "OK", 9 end } }
  local t = Wd.start()
  Wd.run_until(function() return not t.busy() end)
  eq(t.outcome, "ok", "silence 12.5 s: tolerated")
  local W2 = world()
  W2.E.blind = { { 50, 100000 } }
  W2.E.at = { { 0, function(e) e.state = "CONNECT" end } }
  local t2 = W2.start()
  local start
  W2.run_until(function() if t2.state == "poll" and not start then start = W2.now end return not t2.busy() end)
  eq(t2.text("phase"), T.stopped, "silence: stopped answering")
  local took = W2.now - W2.E.sync_at
  check(took >= 1500 and took <= 2200, "silence: gave up after about 15-18 s (" .. took .. " ticks)")
  -- no answer to HELLO at all
  local W3 = world({ esp = { online = false } })
  local t3 = W3.start()
  W3.run_until(function() return not t3.busy() end)
  eq(t3.text("phase"), T.noanswer, "no HELLO answer: what to check")
  -- a garbled reply among the timeouts
  local W4 = world({ esp = { force = { HELLO = { ok = "0", err = "BADREPLY" } } } })
  local t4 = W4.start()
  W4.run_until(function() return not t4.busy() end)
  eq(t4.text("phase"), T.garbled, "garbled HELLO: said")
  count("run: timeouts")
end

do -- 190 s overall: stop waiting
  local Wd = world()
  Wd.E.at = { { 0, function(e) e.state = "CONNECT" end } }
  local t = Wd.start()
  Wd.run_until(function() return not t.busy() end)
  eq(t.phase.key, "too_long", "190 s: gave up")
  check(has(t.text("phase"), T.too_long), "190 s: text")
  local took = Wd.now - Wd.E.sync_at
  check(took >= 19000 and took <= 19500, "190 s: after about 190 s (" .. took .. ")")
  count("run: give-up")
end

do -- SYNC answers: RUNNING, NONETS, BUSY, PORTAL; DIAG unknown (old firmware); STATUS refused
  local Wd = world({ esp = { win = 4, res = "RUN", state = "CONNECT", sync_reply = { "OK", "RUNNING" } } })
  Wd.E.at = { { 300, function(e) e.res, e.state, e.last = "OK", "DONE", 5 end } }
  local t = Wd.start()
  Wd.run_until(function() return not t.busy() end)
  eq(t.outcome, "ok", "RUNNING: the running window followed to its end")
  for _, c in ipairs({ { "NONETS", T.nonets }, { "BUSY", T.busy }, { "PORTAL", T.portal }, { "WAIT", "The ESP32 answered error WAIT." } }) do
    local W2 = world({ esp = { sync_reply = { "ER", c[1] } } })
    local t2 = W2.start()
    W2.run_until(function() return not t2.busy() end)
    eq(t2.text("phase"), c[2], "SYNC ER " .. c[1])
    eq(W2.sent("DIAG"), 1, "SYNC ER " .. c[1] .. ": no polling")
  end
  -- old firmware
  local W3 = world({ esp = { nodiag = true, synced = "0", last = 0 } })
  W3.E.at = { { 0, function(e) e.state = "CONNECT" end }, { 600, function(e) e.state = "NTP" end },
    { 900, function(e) e.state, e.synced, e.last = "DONE", "1", 77 end } }
  local t3 = W3.start()
  local ph = {}
  W3.run_until(function() ph[t3.phase.key] = true return not t3.busy() end)
  eq(t3.outcome, "ok", "old fw: synced from STATUS")
  check(ph.joining and ph.ntp, "old fw: STATUS phases")
  check(has(t3.text("phase"), T.old_fw), "old fw: says so")
  eq(W3.sent("DIAG"), 1, "old fw: DIAG asked once only")
  check(has(t3.text("clock"), "Difference: 0 s"), "old fw: delta after the sync")
  local W4 = world({ esp = { nodiag = true, synced = "0" } })
  W4.E.at = { { 0, function(e) e.state = "CONNECT" end }, { 900, function(e) e.state = "GAVEUP" end } }
  local t4 = W4.start()
  W4.run_until(function() return not t4.busy() end)
  check(has(t4.text("phase"), T.failed_old), "old fw: failure says update for details")
  -- PORTAL at HELLO, ER at the baseline
  local W5 = world({ esp = { force = { HELLO = { ok = "0", err = "PORTAL" } } } })
  local t5 = W5.start()
  W5.run_until(function() return not t5.busy() end)
  eq(t5.text("phase"), T.portal, "PORTAL at HELLO")
  local W6 = world({ esp = { force = { DIAG = { ok = "0", err = "ARGS" } } } })
  local t6 = W6.start()
  W6.run_until(function() return not t6.busy() end)
  eq(t6.text("phase"), "The ESP32 answered error ARGS.", "ER at DIAG baseline")
  local W7 = world({ esp = { force = { STATUS = { ok = "0", err = "ARGS" } } } })
  local t7 = W7.start()
  W7.run_until(function() return not t7.busy() end)
  eq(t7.text("phase"), "The ESP32 answered error ARGS.", "ER at STATUS baseline")
  local W8 = world({ esp = { force = { HELLO = { ok = "0", err = "VERSION" } } } })
  local t8 = W8.start()
  W8.run_until(function() return not t8.busy() end)
  eq(t8.text("phase"), "The ESP32 answered error VERSION.", "ER at HELLO")
  count("run: answers")
end

do -- a poll refused mid-run: noted, the run goes on
  local Wd = world()
  success_script(Wd.E)
  local t = Wd.start()
  Wd.run_until(function() return t.state == "poll" end)
  Wd.E.force = { DIAG = { ok = "0", err = "RATE" } }
  Wd.tick(250)
  check(has(t.text("phase"), "The ESP32 answered error RATE."), "poll ER: noted")
  Wd.E.force = nil
  Wd.run_until(function() return not t.busy() end)
  eq(t.outcome, "ok", "poll ER: the run went on")
  count("run: answers")
end

do -- the AUX1 watch: |delta| > 20, EdgeTX corrects after ~70 s
  local Wd = world({ radio0 = 1765000000 + 3600 + 125 })
  success_script(Wd.E)
  local t = Wd.start()
  Wd.run_until(function() return t.state == "watch" end)
  check(has(t.text("clock"), "Difference: +2 min 05 s"), "watch: delta before (" .. t.text("clock") .. ")")
  check(has(t.text("clock"), ST.say("corrects", "AUX1")), "watch: verdict corrects")
  check(has(t.text("gps"), "Watching for EdgeTX to correct its clock from AUX1..."), "watch: watching")
  local w0 = Wd.now
  Wd.run_until(function() return Wd.now - w0 >= 7000 end)
  local secs_shown = tonumber(string.match(t.text("gps"), "%((%d+) s%)$") or "0")
  check(t.busy() and secs_shown >= 66 and secs_shown <= 70, "watch: still watching, seconds counted (" .. t.text("gps") .. ")")
  Wd.adj = -125 -- rtcAdjust()
  Wd.run_until(function() return not t.busy() end)
  eq(t.text("gps"), ST.say("corrected", "AUX1") .. "\n(It was +2 min 05 s off before.)", "watch: correction seen")
  check(has(t.text("clock"), "Difference: 0 s"), "watch: the new delta shown")
  check(Wd.now - w0 < 7300, "watch: seen within a poll or two")
  -- never corrected
  local W2 = world({ radio0 = 1765000000 + 3600 - 3600 })
  success_script(W2.E)
  local t2 = W2.start()
  W2.run_until(function() return t2.state == "watch" end)
  local w1 = W2.now
  W2.run_until(function() return not t2.busy() end)
  eq(t2.text("gps"), ST.say("not_corrected", "AUX1"), "watch: not corrected")
  check(has(t2.text("gps"), "check AUX1 = GPS,") and has(t2.text("gps"), "-> AUX1 RX wire."), "watch: not corrected names AUX1")
  check(W2.now - w1 >= 13000 and W2.now - w1 <= 13300, "watch: for about 130 s (" .. (W2.now - w1) .. ")")
  check(has(T.not_corrected, "GPIO21, XIAO D6") and has(T.not_corrected, "Adjust RTC ON"), "watch: what to check")
  -- a step that doesn't land near the ESP32 time (the user set the clock by hand) is no correction
  local W3 = world({ radio0 = 1765000000 + 3600 + 300 })
  success_script(W3.E)
  local t3 = W3.start()
  W3.run_until(function() return t3.state == "watch" end)
  W3.adj = -200
  W3.tick(500)
  check(t3.busy(), "watch: a jump to +100 s is no correction")
  -- drift of a second or two isn't one either: the jump must be > 10 s
  local W4 = world({ radio0 = 1765000000 + 3600 + 25 })
  success_script(W4.E)
  local t4 = W4.start()
  W4.run_until(function() return t4.state == "watch" end)
  W4.adj = -23
  W4.tick(500)
  check(not t4.busy() and has(t4.text("gps"), ST.say("corrected", "AUX1")), "watch: +25 -> +2 (a jump of 23 s, landing within 3 s) counts")
  -- a drift by a second or two doesn't
  local W4b = world({ radio0 = 1765000000 + 3600 + 22 })
  success_script(W4b.E)
  local t4b = W4b.start()
  W4b.run_until(function() return t4b.state == "watch" end)
  W4b.adj = -1
  W4b.tick(500)
  check(t4b.busy(), "watch: +22 -> +21 is no correction")
  -- boundaries: +21 -> +3 (lands at 3, jump 18) counts; +21 -> +4 doesn't; +13 can't be watched (fine)
  for _, c in ipairs({ { 21, -18, true }, { 21, -17, false }, { -21, 18, true }, { -21, 17, false } }) do
    local Wb = world({ radio0 = 1765000000 + 3600 + c[1] })
    success_script(Wb.E)
    local tb = Wb.start()
    Wb.run_until(function() return tb.state == "watch" end)
    Wb.adj = c[2]
    Wb.tick(500)
    eq(not tb.busy(), c[3], "watch: " .. c[1] .. " -> " .. (c[1] + c[2]))
  end
  -- 15 s of silence during the watch
  local W5 = world({ radio0 = 1765000000 + 3600 + 300 })
  success_script(W5.E)
  local t5 = W5.start()
  W5.run_until(function() return t5.state == "watch" end)
  W5.E.online = false
  W5.run_until(function() return not t5.busy() end)
  eq(t5.text("gps"), T.stopped, "watch: the ESP32 stopped answering")
  count("run: AUX1 watch")
end

do -- one connector: the tool talks while radio.yml still says GPS (it lags the switch to LUA): no watch
  for _, port in ipairs({ "AUX1", "AUX2" }) do
    for _, off in ipairs({ 125, 5 }) do
      local Wd = world({ radio0 = 1765000000 + 3600 + off })
      success_script(Wd.E)
      local ports = { AUX1 = { mode = "NONE", power = 0 }, AUX2 = { mode = "NONE", power = 0 } }
      ports[port] = { mode = "GPS", power = 1 }
      local t = Wd.start({ ok = true, tz = 3600, tz_text = "+1:00", adjust_rtc = 1, ports = ports })
      Wd.run_until(function() return not t.busy() end)
      eq(t.text("gps"), string.format(T.visit, port), "visit " .. port .. " " .. off .. ": no watch, the way back")
      check(t.state == "done" and not has(t.text("gps"), "GPIO21"), "visit: no two-connector advice")
      check(has(t.text("clock"), "Difference:"), "visit: the clocks still compared")
    end
  end
  -- LUA on USB-VCP in the saved settings is no link port either
  local Wd = world({ radio0 = 1765000000 + 3600 + 125 })
  success_script(Wd.E)
  local t = Wd.start({ ok = true, tz = 3600, tz_text = "+1:00", adjust_rtc = 1, ports = {
    AUX1 = { mode = "GPS", power = 1 }, AUX2 = { mode = "NONE", power = 0 }, VCP = { mode = "LUA", power = 0 } } })
  Wd.run_until(function() return not t.busy() end)
  eq(t.text("gps"), string.format(T.visit, "AUX1"), "visit with VCP = LUA: no watch")
  count("run: one-connector visit")
end

do -- unknown time zone: both clocks, no delta, no watch
  local Wd = world()
  success_script(Wd.E)
  local t = Wd.start({ ok = false, why = "no file" })
  Wd.run_until(function() return not t.busy() end)
  local c = t.text("clock")
  check(has(c, "should be your Time zone setting") and not has(c, "Difference"), "unknown tz: no delta")
  check(has(t.text("warn"), "Can't read /RADIO/radio.yml (no file)"), "unknown tz: warning")
  eq(t.text("gps"), "", "unknown tz: no watch")
  count("run: unknown tz")
end

do -- the settings warnings reach the page
  local Wd = world()
  local t = Wd.start({ ok = true, tz = 0, adjust_rtc = 0, ports = { AUX1 = { mode = "TELEMETRY_IN", power = 0 }, AUX2 = { mode = "NONE", power = 0 } } })
  local w = t.text("warn")
  check(has(w, T.adjust_off) and has(w, "No port is set to GPS (AUX1: TELEMETRY_IN, AUX2: NONE;"), "warnings on the page")
  Wd = world()
  t = Wd.start({ ok = true, tz = 0, adjust_rtc = 0, gf = "off", ports = { AUX1 = { mode = "NONE", power = 0 }, AUX2 = { mode = "LUA", power = 0 } } },
    nil, { sensor = function() return nil end })
  w = t.text("warn")
  check(has(w, T.adjust_off_link) and has(w, string.format(T.no_gf, "it is disabled")) and has(w, T.no_sensor_warn) and
    not has(w, "GPS ("), "warnings on the page, LUA only: " .. w)
  eq(t.text("lead") .. t.text("note"), "", "warnings on the page, LUA only, no GPS mode: no lead, no notes")
  -- the same on a radio with GPS mode: Adjust RTC alone is a warning; the rest are notes after the lead
  Wd = world()
  t = Wd.start({ ok = true, tz = 0, adjust_rtc = 0, gf = "off", ports = { AUX1 = { mode = "LUA", power = 1 }, AUX2 = { mode = "NONE", power = 0 } } },
    nil, { sensor = function() return nil end, gps_mode = true })
  eq(t.text("warn"), T.adjust_off_any, "warnings on the page, GPS mode: Adjust RTC only")
  eq(t.text("lead"), string.format(T.one_connector, "AUX1"), "warnings on the page, GPS mode: the lead")
  check(has(t.text("note"), T.lua_only_needs) and has(t.text("note"), string.format(T.no_gf, "it is disabled")) and
    has(t.text("note"), T.no_sensor_warn), "warnings on the page, GPS mode: the notes: " .. t.text("note"))
  count("run: warnings")
end

do -- the STATUS read before SYNC doesn't hold the phase: the first DIAG after SYNC shows the window
  local Wd = world({ esp = { state = "NTP" } }) -- before SYNC: the old window waited for NTP
  local t = Wd.start()
  Wd.run_until(function() return t.state == "poll" and t.diag ~= nil end)
  eq(t.phase.key, "starting", "after SYNC: the pre-SYNC STATUS is dropped")
  count("run: answers")
end

do -- one request at a time even if the sender's idle() says yes while one is in flight
  local sent = 0
  local t = ST.new_test({ send = function() sent = sent + 1 return true end, idle = function() return true end,
    time = function() return 0 end, clock = function() return 0 end, settings = { ok = false } })
  t.step(0) t.step(10) t.step(500)
  eq(sent, 1, "step: never a second request in flight")
  count("run: answers")
end

do -- text() is cached per change
  local Wd = world()
  local t = Wd.start()
  local a = t.text("phase")
  check(rawequal(a, t.text("phase")), "text cached")
  eq(t.text("nothing"), "", "unknown block: empty")
  count("run: cache")
end

-- ---------------------------------------------------------------------------------------------
-- 5. port roles and what to check

do -- port roles and the plan (what to recommend from them)
  local function roles(ports, lua_port)
    local r = ST.roles(read(yml({ tz = 1, ports = ports })), lua_port)
    return tostring(r.gps) .. "/" .. tostring(r.lua)
  end
  eq(roles(STD_PORTS), "AUX1/AUX2", "roles: GPS AUX1, LUA AUX2")
  eq(roles({ { "AUX1", "LUA", 0 }, { "AUX2", "GPS", 1 } }), "AUX2/AUX1", "roles: swapped")
  eq(roles({ { "AUX2", "GPS", 1 } }), "AUX2/nil", "roles: GPS only")
  eq(roles({ { "AUX1", "LUA", 0 } }), "nil/AUX1", "roles: LUA only")
  eq(roles({ { "AUX1", "GPS", 1 }, { "VCP", "LUA", 0 } }), "AUX1/USB-VCP", "roles: LUA on the USB-VCP")
  -- serialGetLuaPort wins over the file, and the live LUA port is never the GPS port too: radio.yml
  -- lags a change by up to 15 s (here it still says GPS on AUX1, LUA on AUX2)
  eq(roles(STD_PORTS, function() return 0, "AUX1" end), "nil/AUX1", "roles: serialGetLuaPort wins over a stale file")
  check(ST.roles(read(yml({ tz = 1, ports = STD_PORTS })), function() return 0, "AUX1" end).stale and
    not ST.roles(read(yml({ tz = 1, ports = STD_PORTS })), function() return 1, "AUX2" end).stale, "roles: stale only on a clash")
  eq(roles({ { "AUX1", "GPS", 1 }, { "AUX2", "GPS", 1 } }, function() return 0, "AUX1" end), "AUX2/AUX1",
    "roles: live LUA on AUX1: GPS only on the other port")
  eq(roles({ { "AUX1", "LUA", 0 }, { "AUX2", "GPS", 1 } }, function() return 1, "AUX2" end), "nil/AUX2",
    "roles: live LUA on AUX2, the file still says GPS there")
  eq(roles(STD_PORTS, function() return nil end), "AUX1/nil", "roles: serialGetLuaPort nil: no LUA port")
  eq(roles(STD_PORTS, function() return 2 end), "AUX1/USB-VCP", "roles: serialGetLuaPort 2 without a name")
  local r = ST.roles(nil)
  check(r.gps == nil and r.lua == nil and r.known == false, "roles: no settings")
  r = ST.roles({ ok = true, tz = 0 }) -- settings without ports
  check(r.gps == nil and r.lua == nil, "roles: settings without ports")
  local function plan(g, l)
    local p = ST.plan(g, l)
    return string.format("%s/%s %s %s %s %s%s", tostring(p.gps), tostring(p.lua), tostring(p.gps_ok), tostring(p.lua_ok),
      p.clock, p.two and "two" or "-", p.visit and "visit" or "")
  end
  eq(plan("AUX1", "AUX2"), "AUX1/AUX2 true true gps two", "plan: two connectors")
  eq(plan("AUX2", "AUX1"), "AUX2/AUX1 true true gps two", "plan: two connectors, swapped")
  eq(plan("AUX2", nil), "AUX2/AUX2 true false gps -visit",
    "plan: GPS only: one connector, the GPS port itself goes to LUA for the tool (never the other port)")
  eq(plan("AUX1", "USB-VCP"), "AUX1/AUX1 true false gps -visit", "plan: LUA on the VCP: the GPS port for the tool")
  eq(plan(nil, "AUX1"), "nil/AUX1 false true link -", "plan: LUA only: the LUA-only route, no GPS port asked")
  local p = ST.plan(nil, "AUX1", true)
  eq(string.format("%s/%s %s", tostring(p.gps), tostring(p.lua), p.clock), "nil/AUX1 none",
    "plan: LUA only but the GPS role unsure (radio.yml unread or lagging): no route, no GPS port invented")
  eq(ST.plan(nil, "USB-VCP").clock, "none", "plan: LUA on the VCP: no route")
  eq(plan(nil, nil), "nil/nil false false none -", "plan: nothing known")
  count("roles")
end

local function marks(list)
  local m, all = {}, {}
  for _, l in ipairs(list) do
    all[#all + 1] = l.text
    if l.mark then m[#m + 1] = l.mark end
  end
  return m, table.concat(all, "\n")
end

local function short_lines(list, what)
  for _, l in ipairs(list) do
    check(#l.text <= 74, "howto " .. what .. ": short line (" .. #l.text .. "): " .. l.text)
    -- an unknown port's stand-in at the start of a line is capitalised ("The LUA port's ...")
    check(not string.find(l.text, "^ ? ? ?the %u+ port"), "howto " .. what .. ": a capital at the line start: " .. l.text)
  end
end

do
  -- two connectors (GPS on AUX1, LUA on AUX2): the link and the NMEA wire are separate
  local good = read(yml({ tz = 1, adj = 1, ports = STD_PORTS }))
  -- 2.12: no serialGetLuaPort, no serialGetPower (the simulator): all from radio.yml
  local m, s = marks(ST.howto({ yml = good }))
  eq(table.concat(m, ","), "ok,ok,ok", "howto two connectors: all good from radio.yml")
  check(has(s, "EdgeTX 2.12 can't tell a script which port is in LUA mode"), "howto: the limit said")
  check(has(s, "1. SYS > Hardware > Serial port: AUX2 = LUA"), "howto two: step 1")
  check(has(s, "2. AUX1 = GPS: the ESP32 sends the time there."), "howto two: step 2")
  check(has(s, "3. Wiring (two connectors)"), "howto two: the two-connector wiring")
  check(has(s, "ESP32 TX (GPIO6, XIAO D4) -> 1 kOhm -> AUX2 RX"), "howto two: wiring TX")
  check(has(s, "AUX2 TX -> 1 kOhm -> ESP32 RX (GPIO20, XIAO D7)"), "howto two: wiring RX")
  check(has(s, "ESP32 GPIO21 (XIAO D6) -> 1 kOhm -> AUX1 RX"), "howto two: the NMEA wire on GPIO21")
  check(has(s, "AUX1's 5V to the ESP32's 5V"), "howto two: power from the GPS port")
  check(has(s, "AUX2's 5V (and CS, if any) stay unconnected"), "howto two: 5V/CS")
  check(has(s, "A small Schottky in AUX2's TX wire") and has(s, "only if the ESP32 can be off while the radio is on"),
    "howto two: the diode only where the ESP32 can be unpowered")
  check(has(s, "One connector, on AUX1? Then set AUX2 to OFF, and AUX1 to") and has(s, "LUA for this tool, then back to GPS."),
    "howto two: the one-connector way out (a LUA port left over)")
  check(has(s, "NOLINK") and has(s, "LED blips every 3 s"), "howto: firmware")
  check(has(s, "115200 baud 8N1"), "howto: baud")
  check(has(s, "tools/lua_link.py hello"), "howto: bench test")
  check(has(s, "AUX2's Port power doesn't matter"), "howto two: AUX2 power")
  check(has(s, "AUX1 Port power ON: the ESP32 takes its power from AUX1."), "howto two: AUX1 power (radio.yml: 1)")
  check(not has(s, "while this tool runs"), "howto two: no visit asked")
  short_lines(ST.howto({ yml = good }), "good")
  -- one connector on the GPS port route: GPS on AUX2 and nothing on LUA: AUX2 itself goes to LUA for the tool
  local bad = read(yml({ ports = { { "AUX1", "TELEMETRY_IN", 0 }, { "AUX2", "GPS", 0 } } }))
  for _, gm in ipairs({ true, false, "nil" }) do
    m, s = marks(ST.howto({ yml = bad, gps_mode = gm ~= "nil" and gm or nil }))
    eq(table.concat(m, ","), "bad,unknown", "howto one connector, GPS: no LUA port, AUX2's power unknown")
  end
  check(has(s, "1. SYS > Hardware > Serial port: AUX2 = LUA while this tool runs") and
    has(s, "no port is set to LUA (AUX1: TELEMETRY_IN, AUX2: GPS)"), "howto one connector, GPS: this port to LUA")
  check(has(s, "One connector: the ESP32 is on AUX2 (GPS now) and answers there") and
    has(s, "Set AUX2 back to GPS after this tool:"), "howto one connector, GPS: and back to GPS")
  check(has(s, "Two connectors: set the link's AUX port (not AUX2) to LUA instead."), "howto one connector, GPS: two connectors said")
  check(not has(s, "AUX1 = LUA") and not has(s, "AUX1 RX") and not has(s, "AUX1's"), "howto one connector, GPS: never the other port")
  check(has(s, "2. AUX2 Port power ON: the ESP32 takes its power from AUX2.") and
    has(s, "3. Wiring (one connector)") and has(s, "-> 1 kOhm -> AUX2 RX") and has(s, "AUX2 TX -> 1 kOhm -> ESP32 RX") and
    has(s, "AUX2's 5V to the ESP32's 5V (4.75-5.25 V only)"), "howto one connector, GPS: power and wiring on AUX2")
  check(not has(s, "GPIO21") and not has(s, "Schottky") and not has(s, "doesn't matter"), "howto one connector, GPS: no two-connector parts")
  check(has(s, "not switchable on this radio (or the simulator): check your wiring") and
    not has(s, "Port power is OFF"), "howto: no serialGetPower, radio.yml power 0: no OFF alarm")
  short_lines(ST.howto({ yml = bad }), "one connector, GPS")
  -- nothing in GPS or LUA mode
  local none_set = read(yml({ ports = { { "AUX1", "TELEMETRY_IN", 0 }, { "AUX2", "SBUS_TRAINER", 0 } } }))
  m, s = marks(ST.howto({ yml = none_set }))
  eq(table.concat(m, ","), "bad,unknown", "howto: neither port set")
  check(has(s, "1. SYS > Hardware > Serial port: the ESP32's AUX port = LUA") and
    has(s, "2. After this tool: that port = GPS where the radio offers it") and has(s, "LUA-only route") and
    has(s, "Port power ON on the ESP32's port") and has(s, "the LUA port's 5V") and has(s, "Wiring (one connector)"),
    "howto: neither port set: the roles said, not guessed")
  check(not has(s, "AUX1") or has(s, "(AUX1: TELEMETRY_IN"), "howto: neither port set: no port named but in the modes")
  short_lines(ST.howto({ yml = none_set }), "none set")
  -- a radio without GPS mode (getTxGPS() nil): nothing asks for GPS
  m, s = marks(ST.howto({ yml = none_set, gps_mode = false }))
  eq(table.concat(m, ","), "bad,unknown", "howto no GPS mode: neither port set")
  check(has(s, "2. This radio has no GPS mode: the port stays LUA (LUA-only route).") and not has(s, "= GPS"),
    "howto no GPS mode: no GPS asked")
  short_lines(ST.howto({ yml = none_set, gps_mode = false }), "no GPS mode")
  -- serialGetPower present: live, of the port the ESP32 takes its power from, over the file
  local asked
  m = marks(ST.howto({ yml = good, get_power = function(p) asked = p return true end }))
  eq(asked, 0, "howto: serialGetPower(0) for GPS on AUX1")
  eq(m[3], "ok", "howto: live port power on")
  m = marks(ST.howto({ yml = bad, get_power = function(p) asked = p return p == 1 end }))
  eq(asked, 1, "howto: serialGetPower(1) for GPS on AUX2")
  eq(m[2], "ok", "howto: live port power on, AUX2")
  m, s = marks(ST.howto({ yml = good, get_power = function() return false end }))
  check(m[3] == "bad" and has(s, "AUX1's Port power is OFF"), "howto: live port power off")
  m, s = marks(ST.howto({ yml = good, get_power = function() return nil end }))
  check(m[3] == "unknown" and has(s, "AUX1 has no switchable power here: check your wiring"),
    "howto: serialGetPower nil: this port has no switch")
  -- swapped: LUA on AUX1, GPS on AUX2: all good
  local swapped = read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "LUA", 0 }, { "AUX2", "GPS", 1 } } }))
  m, s = marks(ST.howto({ yml = swapped }))
  eq(table.concat(m, ","), "ok,ok,ok", "howto swapped: all good")
  check(has(s, "1. SYS > Hardware > Serial port: AUX1 = LUA") and has(s, "2. AUX2 = GPS") and
    has(s, "AUX2 Port power ON: the ESP32 takes its power from AUX2.") and has(s, "-> 1 kOhm -> AUX1 RX") and
    has(s, "GPIO21 (XIAO D6) -> 1 kOhm -> AUX2 RX") and has(s, "AUX1's Port power doesn't matter"),
    "howto swapped: every line names the real port")
  check(not has(s, "AUX2 = LUA") and not has(s, "AUX1 = GPS"), "howto swapped: no fixed AUX1/AUX2 roles")
  short_lines(ST.howto({ yml = swapped }), "swapped")
  -- LUA only: GPS asked on the other port
  -- LUA only: the LUA-only route's list (Adjust RTC, the Global Function, the Date sensor)
  local lua_only = read(yml({ ports = { { "AUX2", "LUA", 0 } } }))
  m, s = marks(ST.howto({ yml = lua_only }))
  eq(table.concat(m, ","), "ok,unknown,unknown,bad,unknown", "howto LUA only")
  check(has(s, "1. SYS > Hardware > Serial port: AUX2 = LUA") and has(s, "LUA-only route") and
    not has(s, "= GPS"), "howto LUA only: no GPS port asked")
  check(has(s, "2. AUX2 Port power ON: the ESP32 takes its power from AUX2.") and has(s, "AUX2 TX -> 1 kOhm -> ESP32 RX") and
    has(s, "-> 1 kOhm -> AUX2 RX") and has(s, "AUX2's 5V to the ESP32's 5V"), "howto LUA only: one connector, power from AUX2")
  check(has(s, "4. SYS > Global Functions: switch ON, Lua Script, tsync.") and has(s, "none found"), "howto LUA only: the GF")
  short_lines(ST.howto({ yml = lua_only }), "LUA only")
  check(not has(s, "One connector, normally on GPS"), "howto LUA only, no GPS mode: no GPS-route note")
  check(has(s, "tsync asks with TIME: a firmware newer than v0.1.0"), "howto LUA only: the TIME firmware said")
  -- a radio that also has GPS mode: the port may be in LUA mode only for the tool (GPS route, one connector)
  -- (the TX16S MK3's recommended install): it leads, and 4 and 5 are notes, never "bad"
  m, s = marks(ST.howto({ yml = lua_only, gps_mode = true }))
  eq(table.concat(m, ","), "ok,unknown,unknown,unknown", "howto LUA only, GPS mode: the GF not marked bad")
  check(has(s, "One connector, normally on GPS (the usual install)? Set AUX2 back") and
    has(s, "to GPS after this tool: EdgeTX then reads the time there (with 3),") and
    has(s, "which needs 4 and 5 too"), "howto LUA only, GPS mode: the GPS route leads")
  check(string.find(s, "One connector, normally on GPS", 1, true) < string.find(s, "4. SYS > Global Functions", 1, true),
    "howto LUA only, GPS mode: before the LUA-only checks")
  check(has(s, "none found: only needed for the LUA-only route"), "howto LUA only, GPS mode: the GF a note")
  short_lines(ST.howto({ yml = lua_only, gps_mode = true }), "LUA only, GPS mode")
  -- nothing set for tsync, Adjust RTC off, no sensor: Adjust RTC alone is bad (no route works without it)
  local lua_bare = read(yml({ adj = 0, ports = { { "AUX1", "LUA", 1 } } }))
  m, s = marks(ST.howto({ yml = lua_bare, sensor = false, gps_mode = true }))
  eq(table.concat(m, ","), "ok,ok,bad", "howto LUA only, GPS mode, bare: Adjust RTC bad, GF and sensor unmarked")
  check(has(s, "none in this model: only needed for the LUA-only route"), "howto LUA only, GPS mode: the sensor a note")
  short_lines(ST.howto({ yml = lua_bare, sensor = false, gps_mode = true }), "LUA only, GPS mode, bare")
  -- the same without GPS mode: the LUA-only route is the only one: all three bad
  m = marks(ST.howto({ yml = lua_bare, sensor = false, gps_mode = false }))
  eq(table.concat(m, ","), "ok,ok,bad,bad,bad", "howto LUA only, no GPS mode, bare: all three bad")
  local all_set = read(yml({ adj = 1, ports = { { "AUX1", "LUA", 1 } }, extra = GF_OK }))
  m, s = marks(ST.howto({ yml = all_set, sensor = 4 }))
  eq(table.concat(m, ","), "ok,ok,ok,ok,ok", "howto LUA only: all set")
  m, s = marks(ST.howto({ yml = all_set, sensor = false, get_power = function(n) asked = n return false end }))
  eq(table.concat(m, ","), "ok,bad,ok,ok,bad", "howto LUA only: power off (live), no sensor")
  eq(asked, 0, "howto LUA only: serialGetPower of the LUA port (AUX1 = 0)")
  check(has(s, "Discover new sensors") and not has(s, "button below"), "howto LUA only 2.12: discovery said")
  short_lines(ST.howto({ yml = all_set, sensor = false }), "no sensor")
  m, s = marks(ST.howto({ yml = all_set, sensor = false, can_create = true }))
  check(has(s, "create it with the button below") and not has(s, "Discover"), "howto LUA only 3.0: the button")
  m, s = marks(ST.howto({ yml = read(yml({ adj = 0, ports = { { "AUX1", "LUA", 1 } }, extra = gf("tsync,1,On", "SA0") })) }))
  eq(table.concat(m, ","), "ok,ok,bad,bad,unknown", "howto LUA only: Adjust RTC off, the GF on a switch")
  check(has(s, "its switch isn't ON"), "howto LUA only: the switch said")
  -- 3.0: serialGetLuaPort
  m, s = marks(ST.howto({ yml = bad, lua_port = function() return 0, "AUX1" end }))
  eq(m[1], "ok", "howto 3.0: LUA on AUX1 (live, over the file)")
  check(has(s, "The LUA mark is live from EdgeTX"), "howto 3.0: says it is live")
  check(not has(s, "can't tell a script"), "howto 3.0: no 2.12 limit")
  m, s = marks(ST.howto({ yml = good, lua_port = function() return nil end }))
  eq(m[1], "bad", "howto 3.0: no LUA port")
  check(has(s, "no port is in LUA mode") and has(s, "AUX1 = LUA while this tool runs"),
    "howto 3.0: no LUA port said; the GPS port asked for the tool")
  m, s = marks(ST.howto({ yml = good, lua_port = function() return 1, "AUX2" end }))
  eq(m[1], "ok", "howto 3.0: LUA on AUX2")
  -- the file lags a swap just made: AUX1 is LUA now (live), the file still says AUX1 = GPS
  m, s = marks(ST.howto({ yml = good, lua_port = function() return 0, "AUX1" end }))
  check(m[1] == "ok" and m[2] == "unknown" and has(s, "1. SYS > Hardware > Serial port: AUX1 = LUA") and
    has(s, "2. After this tool: AUX1 = GPS where the radio offers it") and not has(s, "AUX2 = GPS") and
    has(s, "not saved yet (still AUX1: GPS, AUX2: LUA): reopen soon"),
    "howto 3.0: live LUA on AUX1 is not also called the GPS port, no GPS port invented; the file's lag said")
  check(has(s, "EdgeTX saves a changed setting up to 15 s later: then reopen this page."), "howto: the save delay said")
  short_lines(ST.howto({ yml = good, lua_port = function() return 0, "AUX1" end }), "stale file")
  m, s = marks(ST.howto({ yml = good, lua_port = function() return 2 end }))
  check(m[1] == "bad" and has(s, "LUA is on USB-VCP: change that first (the link needs an AUX port)"), "howto 3.0: LUA on USB-VCP (no name)")
  check(has(s, "1. SYS > Hardware > Serial port: AUX1 = LUA while this tool runs"),
    "howto 3.0: LUA on the VCP, GPS on AUX1: the GPS port asked for the tool")
  -- radio.yml missing
  local none = read("x", "/RADIO/nope.yml")
  m, s = marks(ST.howto({ yml = none }))
  eq(table.concat(m, ","), "unknown,unknown", "howto: no radio.yml: unknown")
  check(has(s, "can't check from here"), "howto: can't check said")
  check(has(s, "Can't read /RADIO/radio.yml"), "howto: why")
  m = marks(ST.howto({ yml = none, get_power = function() return true end, lua_port = function() return 1 end }))
  eq(table.concat(m, ","), "ok,ok", "howto: no radio.yml, live APIs (power of the LUA port the ESP32 is on)")
  m = marks(ST.howto({}))
  eq(table.concat(m, ","), "unknown,unknown", "howto: nothing known")
  eq(ST.MARK.ok, "\xEF\x80\x8C", "mark ok = LV_SYMBOL_OK")
  eq(ST.MARK.bad, "\xEF\x80\x8D", "mark bad = LV_SYMBOL_CLOSE")
  count("howto")
end

do -- M.say: the texts that name the GPS port
  eq(ST.say("watching", "AUX2", 12), "Watching for EdgeTX to correct its clock from AUX2... (12 s)", "say: watching")
  eq(ST.say("watching", nil, 3), "Watching for EdgeTX to correct its clock from the GPS port... (3 s)", "say: watching, unknown")
  check(has(ST.say("not_corrected", "AUX2"), "check AUX2 = GPS,") and has(ST.say("not_corrected", "AUX2"), "-> AUX2 RX wire"),
    "say: not corrected, AUX2")
  check(has(ST.say("not_corrected", nil), "check that a port is GPS,") and has(ST.say("not_corrected", nil), "-> GPS port RX wire"),
    "say: not corrected, no GPS port")
  check(has(ST.say("prove_hint", nil), "To prove the GPS wire:"), "say: prove hint, unknown")
  for _, k in ipairs({ "corrects", "watching", "corrected", "not_corrected", "prove_hint" }) do
    for _, g in ipairs({ "AUX1", "AUX2", false }) do
      local t = ST.say(k, g or nil, 5)
      check(not has(t, "%"), "say " .. k .. ": every %s filled")
      if g then check(has(t, g) and not has(t, g == "AUX1" and "AUX2" or "AUX1"), "say " .. k .. ": names " .. g .. " only") end
    end
  end
  count("roles")
end

-- ---------------------------------------------------------------------------------------------
-- the LUA-only route: radio.yml's Global Functions, the Date sensor, tsync's values, the Test run

do -- customFn: the Global Function that runs tsync
  local function gfs(lines, top)
    local ex = {}
    for _, l in ipairs(lines) do ex[#ex + 1] = l end
    for _, l in ipairs(top or {}) do ex[#ex + 1] = l end
    return read(yml({ tz = 1, adj = 1, ports = { { "AUX1", "LUA", 1 } }, extra = ex })).gf
  end
  eq(gfs(GF_OK), "ok", "gf: tsync, enabled, switch ON")
  eq(gfs(gf("tsync,1,1x")), "ok", "gf: any repeat")
  eq(gfs(gf("tsync,0,On")), "off", "gf: disabled")
  eq(gfs(gf("tsync,1,On", "SA0")), "switch", "gf: on a switch")
  eq(gfs(gf("tsync,1,On", "!ON")), "switch", "gf: on !ON")
  eq(gfs(gf("tsyncx,1,On")), "missing", "gf: another script")
  eq(gfs(gf("other,1,On")), "missing", "gf: another script")
  eq(gfs(gf("tsync,1,On", "ON", "PLAY_TRACK")), "missing", "gf: not a Lua Script")
  eq(gfs({}), "missing", "gf: no customFn")
  eq(gfs(GF_OK, { "radioGFDisabled: 1" }), "disabled", "gf: radio Global Functions off")
  eq(gfs(GF_OK, { "radioGFDisabled: 0" }), "ok", "gf: radioGFDisabled 0")
  -- several entries: the best one counts, whatever the order
  local two = gf("tsync,0,On", "ON", "PLAY_SCRIPT", 0)
  for i, l in ipairs(gf("tsync,1,On", "ON", "PLAY_SCRIPT", 5)) do if i > 1 then two[#two + 1] = l end end
  eq(gfs(two), "ok", "gf: a disabled entry, then a good one")
  local mixed = gf("1,0,0", "SA0", "SET_TIMER", 0)
  for i, l in ipairs(GF_OK) do if i > 1 then mixed[#mixed + 1] = l end end
  eq(gfs(mixed), "ok", "gf: another function first")
  -- the block ends at the next top-level key: a later "def" elsewhere doesn't count
  eq(gfs({ "customFn: ", "   0: ", "      swtch: \"ON\"", "      func: PLAY_SCRIPT", "other: ", "   def: \"tsync,1,On\"" }),
    "missing", "gf: keys after the block")
  eq(ST.tsync_gf(nil), "missing", "gf: nothing")
  count("link: gf")
end

do -- the Date sensor in the model (model.getSensor, 2.12.6 fields)
  local function getter(list, max)
    return function(i)
      if i >= (max or 60) then return nil end
      return list[i + 1] or { type = 0, name = "", id = 0, instance = 0, unit = 0, prec = 0 }
    end
  end
  local slot, free = ST.find_sensor(getter({ { type = 0, name = "RSSI", id = 0xF101, instance = 0 },
    { type = 0, name = "Date", id = 0x5453, instance = 1 } }))
  check(slot == 1 and free == nil, "sensor: found in slot 1")
  slot, free = ST.find_sensor(getter({ { type = 0, name = "RSSI", id = 0xF101, instance = 0 } }))
  check(slot == nil and free == 1, "sensor: none, first free 1")
  slot = ST.find_sensor(getter({ { type = 0, name = "Date", id = 0x5453, instance = 2 } }))
  eq(slot, nil, "sensor: another instance doesn't count")
  slot = ST.find_sensor(getter({ { type = 1, name = "Calc", id = 0x5453, instance = 1 } }))
  eq(slot, nil, "sensor: a calculated sensor doesn't count")
  slot = ST.find_sensor(getter({ { type = 0, name = "Date", id = 0x5453, instance = 1, subId = 1 } }))
  eq(slot, nil, "sensor: another subId (3.0 gives it) doesn't count")
  local full = {}
  for i = 1, 60 do full[i] = { type = 0, name = "S" .. i, id = i, instance = 0 } end
  slot, free = ST.find_sensor(getter(full))
  check(slot == nil and free == nil, "sensor: full, no free slot")
  -- STM32H7 colour radios (TX16S MK3 ...) have 75 slots: a sensor in slots 60-74 counts, and so does a free one
  local h7 = {}
  for i = 1, 70 do h7[i] = { type = 0, name = "S" .. i, id = i, instance = 0 } end
  h7[71] = { type = 0, name = "Date", id = 0x5453, instance = 1 }
  slot = ST.find_sensor(getter(h7, 75))
  eq(slot, 70, "sensor: slot 70 on a 75-slot radio")
  h7[71] = nil
  for i = 61, 65 do h7[i] = { type = 0, name = "S" .. i, id = i, instance = 0 } end
  slot, free = ST.find_sensor(getter({ table.unpack(h7, 1, 65) }, 75))
  check(slot == nil and free == 65, "sensor: none, first free 65 on a 75-slot radio")
  local asked = 0
  slot = ST.find_sensor(function(i) asked = asked + 1 return getter(full, 75)(i) end)
  check(slot == nil and asked == 76, "sensor: asks up to the first nil (75 slots)")
  check(ST.SENSOR.id == 0x5453 and ST.SENSOR.subId == 0 and ST.SENSOR.instance == 1, "sensor: tsync's")
  check(has(C.read_file(C.root .. "/radio/SCRIPTS/FUNCTIONS/tsync.lua"), "local ID, INST = 0x5453, 1"),
    "sensor: the same id and instance as tsync.lua")
  local lc = ST.link_checks(read(yml({ adj = 1, ports = { { "AUX1", "LUA", 1 } }, extra = GF_OK })), 2)
  check(lc.adjust and lc.gf and lc.sensor, "link_checks: all")
  lc = ST.link_checks({ ok = false }, nil)
  check(not lc.adjust and not lc.gf and not lc.sensor, "link_checks: nothing known")
  count("link: sensor")
end

do -- tsync's two values (EdgeTX decodes them in telemetry_sensors.cpp:139-149)
  local function decode(d, t)
    return ST.days_from_civil((d >> 24) + 2000, (d >> 16) & 255, (d >> 8) & 255) * 86400 +
      (t >> 24) * 3600 + ((t >> 16) & 255) * 60 + ((t >> 8) & 255)
  end
  local n = 0
  for u = 1704067200, 2147483647 - 86400, 86400 * 3 + 3607 do -- 2024 .. 2038 (32-bit), hours and minutes in turn
    local d, t = ST.date_values(u)
    local s = u % 86400
    local skip = s < 60 or s >= 86340
    if skip then
      eq(d, nil, "values: skipped minute " .. u)
    else
      n = n + 1
      check(math.type(d) == "integer" and d & 0xFF == 0xFF and t & 0xFF == 0 and decode(d, t) == u, "values: " .. u)
    end
  end
  check(n > 1500, "values: many checked")
  eq(ST.date_values(1765065570), nil, "values: 23:59:30 skipped")
  eq(ST.date_values(1765065600 + 30), nil, "values: 00:00:30 skipped")
  check(ST.date_values(1765065600 + 60) ~= nil, "values: 00:01:00 sent")
  eq(ST.date_values(1700000000), nil, "values: before 2024")
  count("link: values")
end

local LINK_YML = { ok = true, tz = 3600, tz_text = "+1:00", adjust_rtc = 1, gf = "ok",
  ports = { AUX1 = { mode = "LUA", power = 1 }, AUX2 = { mode = "NONE", power = 0 } } }

local function link_world(o)
  o = o or {}
  local Wd = world({ radio0 = o.radio0 or (1765000000 + 3600 - 185) })
  success_script(Wd.E)
  Wd.E.notime = o.notime
  Wd.pushes = {}
  local extra = {
    sensor = function() if o.nosensor then return nil end return 3 end,
    push = function(d, t)
      Wd.pushes[#Wd.pushes + 1] = { d, t }
      if o.taken ~= false then -- EdgeTX: more than 20 s off -> the clock := pushed UTC + Time zone
        local utc = ST.days_from_civil((d >> 24) + 2000, (d >> 16) & 255, (d >> 8) & 255) * 86400 +
          (t >> 24) * 3600 + ((t >> 16) & 255) * 60 + ((t >> 8) & 255)
        Wd.adj = Wd.adj + (utc + 3600 - Wd.radio_local())
      end
    end,
  }
  local t = Wd.start(o.yml or LINK_YML, nil, extra)
  Wd.run_until(function() return not t.busy() end)
  return Wd, t
end

do -- the Test run in the LUA-only route: TIME, no GPS watch, set the clock now
  local Wd, t = link_world()
  check(t.link, "link run: link mode")
  eq(t.outcome, "ok", "link run: the sync")
  check(Wd.sent("TIME") >= 1, "link run: the clock from TIME")
  local c = t.text("clock")
  check(has(c, "Difference: -3 min 05 s") and has(c, T.corrects_link) and not has(c, "GPS"), "link run: verdict: " .. c)
  eq(t.text("gps"), T.can_push, "link run: set it now offered")
  check(t.can_push, "link run: can_push")
  eq(t.text("warn"), "", "link run: no warnings")
  local before = #Wd.E.log
  check(t.push(), "link run: push started")
  Wd.run_until(function() return not t.busy() end)
  eq(Wd.E.log[before + 1], "TIME", "push: a fresh TIME first")
  eq(#Wd.pushes, 1, "push: once")
  eq(t.text("gps"), T.pushed, "push: EdgeTX took it")
  check(has(t.text("clock"), "Difference: 0 s") and has(t.text("clock"), T.fine_link), "push: the clock now: " .. t.text("clock"))
  check(not t.can_push and not t.push(), "push: not again")
  -- not taken
  Wd, t = link_world({ taken = false })
  t.push()
  Wd.run_until(function() return not t.busy() end)
  eq(t.text("gps"), T.not_pushed, "push: not taken said")
  check(t.can_push, "push: can try again")
  -- no sensor
  Wd, t = link_world({ nosensor = true })
  check(has(t.text("warn"), T.no_sensor_warn), "push: no sensor warned")
  t.push()
  Wd.run_until(function() return not t.busy() end)
  eq(t.text("gps"), T.no_sensor, "push: no sensor said")
  eq(#Wd.pushes, 0, "push: no sensor, nothing sent")
  -- fine: no push offered
  Wd, t = link_world({ radio0 = 1765000000 + 3600 + 5 })
  check(has(t.text("clock"), T.fine_link) and not t.can_push and t.text("gps") == "", "link run: fine, nothing offered")
  check(not t.push(), "link run: fine: push refused")
  -- a firmware without TIME: STATUS, no push (it needs TIME's fresh value)
  Wd, t = link_world({ notime = true })
  check(has(t.text("clock"), T.no_time_link) and not has(t.text("clock"), T.corrects_link) and not t.can_push,
    "link run: no TIME: STATUS, nothing offered, and tsync can't work: update said")
  -- the skipped minutes: 23:59 UTC
  Wd = world({ utc0 = 1765065545, radio0 = 1765065545 + 3600 - 100 })
  success_script(Wd.E)
  Wd.pushes = {}
  t = Wd.start(LINK_YML, nil, { sensor = function() return 1 end, push = function(d, tm) Wd.pushes[#Wd.pushes + 1] = d end })
  Wd.run_until(function() return not t.busy() end)
  -- the sync took ~10 s: 23:59:xx
  t.push()
  Wd.run_until(function() return not t.busy() end)
  eq(t.text("gps"), T.push_skip, "push: 23:59 skipped")
  eq(#Wd.pushes, 0, "push: 23:59 nothing sent")
  count("link: run")
end

print(string.format("  Lua heap high-water mark: %d KB (test included)", C.mem_peak_kb // 1))
C.report("test_selftest")
