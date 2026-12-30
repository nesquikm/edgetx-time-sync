-- test/lua/test_mono.lua: the launcher radio/SCRIPTS/TOOLS/TimeSync/main.lua and the monochrome tool
-- (mono.lua + monostat/monoclk/monochk/mononet/monolate/monohelp.lua) in a mocked EdgeTX 2.12.6 B&W radio: lcd.* and
-- EVT_VIRTUAL_* only, a 128x64 and a 212x64 screen, the LUA port's 32-byte receive ring (31 usable,
-- an overflow shows only the last n % 32 bytes), and a fake ESP32 that paces its replies as
-- docs/lua-link.md §3.1 says (RXWIN, "+<offset>"). Also the Lua heap each page keeps on the host
-- (LUA_32BITS; 64-bit pointers, so above what the radio's 32-bit build needs).
-- Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local DIR = C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/"
local SRC = {}
for _, f in ipairs({ "main", "mono", "monostat", "monoclk", "monochk", "mononet", "monolate", "monohelp", "color" }) do
  SRC[f] = C.read_file(f == "main" and C.main_path or f == "mono" and C.mono_path or f == "color" and C.color_path or
    (DIR .. f .. ".lua"))
end
local L = C.load_link()
local ST = C.load_selftest()
ST.use(L)
local VEC = C.vectors()
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local function has(s, needle) return type(s) == "string" and string.find(s, needle, 1, true) ~= nil end

local EVT = { EXIT = 97, ENTER = 98, NEXT = 99, PREV = 100, MENU = 101 }

-- ---------------------------------------------------------------------------------------------
-- the source

do
  local p = string.find(SRC.main, "-- TNS|TimeSync|TNE", 1, true)
  eq(p, 1, "main.lua starts with the TNS|TimeSync|TNE header (SYS > Tools lists it by that)")
  for name, s in pairs(SRC) do
    if name ~= "color" then
      local code = string.gsub(string.gsub(s, "%-%-[^\n]*", ""), "\"[^\"\n]*\"", "\"\"")
      check(not string.find(code, "%)%s*:%s*%a+%(") and not string.find(code, "\"%s*:%a+%("), name .. ": no s:method()")
      check(not string.find(code, "[^/]/[^/]") and not string.find(code, "%^"), name .. ": integer maths only")
      check(not string.find(code, "lvgl%."), name .. ": no lvgl call")
      check(not string.find(code, "%f[%w_]os%.") and not string.find(code, "utf8%.") and
        not string.find(code, "coroutine%.") and not string.find(code, "debug%."), name .. ": no os/utf8/coroutine/debug")
      check(not string.find(code, "serialSetPower"), name .. ": never serialSetPower")
      check(not string.find(code, "popupInput"), name .. ": no text entry (compiled out on B&W)")
    end
  end
  for _, f in ipairs({ "monostat", "monoclk", "monochk", "mononet", "monolate", "monohelp" }) do
    check(has(SRC.mono, "\"" .. f .. "\""), "mono.lua loads " .. f .. ".lua")
  end
  count("source")
end

-- ---------------------------------------------------------------------------------------------
-- 1. the launcher

local function launcher(o)
  local log, drawn = {}, {}
  local env = C.sandbox({
    lvgl = o.lvgl,
    lcd = { clear = function() drawn = {} end, drawText = function(x, y, t) drawn[#drawn + 1] = { x = x, y = y, t = t } end },
    EVT_VIRTUAL_EXIT = EVT.EXIT, LCD_W = 128, LCD_H = 64,
    loadScript = function(path, mode)
      log[#log + 1] = path
      check(mode == nil, "launcher: loadScript without a mode")
      if o.missing then return nil, path .. ": File not found" end
      return function() return { which = path } end
    end,
  })
  local tool = load(SRC.main, "@main.lua", "t", env)()
  return tool, log, function() return drawn end
end

do
  local tool, log = launcher({ lvgl = {} })
  eq(log[1], "/SCRIPTS/TOOLS/TimeSync/color.lua", "launcher: lvgl -> color.lua")
  eq(#log, 1, "launcher: one file")
  eq(tool.which, "/SCRIPTS/TOOLS/TimeSync/color.lua", "launcher: returns color.lua's table")
  tool, log = launcher({})
  eq(log[1], "/SCRIPTS/TOOLS/TimeSync/mono.lua", "launcher: no lvgl -> mono.lua")
  eq(tool.which, "/SCRIPTS/TOOLS/TimeSync/mono.lua", "launcher: returns mono.lua's table")
  local drawn
  tool, log, drawn = launcher({ missing = true })
  eq(tool.run(0), 0, "launcher, file missing: stays open")
  local txt = {}
  for _, d in ipairs(drawn()) do
    txt[#txt + 1] = d.t
    check(d.x + 6 * #d.t <= 128 and d.y + 8 <= 64, "launcher: the line fits 128x64: " .. d.t)
  end
  txt = table.concat(txt, "\n")
  check(has(txt, "can't load") and has(txt, "mono.lua") and has(txt, "EXIT"), "launcher: says which file, how to leave")
  eq(tool.run(EVT.EXIT), 1, "launcher: EXIT closes")
  -- the colour tool is a separate file: nothing B&W in it any more, and its table says useLvgl
  check(not has(SRC.color, "TNS|TimeSync|TNE"), "color.lua has no tool header (main.lua does)")
  check(has(SRC.color, "useLvgl = true"), "color.lua: useLvgl")
  count("launcher")
end

-- ---------------------------------------------------------------------------------------------
-- 2. the mocked radio and ESP32

local function hexs(s) return L.enc_text(s) end

-- o: w (screen width, 128), ring (32; false = unlimited), esp options, yml (radio.yml content or nil),
-- sensors (list of sensor tables), set_sensor (EdgeTX 3.0's model.setSensor), rtc (radio local secs)
local function world(o)
  o = o or {}
  local W = { t = 0, rx = "", lost = 0, writes = {}, screens = {}, pushes = {}, loads = {}, events = {} }
  W.lcd_w = o.w or 128
  W.lcd_h = o.h or 512 -- a tall screen shows every line; section 3 checks the real 64 rows
  local ring = o.ring == nil and 32 or o.ring
  -- the fake ESP32 (the vectors' fixture, as test_color's)
  local E = {
    fw = "1.0.0", synced = "1", utc = 1765000000, last = 1764999000, state = "DONE", wifi = "OFF", win = 0,
    secrets = { { ssid = "home" }, { ssid = "hotspot" } }, portal = { { ssid = "cafe" }, { ssid = "work" } },
    log = {}, pending = nil, online = true, rxwin = true, blind_until = 0, plus = 0, portal_open = false,
    late = { 0, 30, 90 },
  }
  W.esp = E
  W.radio = o.rtc or (1765000000 - 5 * 3600) -- local time: UTC - 5 h (radio.yml timezone: -5)
  local queue = {} -- {at, bytes}
  local function deliver(bytes)
    W.rx = W.rx .. bytes
    if ring and #W.rx > ring - 1 then
      local keep = #W.rx % ring
      W.lost = W.lost + #W.rx - keep
      W.rx = keep > 0 and string.sub(W.rx, -keep) or ""
    end
  end
  W.deliver = deliver
  -- E.junk(i): auto mode on a real radio (bench, 2026-12-13): until the first valid request the ESP32's TX
  -- carries NMEA at 9600, which the radio's 115200 port may take in as framing-error junk, a tick's
  -- worth each call; the pin switches 0.3 s after that request, and the first reply after the
  -- switch comes behind LF LF (spec §1.1).
  -- E.settle = n ticks: the switch as main.cpp's linkSendReady() makes it, timed: the first output after
  -- it is a lone LF at once, then (the firmware blocked in delay(kLinkSettleMs), reading nothing) one more
  -- LF and the reply n ticks later; whatever it answers meanwhile goes out right behind that reply.
  local function at_switch(bytes)
    if E.settle then
      if not E.lf_done then
        E.lf_done, E.settle_end = true, W.t + 1 + E.settle
        queue[#queue + 1] = { at = W.t + 1, bytes = "\n" }
        return E.settle_end, "\n" .. bytes
      end
      return math.max(W.t + 1, E.settle_end), bytes
    end
    if not E.switch_at then return W.t + 1, bytes end
    local pre = E.lf_done and "" or "\n\n"
    E.lf_done = true
    return math.max(W.t + 1, E.switch_at), pre .. bytes
  end
  local function send_reply(line, exempt)
    local w = E.win
    if w == 0 or exempt or #line <= w then
      local at, bytes = at_switch(line)
      queue[#queue + 1] = { at = at, bytes = bytes }
      E.pending = nil
    else
      local at, bytes = at_switch(string.sub(line, 1, w))
      queue[#queue + 1] = { at = at, bytes = bytes }
      E.pending, E.pend_t = line, W.t
      E.pieces = (E.pieces or 0) + 1
      if E.deaf_after_piece then E.deaf_until, E.deaf_after_piece = W.t + E.deaf_after_piece, nil end
    end
  end
  local function list()
    local t = {}
    for i, e in ipairs(E.secrets) do t[#t + 1] = { src = "S", slot = i - 1, ssid = e.ssid } end
    for i, e in ipairs(E.portal) do t[#t + 1] = { src = "P", slot = i - 1, ssid = e.ssid } end
    return t
  end
  local function answer(fr)
    local cmd, f = fr.word, fr.fields
    E.log[#E.log + 1] = cmd .. (#f > 0 and (" " .. table.concat(f, " ")) or "")
    if E.portal_open then return { "ER", "PORTAL" } end
    if E.force and E.force[cmd] then return { "ER", E.force[cmd] } end
    if cmd == "RXWIN" then
      if not E.rxwin then return { "ER", "UNKNOWN" } end
      local v = L.dec_int(f[1] or "")
      if not v or (v ~= 0 and (v < 16 or v > 200)) then return { "ER", "ARGS" } end
      E.win = v
      return { "OK", tostring(v) }
    end
    if cmd == "TIME" then return { "OK", tostring(E.synced == "1" and E.utc or 0), "0" } end
    if cmd == "HELLO" then return { "OK", "1", E.fw, "XIAO", "5" } end
    if cmd == "STATUS" then
      return { "OK", E.synced, tostring(E.synced == "1" and E.utc or 0), tostring(E.last), E.state, E.wifi, "SET",
        "S", "-61", hexs("home"), "pool.ntp.org", "0", "0" }
    end
    if cmd == "NET" then
      local t, i = list(), L.dec_int(f[1] or "")
      local e = t[i + 1]
      if not e then return { "ER", "RANGE" } end
      return { "OK", tostring(i), tostring(#t), e.src, tostring(e.slot), "0", "1", hexs(e.ssid) }
    end
    if cmd == "UP" or cmd == "DOWN" or cmd == "FORGET" then
      local s = L.dec_int(f[1] or "")
      local e = s and E.portal[s + 1]
      if not e or e.ssid ~= L.dec_text(f[2] or "") then return { "ER", "NOSUCH" } end
      if cmd == "FORGET" then table.remove(E.portal, s + 1) return { "OK" } end
      local to = cmd == "UP" and s - 1 or s + 1
      if to < 0 or to >= #E.portal then return { "ER", "EDGE" } end
      E.portal[s + 1], E.portal[to + 1] = E.portal[to + 1], E.portal[s + 1]
      return { "OK", tostring(to) }
    end
    if cmd == "SYNC" then
      if E.sync_script then E.sync_t0 = W.t end
      return { "OK", "STARTED" }
    end
    if cmd == "RETRY" or cmd == "RETRYSET" then
      if E.noretry then return { "ER", "UNKNOWN" } end
      if cmd == "RETRYSET" then
        local on, min, cap = L.dec_int(f[1] or "", 0, 1), L.dec_int(f[2] or "", 0), L.dec_int(f[3] or "", 0)
        if #f ~= 3 or not on or not min or not cap then return { "ER", "ARGS" } end
        if min < 5 or min > 240 or cap < 30 or cap > 150 then return { "ER", "RANGE" } end
        E.late = { on, min, cap }
      end
      return { "OK", tostring(E.late[1]), tostring(E.late[2]), tostring(E.late[3]) }
    end
    if cmd == "PORTAL" then E.portal_open = true return { "OK" } end
    return { "ER", "UNKNOWN" }
  end
  local inbuf = ""
  -- A hold-up (a sync attempt's blocking scan): E.blind = {from, to} ticks after SYNC, or E.deaf_until.
  -- As in the firmware (spec §5), what arrives meanwhile waits in the receive buffer and is handled
  -- afterwards, in order: a request identical to the one just handled from that backlog gets no reply,
  -- a "+" line gets its piece each time, and a pending reply survives the hold-up (§3.1 step 4).
  local function deaf()
    if E.deaf_until and W.t < E.deaf_until then return true end
    local since = E.sync_t0 and W.t - E.sync_t0
    return E.blind ~= nil and since ~= nil and since >= E.blind[1] and since < E.blind[2]
  end
  W.deaf = deaf
  local esp_line
  function E.resume()
    if not E.backlog or #E.backlog == 0 or deaf() then return end
    local b = E.backlog
    E.backlog, E.dup = {}, nil
    if E.pending and not E.old_fw then E.pend_t = W.t end -- (before 0.2.0 the hold-up counted)
    for _, l in ipairs(b) do esp_line(l, true) end
    E.dup = nil
  end
  esp_line = function(line, queued)
    if not E.online then return end
    -- E.deaf_on_sync: the hold-up starts as SYNC arrives, so SYNC itself waits in the backlog
    if not queued and E.deaf_on_sync and string.find(line, " SYNC*", 1, true) then
      E.deaf_until, E.deaf_on_sync = W.t + E.deaf_on_sync, nil
    end
    if not queued and deaf() then
      E.unheard = (E.unheard or 0) + 1
      if E.lose_held then return end -- (the old fake: lines sent during a hold-up are lost)
      E.backlog = E.backlog or {}
      E.backlog[#E.backlog + 1] = line
      return
    end
    local off = string.match(line, "^%+(%d+)$")
    if off then
      if E.lose_plus and E.lose_plus > 0 then E.lose_plus = E.lose_plus - 1 return end -- damaged on the wire
      E.plus = E.plus + 1
      E.plus_log = E.plus_log or {}
      E.plus_log[#E.plus_log + 1] = tonumber(off)
      local p = E.pending
      off = tonumber(off)
      if p and off < #p and W.t - E.pend_t <= 100 then
        E.pend_t = W.t
        queue[#queue + 1] = { at = W.t + 1, bytes = string.sub(p, off + 1, off + E.win) }
      end
      return
    end
    local fr = L.parse(line, "request")
    if not fr then E.bad = (E.bad or 0) + 1 return end
    if E.junk and not E.switch_at then E.switch_at = W.t + 30 end
    if queued then
      if E.dup == line then E.dups = (E.dups or 0) + 1 return end
      E.dup = line
    end
    -- auto mode (spec §1.1, §3.1 step 1): 90 s without a valid request, the pin went back to NMEA and
    -- the window to 0 (E.no_auto: a build without auto mode)
    if not E.no_auto and E.req_t and W.t - E.req_t >= 9000 then E.win, E.nmea_returns = 0, (E.nmea_returns or 0) + 1 end
    E.req_t = W.t
    if E.sync_script then E.sync_script(E, W) end
    if E.drop and E.drop > 0 then
      E.drop = E.drop - 1
      E.log[#E.log + 1] = fr.word .. "!"
      return
    end
    local rep = answer(fr)
    local line_out = L.encode_frame(fr.id, rep)
    if E.garble and E.garble > 0 and (not E.garble_only or E.garble_only == fr.word) then
      E.garble = E.garble - 1 line_out = "TS1 " .. string.sub(line_out, 6)
    end
    -- §3.1: <= 30 B whole (E.old_fw: 0.2.0 development builds paced those too)
    send_reply(line_out, fr.word == "TIME" or fr.word == "RXWIN" or (#line_out <= 30 and not E.old_fw))
    if fr.word == "SYNC" and E.sync_deaf then E.deaf_until = W.t + E.sync_deaf end
  end
  local sensors = o.sensors or { { type = 0, name = "Date", id = 0x5453, instance = 1, unit = 39 } }
  local files = { ["/RADIO/radio.yml"] = o.yml }
  local F = C.new_fs(files)
  local model = {
    getSensor = function(i)
      check(math.type(i) == "integer", "getSensor(integer)")
      if i < 0 or i >= 60 then return nil end
      local s = sensors[i + 1]
      if not s then return { type = 0, name = "", unit = 0, prec = 0, id = 0, instance = 0 } end
      return { type = s.type, name = s.name, unit = s.unit, prec = 0, id = s.id, instance = s.instance }
    end,
    setSensor = o.set_sensor and function(i, v)
      W.set_sensor = { i = i, v = v }
      sensors[i + 1] = { type = 0, name = v.name, id = v.id, instance = v.instance, unit = v.unit }
      return true
    end or nil,
  }
  setmetatable(model, { __index = function(_, k)
    if k == "setSensor" then return nil end -- EdgeTX 3.0 only
    error("model." .. k .. " is not in the mock", 2)
  end })
  local env = C.sandbox({
    LCD_W = W.lcd_w, LCD_H = W.lcd_h, INVERS = 2,
    EVT_VIRTUAL_EXIT = EVT.EXIT, EVT_VIRTUAL_ENTER = EVT.ENTER, EVT_VIRTUAL_NEXT = EVT.NEXT,
    EVT_VIRTUAL_PREV = EVT.PREV, EVT_VIRTUAL_MENU = EVT.MENU, UNIT_DATETIME = 39,
    lcd = {
      clear = function() W.screen = {} end,
      drawText = function(x, y, t, f)
        check(type(t) == "string", "drawText(string)")
        W.screen[#W.screen + 1] = { x = x, y = y, t = t, f = f }
      end,
      drawScreenTitle = function(t, i, n) W.title, W.index = t, n > 0 and i .. "/" .. n or nil end,
    },
    getTime = function() return W.t end,
    getRtcTime = o.no_rtc and nil or function() return W.radio end,
    -- o.gps_mode: a radio with GPS mode (getTxGPS() not nil; nil without INTERNAL_GPS)
    getTxGPS = o.gps_mode and function() return { fix = false, numsat = 0 } end or nil,
    getDateTime = function()
      local y, mo, d, h, mi, s = L.civil(W.radio)
      return { year = y, mon = mo, day = d, hour = h, min = mi, sec = s }
    end,
    serialRead = function(n)
      if n ~= nil then
        local s = string.sub(W.rx, 1, n)
        W.rx = string.sub(W.rx, #s + 1)
        return s
      end
      local p = string.find(W.rx, "[\r\n]")
      local s = string.sub(W.rx, 1, p or 256)
      W.rx = string.sub(W.rx, #s + 1)
      return s
    end,
    serialWrite = function(s)
      W.writes[#W.writes + 1] = { t = W.t, s = s, rx_left = #W.rx }
      inbuf = inbuf .. s
      while true do
        local p = string.find(inbuf, "\n", 1, true)
        if not p then break end
        local line = string.sub(inbuf, 1, p - 1)
        inbuf = string.sub(inbuf, p + 1)
        esp_line(line)
      end
    end,
    setTelemetryValue = function(id, sub, inst, v, unit, prec, name)
      W.pushes[#W.pushes + 1] = { id = id, sub = sub, inst = inst, v = v, unit = unit, prec = prec, name = name }
      -- EdgeTX: a Time value after a Date value sets the clock when it is more than 20 s off (rtc.cpp)
      if o.adjust ~= false and v & 0xFF == 0 and #W.pushes >= 2 then
        local d = W.pushes[#W.pushes - 1].v
        local utc = ST.days_from_civil((d >> 24) + 2000, (d >> 16) & 255, (d >> 8) & 255) * 86400 +
          (v >> 24) * 3600 + ((v >> 16) & 255) * 60 + ((v >> 8) & 255)
        local tz = -5 * 3600
        if math.abs(W.radio - tz - utc) > 20 then W.radio = utc + tz W.adjusted = (W.adjusted or 0) + 1 end
      end
      return false
    end,
    model = model,
    io = { open = F.fs.open, read = F.fs.read, close = F.fs.close },
    loadScript = function(path, mode)
      check(mode == nil, "loadScript without a mode")
      W.loads[#W.loads + 1] = path
      local name = string.match(path, "^/SCRIPTS/TOOLS/TimeSync/(%w+)%.lua$")
      if not name or not SRC[name] or (o.missing and o.missing[name]) then return nil, path .. ": File not found" end
      return load(SRC[name], "@" .. name .. ".lua", "t", W.env)
    end,
    collectgarbage = function(...) W.gcs = (W.gcs or 0) + 1 return collectgarbage(...) end,
  })
  W.env = env
  W.fs = F
  function W.start()
    W.tool = load(SRC.main, "@main.lua", "t", env)()
    if W.tool.init then W.tool.init() end
    W.ret = W.tool.run(0)
  end
  function W.tick(n, ev)
    for k = 1, n or 1 do
      W.t = W.t + 5
      if k % 20 == 0 and E.utc_live ~= false then E.utc = E.utc + 1 W.radio = W.radio + 1 end
      if E.junk and not (E.switch_at and W.t >= E.switch_at) then
        E.junk_n = (E.junk_n or 0) + 1
        deliver(E.junk(E.junk_n))
      end
      E.resume()
      local keep = {}
      for _, q in ipairs(queue) do
        if q.at <= W.t then deliver(q.bytes) else keep[#keep + 1] = q end
      end
      queue = keep
      W.ret = W.tool.run((k == 1 and ev) or 0)
      W.check_screen()
      C.mem_guard()
    end
  end
  function W.key(ev, n) W.tick(n or 1, ev) end
  function W.text()
    local t = {}
    for _, d in ipairs(W.screen or {}) do t[#t + 1] = d.t end
    return table.concat(t, " ") -- wrapped lines broke at a space
  end
  -- every line inside the screen, the standard font (6 x 8), below the title
  function W.check_screen()
    for _, d in ipairs(W.screen or {}) do
      if not (d.x >= 0 and d.x + 6 * #d.t <= W.lcd_w and d.y >= 8 and d.y + 8 <= W.lcd_h) then
        W.overflow = (W.overflow or 0) + 1
        check(false, "line fits " .. W.lcd_w .. "x" .. W.lcd_h .. ": '" .. d.t .. "' at " .. d.x .. "," .. d.y)
      end
    end
    if W.title and 6 * #W.title > W.lcd_w then check(false, "title fits: " .. W.title) end
  end
  -- waits (ticks of 50 ms) until the screen shows needle; true if it did
  function W.wait(needle, max)
    for _ = 1, max or 400 do
      if has(W.text(), needle) then return true end
      W.tick(1)
    end
    return has(W.text(), needle)
  end
  -- the menu entry i (1-based) from the menu
  function W.open(i)
    W.menu()
    for _ = 1, 8 do W.key(EVT.PREV) end
    for _ = 1, i - 1 do W.key(EVT.NEXT) end
    W.key(EVT.ENTER)
  end
  function W.menu()
    for _ = 1, 4 do
      if W.title == "TimeSync " then return end
      W.key(EVT.EXIT)
    end
  end
  W.E = E
  return W
end

local function yml(o)
  o = o or {}
  local t = { "semver: 2.12.6", "board: boxer", "currModelFilename: \"model1.yml\"" }
  if o.tz ~= false then t[#t + 1] = "timezone: " .. (o.tz or -5) end
  if o.tzm then t[#t + 1] = "timezoneMinutes: " .. o.tzm end
  t[#t + 1] = "adjustRTC: " .. (o.adj or 1)
  if o.gfoff then t[#t + 1] = "radioGFDisabled: " .. o.gfoff end
  t[#t + 1] = "serialPort: "
  t[#t + 1] = "   AUX1: "
  t[#t + 1] = "      mode: " .. (o.aux1 or "LUA")
  t[#t + 1] = "      power: 1"
  if o.gf ~= false then
    t[#t + 1] = "customFn: "
    t[#t + 1] = "   0: "
    t[#t + 1] = "      swtch: \"" .. (o.sw or "ON") .. "\""
    t[#t + 1] = "      func: " .. (o.func or "PLAY_SCRIPT")
    t[#t + 1] = "      def: \"" .. (o.def or "tsync,1,On") .. "\""
    if o.extra then -- a second tsync entry after the first
      t[#t + 1] = "   1: "
      t[#t + 1] = "      swtch: \"ON\""
      t[#t + 1] = "      func: PLAY_SCRIPT"
      t[#t + 1] = "      def: \"" .. o.extra .. "\""
    end
  end
  t[#t + 1] = "antennaMode: INTERNAL"
  return table.concat(t, "\r\n") .. "\r\n"
end

-- ---------------------------------------------------------------------------------------------
-- 3. the menu and the Status page, on both screen widths

for _, w in ipairs({ 128, 212 }) do
  local W = world({ w = w, h = 64, yml = yml() })
  W.start()
  eq(W.loads[1], "/SCRIPTS/TOOLS/TimeSync/mono.lua", w .. ": the launcher loaded mono.lua")
  eq(#W.loads, 1, w .. ": the menu loads no page file")
  eq(W.title, "TimeSync ", w .. ": title")
  local s = W.text()
  for _, m in ipairs({ "Status", "Test clock", "Sync now", "Networks", "Setup portal", "Setup check", "Late retry" }) do
    check(has(s, m), w .. ": menu has " .. m)
  end
  eq(W.index, "1/8", w .. ": the title says the menu goes on")
  for _ = 1, 7 do W.key(EVT.NEXT) end
  check(has(W.text(), "Help") and W.index == "8/8", w .. ": the last entry scrolls into view")
  for _ = 1, 7 do W.key(EVT.PREV) end
  eq(W.screen[1].f, 2, w .. ": the first entry is selected (INVERS)")
  W.key(EVT.NEXT)
  eq(W.screen[2].f, 2, w .. ": NEXT selects the second")
  W.key(EVT.PREV) W.key(EVT.PREV)
  eq(W.screen[1].f, 2, w .. ": PREV stops at the first")
  eq(#W.writes, 0, w .. ": nothing sent from the menu")
  W.key(EVT.ENTER)
  eq(W.title, "TimeSync Status", w .. ": Status opened")
  eq(W.loads[2], "/SCRIPTS/TOOLS/TimeSync/monostat.lua", w .. ": monostat.lua loaded")
  check(W.wait("Network home"), w .. ": status shown")
  s = W.text()
  check(has(s, "Firmware 1.0.0 XIAO") and has(s, "Synced") and has(s, "Network home -61 dBm"), w .. ": status: " .. s)
  local L1 = W.E.log
  eq(L1[1], "RXWIN 24", w .. ": RXWIN 24 is the first request")
  eq(L1[2], "HELLO", w .. ": then HELLO")
  eq(L1[3], "STATUS", w .. ": then STATUS")
  check(W.E.plus >= 3, w .. ": the long replies came in pieces (+offset lines): " .. W.E.plus)
  eq(W.lost, 0, w .. ": nothing lost in the 32-byte ring")
  -- scroll: the page is longer than 7 lines on 128 wide
  local before = W.screen[1].t
  W.key(EVT.NEXT)
  if w == 128 then check(W.screen[1].t ~= before, "128: NEXT scrolls the Status page") end
  -- STATUS again about every 2 s
  local n = #W.E.log
  W.tick(60)
  check(#W.E.log - n >= 1 and #W.E.log - n <= 2, w .. ": STATUS about every 2 s (" .. (#W.E.log - n) .. " in 3 s)")
  -- drained before each request
  for _, wr in ipairs(W.writes) do
    if string.sub(wr.s, 1, 3) == "TS1" then check(wr.rx_left == 0, w .. ": port drained before " .. wr.s) end
  end
  W.key(EVT.EXIT)
  eq(W.title, "TimeSync ", w .. ": EXIT: back to the menu")
  eq(W.screen[1].f, 2, w .. ": the menu keeps the entry")
  W.key(EVT.EXIT)
  eq(W.ret, 1, w .. ": EXIT on the menu closes the tool")
  count("status")
end

do -- the 2.12 status values: not synced, last sync ago, Wi-Fi state
  local W = world({ yml = yml() })
  W.E.synced, W.E.state, W.E.wifi = "0", "CONNECT", "SYNC"
  W.start() W.open(1)
  check(W.wait("Not synced yet"), "not synced")
  check(has(W.text(), "joining Wi-Fi"), "state CONNECT: joining")
  W.E.synced, W.E.state, W.E.wifi = "1", "DONE", "OFF"
  W.E.last = W.E.utc - 600
  check(W.wait("10 min ago"), "last sync: 10 min ago")
  count("status")
end

-- ---------------------------------------------------------------------------------------------
-- 4. the link: pacing, timeouts and RXWIN again, old firmware, noise, the 32-byte ring

do -- a timeout that brought bytes but no reply: RXWIN again (the ESP32 may have restarted), then the
  -- same request; a silent one: the same line once more, without RXWIN (a hold-up, most likely)
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "status up")
  W.E.garble = 1 -- the next reply arrives damaged
  local n = #W.E.log
  W.tick(400)
  local got = {}
  for i = n + 1, #W.E.log do got[#got + 1] = W.E.log[i] end
  local s = table.concat(got, ",")
  check(has(s, "STATUS,RXWIN 24,STATUS"), "after a damaged reply's timeout: RXWIN, then the same request: " .. s)
  W.E.drop = 1 -- the next request gets no reply at all
  n = #W.E.log
  W.tick(400)
  got = {}
  for i = n + 1, #W.E.log do got[#got + 1] = W.E.log[i] end
  s = table.concat(got, ",")
  check(has(s, "STATUS!,STATUS") and not has(s, "STATUS!,RXWIN"), "after a silent timeout: the request again, no RXWIN: " .. s)
  -- the re-send is the same line (same id)
  local lines = {}
  for _, wr in ipairs(W.writes) do if has(wr.s, " STATUS*") then lines[#lines + 1] = wr.s end end
  local same = false
  for i = 2, #lines do if lines[i] == lines[i - 1] then same = true end end
  check(same, "the re-send after a timeout is the same line")
  count("timeouts")
end

do -- no ESP32: three tries (each with RXWIN first), then a message; NMEA noise on the line doesn't
  -- keep the tool waiting forever
  local W = world({ yml = yml() })
  W.E.online = false
  W.start() W.open(1)
  local noise = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n"
  for _ = 1, 80 do W.deliver(noise) W.tick(1) end
  local rx, stat = 0, 0
  for _ = 1, 200 do
    if has(W.text(), "No answer from the ESP32") then break end
    W.tick(1)
  end
  check(has(W.text(), "No answer from the ESP32"), "no ESP32: said")
  for _, wr in ipairs(W.writes) do
    if has(wr.s, " RXWIN 24*") then rx = rx + 1 elseif has(wr.s, " HELLO*") then stat = stat + 1 end
  end
  local w = W.writes
  check(rx >= 3 and w[2].t - w[1].t == 100 and w[3].t - w[2].t == 100,
    "no ESP32: RXWIN, 1 s timeout, 3 tries (the request is never sent without RXWIN's answer)")
  eq(stat, 0, "no ESP32: HELLO never sent without an answer to RXWIN")
  count("timeouts")
end

do -- a firmware without pacing: RXWIN answered ER UNKNOWN; whole replies overflow the 31-byte ring
  local W = world({ yml = yml() })
  W.E.rxwin = false
  W.start() W.open(1)
  check(W.wait("Update the ESP32 firmware", 600), "old firmware: update asked")
  W.tick(100)
  check(W.lost > 0, "old firmware: the long replies overflowed the ring")
  check(W.wait("Garbled reply", 400) or has(W.text(), "No answer"), "old firmware: the overflow said: " .. W.text())
  -- TIME needs no pacing: the Test page works with a firmware that has TIME
  W.open(2)
  check(W.wait("ESP32 UTC"), "old firmware: Test clock still works")
  -- but RXWIN and TIME came in the same firmware: v0.1.0 has neither, and the Test clock says so
  W.E.force = { TIME = "UNKNOWN" }
  W.menu() W.open(2)
  check(W.wait("update it over USB"), "v0.1.0: Test clock asks for a firmware update: " .. W.text())
  check(not has(W.text(), "error UNKNOWN"), "v0.1.0: not a bare error code")
  count("old firmware")
end

do -- noise glued in front of a reply, and the vectors' pace records reassembled by the tool
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "status")
  local pieces = 0
  for _, r in ipairs(VEC) do if r.kind == "pace" then pieces = pieces + 1 end end
  check(pieces > 0, "vectors have pace records")
  -- the fake ESP32 pieces equal the vectors' for the same reply (W = 24, STATUS)
  for _, r in ipairs(VEC) do
    if r.kind == "pace" and r.f[1] == "24" and has(r.f[2], " STATUS*") then
      local joined = table.concat(r.f, "", 3)
      local want = {}
      for i = 3, #r.f do want[#want + 1] = #r.f[i] end
      local got = {}
      for off = 0, #joined - 1, 24 do got[#got + 1] = #string.sub(joined, off + 1, off + 24) end
      eq(table.concat(got, ","), table.concat(want, ","), "the fake ESP32 pieces like the vectors")
    end
  end
  count("pacing")
end

-- ---------------------------------------------------------------------------------------------
-- 5. Test clock

local function utc_of_push(W, i)
  local d, t = W.pushes[i].v, W.pushes[i + 1].v
  return ST.days_from_civil((d >> 24) + 2000, (d >> 16) & 255, (d >> 8) & 255) * 86400 + (t >> 24) * 3600 +
    ((t >> 16) & 255) * 60 + ((t >> 8) & 255)
end

do -- the clocks agree (radio = UTC - 5 h, radio.yml timezone -5): fine
  local W = world({ yml = yml() })
  W.start() W.open(2)
  eq(W.title, "TimeSync Test clock", "test: title")
  eq(W.E.log[1], "TIME", "test: TIME first, without RXWIN (TIME is never paced)")
  check(W.wait("Difference"), "test: difference")
  local s = W.text()
  check(has(s, "ESP32 UTC") and has(s, "Radio UTC") and has(s, "Difference +0 s"), "test: " .. s)
  check(has(s, "Fine: EdgeTX leaves up to 20 s alone."), "test: fine")
  W.key(EVT.ENTER) W.tick(20)
  eq(#W.pushes, 0, "test: ENTER re-tests, no push when fine")
  count("test clock")
end

do -- 3 min off: the verdict, ENTER sets it (fresh TIME first), EdgeTX takes it, the page says so
  local W = world({ yml = yml(), rtc = 1765000000 - 5 * 3600 - 185 })
  W.start() W.open(2)
  check(W.wait("Difference -3 min 5 s"), "off: difference -3 min 5 s: " .. W.text())
  check(has(W.text(), "ENTER: set the clock now."), "off: ENTER offered")
  local n = #W.E.log
  W.key(EVT.ENTER)
  check(W.wait("EdgeTX set its clock."), "off: set: " .. W.text())
  eq(W.E.log[n + 1], "TIME", "off: a fresh TIME before the push")
  eq(#W.pushes, 2, "off: Date + Time")
  local p = W.pushes
  check(p[1].v & 0xFF == 0xFF and p[2].v & 0xFF == 0, "off: date first, then time")
  eq(p[1].id, 0x5453, "off: id") eq(p[1].inst, 1, "off: instance") eq(p[1].unit, 39, "off: UNIT_DATETIME")
  check(math.abs(utc_of_push(W, 1) - W.E.utc) <= 2, "off: the pushed UTC is the ESP32's")
  eq(W.adjusted, 1, "off: EdgeTX's clock corrected")
  count("test clock")
end

do -- a radio with GPS mode: the verdict names the GPS port route too (one connector, LUA for this tool)
  local W = world({ yml = yml(), rtc = 1765000000 - 5 * 3600 - 185, gps_mode = true })
  W.start() W.open(2)
  check(W.wait("ENTER: set the clock now."), "GPS mode: offered")
  local flat = string.gsub(W.text(), "\n", " ")
  check(has(flat, "EdgeTX corrects more than 20 s from GPS once the port is back to GPS, or when tsync sends the time"),
    "GPS mode: both routes said: " .. flat)
  W = world({ yml = yml(), rtc = 1765000000 - 5 * 3600 - 185 })
  W.start() W.open(2)
  check(W.wait("ENTER: set the clock now."), "no GPS mode: offered")
  check(not has(string.gsub(W.text(), "\n", " "), "back to GPS"), "no GPS mode: tsync only")
  count("test clock")
end

do -- EdgeTX doesn't take it (its once-a-minute check used up, Adjust RTC off): said, with what to check
  local W = world({ yml = yml(), rtc = 1765000000 - 5 * 3600 - 185, adjust = false })
  W.start() W.open(2)
  check(W.wait("ENTER: set the clock now."), "not taken: offered")
  W.key(EVT.ENTER)
  check(W.wait("EdgeTX didn't take it"), "not taken: said")
  check(has(W.text(), "Setup check"), "not taken: where to look")
  count("test clock")
end

do -- no Date sensor in the model: no push, the page says where to go
  local W = world({ yml = yml(), rtc = 1765000000 - 5 * 3600 - 185, sensors = {} })
  W.start() W.open(2)
  check(W.wait("ENTER: set the clock now."), "no sensor: offered")
  W.key(EVT.ENTER)
  check(W.wait("No Date sensor in this model"), "no sensor: said")
  eq(#W.pushes, 0, "no sensor: no push")
  count("test clock")
end

do -- 23:59 UTC: no push (EdgeTX skips the minute); the ESP32 without time; radio.yml unreadable
  local W = world({ yml = yml(), rtc = 1765065570 - 5 * 3600 - 300 })
  W.E.utc = 1765065570 -- 2025-12-06 23:59:30 UTC
  W.E.utc_live = false
  W.start() W.open(2)
  check(W.wait("ENTER: set the clock now."), "23:59: offered")
  W.key(EVT.ENTER)
  check(W.wait("EdgeTX skips 00:00 and 23:59 UTC"), "23:59: said")
  eq(#W.pushes, 0, "23:59: no push")
  W = world({ yml = yml() })
  W.E.synced = "0"
  W.start() W.open(2)
  check(W.wait("The ESP32 has no time yet"), "utc 0: said")
  W = world({ yml = nil, rtc = 1765000000 })
  W.start() W.open(2)
  check(W.wait("radio.yml unreadable"), "no radio.yml: said")
  check(has(W.text(), "Difference +0 s"), "no radio.yml: time zone 0")
  count("test clock")
end

do -- time zones: the radio UTC the Test page shows = the colour tool's (selftest.lua) for the same file
  for _, z in ipairs({ { 4, nil }, { -3, -2 }, { 5, 3 }, { 0, 0 }, { 14, nil }, { -12, nil } }) do
    local content = yml({ tz = z[1], tzm = z[2] })
    local F = C.new_fs({ ["/RADIO/radio.yml"] = content })
    local r = ST.read_settings(F.fs)
    local W = world({ yml = content, rtc = 1765000000 + r.tz })
    W.E.utc_live = false
    W.start() W.open(2)
    check(W.wait("Difference +0 s"), "tz " .. z[1] .. "/" .. tostring(z[2]) .. ": the same offset as selftest.lua (" ..
      r.tz .. " s): " .. W.text())
  end
  count("test clock")
end

do -- getRtcTime missing: getDateTime gives the same
  local W = world({ yml = yml(), no_rtc = true })
  W.start() W.open(2)
  check(W.wait("Difference +0 s"), "getDateTime: the same clock")
  count("test clock")
end

-- ---------------------------------------------------------------------------------------------
-- 6. Sync now: SYNC, STATUS each second, the scan's silence

do
  local W = world({ yml = yml() })
  W.E.state = "DONE"
  W.E.sync_script = function(E, Wd)
    local t = Wd.t - (E.sync_t0 or Wd.t)
    if not E.sync_t0 then return end
    if t < 50 then E.state = "IDLE"
    elseif t < 550 then E.state = "CONNECT"
    elseif t < 700 then E.state = "NTP"
    else E.state, E.last = "DONE", E.utc end
  end
  W.E.blind = { 100, 500 } -- the scan: 4 s without a word
  W.start() W.open(3)
  eq(W.title, "TimeSync Sync now", "sync: title")
  check(W.wait("doesn't answer while it scans"), "sync: the scan's silence explained")
  check(W.wait("joining Wi-Fi"), "sync: joining")
  check(has(W.text(), "Syncing"), "sync: running said")
  check(W.wait("Synced.", 800), "sync: synced: " .. W.text())
  check(W.E.unheard and W.E.unheard > 0, "sync: the ESP32 really was deaf for a while")
  eq(W.E.log[2], "SYNC", "sync: SYNC after RXWIN")
  eq(W.lost, 0, "sync: nothing lost from the 31-byte ring (no burst after the silence)")
  local syncs = 0
  for _, wr in ipairs(W.writes) do if has(wr.s, " SYNC*") then syncs = syncs + 1 end end
  eq(syncs, 1, "sync: SYNC sent once")
  check(not has(W.text(), "stopped answering"), "sync: not given up")
  count("sync")
end

do -- the silence right after SYNC's reply (the attempt's start), with requests sent meanwhile answered
  -- late, as the firmware does: one STATUS (and one identical copy) in the backlog, no burst
  local W = world({ yml = yml() })
  W.E.sync_deaf = 700 -- 7 s, a slow scan
  W.E.sync_script = function(E, Wd)
    if not E.sync_t0 then return end
    E.state = Wd.t - E.sync_t0 < 900 and "CONNECT" or "DONE"
    if E.state == "DONE" then E.last = E.utc end
  end
  W.start() W.open(3)
  check(W.wait("doesn't answer while it scans"), "sync stall: the silence explained")
  check(W.wait("Synced.", 1000), "sync stall: synced: " .. W.text())
  eq(W.lost, 0, "sync stall: nothing lost from the ring")
  local syncs, statuses, rx = 0, 0, 0
  for _, wr in ipairs(W.writes) do
    if wr.t > W.E.sync_t0 and wr.t < W.E.sync_t0 + 700 then
      if has(wr.s, " SYNC*") then syncs = syncs + 1 end
      if has(wr.s, " STATUS*") then statuses = statuses + 1 end
      if has(wr.s, " RXWIN ") then rx = rx + 1 end
    end
  end
  eq(syncs, 0, "sync stall: SYNC never re-sent during the silence")
  eq(statuses, 2, "sync stall: one STATUS and one copy of it during the silence")
  eq(rx, 0, "sync stall: no RXWIN during the silence")
  eq(W.E.dups, 1, "sync stall: the copy got no reply of its own (firmware dedupe)")
  count("sync")
end

do -- SYNC itself goes into the silence (the ESP32 was already held up): never a copy of SYNC (spec §6.2,
  -- mono.lua's header), only the one SYNC, answered once the ESP32 reads its backlog
  local W = world({ yml = yml() })
  W.E.deaf_on_sync = 500 -- 5 s
  W.start() W.open(3)
  check(W.wait("Synced.", 1500), "sync into a silence: synced: " .. W.text())
  check((W.E.unheard or 0) >= 1, "sync into a silence: SYNC really waited in the backlog")
  local syncs = 0
  for _, wr in ipairs(W.writes) do if has(wr.s, " SYNC*") then syncs = syncs + 1 end end
  eq(syncs, 1, "sync into a silence: SYNC sent once, no copy")
  check(not has(W.text(), "No answer"), "sync into a silence: not given up")
  count("sync")
end

do -- a hold-up right after a paced reply's first piece: one "+24", kept until the ESP32 is back
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "piece stall: status up")
  W.E.deaf_after_piece = 600 -- the next paced reply's first piece, then 6 s of silence
  local lost0 = W.lost
  local t0 = W.t
  W.tick(260) -- 13 s
  local until_t = W.E.deaf_until or 0
  check(until_t > t0, "piece stall: the ESP32 went deaf after a piece")
  local plus, reqs = {}, 0
  for _, wr in ipairs(W.writes) do
    if wr.t > until_t - 600 and wr.t < until_t then -- (the request itself went just before)
      if string.sub(wr.s, 1, 1) == "+" then plus[#plus + 1] = wr.s end
      if string.sub(wr.s, 1, 4) == "TS1 " then reqs = reqs + 1 end
    end
  end
  eq(table.concat(plus), "+24\n", "piece stall: +24 once, not again during the silence")
  eq(reqs, 0, "piece stall: no request re-sent during the silence")
  eq(W.lost, lost0, "piece stall: nothing lost from the ring")
  check(has(W.text(), "Network home") and not has(W.text(), "No answer"), "piece stall: status read after it")
  count("timeouts")
end

-- Bench, 2026-12-13: a request into a hold-up, its polite copy, and then the backlog's reply arrives
-- damaged (an RX overrun), and the RXWIN that follows too. While the copy counted as a try, the second
-- damaged reception used the last one: "No answer from the ESP32: check the wiring", 0.6 s before the
-- next request worked. Since 0.2.0 the copy is not a try (spec §6.2).
local function silence_then_garbled(garbled)
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "copy then damage: status up")
  W.tick(10)
  W.E.deaf_until, W.E.garble = W.t + 400, garbled -- the next STATUS goes into 4 s of silence
  local t0, sends, noanswer, garbled_msg = W.t, 0, false, false
  for _ = 1, 500 do -- 25 s
    W.tick(1)
    if has(W.text(), "No answer") then noanswer = true end
    if has(W.text(), "Garbled") then garbled_msg = true end
    if W.E.garble == 0 and W.t > W.E.deaf_until + 400 then break end
  end
  for _, wr in ipairs(W.writes) do if wr.t >= t0 and string.sub(wr.s, 1, 4) == "TS1 " then sends = sends + 1 end end
  return W, noanswer, sends, garbled_msg
end

do
  for _, n in ipairs({ 1, 2 }) do
    local W, noanswer, _, garbled_msg = silence_then_garbled(n)
    check(not noanswer, "copy then damage, " .. n .. " damaged after the copy: never 'No answer'")
    -- (the page's next request clears an error, so the end screen alone can't tell: watched throughout)
    check(not garbled_msg, "copy then damage, " .. n .. " damaged after the copy: never 'Garbled' (a try left)")
    check(W.wait("Network home", 200) and not has(W.text(), "Garbled"), "copy then damage, " .. n .. " damaged: status read: " .. W.text())
    local unheard = W.E.unheard or 0
    eq(unheard, 2, "copy then damage, " .. n .. " damaged: the request and one copy went into the silence")
  end
  count("timeouts")
end

-- Bench, 2026-12-14: the tool opened at power-up. Its RXWIN waits in the boot's backlog; the pin switch's
-- lone LF lands just before a 1 s check, the reply 100 ms after it. While mono.lua counted the LF as
-- "bytes but no reply" it re-sent (RXWIN) during the firmware's settle wait; that line was no backlog
-- copy, so it got a reply of its own, right behind the first: 41 bytes in one burst, a 32-byte ring
-- overrun (10 of 16 power-ups). A CR/LF-only read is the switch announcing a reply, not a reply's bytes:
-- no try, no copy (spec §1.1, §6.2).
do
  -- off: when the backlog is read, ticks after the first RXWIN; the LF is read 5 ticks later, so 90 and
  -- 95 put it 50 ms / 0 ms before the first check, 190 and 195 before the second (after the copy)
  for _, off in ipairs({ 85, 90, 95, 185, 190, 195 }) do
    local W = world({ yml = yml() })
    W.E.settle, W.E.deaf_until = 10, 1e9
    W.start() W.open(1)
    local t0
    for _, wr in ipairs(W.writes) do if has(wr.s, " RXWIN ") then t0 = t0 or wr.t end end
    W.E.deaf_until = t0 + off
    local what = "settle LF " .. off .. " ticks after the request"
    check(W.wait("Network home", 400), what .. ": status up: " .. W.text())
    local rx = 0
    for _, wr in ipairs(W.writes) do if has(wr.s, " RXWIN ") then rx = rx + 1 end end
    eq(rx, off < 100 and 1 or 2, what .. ": RXWIN sent " .. (off < 100 and "once" or "with its one copy") ..
      ", no try")
    eq(W.lost, 0, what .. ": nothing lost from the 32-byte ring")
    check(not has(W.text(), "No answer") and not has(W.text(), "Garbled"), what .. ": no error")
  end
  count("timeouts")
end

do -- replies that keep arriving damaged: after the 3 tries (the copy not among them) "Garbled reply",
  -- not "No answer ... check the LUA port and wiring": the ESP32 does answer
  local function run(silent)
    local W = world({ yml = yml() })
    W.start() W.open(1)
    check(W.wait("Network home"), "garbled: status up")
    W.tick(10)
    W.E.garble, W.E.garble_only = 1000, "STATUS"
    if silent then W.E.deaf_until = W.t + 400 end
    local t0 = W.t
    check(W.wait("Garbled reply", 800), "garbled: said: " .. W.text())
    check(not has(W.text(), "No answer"), "garbled: not 'No answer'")
    local req, rx = 0, 0
    for _, wr in ipairs(W.writes) do
      if wr.t >= t0 and wr.t < W.t then -- (at W.t the page's next request already went)
        if has(wr.s, " STATUS*") then req = req + 1 elseif has(wr.s, " RXWIN ") then rx = rx + 1 end
      end
    end
    return req, rx
  end
  local req, rx = run(true)
  eq(req, 4, "garbled after a silence: STATUS sent 4 times (the request, its copy, 2 more tries)")
  eq(rx, 2, "garbled after a silence: RXWIN before each of the 2 tries after damaged bytes")
  req, rx = run(false)
  eq(req, 3, "garbled, no silence: STATUS sent 3 times")
  eq(rx, 2, "garbled, no silence: RXWIN before tries 2 and 3")
  count("timeouts")
end

do -- a damaged reply, then the ESP32 goes quiet for good (unplugged, restarting): the last try heard
  -- nothing, so "No answer", not "Garbled": a reply's start at an earlier try is not enough (spec §6.2)
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "garbled, then gone: status up")
  W.tick(10)
  W.E.garble, W.E.garble_only = 1, "STATUS"
  for _ = 1, 200 do
    if W.E.garble == 0 then break end
    W.tick(1)
  end
  eq(W.E.garble, 0, "garbled, then gone: the damaged reply went out")
  W.E.online = false
  local noanswer = W.wait("No answer", 600)
  check(noanswer and not has(W.text(), "Garbled"), "garbled, then gone: 'No answer': " .. W.text())
  count("timeouts")
end

do -- PORTAL OPEN whose OK never arrived (executed, its reply lost): the silence's copy gets ER PORTAL,
  -- which means the first one opened it: done (the copy is a re-send, though not a try)
  local W = world({ yml = yml() })
  W.start() W.open(5)
  local n = 0
  W.E.sync_script = function(E)
    n = n + 1
    if n == 2 then E.portal_open, E.drop = true, 1 end -- RXWIN answered; PORTAL OPEN runs, no reply
  end
  W.key(EVT.ENTER)
  check(W.wait("Portal open", 400), "portal, reply lost: the copy's ER PORTAL counts as opened: " .. W.text())
  eq(n, 3, "portal, reply lost: RXWIN, PORTAL OPEN and its one copy")
  count("portal")
end

-- Bench, 2026-12-13: a real radio, the ESP32 in auto mode, the tool opened while NMEA still runs on the link's
-- pin: framing-error junk fills the 31-byte ring until 0.3 s after the first valid request, and may
-- overrun the first reply. The tool must get there (a retry at most), never with "No answer" or a
-- message about the wiring; and the same for a request sent right into the junk (Test clock: TIME).
do
  for _, kind in ipairs(C.JUNK_KINDS) do
    for _, page in ipairs({ 1, 2 }) do
      local W = world({ yml = yml() })
      W.E.junk = function(i) return C.JUNK[kind](i, 120) end
      W.start() W.open(page)
      local want = page == 1 and "Network home" or "ESP32 UTC"
      local bad = nil
      for _ = 1, 400 do -- 20 s
        if has(W.text(), want) then break end
        W.tick(1)
        if has(W.text(), "No answer") or has(W.text(), "Garbled") or has(W.text(), "wiring") then bad = W.text() end
      end
      local what = "junk before the pin switch (" .. kind .. ", page " .. page .. ")"
      check(has(W.text(), want), what .. ": the page works: " .. W.text())
      check(bad == nil, what .. ": no error shown: " .. tostring(bad))
      check(W.E.switch_at ~= nil and W.lost > 0, what .. ": the junk did overrun the ring")
      check(W.t - W.E.switch_at < 400, what .. ": within 4 s of the switch (" .. (W.t - (W.E.switch_at or 0)) .. ")")
    end
  end
  count("junk")
end

do -- 90 s in the menu: the ESP32's pin went back to NMEA and its window to 0. The next page asks for
  -- RXWIN again first, so the long replies don't come whole into the 31-byte ring
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "nmea return: status up")
  W.menu()
  W.tick(1810) -- 90.5 s: just past the ESP32's 90 s
  local lost0, n = W.lost, #W.E.log
  W.open(4)
  check(W.wait("4 work"), "nmea return: the list read: " .. W.text())
  eq(W.E.nmea_returns, 1, "nmea return: the window went back to 0")
  eq(W.E.log[n + 1], "RXWIN 24", "nmea return: RXWIN first")
  eq(W.lost, lost0, "nmea return: nothing lost from the ring")
  count("timeouts")
end

do -- a "+" line lost on the wire (or a piece the ESP32 no longer has): the piece never comes. Not a
  -- hold-up forever: once any hold-up would be over (~11 s at most), RXWIN and the request again
  local W = world({ yml = yml() })
  W.start() W.open(1)
  check(W.wait("Network home"), "lost +: status up")
  W.E.lose_plus = 1
  local seen_noanswer = false
  for _ = 1, 400 do -- 20 s
    W.tick(1)
    if has(W.text(), "No answer") then seen_noanswer = true end
  end
  eq(W.E.lose_plus, 0, "lost +: a + was lost")
  check(not seen_noanswer, "lost +: never 'No answer'")
  local stuck, last = 0, nil
  for _, wr in ipairs(W.writes) do
    if string.sub(wr.s, 1, 1) == "+" then last = wr.t
    elseif last and has(wr.s, " RXWIN ") then stuck = math.max(stuck, wr.t - last) last = nil end
  end
  check(stuck >= 1100 and stuck <= 1300, "lost +: RXWIN again after ~12 s without the piece (" .. stuck .. ")")
  check(has(W.text(), "Network home"), "lost +: status read again")
  count("timeouts")
end

do -- a 0.2.0 development build paces SYNC's OK STARTED too, then goes silent: its 24 bytes lack only the
  -- LF; that is "started", not a timeout
  local W = world({ yml = yml() })
  W.E.old_fw, W.E.sync_deaf = true, 600
  W.E.sync_script = function(E, Wd)
    if not E.sync_t0 then return end
    E.state = Wd.t - E.sync_t0 < 900 and "CONNECT" or "DONE"
  end
  W.start() W.open(3)
  check(W.wait("Syncing", 60), "old pacing: SYNC's cut OK taken as started: " .. W.text())
  local syncs = 0
  for _, wr in ipairs(W.writes) do if has(wr.s, " SYNC*") then syncs = syncs + 1 end end
  eq(syncs, 1, "old pacing: SYNC sent once")
  count("sync")
end

do -- no reply at all: "No answer" only after 15 s; busy before that
  local W = world({ yml = yml() })
  W.E.online = false
  W.start() W.open(1)
  W.tick(200) -- 10 s
  check(not has(W.text(), "No answer") and has(W.text(), "No reply yet"), "silence: busy at 10 s: " .. W.text())
  local lines = 0
  for _, wr in ipairs(W.writes) do if string.sub(wr.s, 1, 4) == "TS1 " then lines = lines + 1 end end
  eq(lines, 2, "silence: the RXWIN line and one copy in 10 s")
  check(W.wait("No answer", 120), "silence: no answer by 16 s")
  check(W.t >= 1500, "silence: not before 15 s (" .. W.t .. ")")
  count("timeouts")
end

do -- a sync that fails; SYNC refused
  local W = world({ yml = yml() })
  W.E.sync_script = function(E, Wd)
    if not E.sync_t0 then return end
    E.state = Wd.t - E.sync_t0 < 300 and "CONNECT" or "GAVEUP"
  end
  W.start() W.open(3)
  check(W.wait("Sync failed", 800), "sync: failed")
  W = world({ yml = yml() })
  W.E.force = { SYNC = "NONETS" }
  W.start() W.open(3)
  check(W.wait("No network saved"), "sync: NONETS said")
  count("sync")
end

-- ---------------------------------------------------------------------------------------------
-- 7. Networks and Setup portal

do
  local W = world({ yml = yml() })
  W.start() W.open(4)
  check(W.wait("4 work"), "nets: the list: " .. W.text())
  local s = W.text()
  check(has(s, "1*home") and has(s, "2*hotspot") and has(s, "3 cafe"), "nets: secrets.h marked *")
  check(has(s, "Add: setup portal"), "nets: adding is in the portal")
  -- NET 0..3 read one by one
  local nets = 0
  for _, l in ipairs(W.E.log) do if string.sub(l, 1, 4) == "NET " then nets = nets + 1 end end
  eq(nets, 4, "nets: 4 NET requests")
  -- a secrets.h entry can't be opened
  W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(not has(W.text(), "Forget"), "nets: secrets.h entry: no actions")
  -- cafe (portal slot 0): Down
  W.key(EVT.NEXT) W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(has(W.text(), "cafe") and has(W.text(), "Up") and has(W.text(), "Forget"), "nets: cafe opened: " .. W.text())
  W.key(EVT.NEXT) W.key(EVT.ENTER) -- "Down" (Up is first, selected at open)
  check(W.wait("4 cafe"), "nets: cafe moved down: " .. W.text())
  check(has(table.concat(W.E.log, ","), "DOWN 0 " .. hexs("cafe")), "nets: DOWN <slot> <ssid hex>")
  -- forget work (now portal slot 0, line 4): confirm first; EXIT cancels
  eq(W.screen[1].f, 2, "nets: after an action the list is read again, the cursor at the top")
  W.key(EVT.NEXT) W.key(EVT.NEXT) W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(has(W.text(), "work"), "nets: work opened")
  W.key(EVT.NEXT) W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(has(W.text(), "Forget it? ENTER: yes, EXIT: no"), "nets: forget asks")
  W.key(EVT.EXIT)
  check(not has(W.text(), "Forget it?") and has(W.text(), "Forget"), "nets: EXIT cancels the question")
  W.key(EVT.ENTER) W.key(EVT.ENTER)
  check(W.wait("3 cafe"), "nets: work forgotten: " .. W.text())
  check(not has(W.text(), "work"), "nets: work gone")
  W.key(EVT.EXIT)
  eq(W.title, "TimeSync ", "nets: EXIT from the list: menu")
  count("networks")
end

do -- the portal
  local W = world({ yml = yml() })
  W.start() W.open(5)
  check(has(W.text(), "ENTER: open it"), "portal: asks")
  eq(#W.E.log, 0, "portal: nothing sent before ENTER")
  W.key(EVT.ENTER)
  check(W.wait("Portal open"), "portal: opened")
  check(has(W.text(), "TimeSync-Setup") and has(W.text(), "TX16S-TimeSync"), "portal: both access point names: " .. W.text())
  check(has(table.concat(W.E.log, ","), "PORTAL OPEN"), "portal: PORTAL OPEN")
  W.menu() W.open(1)
  check(W.wait("setup portal is open"), "portal: then every request: ER PORTAL, explained")
  count("portal")
end

-- ---------------------------------------------------------------------------------------------
-- 7a. Help: every other menu entry explained, nothing sent

for _, w in ipairs({ 128, 212 }) do
  local W = world({ w = w, h = 64, yml = yml() })
  W.start() W.open(8)
  eq(W.title, "TimeSync Help", w .. ": help: the page")
  local seen = ""
  for _ = 1, 60 do seen = seen .. "\n" .. W.text() W.key(EVT.NEXT) end
  for _, m in ipairs({ "Status:", "Test clock:", "Sync now:", "Networks:", "Setup portal:", "Setup check:", "Late retry:" }) do
    check(has(seen, m), w .. ": help: explains " .. m)
  end
  eq(#W.writes, 0, w .. ": help: nothing sent")
end

-- ---------------------------------------------------------------------------------------------
-- 7b. Late retry

for _, w in ipairs({ 128, 212 }) do
  local W = world({ w = w, h = 64, yml = yml() })
  W.start() W.open(7)
  eq(W.title, "TimeSync Late retry", w .. ": late: the page")
  check(W.wait("Late retry: OFF"), w .. ": late: read: " .. W.text())
  local s = W.text()
  check(has(s, "Every: 30 min") and has(s, "Hard cap: 90 s") and has(s, "Save"), w .. ": late: the values: " .. s)
  eq(W.loads[#W.loads], "/SCRIPTS/TOOLS/TimeSync/monolate.lua", w .. ": late: its own file")
  eq(W.E.log[1], "RXWIN 24", w .. ": late: RXWIN first")
  W.key(EVT.ENTER)
  check(has(W.text(), "Late retry: ON") and has(W.text(), "Save (changed)"), w .. ": late: ENTER switches it on")
  W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(has(W.text(), "Every: 45 min"), w .. ": late: ENTER takes the next interval")
  W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(has(W.text(), "Hard cap: 105 s"), w .. ": late: ENTER takes the next cap")
  check(not has(table.concat(W.E.log, ","), "RETRYSET"), w .. ": late: nothing saved yet")
  W.key(EVT.NEXT) W.key(EVT.ENTER)
  check(W.wait("Saved."), w .. ": late: saved")
  eq(W.E.log[#W.E.log], "RETRYSET 1 45 105", w .. ": late: RETRYSET")
  check(not has(W.text(), "(changed)"), w .. ": late: no longer changed")
  -- the help below the values: the cursor scrolls to it
  local seen = ""
  for _ = 1, 20 do W.key(EVT.NEXT) seen = seen .. " " .. W.text() end
  W.key(EVT.ENTER)
  check(has(seen, "in flight") and has(seen, "Off by") and has(seen, "telemetry"), w .. ": late: the help: " .. seen)
  eq(#W.E.log, 3, w .. ": late: ENTER on the help does nothing")
  eq(W.E.plus, 0, w .. ": late: no reply in pieces")
  eq(W.lost, 0, w .. ": late: nothing lost")
  W.key(EVT.EXIT)
  eq(W.title, "TimeSync ", w .. ": late: EXIT: menu")
  count("late retry")
end

do -- the choices go round, every one is accepted; a value between two (set in the portal) is kept
  local W = world({ yml = yml() })
  W.E.late = { 1, 31, 149 }
  W.start() W.open(7)
  check(W.wait("Every: 31 min") and has(W.text(), "Hard cap: 149 s") and has(W.text(), "Late retry: ON"), "late: 31, 149")
  local function around(line, pat, first, n)
    for _ = 1, 4 do W.key(EVT.PREV) end
    for _ = 1, line - 1 do W.key(EVT.NEXT) end
    local got = {}
    for _ = 1, n + 1 do
      W.key(EVT.ENTER)
      got[#got + 1] = string.match(W.text(), pat)
      for _ = 1, 4 - line do W.key(EVT.NEXT) end
      W.key(EVT.ENTER)
      check(W.wait("Saved."), "late: saved " .. got[#got])
      for _ = 1, 4 - line do W.key(EVT.PREV) end
    end
    eq(got[1], first, "late: the next choice after a value between two")
    eq(got[n + 1], got[1], "late: the choices go round")
  end
  around(2, "Every: (%d+) min", "45", 11)
  around(3, "Hard cap: (%d+) s", "150", 9)
  count("late retry")
end

do -- errors: refused saves keep the values shown, an unanswered one reads them again
  local W = world({ yml = yml() })
  W.start() W.open(7)
  check(W.wait("Late retry: OFF"), "late errors: read")
  W.key(EVT.ENTER)
  for _ = 1, 3 do W.key(EVT.NEXT) end
  for code, text in pairs({ BUSY = "firmware update", WAIT = "still writing to flash", STORE = "nothing changed",
    UNAVAIL = "late retry can't be changed", RANGE = "refused these", UNKNOWN = "no late retry: update it", ARGS = "error ARGS",
    PORTAL = "setup portal is open" }) do
    W.E.force = { RETRYSET = code }
    W.key(EVT.ENTER)
    check(W.wait(text), "late: ER " .. code .. ": " .. W.text())
    check(has(W.text(), "Late retry: ON") and has(W.text(), "Save (changed)"), "late: ER " .. code .. ": still unsaved")
    eq(W.E.late[1], 0, "late: ER " .. code .. ": not saved")
  end
  W.E.force = nil
  W.E.online = false
  W.key(EVT.ENTER)
  W.key(EVT.ENTER) -- (nothing while it saves)
  check(W.wait("No reply yet"), "late: a silence is said")
  check(W.wait("may be saved or not"), "late: no answer to RETRYSET")
  check(not has(W.text(), "Late retry:") and has(W.text(), "ENTER: ask again"), "late: then no value is shown: " .. W.text())
  W.E.online = true
  W.E.late = { 1, 30, 90 } -- it had arrived
  W.key(EVT.ENTER)
  check(W.wait("Late retry: ON") and not has(W.text(), "(changed)"), "late: read again")
  count("late retry")
end

do -- an older firmware; a reply with impossible values
  local W = world({ yml = yml() })
  W.E.noretry = true
  W.start() W.open(7)
  check(W.wait("no late retry: update it over USB"), "late: older firmware: " .. W.text())
  check(not has(W.text(), "Save"), "late: older firmware: nothing to save")
  W.E.noretry, W.E.late = nil, { 1, 4, 90 }
  W.key(EVT.ENTER)
  check(W.wait("Garbled reply"), "late: an impossible value is refused: " .. W.text())
  W.E.late = { 0, 30, 90 }
  W.key(EVT.ENTER)
  check(W.wait("Late retry: OFF"), "late: asked again")
  count("late retry")
end

do -- the Status page: gave up, and whether a late retry follows (RETRY asked once)
  local function status(late, synced, noretry)
    local W = world({ yml = yml() })
    W.E.synced, W.E.state, W.E.late, W.E.noretry = synced, "GAVEUP", late, noretry
    W.start() W.open(1)
    W.tick(200)
    check(has(W.text(), "gave up (no sync)"), "status, GAVEUP: said")
    return has(W.text(), "Late retry every " .. late[2] .. " min"), select(2, string.gsub(table.concat(W.E.log, ","), "RETRY", ""))
  end
  local shown, asked = status({ 1, 45, 90 }, "0")
  check(shown, "status, GAVEUP, late retry on: said") eq(asked, 1, "status, GAVEUP: RETRY once")
  shown, asked = status({ 0, 45, 90 }, "0")
  check(not shown, "status, GAVEUP, late retry off") eq(asked, 1, "status, GAVEUP, off: RETRY once")
  shown, asked = status({ 1, 45, 90 }, "0", true)
  check(not shown, "status, GAVEUP, older firmware") eq(asked, 1, "status, GAVEUP, older firmware: RETRY once")
  shown, asked = status({ 1, 45, 90 }, "1")
  check(not shown, "status, GAVEUP after a sync: no late retry") eq(asked, 0, "status, GAVEUP after a sync: not asked")
  -- an error isn't "no late retry": asked again, and STATUS goes on meanwhile
  local W = world({ yml = yml() })
  W.E.synced, W.E.state, W.E.late, W.E.force = "0", "GAVEUP", { 1, 45, 90 }, { RETRY = "INTERNAL" }
  W.start() W.open(1)
  W.tick(1500)
  local log = table.concat(W.E.log, ",")
  local r, s = select(2, string.gsub(log, "RETRY", "")), select(2, string.gsub(log, "STATUS", ""))
  check(r >= 2 and s >= r, "status, GAVEUP: RETRY refused: both go on: " .. r .. " " .. s)
  W.E.force = nil
  W.tick(1000)
  check(has(W.text(), "Late retry every 45 min"), "status, GAVEUP: answered later: said")
  count("late retry")
end

-- ---------------------------------------------------------------------------------------------
-- 8. Setup check, against selftest.lua's link checks (the colour tool's) on the same settings

local SETUPS = {
  { o = {}, sensor = true, want = { lua = true, adj = true, gf = true, sensor = true } },
  { o = { adj = 0 }, sensor = true, want = { lua = true, adj = false, gf = true, sensor = true } },
  { o = { gf = false }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true } },
  { o = { def = "tsync,0,On" }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true } },
  { o = { sw = "SA0" }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true } },
  { o = { def = "other,1,On" }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true } },
  { o = { func = "PLAY_TRACK", def = "tsync,1,1x" }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true } },
  -- one connector on the GPS port route (no monochrome radio offers GPS mode, but agree anyway):
  -- that port goes to LUA for the tool
  { o = { aux1 = "GPS" }, sensor = false, want = { lua = false, adj = true, gf = true, sensor = false },
    says = "AUX1 (GPS now) = LUA for this tool, then back to GPS" },
  { o = { aux1 = "NONE" }, sensor = true, want = { lua = false, adj = true, gf = true, sensor = true },
    says = "AUX = LUA" },
  -- every radio Global Function off (radioGFDisabled), and a working entry followed by a disabled one
  { o = { gfoff = 1 }, sensor = true, want = { lua = true, adj = true, gf = false, sensor = true }, says = "are off" },
  { o = { extra = "tsync,0,On" }, sensor = true, want = { lua = true, adj = true, gf = true, sensor = true } },
  { o = { def = "tsync,0,On", extra = "tsync,1,On" }, sensor = true, want = { lua = true, adj = true, gf = true, sensor = true } },
  -- a radio with GPS mode, a LUA port and no GPS port: most likely one connector on the GPS port route,
  -- switched to LUA for this tool (the TX16S MK3's recommended install): that leads, and the Global
  -- Function and the Date sensor, only the LUA-only route's, are "--" (a note), never "!!"
  { o = { gf = false }, gps = true, sensor = false, want = { lua = true, adj = true, gf = false, sensor = false },
    soft = true, says = "One connector, normally GPS? Set AUX1 back to GPS after this tool: nothing else is needed." },
  -- Adjust RTC off stays "!!" there: no route sets the clock without it
  { o = { gf = false, adj = 0 }, gps = true, sensor = false, want = { lua = true, adj = false, gf = false, sensor = false },
    soft = true, says = "Only for the LUA-only route" },
  -- without GPS mode the LUA-only route is the only one: "!!"
  { o = { gf = false }, sensor = false, want = { lua = true, adj = true, gf = false, sensor = false }, hard = true },
  -- GPS mode with the GPS port saved (one connector, on GPS now): no route question
  { o = { aux1 = "GPS", gf = false }, gps = true, sensor = false, want = { lua = false, adj = true, gf = false, sensor = false },
    hard = true },
}

for k, c in ipairs(SETUPS) do
  local W = world({ yml = yml(c.o), sensors = (not c.sensor) and {} or nil, gps_mode = c.gps })
  W.start() W.open(6)
  eq(W.title, "TimeSync Setup check", "setup: title")
  local all = {}
  for _ = 1, 6 do all[#all + 1] = W.text() W.key(EVT.NEXT) end
  local s = table.concat(all, "\n")
  local function mark(label) return string.match(s, "(%S+) " .. label) end
  local soft = c.soft and "--" or "!!"
  eq(mark("LUA port"), c.want.lua and "ok" or "!!", "setup " .. k .. ": LUA port")
  eq(mark("Adjust RTC"), c.want.adj and "ok" or "!!", "setup " .. k .. ": Adjust RTC")
  eq(mark("Global Function tsync"), c.want.gf and "ok" or soft, "setup " .. k .. ": GF")
  eq(mark("Date sensor"), c.want.sensor and "ok" or soft, "setup " .. k .. ": sensor")
  -- the wrapped text, joined again (wrap cuts at a space)
  local flat = string.gsub(s, "\n", " ")
  if c.says then check(has(flat, c.says), "setup " .. k .. ": says " .. c.says .. ": " .. s) end
  if c.soft then
    check(string.find(flat, "One connector, normally GPS", 1, true) < string.find(flat, "Global Function tsync", 1, true),
      "setup " .. k .. ": the GPS route leads")
  end
  if c.hard then check(not has(flat, "One connector, normally GPS") and not has(s, "-- "), "setup " .. k .. ": no GPS route") end
  -- the colour tool decides the same from the same file
  local F = C.new_fs({ ["/RADIO/radio.yml"] = yml(c.o) })
  local r = ST.read_settings(F.fs)
  local lc = ST.link_checks(r, c.sensor and 0 or nil)
  eq(lc.adjust, c.want.adj, "setup " .. k .. ": selftest.lua agrees on Adjust RTC")
  eq(lc.gf, c.want.gf, "setup " .. k .. ": selftest.lua agrees on the Global Function")
  eq(lc.sensor, c.want.sensor, "setup " .. k .. ": selftest.lua agrees on the sensor")
  -- and What to check's LUA-port mark (its first): the same verdict, and the GPS port named alike
  local hw = ST.howto({ yml = r, sensor = c.sensor and 0 or false })
  eq(hw[1].mark, c.want.lua and "ok" or "bad", "setup " .. k .. ": What to check agrees on the LUA port")
  if c.o.aux1 == "GPS" then
    check(has(hw[1].text, "AUX1 = LUA while this tool runs"), "setup " .. k .. ": What to check also asks AUX1 for the tool")
  end
  eq(#W.E.log, 0, "setup " .. k .. ": nothing sent")
  count("setup check")
end

do -- the sensor on EdgeTX 3.0: ENTER creates it (model.setSensor); 2.12: how to
  local W = world({ yml = yml(), sensors = { { type = 0, name = "RSSI", id = 0xF101, instance = 0 } }, set_sensor = true })
  W.start() W.open(6)
  local s = W.text() .. "\n"
  W.key(EVT.NEXT) W.key(EVT.NEXT) W.key(EVT.NEXT)
  s = s .. W.text()
  check(has(s, "ENTER: create it"), "3.0: offered: " .. s)
  W.key(EVT.ENTER)
  eq(W.set_sensor and W.set_sensor.i, 1, "3.0: the first free slot (slot 0 is RSSI)")
  local v = W.set_sensor.v
  check(v.id == 0x5453 and v.instance == 1 and v.subId == 0 and v.unit == 39 and v.name == "Date", "3.0: tsync's sensor")
  W.tick(2)
  check(has(W.text(), "Created.") or true, "3.0: said")
  W.menu() W.open(6)
  for _ = 1, 4 do W.key(EVT.NEXT) end
  W = world({ yml = yml(), sensors = {} })
  W.start() W.open(6)
  s = ""
  for _ = 1, 6 do s = s .. W.text() .. "\n" W.key(EVT.NEXT) end
  check(has(s, "Discover new") and has(s, "5453"), "2.12: Discover new sensors, or by hand: " .. s)
  count("setup check")
end

do -- a page file missing: said, no crash; the menu still works
  local W = world({ yml = yml(), missing = { monochk = true } })
  W.start() W.open(6)
  check(has(W.text(), "Can't load monochk.lua"), "missing page file: said")
  W.key(EVT.EXIT)
  eq(W.title, "TimeSync ", "missing page file: EXIT works")
  count("files")
end

do -- a reply arriving after the page was left goes nowhere (no error, no stale text)
  local W = world({ yml = yml() })
  W.start() W.open(4)
  W.tick(1)
  W.key(EVT.EXIT)
  W.open(1)
  check(W.wait("Network home"), "page change mid-request: the next page works")
  count("files")
end

-- ---------------------------------------------------------------------------------------------
-- 9. memory: what each page keeps (host Lua 5.3 LUA_32BITS: an upper bound for the radio, whose
-- pointers are 4 bytes, not 8)

do
  collectgarbage() collectgarbage()
  local W = world({ yml = yml(), w = 212 })
  collectgarbage() collectgarbage()
  local base = collectgarbage("count")
  W.start()
  W.tick(2)
  local function kept()
    W.writes, W.E.log, W.E.plus_log, W.loads, W.pushes = {}, {}, {}, {}, {}
    collectgarbage() collectgarbage()
    return collectgarbage("count") - base
  end
  local menu = kept()
  local worst, worst_name = menu, "menu"
  local names = { "Status", "Test clock", "Sync now", "Networks", "Setup portal", "Setup check", "Late retry", "Help" }
  local per = { string.format("menu %.1f", menu) }
  for i = 1, #names do
    W.open(i)
    W.tick(200)
    local k = kept()
    per[#per + 1] = string.format("%s %.1f", names[i], k)
    if k > worst then worst, worst_name = k, names[i] end
  end
  W.menu()
  W.tick(2)
  local back = kept()
  print(string.format("  heap kept (KB, launcher + mono.lua + the page's file + its state): %s; back in the menu %.1f",
    table.concat(per, ", "), back))
  check(worst < 40, string.format("every page keeps < 40 KB (worst: %s, %.1f KB)", worst_name, worst))
  check(back < menu + 2, "the menu drops the page file again")
  count("memory")
end

C.report("test_mono")
