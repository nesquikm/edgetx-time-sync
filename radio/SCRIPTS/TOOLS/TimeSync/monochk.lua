-- TimeSync monochrome tool, page Setup check (loaded by mono.lua, which passes T): what the LUA-only
-- route needs (docs/lua-only-route.md), from the radio's settings and the model. The Date sensor is
-- /SCRIPTS/FUNCTIONS/tsync.lua's: id 0x5453, subId 0, instance 1.
local T = ...
local wrap, match = T.wrap, string.match
local ID, INST = 0x5453, 1

-- /RADIO/radio.yml (EdgeTX writes it with 3 spaces a level): the Time zone, Adjust RTC, the LUA
-- and GPS ports, the Global Function that runs tsync (customFn: func PLAY_SCRIPT, def "tsync,<on>,<repeat>").
local function settings()
  local r = {}
  local f = io.open("/RADIO/radio.yml", "r")
  if not f then return nil end
  local blk, ent, buf, n = nil, nil, "", 0
  local function line(l)
    local ind, k, v = match(l, "^( *)([%w_]+):%s*(.-)%s*$")
    if not k then return end
    v = match(v, "^\"(.*)\"$") or v
    if ind == "" then
      blk = k
      if k == "timezone" then r.h = T.int(v)
      elseif k == "timezoneMinutes" then r.m = T.int(v)
      elseif k == "adjustRTC" then r.adj = v
      elseif k == "radioGFDisabled" then r.gfoff = v end
    elseif v == "" then
      ent = k
      if blk == "customFn" then r[#r + 1] = {} end
    elseif blk == "serialPort" and k == "mode" and v == "LUA" then r.lua = ent
    elseif blk == "serialPort" and k == "mode" and v == "GPS" then r.gps = ent
    elseif blk == "customFn" and r[#r] then r[#r][k] = v end
  end
  while n < 65536 do
    local s = io.read(f, 256)
    if not s or s == "" then break end
    n = n + #s
    buf = buf .. s
    for l in string.gmatch(buf, "([^\r\n]*)[\r\n]") do if #l < 200 then line(l) end end
    buf = match(buf, "[^\r\n]*$")
    if #buf > 200 then buf = "" end
  end
  io.close(f)
  line(buf)
  r.tz = (r.h or 0) * 3600 + (r.m or 0) * 900
  local best = 0 -- the best tsync entry: on with switch ON (3), on (2), disabled (1)
  for _, e in ipairs(r) do
    local on = e.func == "PLAY_SCRIPT" and match(e.def or "", "^tsync,([01])")
    local rank = on and (on == "0" and 1 or e.swtch == "ON" and 3 or 2) or 0
    if rank > best then best, r.gf = rank, { on = on == "1", sw = e.swtch } end
  end
  return r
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

-- Setup check
local setup = {}

function setup.open() T.P.cfg = settings() end

function setup.lines(o)
  local P = T.P
  local c = P.cfg
  -- soft: a check only the LUA-only route needs, on a radio that also has GPS mode: "--", not "!!"
  local function item(ok, text, todo, soft)
    wrap(o, (ok and "ok " or soft and "-- " or "!! ") .. text)
    if not ok and todo then wrap(o, "   " .. todo) end
  end
  -- as selftest.lua's settings_warnings: a LUA port and no GPS port on a radio with GPS mode is most
  -- likely one connector on the GPS port route, switched to LUA for this tool: that leads, and the
  -- Global Function and the Date sensor are only the LUA-only route's
  local soft = c and (c.lua == "AUX1" or c.lua == "AUX2") and c.gps ~= "AUX1" and c.gps ~= "AUX2" and
    getTxGPS ~= nil and getTxGPS() ~= nil
  if not c then wrap(o, "Can't read /RADIO/radio.yml.") else
    -- as selftest.lua's What to check: GPS on an AUX port and no AUX port LUA is one connector on
    -- the GPS port route: that port goes to LUA for the tool, then back
    local aux = c.lua == "AUX1" or c.lua == "AUX2"
    item(aux, "LUA port: " .. (c.lua or "none"), (c.gps == "AUX1" or c.gps == "AUX2") and
      ("SYS > Hardware: " .. c.gps .. " (GPS now) = LUA for this tool, then back to GPS") or
      "SYS > Hardware: AUX = LUA")
    if soft then
      wrap(o, "One connector, normally GPS? Set " .. c.lua .. " back to GPS after this tool: " ..
        "nothing else is needed.")
    end
    item(c.adj == "1", "Adjust RTC", "Radio setup: Adjust RTC ON")
    if soft then wrap(o, "Only for the LUA-only route (no GPS mode, or chosen):") end
    local g = c.gf
    item(c.gfoff ~= "1" and g and g.on and g.sw == "ON", "Global Function tsync", c.gfoff == "1" and
      "the radio's Global Functions are off: turn them on" or
      g and (g.on and ("its switch is " .. tostring(g.sw) .. ": set ON") or "enable it")
      or "SYS > Global Functions: ON, Lua Script, tsync", soft)
  end
  local slot, free = sensor()
  item(slot ~= nil, "Date sensor (this model)", model.setSensor and (free and "ENTER: create it" or "no free slot")
    or "Telemetry: Discover new sensors while tsync runs, or add Custom id 5453 instance 1", soft)
  wrap(o, "The model must not turn Global Functions off.")
  if P.msg then wrap(o, P.msg) end
end

function setup.enter()
  local slot, free = sensor()
  if slot or not free or not model.setSensor then return end
  T.P.msg = model.setSensor(free, { name = "Date", unit = UNIT_DATETIME, id = ID, subId = 0, instance = INST }) and
    "Created." or "EdgeTX refused."
end

return { setup = setup }
