-- TimeSync background clock (docs/lua-only-route.md): sets the radio's clock from the ESP32.
-- SD card: /SCRIPTS/FUNCTIONS/tsync.lua. Use: SYS > Global Functions: switch ON, Lua Script, tsync.
-- It asks the ESP32 for TIME over the LUA port (docs/lua-link.md section 4) and hands the answer to
-- EdgeTX as a Date telemetry value: with Adjust RTC on, EdgeTX sets its clock. About every 65 s until
-- the clock is confirmed right, then once an hour; from the start again whenever EdgeTX reloads it.
-- No time on the ESP32 yet: every 20 s while it still tries (also while it waits for a late retry),
-- hourly once it gave up (TIME's age 1).
-- Each model needs the sensor: id 0x5453, subId 0, instance 1 (type Custom, any name, e.g. "Date").
-- Kept small on purpose: it also runs on monochrome radios.

local ID, INST = 0x5453, 1 -- 0x5453 = "TS": outside every FrSky id range (0x5100-0x52FF is DIY)
local nxt, line, dl, tries, fails, buf, ok, chk = 0, nil, 0, 0, 0, "", false, 0
local lf, cr -- when a lone LF came (the ESP32's pin switch: its reply follows 100 ms later); the last read ended CR
local rid = getTime() % 0xFFFF

local function crc(s) -- CRC-16/CCITT-FALSE
  local c = 0xFFFF
  for i = 1, #s do
    c = c ~ (string.byte(s, i) << 8)
    for _ = 1, 8 do
      c = c << 1
      if c > 0xFFFF then c = (c ~ 0x1021) & 0xFFFF end
    end
  end
  return c
end

local function send(now)
  for _ = 1, 10 do -- drain: NMEA noise or old bytes waiting in the receive buffer
    local s = serialRead(64)
    if not s or s == "" then break end
  end
  buf, dl, tries, lf, cr = "", now + 100, tries + 1, nil, false
  serialWrite(line)
end

-- UTC -> EdgeTX's Date and Time values, integer maths only (EdgeTX floors floats silently).
-- Returns the ticks until the next request.
local function push(t, now)
  local s = t % 86400
  local h, mi = s // 3600, s % 3600 // 60
  if (h == 0 and mi == 0) or (h == 23 and mi == 59) then -- EdgeTX skips these minutes: ask at 00:01:01
    return (h == 0 and 6100 or 12100) - s % 60 * 100
  end
  local z = t // 86400 + 719468 -- days to a civil date (H. Hinnant)
  local doe = z % 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local m = mp < 10 and mp + 3 or mp - 9
  local y = yoe + z // 146097 * 400 + (m <= 2 and 1 or 0) - 2000
  if y < 24 or y > 99 then return 6500 end
  setTelemetryValue(ID, 0, INST, (y << 24) | (m << 16) | ((doy - (153 * mp + 2) // 5 + 1) << 8) | 0xFF,
    UNIT_DATETIME, 0, "Date")
  setTelemetryValue(ID, 0, INST, (h << 24) | (mi << 16) | ((s % 60) << 8), UNIT_DATETIME, 0, "Date")
  -- Right, once EdgeTX had the push: the radio's clock (local time) minus UTC now (t + the reply's age) is
  -- a time zone (within 14 h, a multiple of 15 min) give or take the 20 s EdgeTX leaves alone, and this
  -- model has the sensor. A clock a whole hour off passes too, so it never decides before a push.
  z = getRtcTime and getRtcTime() - t - (now - dl + 100) // 100
  ok = false
  if z and z >= -50420 and z <= 50420 and (z + 20) % 900 <= 40 then
    for i = 0, 99 do -- (only a Custom sensor has an id)
      local c = model.getSensor(i)
      if not c then break end
      if c.id == ID and c.instance == INST then ok = true break end
    end
  end
  return 6500
end

-- One reply line (no LF; noise without a line end may precede it). true when it answered our request.
local function reply(l, now)
  local id, rest, c = string.match(l, "TS1 (%x%x%x%x) (.+)%*(%x%x%x%x)$")
  if not id or tonumber(id, 16) ~= rid or string.upper(id .. c) ~= id .. c or
    crc("TS1 " .. id .. " " .. rest) ~= tonumber(c, 16) then return end
  line, fails, nxt = nil, 0, now + 6500
  local u = string.match(rest, "^OK ([1-9]%d*) %d$")
  if u and (#u < 10 or (#u == 10 and u <= "2147483647")) then
    nxt = now + push(tonumber(u), now)
  elseif rest == "OK 0 0" then
    nxt = now + 2000 -- the ESP32 has no time yet but still tries, or will (late retry): ask again in 20 s
  elseif rest == "OK 0 1" then
    nxt = now + 360000 -- it gave up for this power-up: ask again in an hour
  end -- else ER (portal open, old firmware) or malformed: ask again in 65 s
  return true
end

local function step()
  local now = getTime()
  if now < 6100 then return end -- EdgeTX ignores clock updates in the first 60 s after power-on
  if line then
    -- a reply read more than 0.5 s after the deadline may have waited in the buffer while this script
    -- didn't run (a colour tool paused it, Lua held up): too old to set a clock with
    for _ = 1, now <= dl + 50 and 8 or 0 do
      local s = serialRead() -- up to the first LF or CR
      if not s or s == "" then break end
      local e = string.byte(s, -1)
      if e == 10 and #s == 1 and not cr then lf = now end -- (an LF after a CR ends a CR LF line)
      cr = e == 13
      buf = buf .. s
      local l = string.match(buf, "^(.*)[\r\n]$")
      if l or #buf > 40 then buf = "" end -- a longer line is noise
      if l and reply(l, now) then return end
    end
    -- a lone LF just now: the reply is 100 ms behind it; a retry meanwhile would get a reply of its own,
    -- two in one burst, more than a monochrome radio's 31-byte buffer holds (bench, 2026-12-14)
    if now >= dl and not (lf and now < lf + 20) then
      if tries < 2 then send(now) return end -- one retry: the first reply after a pause may be lost
      line, fails = nil, fails + 1
      nxt = now + (fails < 5 and 6500 * fails or 30000) -- no ESP32 (or no LUA port): back off up to 5 min
    end
  elseif now >= nxt and (not ok or now >= chk) then -- right: only the hourly check
    rid = rid % 0xFFFF + 1
    local b = string.format("TS1 %04X TIME", rid)
    line, tries, chk = b .. string.format("*%04X\n", crc(b)), 0, now + 360000
    send(now)
  end
end

return { run = step, background = step }
