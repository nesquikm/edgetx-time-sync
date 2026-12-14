-- test/lua/test_tsync.lua: radio/SCRIPTS/FUNCTIONS/tsync.lua, the LUA-only route's background script
-- (docs/lua-only-route.md), on a host Lua 5.3 with LUA_32BITS, in a mocked EdgeTX: getTime, the LUA
-- port (serialRead/serialWrite, optionally a monochrome radio's 32-byte receive ring) and
-- setTelemetryValue, which decodes the values exactly as EdgeTX 2.12.6 does
-- (telemetry/telemetry_sensors.cpp:139-149). A fake ESP32 answers TIME per docs/lua-link.md §4.
-- The script's framing is checked against link.lua (itself checked against the shared vectors) and
-- the vectors' own TIME records.
-- Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local PATH = os.getenv("TSYNC_TSYNC") or (C.root .. "/radio/SCRIPTS/FUNCTIONS/tsync.lua")
local SRC = C.read_file(PATH)
local L = C.load_link()
local ST = C.load_selftest()
ST.use(L)
local VEC = C.vectors()
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local ID, SUB, INST, UNIT_DATETIME = 0x5453, 0, 1, 39

-- ---------------------------------------------------------------------------------------------
-- the source

do
  local code = string.gsub(string.gsub(SRC, "%-%-[^\n]*", ""), "\"[^\"\n]*\"", "\"\"") -- no comments, no strings
  check(not string.find(code, "[^/]/[^/]"), "tsync: no float division '/' (only '//')")
  check(not string.find(code, "%^"), "tsync: no '^' (a float power)")
  for _, bad in ipairs({ "math.floor", "math.ceil", "2^", "os.", "io.", "lcd.", "lvgl", "%f[%w]print%(" }) do
    check(not string.find(code, bad, 1, bad ~= "%f[%w]print%("), "tsync: doesn't use " .. bad)
  end
  local _, nmodel = string.gsub(code, "model%.", "")
  local _, ngs = string.gsub(code, "model%.getSensor%(", "")
  check(nmodel == 1 and ngs == 1, "tsync: of model.* only model.getSensor, once")
  check(string.find(SRC, "^%-%- TimeSync background clock") ~= nil, "tsync: header")
  check(string.find(SRC, "0x5453, subId 0, instance 1", 1, true) ~= nil, "tsync: the header names the sensor")
  check(#"tsync" <= 8, "a Global Function script name has at most 8 characters (LEN_FUNCTION_NAME)")
  count("source")
end

-- ---------------------------------------------------------------------------------------------
-- the mocked radio

-- EdgeTX's decoding of a UNIT_DATETIME value (telemetry_sensors.cpp:139-149): low byte non-zero =
-- date (year = byte3 + 2000), zero = time. value is what luaL_checkinteger gives: an int32.
local function decode_dt(v)
  assert(math.type(v) == "integer", "setTelemetryValue got a float: " .. tostring(v))
  local u = v & 0xFFFFFFFF
  if u & 0xFF ~= 0 then
    return { date = true, year = (u >> 24) + 2000, mon = (u >> 16) & 0xFF, day = (u >> 8) & 0xFF }
  end
  return { time = true, hour = (u >> 24) & 0xFF, min = (u >> 16) & 0xFF, sec = (u >> 8) & 0xFF }
end

local function secs(y, mo, d, h, mi, s)
  -- days from civil (H. Hinnant), independent of the script
  if mo <= 2 then y = y - 1 end
  local era = y // 400
  local yoe = y - era * 400
  local mp = mo > 2 and mo - 3 or mo + 9
  local doy = (153 * mp + 2) // 5 + d - 1
  local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
  return (era * 146097 + doe - 719468) * 86400 + h * 3600 + mi * 60 + s
end

-- o: ring = n (a receive ring of n bytes, n-1 usable, silent overwrite as on the STM32 DMA ring;
-- default: unlimited), noport = true (no LUA port: reads "", writes vanish), nilread = true
-- (serialRead returns nil), esp = fake ESP32 options.
-- The clock: without o.rtc the radio has no getRtcTime (as without RTCLOCK) and nothing reacts to the
-- pushes. With o.rtc = the radio's clock (local Unix seconds) at o.t0, it ticks with getTime, and the
-- pushes reach EdgeTX's rtcAdjust as in rtc.cpp:458-494 when the model has the sensor (o.nosensor: it
-- hasn't) and Adjust RTC is on (o.adjust == false: off): the time zone o.tz (seconds), a 60 s window that
-- starts closed at boot and is used up by every evaluated push, the skipped minutes, the 20 s threshold.
local function radio(o)
  o = o or {}
  local R = { t = o.t0 or 0, rx = "", tx = {}, pushes = {}, reads = 0, sets = 0, lost = 0, adjusts = 0, scans = 0,
    last_adj = 0 }
  R.base, R.bt = o.rtc, R.t
  function R.rtc() return R.base + (R.t - R.bt) // 100 end
  function R.set_rtc(v) R.base, R.bt = v, R.t end
  local function rtc_adjust(dt, tm)
    if R.t - R.last_adj <= 6000 then return end
    R.last_adj = R.t
    if not dt or (tm.hour == 0 and tm.min == 0) or (tm.hour == 23 and tm.min == 59) then return end
    local new = secs(dt.year, dt.mon, dt.day, tm.hour, tm.min, tm.sec) + (o.tz or 0)
    local diff = R.rtc() - new
    if diff > 20 or diff < -20 then R.set_rtc(new) R.adjusts = R.adjusts + 1 end
  end
  local function deliver(bytes)
    if o.noport then return end
    R.rx = R.rx .. bytes
    if o.ring and #R.rx > o.ring - 1 then
      -- the circular DMA ring has no overflow check (stm32_serial_driver.cpp): it is empty when its
      -- read and write positions meet, so after n unread bytes the reader sees only the last n % size
      local keep = #R.rx % o.ring
      R.lost = R.lost + #R.rx - keep
      R.rx = keep > 0 and string.sub(R.rx, -keep) or ""
    end
  end
  R.deliver = deliver
  local env = C.sandbox({
    getTime = function() return R.t end,
    serialRead = function(n)
      R.reads = R.reads + 1
      if o.nilread then return nil end
      if n ~= nil then
        check(math.type(n) == "integer" and n > 0, "serialRead(n): n a positive integer")
        local s = string.sub(R.rx, 1, n)
        R.rx = string.sub(R.rx, n + 1)
        return s
      end
      local p = string.find(R.rx, "[\r\n]")
      local s = string.sub(R.rx, 1, p or 256)
      R.rx = string.sub(R.rx, #s + 1)
      return s
    end,
    serialWrite = function(s)
      check(type(s) == "string", "serialWrite(string)")
      R.tx[#R.tx + 1] = { t = R.t, line = s }
      if not o.noport and R.on_write then R.on_write(s) end
    end,
    setTelemetryValue = function(id, sub, inst, value, unit, prec, name)
      R.sets = R.sets + 1
      local dt = decode_dt(value)
      R.pushes[#R.pushes + 1] = { t = R.t, id = id, sub = sub, inst = inst, v = value, unit = unit, prec = prec,
        name = name, dt = dt }
      if o.rtc and not o.nosensor and o.adjust ~= false and id == ID and sub == SUB and inst == INST and
        unit == UNIT_DATETIME then
        if dt.date then R.date = dt else rtc_adjust(R.date, dt) end
      end
      return false -- what EdgeTX returns for a stored value (true only when a sensor was just created)
    end,
    UNIT_DATETIME = UNIT_DATETIME,
    getRtcTime = o.rtc and function() return R.rtc() end,
    model = { getSensor = function(i) -- 60 slots (MAX_TELEMETRY_SENSORS), the Date sensor in slot 5
      check(math.type(i) == "integer" and i >= 0, "model.getSensor(i): i a non-negative integer")
      R.scans = R.scans + 1
      if i >= 60 then return nil end
      if i == 5 and not o.nosensor then return { type = 0, name = "Date", unit = 39, prec = 0, id = ID, instance = INST } end
      if i == 2 then return { type = 0, name = "Othr", unit = 0, prec = 0, id = ID, instance = 2 } end
      if i == 3 then return { type = 1, name = "Calc", unit = 0, prec = 0, formula = 0 } end
      return { type = 0, name = "", unit = 0, prec = 0, id = 0, instance = 0 }
    end },
  })
  R.script = C.loadfile_in(PATH, env)()
  function R.reload() R.script = C.loadfile_in(PATH, env)() end -- EdgeTX reloads it on a model load
  function R.step(n, dt)
    for _ = 1, n or 1 do
      R.t = R.t + (dt or 5)
      R.script.run()
    end
  end
  function R.bg(n, dt)
    for _ = 1, n or 1 do
      R.t = R.t + (dt or 5)
      R.script.background()
    end
  end
  return R
end

-- A fake ESP32 answering TIME (and nothing else) with link.lua's encoder. E.utc(): the time it
-- sends; E.mode: "ok" | "silent" | "er" | "prefix" (LF, then LF + reply: the first reply after its
-- pin switch, docs/lua-link.md §1.1); E.delay: replies are delivered on the read after this many
-- write-to-read ticks (0: at once); E.age: the age field (default 0; with utc 0: 0 = still trying,
-- 1 = gave up for this power-up).
local function esp(R, o)
  local E = { utc = o and o.utc or 1765000000, mode = o and o.mode or "ok", log = {}, ids = {},
    age = o and o.age or 0 }
  R.on_write = function(s)
    local fr = L.parse(s, "request")
    check(fr ~= nil, "the script's request parses: " .. s)
    if not fr then return end
    E.log[#E.log + 1] = fr.word
    E.ids[#E.ids + 1] = fr.id
    eq(fr.word, "TIME", "the script only ever sends TIME")
    eq(#fr.fields, 0, "TIME has no field")
    eq(L.encode_request(fr.id, "TIME", {}), s, "the request is link.lua's encoding, byte for byte")
    local mode = E.mode
    if type(mode) == "function" then mode = mode(E, fr) end
    if mode == "silent" then return end
    local rep
    if mode == "er" then rep = L.encode_frame(fr.id, { "ER", E.er or "PORTAL" })
    elseif mode == "raw" then rep = E.raw(fr.id)
    else
      local u = type(E.utc) == "function" and E.utc() or E.utc
      rep = L.encode_frame(fr.id, { "OK", tostring(u), tostring(E.age) })
    end
    if mode == "prefix" then rep = "\n\n" .. rep end
    R.deliver((E.junk or "") .. rep)
  end
  return E
end

-- the two pushes of one reply, checked against utc
local function check_push(R, i, utc, what)
  local d, t = R.pushes[i], R.pushes[i + 1]
  if not check(d ~= nil and t ~= nil, what .. ": two pushes") then return end
  local y, mo, dd, h, mi, s = L.civil(utc)
  for _, p in ipairs({ d, t }) do
    eq(p.id, ID, what .. ": id") eq(p.sub, SUB, what .. ": subId") eq(p.inst, INST, what .. ": instance")
    eq(p.unit, UNIT_DATETIME, what .. ": UNIT_DATETIME") eq(p.prec, 0, what .. ": prec 0")
    eq(p.name, "Date", what .. ": name")
  end
  check(d.dt.date and d.v & 0xFF == 0xFF, what .. ": the date first, low byte 0xFF")
  check(t.dt.time and t.v & 0xFF == 0, what .. ": then the time, low byte 0")
  eq(string.format("%04d-%02d-%02d %02d:%02d:%02d", d.dt.year, d.dt.mon, d.dt.day, t.dt.hour, t.dt.min, t.dt.sec),
    string.format("%04d-%02d-%02d %02d:%02d:%02d", y, mo, dd, h, mi, s), what .. ": decodes to the UTC sent")
  eq(d.t, t.t, what .. ": both pushed in the same run")
end

-- ---------------------------------------------------------------------------------------------
-- 1. the first minute, the first request, the push

do
  local R = radio()
  local E = esp(R)
  R.deliver("junk before power-on\n")
  R.t = 0
  for t = 0, 6095, 5 do R.t = t R.script.run() end
  eq(#R.tx, 0, "nothing sent in the first 61 s (EdgeTX ignores clock updates in its first 60 s)")
  eq(R.reads, 0, "the port isn't even read then")
  R.t = 6100 R.script.run()
  eq(#R.tx, 1, "at 61 s: one TIME request")
  check(not string.find(R.rx, "junk", 1, true), "the receive buffer was drained before the request")
  eq(#R.pushes, 0, "no push before the reply is read")
  R.step(1)
  check_push(R, 1, 1765000000, "first reply")
  eq(#R.pushes, 2, "one Date + one Time")
  -- no stale push: nothing more until the next fresh reply
  R.step(1200, 5) -- 60 s
  eq(#R.pushes, 2, "no push without a fresh reply")
  eq(#R.tx, 1, "no request for 60 s")
  local t_first = R.tx[1].t
  R.step(200, 5)
  eq(#R.tx, 2, "the next request about 65 s after the reply")
  check(R.tx[2].t - t_first >= 6500 and R.tx[2].t - t_first <= 6515, "... 65 s: " .. (R.tx[2].t - t_first))
  check(E.ids[2] ~= E.ids[1], "a new request gets a new id")
  eq(#R.pushes, 4, "a fresh reply, a fresh push")
  count("first minute")
end

do -- background() does the same (a Global Function whose switch is off for a moment calls it)
  local R = radio({ t0 = 6100 })
  esp(R)
  R.bg(2)
  eq(#R.pushes, 2, "background(): pushes too")
  count("background")
end

-- ---------------------------------------------------------------------------------------------
-- 2. the vectors' TIME replies: decoded by link.lua, pushed (or not) by the script

do
  local n = 0
  for _, r in ipairs(VEC) do
    local f = r.f
    local cmd = (r.kind == "decode" or r.kind == "baddecode") and f[2]
    if cmd == "TIME" then
      local id = L.parse_reply(f[1]).id
      -- the script must send the vector's id: its first id is getTime() % 0xFFFF + 1, read at load
      local R = radio({ t0 = id - 1 })
      local E = esp(R, { mode = "raw" })
      E.raw = function() return f[1] end
      R.t = 6100
      R.script.run()
      eq(E.ids[1], id, "line " .. r.line .. ": the script sent the vector's id")
      R.step(1)
      local d = r.kind == "decode" and L.decode("TIME", f[1])
      local utc = d and d.ok == "1" and L.dec_int(d.utc) or 0
      if utc ~= 0 then
        check_push(R, 1, utc, "line " .. r.line)
      else
        eq(#R.pushes, 0, "line " .. r.line .. ": no push (" .. (r.kind == "baddecode" and "malformed" or
          (d and d.ok == "0" and "ER" or "utc 0")) .. ")")
      end
      n = n + 1
    end
  end
  check(n >= 12, "the vectors hold the TIME decode/baddecode records (" .. n .. ")")
  count("vector TIME replies")
end

do -- the x records' TIME exchange: the request the vectors give is what the script writes for that id
  local n = 0
  for _, r in ipairs(VEC) do
    if r.kind == "x" or r.kind == "pace" then
      local req = r.kind == "x" and r.f[1] or r.f[2]
      local fr = L.parse(req, "request")
      if fr and fr.word == "TIME" and #fr.fields == 0 and string.find(req, "*0000", 1, true) == nil then
        local R = radio({ t0 = (fr.id - 1) % 0xFFFF })
        esp(R, { mode = "silent" })
        R.t = 6100
        R.script.run()
        eq(R.tx[1] and R.tx[1].line, req, "line " .. r.line .. ": byte for byte the vector's TIME request")
        n = n + 1
      end
    end
  end
  check(n >= 2, "vectors hold TIME requests (" .. n .. ")")
  count("vector TIME requests")
end

do -- CRC: many ids, every request is a valid frame with link.lua's CRC
  for k = 0, 600 do
    local t0 = (k * 109) % 0xFFFF
    local R = radio({ t0 = t0 })
    esp(R, { mode = "silent" })
    R.t = 6100
    R.script.run()
    local fr = L.parse(R.tx[1].line, "request")
    if not check(fr ~= nil, "id " .. t0 .. ": request parses") then break end
    eq(fr.id, t0 % 0xFFFF + 1, "id = getTime() at load % 0xFFFF + 1")
    check(fr.id >= 1 and fr.id <= 0xFFFF, "id 0001..FFFF")
  end
  -- the wrap FFFF -> 0001 and 0000 never used
  local R = radio({ t0 = 0xFFFE })
  local E = esp(R)
  R.t = 6100 R.script.run()
  R.step(1) R.step(1400, 5) R.step(1)
  eq(E.ids[1], 0xFFFF, "id FFFF") eq(E.ids[2], 1, "then 0001 (0000 is never used)")
  count("ids")
end

-- ---------------------------------------------------------------------------------------------
-- 3. dates: every 3 days 2024..2099 at varying times, leap days, edges; and the minutes EdgeTX skips

do
  local n = 0
  local u = secs(2024, 1, 1, 0, 1, 0)
  local last = secs(2037, 12, 31, 23, 58, 59) -- utc is a 32-bit field: the ESP32 sends 0 past 2038-01-19
  while u <= last do
    local R = radio({ t0 = 6100 })
    esp(R, { utc = u })
    R.step(2)
    local _, _, _, h, mi = L.civil(u)
    if (h == 0 and mi == 0) or (h == 23 and mi == 59) then
      eq(#R.pushes, 0, "skipped minute " .. L.fmt_utc(u))
    else
      check_push(R, 1, u, L.fmt_utc(u))
      -- the colour tool's "Set the clock now" (selftest.lua) sends the same two values
      local d, t = ST.date_values(u)
      check(R.pushes[1] and R.pushes[1].v == d and R.pushes[2].v == t, "selftest.date_values agrees " .. L.fmt_utc(u))
    end
    if (h == 0 and mi == 0) or (h == 23 and mi == 59) then eq(ST.date_values(u), nil, "selftest skips it too") end
    n = n + 1
    u = u + 3 * 86400 + 3607 * 7 -- walks through hours and minutes too
  end
  for _, e in ipairs({ { 2024, 2, 29, 12, 0, 0 }, { 2028, 2, 29, 23, 58, 59 }, { 2025, 12, 31, 23, 58, 0 },
    { 2026, 1, 1, 0, 1, 0 }, { 2026, 3, 1, 0, 1, 1 }, { 2036, 12, 31, 12, 30, 30 }, { 2038, 1, 19, 3, 14, 7 } }) do
    local v = secs(table.unpack(e))
    local R = radio({ t0 = 6100 })
    esp(R, { utc = v })
    R.step(2)
    check_push(R, 1, v, "edge " .. L.fmt_utc(v))
    n = n + 1
  end
  check(n > 1500, "dates checked: " .. n)
  count("dates")
end

do -- every day 2024-01-01 .. 2038-01-19 (the last day utc can carry), against a calendar walked day by
  -- day with the Gregorian leap rule (no shared formula, no os.date): month ends, leap days, years
  local function leap(y) return (y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0 end
  local ML = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }
  local y, mo, d, days = 1970, 1, 1, 0
  local n, last = 0, 2147483647
  while true do
    if y >= 2024 then
      local sec = (days * 7919) % 86400 -- a different time of day each day
      if sec < 60 then sec = sec + 60 elseif sec >= 86340 then sec = sec - 60 end -- not 00:00 or 23:59
      if days > last // 86400 then break end -- (days * 86400 would wrap: 32-bit integers)
      local u = days * 86400 + sec
      if u > last then u = last end -- the last day: its last second (03:14:07)
      local R = radio({ t0 = 6100 })
      esp(R, { utc = u })
      R.step(2)
      local p1, p2 = R.pushes[1], R.pushes[2]
      local got = p1 and p2 and string.format("%04d-%02d-%02d %02d:%02d:%02d", p1.dt.year, p1.dt.mon, p1.dt.day,
        p2.dt.hour, p2.dt.min, p2.dt.sec)
      local s = u % 86400
      if not eq(got, string.format("%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, s // 3600, s % 3600 // 60, s % 60),
        "walked calendar day " .. days) then break end
      n = n + 1
    end
    days = days + 1
    d = d + 1
    if d > ((mo == 2 and leap(y)) and 29 or ML[mo]) then d, mo = 1, mo + 1 end
    if mo > 12 then mo, y = 1, y + 1 end
  end
  check(n >= 5133, "every day checked: " .. n)
  -- the last seconds utc can carry, and every second of one day (a leap day)
  for _, u in ipairs({ 2147483647, 2147483646, 2147483647 - 86399, 2147400000 }) do
    local R = radio({ t0 = 6100 })
    esp(R, { utc = u })
    R.step(2)
    check_push(R, 1, u, "near INT32 max " .. u)
  end
  local base = secs(2028, 2, 29, 0, 0, 0)
  for k = 0, 86399, 1 do
    local u = base + k
    local h, mi = k // 3600, k % 3600 // 60
    if not ((h == 0 and mi == 0) or (h == 23 and mi == 59)) and k % 7 == 0 then -- every 7th second
      local R = radio({ t0 = 6100 })
      esp(R, { utc = u })
      R.step(2)
      local p1, p2 = R.pushes[1], R.pushes[2]
      if not eq(p1 and p2 and string.format("%d-%d-%d %d:%d:%d", p1.dt.year, p1.dt.mon, p1.dt.day, p2.dt.hour,
        p2.dt.min, p2.dt.sec), string.format("2028-2-29 %d:%d:%d", h, mi, k % 60), "2028-02-29 +" .. k) then break end
    end
  end
  count("calendar walk")
end

do -- 00:00 and 23:59 UTC: no push (EdgeTX would use up its once-a-minute check for nothing), and the
  -- next request is out of that minute
  for _, e in ipairs({ { 0, 0, 0 }, { 0, 0, 59 }, { 23, 59, 0 }, { 23, 59, 59 } }) do
    local v = secs(2026, 12, 13, e[1], e[2], e[3])
    local R = radio({ t0 = 6100 })
    local E = esp(R, { utc = function() return v + (R.t - 6100) // 100 end })
    R.step(2)
    eq(#R.pushes, 0, string.format("%02d:%02d:%02d: no push", e[1], e[2], e[3]))
    R.step(1200 - e[3] * 20, 5)
    eq(#E.log, 1, "not asked again within the skipped minutes")
    for _ = 1, 3000 do if #E.log >= 2 then break end R.step(1, 5) end
    R.step(1)
    eq(#E.log, 2, "asked again once the skipped minutes are over")
    eq(#R.pushes, 2, string.format("%02d:%02d:%02d, then: pushed", e[1], e[2], e[3]))
    local asked = v + (R.tx[2].t - R.tx[1].t) // 100
    local _, _, _, h, mi, sec = L.civil(asked)
    eq(string.format("%02d:%02d:%02d", h, mi, sec), "00:01:01", "asked again at 00:01:01 UTC")
  end
  for _, e in ipairs({ { 23, 58, 59 }, { 0, 1, 0 }, { 12, 0, 0 }, { 0, 59, 59 }, { 23, 0, 0 } }) do
    local v = secs(2026, 12, 13, e[1], e[2], e[3])
    local R = radio({ t0 = 6100 })
    esp(R, { utc = v })
    R.step(2)
    eq(#R.pushes, 2, string.format("%02d:%02d:%02d: pushed", e[1], e[2], e[3]))
  end
  count("skipped minutes")
end

-- ---------------------------------------------------------------------------------------------
-- 4. no time, errors, timeouts, back-off, no port

do -- utc 0 (the ESP32 isn't synced yet): no push, asked again in 20 s; then synced: pushed
  local R = radio({ t0 = 6100 })
  local E = esp(R, { utc = 0 })
  R.step(2)
  eq(#R.pushes, 0, "utc 0: no push")
  R.step(390, 5)
  eq(#E.log, 1, "not asked again within 19.5 s")
  R.step(10, 5)
  eq(#E.log, 2, "asked again after 20 s")
  E.utc = 1765000000
  R.step(420, 5)
  eq(#E.log, 3, "asked again after another 20 s")
  eq(#R.pushes, 2, "synced now: pushed")
  count("utc 0")
end

do -- utc 0, age 1 (the ESP32 gave up for this power-up, docs/lua-link.md §4): asked again only after
  -- an hour, not every 20 s; a Sync now on the ESP32's side then gives age 0 again: back to 20 s
  local R = radio({ t0 = 6100 })
  local E = esp(R, { utc = 0, age = 1 })
  R.step(2)
  eq(#R.pushes, 0, "gave up: no push")
  R.step(71980, 5) -- 3599 s
  eq(#E.log, 1, "gave up: not asked again within the hour")
  E.age = 0 -- meanwhile a Sync now (or a network list change) opened a new window
  R.step(30, 5)
  eq(#E.log, 2, "gave up: asked again after an hour")
  R.step(390, 5)
  eq(#E.log, 2, "trying again: not asked within 19.5 s")
  R.step(10, 5)
  eq(#E.log, 3, "trying again: asked after 20 s")
  E.utc = 1765000000
  R.step(420, 5)
  eq(#R.pushes, 2, "synced at last: pushed")
  count("utc 0 gave up")
end

do -- ER replies (portal open, a firmware without TIME): no push, no retry, ask again in 65 s
  for _, code in ipairs({ "PORTAL", "UNKNOWN", "BUSY" }) do
    local R = radio({ t0 = 6100 })
    local E = esp(R, { mode = "er" })
    E.er = code
    R.step(2)
    R.step(1290, 5)
    eq(#E.log, 1, "ER " .. code .. ": no retry within 64.5 s")
    eq(#R.pushes, 0, "ER " .. code .. ": no push")
    R.step(20, 5)
    eq(#E.log, 2, "ER " .. code .. ": asked again 65 s later")
  end
  count("ER")
end

do -- no answer: one retry after 1 s (the same line), then back off 65, 130, 195, 260, 300, 300 s
  local R = radio({ t0 = 6100 })
  local E = esp(R, { mode = "silent" })
  R.step(1, 0)
  for _ = 1, 80000 do R.step(1, 5) end -- 4000 s
  local tx = R.tx
  check(#tx >= 20, "asked repeatedly meanwhile: " .. #tx)
  eq(tx[2].line, tx[1].line, "the retry re-sends the same line (same id)")
  eq(tx[2].t - tx[1].t, 100, "the retry 1 s after the first send")
  check(tx[3].line ~= tx[1].line, "the next request has a new id")
  local gaps = {}
  for i = 3, #tx, 2 do
    eq(tx[i + 1] and tx[i + 1].line, tx[i].line, "each request: one retry with the same line")
    gaps[#gaps + 1] = (tx[i].t - tx[i - 1].t) // 100
  end
  -- from the retry: its 1 s timeout, then 65, 130, ... s
  eq(table.concat({ gaps[1], gaps[2], gaps[3], gaps[4], gaps[5], gaps[6], gaps[7] }, " "), "66 131 196 261 301 301 301",
    "back-off after each unanswered request, at most 5 min")
  local minimum = math.huge
  for i = 2, #tx do if tx[i].line ~= tx[i - 1].line then minimum = math.min(minimum, tx[i].t - tx[i - 1].t) end end
  check(minimum >= 6400, "never a new request sooner than ~65 s while unanswered")
  -- the ESP32 comes back: the back-off ends
  E.mode = "ok"
  local before = #tx
  for _ = 1, 12000 do R.step(1, 5) end
  check(#R.pushes >= 2, "answered again: pushed")
  local after = {}
  for i = before + 1, #tx do after[#after + 1] = tx[i].t end
  local n = #after
  check(n >= 3 and after[n] - after[n - 1] >= 6500 and after[n] - after[n - 1] <= 6510, "back to every 65 s")
  count("back-off")
end

do -- no LUA port at all (EdgeTX: serialRead gives "", serialWrite does nothing), or serialRead nil
  for _, o in ipairs({ { noport = true }, { nilread = true } }) do
    local R = radio(o)
    local ok, err = pcall(function() for t = 0, 360000, 5 do R.t = t R.script.run() end end)
    check(ok, "no port: no error (" .. tostring(err) .. ")")
    eq(#R.pushes, 0, "no port: no push")
    check(#R.tx <= 2 * 14, "no port: at most a request (+ retry) every 65-300 s over an hour: " .. #R.tx)
  end
  count("no port")
end

-- Bench, 2026-12-14 (the monochrome tool's case, same rule): the pin switch's lone LF just before the 1 s
-- deadline, the reply 100 ms after it. The retry went out while the firmware waited in its settle delay and
-- got a reply of its own, right behind the first: two TIME replies in one burst overrun a monochrome
-- radio's 32-byte ring. A lone LF holds the retry off for 200 ms instead (spec §1.1, §6.3).
do
  -- off: the LF is read this many ticks before the deadline (0: in the same run), the reply 10 ticks later
  for _, off in ipairs({ 0, 5, 10, 15 }) do
    local R = radio({ t0 = 6100, ring = 32 })
    local reqs = {}
    R.on_write = function(s) reqs[#reqs + 1] = L.parse(s, "request") end
    R.step(1)
    local dl = R.t + 100
    while R.t < dl + 200 do
      if R.t + 5 == dl - off then R.deliver("\n") end
      if R.t + 5 == dl - off + 10 then -- the reply, and one to each line read during the settle wait
        local out = "\n"
        for _, fr in ipairs(reqs) do out = out .. L.encode_frame(fr.id, { "OK", "1765000000", "0" }) end
        R.deliver(out)
      end
      R.step(1)
    end
    local what = "settle LF " .. (off * 10) .. " ms before the deadline"
    eq(#reqs, 1, what .. ": no retry")
    eq(R.lost, 0, what .. ": nothing lost from the 32-byte ring")
    check_push(R, 1, 1765000000, what)
  end
  -- an LF that ends a CR LF line (NMEA on the wire) is no switch: the retry goes at the deadline
  local R = radio({ t0 = 6100, ring = 32 })
  local reqs = {}
  R.on_write = function(s) reqs[#reqs + 1] = R.t end
  R.step(1)
  for _ = 1, 30 do R.deliver("$GPGGA,1*00\r\n") R.step(1) end
  eq(#reqs, 2, "CR LF noise: the retry")
  eq(reqs[2] and reqs[2] - reqs[1], 100, "CR LF noise: at the 1 s deadline")
  count("settle LF")
end

-- ---------------------------------------------------------------------------------------------
-- 5. what the line carries besides the reply

do -- the first reply after the ESP32's pin switch: LF, LF, reply; NMEA noise before; replies to other ids
  local R = radio({ t0 = 6100 })
  local E = esp(R, { mode = "prefix" })
  R.step(2)
  check_push(R, 1, 1765000000, "LF LF prefix")
  -- junk lines and a stale reply with another id before ours
  R = radio({ t0 = 6100 })
  E = esp(R)
  E.junk = "\x8a\xff$GPRMC,garbage\r\nTS1 0001 OK 1999999999 0*0000\n" .. L.encode_frame(0x1234, { "OK", "1999999999", "0" })
    .. "\n\r"
  R.step(2)
  check_push(R, 1, 1765000000, "junk and a foreign reply first")
  -- noise without a line end right before the reply (the ESP32's LF before it lost): still taken
  R = radio({ t0 = 6100 })
  E = esp(R)
  E.junk = "\x8a$GPRMC,1TS1 9,*x"
  R.step(2)
  check_push(R, 1, 1765000000, "noise glued to the reply")
  eq(#E.log, 1, "noise glued to the reply: no retry needed")
  -- more than 40 bytes without a line end are noise and dropped (the buffer stays small): a reply whose
  -- start was read with them is lost, and the one retry gets it
  R = radio({ t0 = 6100 })
  local reqs, rest = 0, nil
  R.on_write = function(line)
    local fr = L.parse(line, "request")
    reqs = reqs + 1
    local rep = L.encode_frame(fr.id, { "OK", "1765000000", "0" })
    if reqs == 1 then
      R.deliver(string.rep("x", 30) .. string.sub(rep, 1, 12)) -- 42 bytes, no LF
      rest = string.sub(rep, 13)
    else
      R.deliver(rep)
    end
  end
  R.step(1) -- the request
  R.step(1) -- reads the 42 bytes: dropped
  R.deliver(rest)
  R.step(1)
  eq(#R.pushes, 0, "noise over 40 bytes: the cut reply isn't pushed")
  for _ = 1, 400 do
    R.step(1)
    if #R.pushes > 0 then break end
  end
  eq(reqs, 2, "noise over 40 bytes: one retry")
  check_push(R, 1, 1765000000, "noise over 40 bytes: the retry's reply")
  count("noise")
end

-- Bench, 2026-12-13: a real radio, the ESP32 in auto mode. Until its first valid request the link's
-- pin carries NMEA at 9600, which the 115200 port may read as framing-error junk (~120 bytes per 50 ms),
-- before and after the script's request, until the pin switches 0.3 s after it; then LF LF and the reply.
-- On a monochrome radio (32-byte ring) the junk overruns the ring and may cut the first reply: the one
-- re-send gets it. Never a wrong push, and the clock is set from the first or second request.
do
  for _, kind in ipairs(C.JUNK_KINDS) do
    for _, ring in ipairs({ 32, false }) do
      local R = radio({ t0 = 6000, ring = ring or nil })
      local reqs, switch_at, sent = {}, nil, false
      R.on_write = function(line)
        local fr = L.parse(line, "request")
        reqs[#reqs + 1] = fr and fr.id
        if not switch_at then switch_at = R.t + 30
        elseif fr then R.deliver(L.encode_frame(fr.id, { "OK", "1765000000", "0" })) end -- after the switch
      end
      local i = 0
      for _ = 1, 600 do -- 30 s
        R.t = R.t + 5
        if not switch_at or R.t < switch_at then
          i = i + 1
          R.deliver(C.JUNK[kind](i, 120))
        elseif not sent then
          sent = true
          R.deliver("\n\n" .. L.encode_frame(reqs[1], { "OK", "1765000000", "0" }))
        end
        R.script.run()
        if #R.pushes >= 2 then break end
      end
      local what = "junk before the switch (" .. kind .. ", ring " .. tostring(ring) .. ")"
      check(#R.pushes == 2, what .. ": pushed (" .. #R.pushes .. " pushes, " .. #reqs .. " requests)")
      if #R.pushes == 2 then check_push(R, 1, 1765000000, what) end
      check(#reqs >= 1 and #reqs <= 2, what .. ": the first or second request (" .. #reqs .. ")")
      if ring then check(R.lost > 0, what .. ": the junk did overrun the ring") end
    end
  end
  count("noise")
end

do -- replies the script must not take: CRC wrong, lowercase hex, leading zero, too big, extra fields
  local function bad(raw, what)
    local R = radio({ t0 = 6100 })
    local E = esp(R, { mode = "raw" })
    E.raw = raw
    R.step(2)
    eq(#R.pushes, 0, what .. ": no push")
    R.step(30, 5)
    eq(#E.log, 2, what .. ": ignored, so it times out and retries")
  end
  bad(function(id) local l = L.encode_frame(id, { "OK", "1765000000", "0" }) return string.sub(l, 1, -6) .. "0000\n" end,
    "CRC wrong")
  bad(function(id)
    local body = string.format("TS1 %04x OK 1765000000 0", id)
    return body .. "*" .. string.format("%04X", L.crc16(body)) .. "\n"
  end, "lowercase id")
  bad(function(id)
    local body = string.format("TS1 %04X OK 1765000000 0", id)
    return body .. "*" .. string.format("%04x", L.crc16(body)) .. "\n"
  end, "lowercase crc")
  -- answered (right id and CRC) but not a time to use: no push, no retry
  local function answered(fields, what)
    local R = radio({ t0 = 6100 })
    local E = esp(R, { mode = "raw" })
    E.raw = function(id) return L.encode_frame(id, fields) end
    R.step(2)
    R.step(30, 5)
    eq(#R.pushes, 0, what .. ": no push")
    eq(#E.log, 1, what .. ": answered, no retry")
  end
  answered({ "OK", "01765000000", "0" }, "leading zero")
  answered({ "OK", "2147483648", "0" }, "past 32 bits")
  answered({ "OK", "21474836470", "0" }, "11 digits")
  answered({ "OK", "1765000000" }, "no age")
  answered({ "OK", "1765000000", "10" }, "age 10")
  answered({ "OK", "1765000000", "0", "0" }, "extra field")
  answered({ "OK", "-1", "0" }, "negative")
  answered({ "OK", "0", "2" }, "utc 0, age 2")
  answered({ "OK", "0" }, "utc 0, no age")
  answered({ "OK", "1700000000", "0" }, "a 2023 time (EdgeTX's year byte would be off): no push")
  count("bad replies")
end

do -- the reply split over several reads (serialRead returns partial lines), and late (0.5 s)
  local R = radio({ t0 = 6100 })
  local E = esp(R, { mode = "silent" })
  R.step(1)
  local rep = L.encode_frame(E.ids[1], { "OK", "1765000000", "3" })
  for i = 1, #rep, 7 do
    R.deliver(string.sub(rep, i, i + 6))
    R.step(2, 5)
  end
  check_push(R, 1, 1765000000, "reply in pieces, over 0.5 s")
  count("pieces")
end

do -- a monochrome radio's 32-byte ring (31 usable): the reply (<= 30 bytes) fits; the first reply
  -- after the ESP32's pin switch is preceded by LF LF, which can be lost: one retry recovers
  local R = radio({ t0 = 6100, ring = 32 })
  local E = esp(R, { utc = 2147483647 - 100000 }) -- the longest utc
  R.step(2)
  check_push(R, 1, 2147483647 - 100000, "32-byte ring: the longest reply fits")
  eq(R.lost, 0, "nothing lost")
  -- LF LF + a 30-byte reply arriving between two reads: 32 bytes, the ring shows 32 % 32 = 0 of them
  -- (on the radio the ESP32's 100 ms pause after the first LF prevents this; the worst case is
  -- covered anyway): one retry gets a clean reply
  for _, junk in ipairs({ "", "$GPGGA,noise-noise" }) do
    R = radio({ t0 = 6100, ring = 32 })
    E = esp(R, { utc = 2147483647 - 100000, mode = function(E2) return #E2.log == 1 and "prefix" or "ok" end })
    E.junk = junk
    R.step(2)
    E.junk = nil
    eq(#R.pushes, 0, "the damaged first reply isn't taken (junk " .. #junk .. ")")
    R.step(30, 5)
    check(R.lost > 0, "the ring overflowed")
    eq(#E.log, 2, "the damaged first reply: one retry")
    check_push(R, 1, 2147483647 - 100000, "after the retry")
  end
  count("32-byte ring")
end

do -- staleness: a reply that waited in the buffer while the script didn't run (its Global Function
  -- switched off a while) is never pushed; the retry gets a fresh one, and that is what is pushed
  for _, gap in ipairs({ 151, 500, 1000, 60000 }) do
    local R = radio({ t0 = 6100 })
    local E = esp(R, { utc = function() return 1765000000 + (R.t - 6100) // 100 end })
    R.t = 6100 R.script.run() -- sends; the ESP32 answers at once, but nothing reads it
    eq(#E.log, 1, "gap " .. gap .. ": one request")
    R.t = 6100 + gap R.script.run()
    eq(#R.pushes, 0, "gap " .. gap .. ": the reply that waited " .. gap * 10 .. " ms isn't pushed")
    do
      R.step(1)
      if check(#R.pushes == 2, "gap " .. gap .. ": the fresh reply is pushed") then
        local fresh = 1765000000 + (R.tx[#R.tx].t - 6100) // 100
        check_push(R, 1, fresh, "gap " .. gap .. ": pushed the fresh time, not the old one")
      end
    end
  end
  -- within the deadline (+ 0.5 s slack) the reply is still taken
  for _, gap in ipairs({ 5, 100, 150 }) do
    local R = radio({ t0 = 6100 })
    esp(R)
    R.t = 6100 R.script.run()
    R.t = 6100 + gap R.script.run()
    eq(#R.pushes, 2, "gap " .. gap .. ": taken")
  end
  -- the retry's deadline: a reply to the first send read up to 1.5 s after the retry is taken
  local R = radio({ t0 = 6100 })
  local E = esp(R, { mode = "silent" })
  R.t = 6100 R.script.run()
  R.t = 6200 R.script.run()
  eq(#E.log, 2, "retried")
  R.deliver(L.encode_frame(E.ids[1], { "OK", "1765000000", "0" }))
  R.t = 6350 R.script.run()
  eq(#R.pushes, 2, "the retry's reply 1.5 s after it: taken")
  count("stale replies")
end

do -- a run while it waits for the reply never sends; at most 2 sends per request
  local R = radio({ t0 = 6100 })
  local E = esp(R, { mode = "silent" })
  R.step(1)
  R.step(19, 5)
  eq(#E.log, 1, "no second send within 1 s")
  count("one in flight")
end

-- ---------------------------------------------------------------------------------------------
-- 6. every 65 s only until the clock is confirmed right, then once an hour

local U0 = secs(2026, 12, 13, 10, 20, 30)
local OLD = secs(2020, 1, 1, 12, 0, 0)

-- a radio with a clock (o: radio's options; o.rtc defaults to 2020) and an ESP32 whose UTC ticks with it
local function live(o)
  o.t0, o.rtc = o.t0 or 6100, o.rtc or OLD
  local R = radio(o)
  local E = esp(R, { utc = function() return U0 + (R.t - 6100) // 100 end })
  return R, E
end
local function utc_now(R) return U0 + (R.t - 6100) // 100 end
-- the ticks from each new request (not a retry) to the next
local function gaps(R)
  local g, last = {}, nil
  for i, x in ipairs(R.tx) do
    if i == 1 or x.line ~= R.tx[i - 1].line then
      if last then g[#g + 1] = x.t - last end
      last = x.t
    end
  end
  return g
end
-- after the first reply: was it confirmed (nothing asked in the next 70 s)?
local function quiet_after_first(R, E)
  R.step(2)
  R.step(1400, 5)
  return #E.log == 1
end

do -- set, confirmed, quiet for an hour; then one TIME, one push (a no-op), quiet again
  local o = { tz = 7200 }
  local R, E = live(o)
  R.step(2)
  eq(#R.pushes, 2, "pushed")
  eq(R.adjusts, 1, "EdgeTX set its clock")
  eq(R.rtc(), utc_now(R) + 7200, "to UTC + the time zone")
  local t_ask = R.tx[1].t
  R.step(59 * 60 * 20, 5)
  eq(#E.log, 1, "confirmed: no request for 59 min")
  for _ = 1, 3 * 60 * 20 do if #E.log >= 2 then break end R.step(1, 5) end
  eq(#E.log, 2, "one request about an hour later")
  local dt = R.tx[2].t - t_ask
  check(dt >= 360000 and dt <= 360005, "... 60 min after the last one: " .. dt)
  R.step(2)
  eq(#R.pushes, 4, "the hourly check pushes too")
  eq(R.adjusts, 1, "a no-op: the clock is right")
  R.step(59 * 60 * 20, 5)
  eq(#E.log, 2, "confirmed again: quiet for another hour")
  R.step(2 * 60 * 20, 5)
  eq(#E.log, 3, "and the next hourly check")
  count("confirmed: hourly")
end

do -- unconfirmed: keeps the 65 s pacing. No sensor (EdgeTX ignores the push): the clock stays wrong
  for _, c in ipairs({
    { o = { tz = 7200, nosensor = true }, what = "no sensor, clock 2020" },
    { o = { tz = 7200, nosensor = true, rtc = U0 + 7200 }, what = "no sensor, the clock already right" },
    { o = { tz = 7200, adjust = false }, what = "Adjust RTC off, clock 2020" },
    { o = { tz = 7200, adjust = false, rtc = U0 + 7200 + 21 }, what = "Adjust RTC off, the clock 21 s off" },
  }) do
    local R, E = live(c.o)
    R.step(1)
    R.step(10 * 60 * 20, 5) -- 10 min
    eq(R.adjusts, 0, c.what .. ": the clock never set")
    local g = gaps(R)
    check(#E.log >= 9 and #g >= 8, c.what .. ": still asking: " .. #E.log)
    local good = true
    for _, x in ipairs(g) do if x < 6500 or x > 6510 then good = false end end
    check(good, c.what .. ": every 65 s (" .. table.concat(g, " ") .. ")")
    eq(#R.pushes, 2 * #E.log, c.what .. ": every reply pushed")
  end
  -- the sensor scan only runs once the clock check passes: never for a clock in 2020
  local R = live({ tz = 7200, nosensor = true })
  R.step(1) R.step(3000, 5)
  eq(R.scans, 0, "clock 2020: no sensor scan")
  R = live({ tz = 7200, nosensor = true, rtc = U0 + 7200 })
  R.step(2)
  eq(R.scans, 61, "clock right, no sensor: one scan of the 60 slots per reply")
  R = live({ tz = 7200 })
  R.step(2)
  eq(R.scans, 6, "the sensor in slot 5: the scan stops there")
  count("unconfirmed: 65 s")
end

do -- a time zone it cannot know: every EdgeTX zone (-12:00 .. +14:00 in 15 min steps) is confirmed
  local n = 0
  for q = -48, 56 do
    local R, E = live({ tz = q * 900 })
    if not check(quiet_after_first(R, E), "zone " .. q * 15 .. " min: confirmed") then break end
    eq(R.rtc(), utc_now(R) + q * 900, "zone " .. q * 15 .. " min: the clock set")
    n = n + 1
  end
  eq(n, 105, "all 105 zones")
  -- Adjust RTC off, so the push changes nothing: the clock as it is decides. d = clock - UTC
  for _, c in ipairs({ { 0, true }, { 20, true }, { -20, true }, { 21, false }, { -21, false }, { 300, false },
    { 1800, true }, { 1800 + 21, false }, { 2700 - 20, true }, { 50400, true }, { 50400 + 20, true },
    { -43200 - 20, true }, { -50400, true }, { 50400 + 900, false }, { -50400 - 900, false }, { 50400 + 21, false },
    { 3600, true }, { -3600, true }, { 5 * 3600 + 30 * 60, true }, { 5 * 3600 + 45 * 60 + 19, true },
    { 9 * 3600 + 30 * 60 - 25, false }, { 86400, false } }) do
    local R, E = live({ tz = 0, adjust = false, rtc = U0 + c[1] })
    eq(quiet_after_first(R, E), c[2], "clock - UTC = " .. c[1] .. " s, push ignored")
  end
  count("time zones")
end

do -- the reply's age counts: read 1.5 s after the request, utc is a second older than now
  for _, c in ipairs({ { 19, true }, { 20, false } }) do
    local R = radio({ t0 = 6100, rtc = U0 + c[1], tz = 0, adjust = false })
    local E = esp(R, { mode = "silent", utc = U0 })
    R.t = 6100 R.script.run()
    R.t = 6200 R.script.run() -- the retry
    R.deliver(L.encode_frame(E.ids[1], { "OK", tostring(U0), "0" }))
    R.t = 6350 R.script.run() -- read 1.5 s after the retry: the clock reads U0 + c[1] + 2
    eq(#R.pushes, 2, "late reply: pushed")
    E.mode = "ok"
    R.step(1400, 5)
    eq(#E.log == 2, c[2], "late reply, clock " .. c[1] + 2 .. " s ahead of utc (" .. c[1] + 1 .. " s of now): confirmed")
  end
  count("reply age")
end

do -- a clock a whole hour off (DST, a time zone changed): still pushed first, EdgeTX corrects it
  for _, off in ipairs({ 3600, -3600, 2 * 3600, 900 }) do
    local R, E = live({ tz = 3600, rtc = U0 + 3600 + off })
    check(quiet_after_first(R, E), "off by " .. off .. " s: confirmed")
    eq(#R.pushes, 2, "off by " .. off .. " s: pushed")
    eq(R.adjusts, 1, "off by " .. off .. " s: EdgeTX corrected it")
    eq(R.rtc(), utc_now(R) + 3600, "off by " .. off .. " s: now UTC + the time zone")
  end
  count("an hour off")
end

do -- the hourly check finds the clock wrong (changed by hand meanwhile)
  local o = { tz = -18000 }
  local R, E = live(o)
  R.step(2)
  R.step(30 * 60 * 20, 5)
  R.set_rtc(R.rtc() + 300) -- 5 min off
  R.step(31 * 60 * 20, 5)
  eq(#E.log, 2, "the hourly check")
  eq(R.adjusts, 2, "it pushed, EdgeTX corrected the clock")
  check(math.abs(R.rtc() - (utc_now(R) - 18000)) <= 1, "right again")
  R.step(10 * 60 * 20, 5)
  eq(#E.log, 2, "confirmed again: quiet")
  -- the same, but the push can't land (the sensor gone): back to every 65 s
  R, E = live(o)
  R.step(2)
  R.step(30 * 60 * 20, 5)
  o.nosensor = true
  R.set_rtc(R.rtc() + 300)
  R.step(31 * 60 * 20, 5)
  eq(#E.log, 2, "the hourly check")
  R.step(10 * 60 * 20, 5)
  local g = gaps(R)
  check(#g >= 9 and g[#g] >= 6500 and g[#g] <= 6510, "the check failed: every 65 s again (" .. table.concat(g, " ") .. ")")
  count("hourly check fails")
end

do -- confirmed, the hourly check unanswered, ER or utc 0: the clock is still right, ask in an hour
  for _, mode in ipairs({ "silent", "er", "zero" }) do
    local R, E = live({ tz = 0 })
    R.step(2)
    if mode == "zero" then E.utc = 0 else E.mode = mode end
    R.step(60 * 60 * 20 + 20, 5)
    eq(#E.log, mode == "silent" and 3 or 2, mode .. ": the hourly check (+ one retry)")
    R.step(58 * 60 * 20, 5)
    eq(#E.log, mode == "silent" and 3 or 2, mode .. ": then quiet for an hour, no 65 s back-off")
    R.step(2 * 60 * 20, 5)
    eq(#E.log, mode == "silent" and 5 or 3, mode .. ": asked again an hour later")
  end
  count("confirmed: no answer")
end

do -- a model load reloads the script (storage/storage_common.cpp:310): it asks and pushes again at once
  local R, E = live({ tz = 3600 })
  R.step(2)
  R.step(20 * 60 * 20, 5)
  eq(#E.log, 1, "confirmed, quiet")
  R.set_rtc(R.rtc() + 3600) -- wrong by an hour meanwhile
  R.reload()
  R.step(2)
  eq(#E.log, 2, "reloaded: asks at once")
  eq(#R.pushes, 4, "and pushes")
  eq(R.rtc(), utc_now(R) + 3600, "EdgeTX corrected the clock")
  R.step(1400, 5)
  eq(#E.log, 2, "confirmed again")
  -- a reload before 61 s after power-on still waits for EdgeTX's first minute
  R = live({ tz = 0, t0 = 0 })
  E = esp(R, { utc = U0 })
  R.reload()
  R.step(1219, 5)
  eq(#E.log, 0, "nothing in the first 61 s")
  count("reload")
end

do -- the skipped minutes: confirmed, an hourly check at 23:59 UTC pushes nothing and waits another hour
  local R = radio({ t0 = 6100, rtc = OLD, tz = 0 })
  local base = secs(2026, 12, 13, 22, 59, 30)
  local E = esp(R, { utc = function() return base + (R.t - 6100) // 100 end })
  R.step(2)
  eq(R.adjusts, 1, "set at 22:59:30")
  R.step(61 * 60 * 20, 5)
  eq(#E.log, 2, "the hourly check at 23:59:30")
  eq(#R.pushes, 2, "nothing pushed at 23:59")
  R.step(58 * 60 * 20, 5)
  eq(#E.log, 2, "quiet for another hour")
  R.step(2 * 60 * 20, 5)
  eq(#E.log, 3, "asked at 00:59")
  eq(#R.pushes, 4, "pushed")
  count("confirmed: skipped minute")
end

do -- no getRtcTime (a radio without RTCLOCK): as before, every 65 s, no sensor scan
  local R = radio({ t0 = 6100 })
  local E = esp(R)
  R.step(1) R.step(10 * 60 * 20, 5)
  check(#E.log >= 9, "no RTC: every 65 s: " .. #E.log)
  eq(R.scans, 0, "no RTC: no sensor scan")
  count("no RTC")
end

C.report("test_tsync")
