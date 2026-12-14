-- TimeSync monochrome tool, page Test clock (loaded by mono.lua, which passes T): the ESP32's UTC
-- against the radio's clock, and setting it now (tsync.lua, paused while a tool runs, would do it
-- once the tool ends: EdgeTX reloads the scripts then, lua/interface.cpp:1209, and tsync starts over).
-- The Date sensor is tsync.lua's: id 0x5453, subId 0, instance 1.
local T = ...
local wrap = T.wrap
local ID, INST = 0x5453, 1

local function civil(t) -- Unix seconds -> y, m, d, h, mi, s (H. Hinnant, integers only)
  local s = t % 86400
  local z = t // 86400 + 719468
  local doe = z % 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local m = mp < 10 and mp + 3 or mp - 9
  return yoe + z // 146097 * 400 + (m <= 2 and 1 or 0), m, doy - (153 * mp + 2) // 5 + 1,
    s // 3600, s % 3600 // 60, s % 60
end

local function hms(t) return string.format("%02d:%02d:%02d", t % 86400 // 3600, t % 3600 // 60, t % 60) end

local function radio_secs() -- the radio's clock: LOCAL time (EdgeTX keeps UTC + Time zone)
  if getRtcTime then
    local t = getRtcTime()
    if math.type(t) == "integer" then return t end
  end
  local d = getDateTime()
  local y, m = d.year, d.mon
  if m <= 2 then y = y - 1 end
  local era = y // 400
  local yoe = y - era * 400
  local doy = (153 * (m > 2 and m - 3 or m + 9) + 2) // 5 + d.day - 1
  return (era * 146097 + yoe * 365 + yoe // 4 - yoe // 100 + doy - 719468) * 86400 + d.hour * 3600 + d.min * 60 + d.sec
end

-- The Time zone (top-level timezone, timezoneMinutes of /RADIO/radio.yml: offset = h * 3600 +
-- m * 15 min, strhelpers.cpp:1335), or nil if the file can't be read.
local function tz()
  local f = io.open("/RADIO/radio.yml", "r")
  if not f then return nil end
  local h, m, tail, n = 0, 0, "", 0
  while n < 65536 do
    local s = io.read(f, 256)
    if not s or s == "" then break end
    n = n + #s
    s = tail .. s
    for k, v in string.gmatch(s, "[\r\n]timezone(%a*): *\"?(%-?%d+)\"?[\r\n]") do
      if k == "" then h = T.int(v) or 0 elseif k == "Minutes" then m = T.int(v) or 0 end
    end
    tail = string.sub(s, -40)
  end
  io.close(f)
  return h * 3600 + m * 900
end

local function sensor() -- -> the Date sensor's slot in this model, or nil and the first free slot
  local free
  for i = 0, 59 do
    local s = model.getSensor(i)
    if not s then break end
    if s.type == 0 and s.id == ID and s.instance == INST then return i end
    if not free and (s.name or "") == "" then free = i end
  end
  return nil, free
end

-- As tsync.lua: the date first, then the time; nothing at 00:00 and 23:59 UTC (EdgeTX skips them).
local function push(u)
  local y, m, d, h, mi, s = civil(u)
  if (h == 0 and mi == 0) or (h == 23 and mi == 59) or y < 2024 or y > 2099 then return false end
  setTelemetryValue(ID, 0, INST, ((y - 2000) << 24) | (m << 16) | (d << 8) | 0xFF, UNIT_DATETIME, 0, "Date")
  setTelemetryValue(ID, 0, INST, (h << 24) | (mi << 16) | (s << 8), UNIT_DATETIME, 0, "Date")
  return true
end

-- Test clock: TIME against the radio's clock; ENTER sets it now (tsync is paused while a tool runs).
local test = {}

function test.open()
  local P = T.P
  P.time, P.msg, P.ask, P.tz = nil, nil, true, tz()
end

function test.lines(o)
  local P = T.P
  local t = P.time
  if not t then wrap(o, P.msg or "Asking the ESP32 for the time...") return end
  local u = t.utc
  if u == 0 then wrap(o, "The ESP32 has no time yet (not synced): see Sync now.") return end
  local radio_utc = t.radio - (P.tz or 0)
  local d = radio_utc - u
  o[#o + 1] = "ESP32 UTC " .. hms(u)
  o[#o + 1] = "Radio UTC " .. hms(radio_utc)
  if not P.tz then wrap(o, "(radio.yml unreadable: Time zone taken as 0)") end
  local a = d < 0 and -d or d
  wrap(o, "Difference " .. (d < 0 and "-" or "+") .. (a < 60 and a .. " s" or a < 3600 and
    (a // 60 .. " min " .. a % 60 .. " s") or (a // 3600 .. " h " .. a % 3600 // 60 .. " min")))
  if a <= 20 then
    wrap(o, "Fine: EdgeTX leaves up to 20 s alone.")
  else
    if getTxGPS ~= nil and getTxGPS() ~= nil then -- GPS mode: maybe one connector on the GPS port route
      wrap(o, "EdgeTX corrects more than 20 s from GPS once the port is back to GPS, or when tsync sends " ..
        "the time (LUA-only route, Setup check).")
    else
      wrap(o, "EdgeTX corrects more than 20 s when tsync sends the time (Setup check): it starts over when " ..
        "you leave this tool.")
    end
    wrap(o, "ENTER: set the clock now.")
  end
  if P.msg then wrap(o, P.msg) end
end

function test.step(now)
  local P = T.P
  if P.ask and T.request("TIME", nil, function(res)
    if res.ok then P.time = { utc = T.int(res.f[1]) or 0, radio = radio_secs(), at = getTime() }
    else P.msg = T.err(res) end
  end) then P.ask = nil end
  if P.check and now >= P.check then -- 1.5 s after a push: did EdgeTX take it?
    P.check = nil
    local d = radio_secs() - (P.tz or 0) - (P.time.utc + (now - P.time.at) // 100)
    P.msg = (d <= 3 and d >= -3) and "EdgeTX set its clock." or "EdgeTX didn't take it: it takes one time a " ..
      "minute, not in its first minute, not at 00:00/23:59 UTC. Adjust RTC ON? Date sensor? (Setup check)"
  end
end

function test.enter()
  local P = T.P
  local t = P.time
  if not T.idle() then return end
  if not t or t.utc == 0 or P.check then return test.open() end
  -- push only a fresh time: ask again, push right after the reply
  T.request("TIME", nil, function(res)
    if not res.ok then P.msg = T.err(res) return end
    local u = T.int(res.f[1]) or 0
    local r = radio_secs()
    P.time = { utc = u, radio = r, at = getTime() }
    r = r - (P.tz or 0) - u
    if u == 0 or (r <= 20 and r >= -20) then return end -- nothing to set (EdgeTX would ignore it)
    if not sensor() then P.msg = "No Date sensor in this model: see Setup check." return end
    if push(u) then P.check, P.msg = getTime() + 150, "Sent the time to EdgeTX..."
    else P.msg = "Not now: EdgeTX skips 00:00 and 23:59 UTC." end
  end)
end

return { test = test }
