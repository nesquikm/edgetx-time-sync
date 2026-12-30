-- test/lua/test_color.lua: loads radio/SCRIPTS/TOOLS/TimeSync/color.lua (the colour tool, which the
-- launcher main.lua picks where lvgl exists: test_mono.lua checks the launcher) in a mocked EdgeTX 2.12.6
-- (lvgl widget tree, serial port, clock) and drives its screens against a fake ESP32 that answers
-- like the fixture of test/vectors/lua_link.txt. Run via test/lua/run.sh, which runs this file once
-- per colour screen size: TSYNC_LCD=<w>x<h> (logical LCD_W x LCD_H), 800x480 when unset.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local MAIN = C.color_path
local LINK = C.link_path
local main_src = C.read_file(MAIN)
local link_src = C.read_file(LINK)
local update_src = C.read_file(C.update_path)
local selftest_src = C.read_file(C.selftest_path)
local ST = C.load_selftest() -- for its texts
ST.use(C.load_link())
local UPD = C.load_update() -- for the folder name
local L = C.load_link() -- for the fake ESP32 (its own copy)
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local function has(s, needle) return type(s) == "string" and string.find(s, needle, 1, true) ~= nil end

-- ---------------------------------------------------------------------------------------------
-- the screen, and the layout values EdgeTX derives from it (gui/colorlcd/libui/etx_lv_theme.h:38-91:
-- LAYOUT_SCALE is x0.8 on 320-wide landscape screens, x1.375 on 800-wide ones, x1 otherwise)

local LCD = { w = 800, h = 480 }
do
  local e = os.getenv("TSYNC_LCD")
  if e then
    local w, h = string.match(e, "^(%d+)x(%d+)$")
    assert(w, "TSYNC_LCD must be <w>x<h>, not " .. e)
    LCD.w, LCD.h = math.tointeger(tonumber(w)), math.tointeger(tonumber(h))
  end
end
local function scale(x)
  if LCD.w > LCD.h and LCD.w == 320 then return (x * 8 + 5) // 10 end
  if LCD.w > LCD.h and LCD.w == 800 then return (x * 11 + 4) // 8 end
  return x
end
local PAD = { TINY = scale(2), SMALL = scale(4), MEDIUM = scale(6), LARGE = scale(8), OUTLINE = scale(2), BORDER = 2 }
local TOGGLE_W = scale(52) -- libui/toggleswitch.h:51, a toggle's width when none is given
local MAXW = LCD.w - 40 -- no widget wider than the tool's content width W
local WIDE = LCD.w == 800
local NARROW = LCD.w - 40 < 600
print(string.format("  screen %dx%d (PAD_OUTLINE %d, PAD_SMALL %d, PAD_MEDIUM %d)", LCD.w, LCD.h, PAD.OUTLINE,
  PAD.SMALL, PAD.MEDIUM))

-- ---------------------------------------------------------------------------------------------
-- header and shape

do
  for i, full in ipairs({ main_src, link_src, update_src, selftest_src }) do
    local src = string.gsub(full, "%-%-[^\n]*", "") -- code only (comments may mention s:sub)
    if i == 1 then -- color.lua hands EdgeTX's io.open/read/seek/close to update.lua; nothing else of io
      src = string.gsub(src, "io%.open", "") src = string.gsub(src, "io%.read", "")
      src = string.gsub(src, "io%.seek", "") src = string.gsub(src, "io%.close", "")
    end
    -- no method calls on strings (no string metatable on the radio): crude but useful scan
    check(not string.find(src, "%)%s*:%s*%a+%(") and not string.find(src, "\"%s*:%a+%("),
      "no s:method() calls on string literals/results")
    check(not string.find(src, "%f[%w_]os%.") and not string.find(src, "%f[%w_]io%.") and
      not string.find(src, "utf8%.") and not string.find(src, "coroutine%.") and
      not string.find(src, "debug%."), "no os/io/utf8/coroutine/debug use")
    check(not string.find(src, "serialSetPower", 1, true) or not string.find(src, "serialSetPower%(") ,
      "never calls serialSetPower")
    check(not string.find(src, "serialGetPower%("), "never calls serialGetPower")
  end
end

-- ---------------------------------------------------------------------------------------------
-- fake ESP32 (fixture of the vectors' header)

local function fake_esp32()
  local E = {
    online = true, utc = 1765000000, last = 1764999000, synced = "1", state = "DONE", wifi = "OFF",
    ppw = "SET", pend = "0", late = { 0, 30, 90 },
    secrets = { { ssid = "home", pass = "homepassword" }, { ssid = "hotspot", pass = "" } },
    portal = { { ssid = "cafe", pass = "" }, { ssid = "home", pass = "homepassword" },
      { ssid = "work", pass = "workpassword" } },
    scan = { { ssid = "cafe", rssi = -50, open = "1" }, { ssid = "home", rssi = -61, open = "0" },
      { ssid = "Caf\xC3\xA9 *", rssi = -80, open = "1" } },
    scan_state = "none", log = {}, force = {}, bad_requests = 0, drop = 0, portal_mode = false,
    fw = "1.0.0", max = 1310720, boot = "-", sess = nil, busy_n = 0, aborts = 0, activated = nil,
    diag = { win = 1, res = "OK", att = 1, max = 2, cand = 1, ncand = 1, prio = 1, rssi = -61, ssid = "home",
      fail = "-", why = "-", code = 0 },
  }
  local function list()
    local t = {}
    for i, e in ipairs(E.secrets) do t[#t + 1] = { src = "S", slot = i - 1, ssid = e.ssid, pass = e.pass } end
    for i, e in ipairs(E.portal) do t[#t + 1] = { src = "P", slot = i - 1, ssid = e.ssid, pass = e.pass } end
    for i, e in ipairs(t) do
      e.used = "1"
      for j = 1, i - 1 do if t[j].ssid == e.ssid and t[j].pass == e.pass then e.used = "0" end end
    end
    return t
  end
  local function find_slot(slot, ssid)
    local s = L.dec_int(slot)
    local e = s and E.portal[s + 1]
    if e and e.ssid == ssid then return s + 1 end
  end
  -- E.now (set by new_world) gives the mock's ticks; E.tick_hook(E) runs before each answer (a
  -- scripted sync), E.blind(E) true = no answer (the sync attempt's blocking scan).
  local function utc()
    if E.utc_live and E.now then return E.utc + (E.now() - E.utc_t0) // 100 end
    return E.utc
  end
  function E.answer(line)
    local fr = L.parse(line, "request")
    if not fr then E.bad_requests = E.bad_requests + 1 return nil end
    local cmd, f = fr.word, fr.fields
    if E.tick_hook then E.tick_hook(E) end
    if E.blind and E.blind(E) then E.unheard = (E.unheard or 0) + 1 return nil end
    E.log[#E.log + 1] = cmd .. (#f > 0 and (" " .. table.concat(f, " ")) or "")
    if E.portal_mode then return { "ER", "PORTAL" } end
    -- E.has_rxwin: a firmware with reply pacing (spec §3.1); E.window cuts longer replies (serialWrite)
    if cmd == "RXWIN" and E.has_rxwin then E.window = L.dec_int(f[1]) return { "OK", f[1] } end
    local forced = E.force[cmd]
    if forced and #forced > 0 then return { "ER", table.remove(forced, 1) } end
    if cmd == "HELLO" then return { "OK", "1", E.fw, "XIAO", "5" } end
    -- firmware update (spec §7.2), replies at once
    local s = E.sess
    if cmd == "UINFO" then
      return { "OK", E.fw, "XIAO", "NMEA", tostring(E.max), E.boot, s and (s.ready and "READY" or "RECV") or "IDLE" }
    end
    if cmd == "UBEGIN" then
      if E.busy_n > 0 then E.busy_n = E.busy_n - 1 return { "ER", "BUSY" } end
      local size, hash = L.dec_int(f[1] or ""), L.dec_text(f[2] or "")
      if not size or not hash or #hash ~= 32 then return { "ER", "ARGS" } end
      if size > E.max then return { "ER", "SIZE", tostring(E.max) } end
      E.sess = { size = size, hash = hash, next = 0, count = (size + 155) // 156, data = {} }
      return { "OK", "156", tostring(E.sess.count) }
    end
    if cmd == "UDATA" then
      if not s then return { "ER", "NOSESS" } end
      local seq, data = L.dec_int(f[1] or ""), C.unb64(f[2] or "")
      if not seq or not data then return { "ER", "ARGS" } end
      if seq < s.next then return { "OK", tostring(s.next) } end
      if seq > s.next then return { "ER", "GAP", tostring(s.next) } end
      s.data[#s.data + 1] = data
      s.next = s.next + 1
      return { "OK", tostring(s.next) }
    end
    if cmd == "UEND" then
      if not s then return { "ER", "NOSESS" } end
      local img = table.concat(s.data)
      if s.next < s.count then return { "ER", "GAP", tostring(s.next) } end
      if string.sub(img, -32) ~= s.hash then E.sess = nil return { "ER", "HASH" } end
      s.ready, E.received = true, img
      return { "OK" }
    end
    if cmd == "UAPPLY" then
      if not s then return { "ER", "NOSESS" } end
      if not s.ready then return { "ER", "STATE" } end
      local d = UPD.parse_desc(string.sub(E.received, 289, 352))
      E.activated, E.fw, E.boot, E.sess = d.version, d.version, "NEW", nil -- restarts at once
      return { "OK" }
    end
    if cmd == "UABORT" then E.sess, E.aborts = nil, E.aborts + 1 return { "OK" } end
    if cmd == "TIME" and not E.notime then return { "OK", tostring(E.synced == "1" and utc() or 0), "0" } end
    if cmd == "STATUS" then
      return { "OK", E.synced, tostring(E.synced == "1" and utc() or 0), tostring(E.last), E.state, E.wifi, E.ppw, "S", "-61",
        L.enc_text("home"), "pool.ntp.org", "0", E.pend }
    end
    if cmd == "NET" then
      local t, i = list(), L.dec_int(f[1] or "")
      if not i or #f ~= 1 then return { "ER", "ARGS" } end
      local e = t[i + 1]
      if not e then return { "ER", "RANGE" } end
      return { "OK", tostring(i), tostring(#t), e.src, tostring(e.slot), e.pass == "" and "1" or "0", e.used, L.enc_text(e.ssid) }
    end
    if cmd == "SCAN" then E.scan_state = "run1" return { "OK", "RUN" } end
    if cmd == "SCANR" then
      if E.scan_state == "none" then return { "ER", "NOSCAN" } end
      if E.scan_hold and E.scan_hold > 0 then E.scan_hold = E.scan_hold - 1 return { "OK", "RUN" } end
      if E.scan_state == "run1" then E.scan_state = "done" return { "OK", "RUN" } end
      local i = L.dec_int(f[1])
      local e = E.scan[i + 1]
      if not e then return { "OK", tostring(#E.scan) } end
      return { "OK", tostring(#E.scan), tostring(i), tostring(e.rssi), e.open, L.enc_text(e.ssid) }
    end
    if cmd == "ADD" then
      local ssid, pass = L.dec_text(f[1]), L.dec_text(f[2])
      if not ssid or not pass then return { "ER", "ARGS" } end
      if #ssid < 1 or #ssid > 31 then return { "ER", "SSID" } end
      if not (pass == "" or (#pass >= 8 and #pass <= 63) or string.match(pass, "^" .. string.rep("%x", 64) .. "$")) then
        return { "ER", "PASS" }
      end
      for i, e in ipairs(E.portal) do
        if e.ssid == ssid then
          if e.pass == pass then return { "OK", "SAME", tostring(i - 1) } end
          e.pass = pass
          return { "OK", "UPDATED", tostring(i - 1) }
        end
      end
      if #E.portal >= 5 then return { "ER", "FULL" } end
      E.portal[#E.portal + 1] = { ssid = ssid, pass = pass }
      if E.on_add then E.on_add(E) end
      return { "OK", "ADDED", tostring(#E.portal - 1) }
    end
    if cmd == "UP" or cmd == "DOWN" or cmd == "FORGET" then
      local k = find_slot(f[1], L.dec_text(f[2] or "") or "")
      if not k then return { "ER", "NOSUCH" } end
      if cmd == "FORGET" then table.remove(E.portal, k) return { "OK" } end
      local to = cmd == "UP" and k - 1 or k + 1
      if to < 1 or to > #E.portal then return { "ER", "EDGE" } end
      E.portal[k], E.portal[to] = E.portal[to], E.portal[k]
      return { "OK", tostring(to - 1) }
    end
    if cmd == "SYNC" then
      if E.on_sync then return E.on_sync(E) end
      return { "OK", "STARTED" }
    end
    if cmd == "DIAG" and not E.nodiag then
      local d = E.diag
      return { "OK", tostring(d.win), d.res, tostring(d.att), tostring(d.max), tostring(d.cand), tostring(d.ncand),
        tostring(d.prio), tostring(d.rssi), L.enc_text(d.ssid), d.fail, d.why, tostring(d.code) }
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
    if cmd == "PORTAL" then
      if #f ~= 1 or f[1] ~= "OPEN" then return { "ER", "ARGS" } end
      E.portal_mode = true
      return { "OK" }
    end
    if cmd == "PPWSET" then
      if E.ppw == "COMPILED" then return { "ER", "FIXED" } end
      E.ppw_value = L.dec_text(f[1])
      E.ppw = "SET"
      return { "OK" }
    end
    if cmd == "PPWCLR" then E.ppw = "OPEN" return { "OK" } end
    if cmd == "WIPE" then
      if f[1] ~= "ERASE" then return { "ER", "ARGS" } end
      E.portal = {}
      E.ppw = "OPEN"
      E.late = { 0, 30, 90 }
      return { "OK" }
    end
    return { "ER", "UNKNOWN" }
  end
  return E
end

-- ---------------------------------------------------------------------------------------------
-- mocked EdgeTX: lvgl, serial, clock

-- Keys each constructor accepts in 2.12.6 (lua_lvgl_widget.cpp parseParam chains).
local BASE_KEYS = { "x", "y", "w", "h", "color", "opacity", "visible", "size", "pos", "floating", "type", "name", "children" }
local WIN_KEYS = { "flexFlow", "flexPad", "borderPad", "active" }
local function keys(...)
  local s = {}
  for _, list in ipairs({ ... }) do for _, k in ipairs(list) do s[k] = true end end
  return s
end
local KEYS = {
  label = keys(BASE_KEYS, { "text", "font", "align" }),
  box = keys(BASE_KEYS, WIN_KEYS, { "scrollBar", "scrollDir", "scrolled", "scrollTo", "align" }),
  button = keys(BASE_KEYS, WIN_KEYS, { "text", "press", "longpress", "checked", "textColor", "cornerRadius", "font" }),
  toggle = keys(BASE_KEYS, WIN_KEYS, { "get", "set" }),
  textEdit = keys(BASE_KEYS, WIN_KEYS, { "value", "length", "set" }),
  page = keys(BASE_KEYS, WIN_KEYS, { "title", "subtitle", "icon", "back", "menu", "backButton", "prevButton",
    "nextButton", "align", "scrollBar", "scrollDir", "scrolled", "scrollTo" }),
  confirm = keys(BASE_KEYS, WIN_KEYS, { "title", "message", "confirm", "cancel" }),
  menu = keys(BASE_KEYS, WIN_KEYS, { "title", "values", "get", "set" }),
  rectangle = keys(BASE_KEYS, WIN_KEYS, { "filled", "thickness", "rounded", "scrollBar", "scrollDir", "scrolled", "scrollTo", "align" }),
  message = keys(BASE_KEYS, WIN_KEYS, { "title", "message", "details" }),
}
local INT_KEYS = { x = true, y = true, w = true, h = true, length = true, flexPad = true, font = true, flexFlow = true }
local FULL = { box = true, page = true } -- full metatable: child constructors available
local MODAL = { confirm = true, menu = true, message = true }

-- The AUX2 receive buffer: a 512-byte circular DMA ring without overflow detection
-- (boards/generic_stm32/aux_ports.cpp:32-37, stm32_serial_driver.cpp stm32_serial_get_byte). It is
-- empty when the read and write positions are equal, so it holds at most 511 unread bytes: from 512
-- on, the writer laps the reader, which then sees only the newest (unread % 512) bytes.
local RING = 512
local function ring(rx)
  if #rx < RING then return rx end
  local keep = #rx % RING
  return keep == 0 and "" or string.sub(rx, -keep)
end

-- radio.yml as EdgeTX writes it: Time zone +1:00, Adjust RTC on, AUX1 GPS powered, AUX2 LUA
local function yml(tz, tzm, adj, aux1, aux1pw, aux2, aux2pw)
  return "semver: 2.12.6\r\nboard: tx16smk3\r\ntrainer: \r\n   mix: \r\n      0:\r\n         mode: ADD\r\n" ..
    "timezoneMinutes: " .. tzm .. "\r\ntimezone: " .. tz .. "\r\nadjustRTC: " .. adj .. "\r\nserialPort: \r\n" ..
    "   AUX1:\r\n      mode: " .. aux1 .. "\r\n      power: " .. aux1pw .. "\r\n" ..
    "   AUX2:\r\n      mode: " .. aux2 .. "\r\n      power: " .. (aux2pw or 0) .. "\r\n"
end
local DEFAULT_YML = yml(1, 0, 1, "GPS", 1, "LUA")

local function new_world(opts)
  opts = opts or {}
  local W = {
    now = opts.t0 or 5000, rx = ring(opts.stale or ""), tx = {}, reads = 0, roots = {}, all = {},
    modals = {}, texts = {}, runs = {}, mode = "chunk", esp = fake_esp32(), errors = {},
    clears = 0, kb = nil,
    -- trickle = n: replies arrive n bytes per serialRead call (partial lines), not at once
    trickle = opts.trickle, wire = "",
    -- delay = true: a reply becomes readable only at the next tick (as on the radio), not
    -- within the poll() that sent the request
    delay = false, later = "",
  }
  local files = opts.files or {}
  if opts.yml ~= false then files["/RADIO/radio.yml"] = opts.yml or DEFAULT_YML end
  W.F = C.new_fs(files, opts.folder_missing, UPD.FOLDER)
  W.esp.now = function() return W.now end
  W.esp.utc_t0 = W.now
  -- the radio clock: fixed (2025-12-06 06:46:40) unless opts.rtc (local seconds at t0) makes it run;
  -- W.rtc_adj is what EdgeTX's rtcAdjust() changes. getRtcTime only with opts.rtc and not opts.no_rtc_fn.
  W.rtc_adj = 0
  local function radio_secs()
    if not opts.rtc then return 1765003600 end
    return opts.rtc + (W.now - W.esp.utc_t0) // 100 + W.rtc_adj
  end
  W.fs = W.F.fs
  local function fail(msg) error("mock EdgeTX: " .. msg, 3) end
  -- the model's telemetry sensors (model.getSensor, 2.12.6 fields; setSensor only with opts.set_sensor, 3.0)
  W.pushes, W.tz, W.adjust_rtc = {}, opts.tz or 3600, opts.adjust_rtc ~= false
  W.sensors = opts.sensors or {}
  W.model = {
    getSensor = function(i)
      if math.type(i) ~= "integer" then fail("getSensor(integer)") end
      if i < 0 or i >= 60 then return nil end
      local x = W.sensors[i + 1]
      if not x then return { type = 0, name = "", unit = 0, prec = 0, id = 0, instance = 0 } end
      return { type = x.type or 0, name = x.name, unit = x.unit or 0, prec = 0, id = x.id, instance = x.instance }
    end,
    setSensor = opts.set_sensor and function(i, v)
      W.set_sensor = { i = i, v = v }
      W.sensors[i + 1] = { name = v.name, id = v.id, instance = v.instance, unit = v.unit }
      return true
    end or nil,
  }
  function W.sensor_slot()
    for _, x in ipairs(W.sensors) do if x.id == 0x5453 and x.instance == 1 then return true end end
  end

  -- serial
  local function serialRead(n)
    W.reads = W.reads + 1
    if n ~= nil and (math.type(n) ~= "integer" or n < 0) then fail("serialRead(n): bad n") end
    if W.trickle and W.wire ~= "" then
      W.rx = ring(W.rx .. string.sub(W.wire, 1, W.trickle))
      W.wire = string.sub(W.wire, W.trickle + 1)
    end
    if W.rx == "" then return "" end
    local take
    if n and n > 0 then
      take = math.min(n, 256, #W.rx)
    else
      local e = string.find(W.rx, "[\r\n]")
      take = math.min(e or #W.rx, 256)
    end
    local s = string.sub(W.rx, 1, take)
    W.rx = string.sub(W.rx, take + 1)
    return s
  end
  local function serialWrite(s)
    if type(s) ~= "string" then fail("serialWrite: not a string") end
    W.tx[#W.tx + 1] = s
    if W.esp.online then
      local toks = W.esp.answer(s)
      if toks and W.esp.drop > 0 then W.esp.drop = W.esp.drop - 1 toks = nil end -- reply lost
      if toks then
        local reply = L.encode_frame(L.parse(s, "request").id, toks)
        -- a window left set (by a monochrome tool or a bench client): only the first piece comes, and
        -- the colour tool never asks for the rest (replies of at most 30 bytes are never paced)
        local w = W.esp.window
        if w and w > 0 and #reply > w and #reply > 30 then reply = string.sub(reply, 1, w) end
        if W.trickle then W.wire = W.wire .. reply
        elseif W.delay then W.later = W.later .. reply
        else W.rx = ring(W.rx .. reply) end
      end
    end
  end

  -- lvgl
  local lv = {}
  local function log_text(v)
    if type(v) == "string" then W.texts[#W.texts + 1] = v end
  end
  local new_obj
  local function ctor(kind, parent)
    return function(a, b)
      local params = b or a
      if b ~= nil and parent == nil then params = b end
      if W.mode == "chunk" then fail("lvgl." .. kind .. " at chunk level returns nil in 2.12.6") end
      if W.mode == "param" then fail("lvgl." .. kind .. " from a param function") end
      if MODAL[kind] and parent then fail(kind .. " is not a child constructor") end
      if kind == "page" and parent then fail("page takes no parent") end
      if not MODAL[kind] and W.mode ~= "run" then fail("lvgl." .. kind .. " built outside run() (in a " .. W.mode .. ")") end
      return new_obj(kind, parent, params)
    end
  end
  local OBJ = {}
  OBJ.__index = function(o, k)
    if k == "set" then return function(self, t) for kk, v in pairs(t) do self.p[kk] = v end end end
    if k == "show" or k == "hide" then return function() end end
    if FULL[o.kind] then
      if k == "clear" then return function(self) self.children = {} end end
      if KEYS[k] and not MODAL[k] and k ~= "page" then
        return function(self, params)
          if not self.alive then fail("Invalid object (it has been closed or cleared).") end
          if W.mode ~= "run" then fail(k .. " built outside run() (in a " .. W.mode .. ")") end
          return new_obj(k, self, params)
        end
      end
    end
    fail("no method '" .. tostring(k) .. "' on a " .. o.kind)
  end
  new_obj = function(kind, parent, params)
    if type(params) ~= "table" then fail(kind .. ": params must be a table") end
    if parent and not parent.alive then fail("Invalid object (it has been closed or cleared).") end
    for k, v in pairs(params) do
      if not KEYS[kind][k] then fail(kind .. ": Invalid property '" .. tostring(k) .. "'") end
      if INT_KEYS[k] and math.type(v) ~= "integer" then fail(kind .. "." .. k .. " must be an integer") end
      if k == "color" and type(v) ~= "function" and math.type(v) ~= "integer" then fail(kind .. ".color") end
    end
    if kind == "textEdit" and params.length and params.length > 128 then fail("textEdit length > 128") end
    if kind == "page" and type(params.back) ~= "function" then fail("page without back: RTN does nothing") end
    if kind == "button" and type(params.press) ~= "function" then fail("button without press") end
    for _, k in ipairs({ "text", "title", "subtitle", "message" }) do log_text(params[k]) end
    if params.values then for _, v in ipairs(params.values) do log_text(v) end end
    local o = setmetatable({ kind = kind, p = params, children = {}, parent = parent, alive = true, cur = {} }, OBJ)
    W.all[#W.all + 1] = o
    if MODAL[kind] then
      W.modals[#W.modals + 1] = o
    elseif parent then
      parent.children[#parent.children + 1] = o
    else
      W.roots[#W.roots + 1] = o
    end
    return o
  end
  lv.clear = function(o)
    if o ~= nil then fail("clear(obj) not used here") end
    if W.mode ~= "run" then fail("lvgl.clear() outside run() (mode " .. W.mode .. ")") end
    -- the text keyboard is not modal: run() goes on while it is open, and deleting its field
    -- leaves the keyboard pointing at a freed object (libui/keyboard_base.cpp)
    if W.kb then fail("lvgl.clear() deletes the textEdit under the open keyboard") end
    W.clears = W.clears + 1
    for _, x in ipairs(W.all) do if not MODAL[x.kind] then x.alive = false end end
    W.roots = {}
  end
  for _, k in ipairs({ "label", "box", "button", "toggle", "textEdit", "page", "confirm", "menu", "message", "rectangle" }) do
    lv[k] = ctor(k)
  end
  lv.FLOW_ROW, lv.FLOW_COLUMN = 0, 1
  lv.PAD_TINY, lv.PAD_SMALL, lv.PAD_MEDIUM, lv.PAD_LARGE, lv.PAD_OUTLINE, lv.PAD_BORDER =
    PAD.TINY, PAD.SMALL, PAD.MEDIUM, PAD.LARGE, PAD.OUTLINE, PAD.BORDER
  lv.PAGE_BODY_HEIGHT, lv.UI_ELEMENT_HEIGHT = LCD.h - scale(45), scale(32)
  setmetatable(lv, { __index = function(_, k) error("lvgl." .. tostring(k) .. " is not in EdgeTX 2.12.6 (or the mock)", 2) end })

  local env = C.sandbox({
    lvgl = lv,
    serialRead = serialRead,
    serialWrite = serialWrite,
    getTime = function() return W.now end,
    io = { open = W.fs.open, read = W.fs.read, seek = W.fs.seek, close = W.fs.close },
    fstat = W.fs.fstat,
    dir = W.fs.dir,
    getDateTime = function()
      local y, mo, d, h, mi, sec = L.civil(radio_secs())
      return { year = y, mon = mo, day = d, hour = h, min = mi, sec = sec, hour12 = (h + 11) % 12 + 1,
        suffix = h < 12 and "am" or "pm" }
    end,
    getRtcTime = (opts.rtc and not opts.no_rtc_fn) and radio_secs or nil,
    serialGetPower = opts.power,
    serialGetLuaPort = opts.lua_port,
    -- always there in 2.12.6; nil without INTERNAL_GPS (api_general.cpp:1464-1483); nil = no GPS mode
    getTxGPS = function() if opts.gps_mode then return { fix = false, numsat = 0 } end end,
    model = W.model,
    UNIT_DATETIME = 39,
    setTelemetryValue = function(id, sub, inst, v, unit, prec, name)
      W.pushes[#W.pushes + 1] = { id = id, sub = sub, inst = inst, v = v, unit = unit, prec = prec, name = name }
      -- EdgeTX (telemetry_sensors.cpp, rtc.cpp): a time after a date on the same sensor sets the clock
      -- when it is more than 20 s off and Adjust RTC is on (W.adjust_rtc)
      local d = W.pushes[#W.pushes - 1]
      if unit == 39 and v & 0xFF == 0 and d and d.v & 0xFF == 0xFF and W.adjust_rtc and W.sensor_slot() then
        local utc = ST.days_from_civil((d.v >> 24) + 2000, (d.v >> 16) & 255, (d.v >> 8) & 255) * 86400 +
          (v >> 24) * 3600 + ((v >> 16) & 255) * 60 + ((v >> 8) & 255)
        local delta = radio_secs() - W.tz - utc
        if delta > 20 or delta < -20 then W.rtc_adj = W.rtc_adj - delta end
      end
      return false
    end,
    loadScript = function(path, mode)
      if mode ~= nil then fail("loadScript mode not expected") end
      if path == "/SCRIPTS/TOOLS/TimeSync/selftest.lua" then
        if opts.no_selftest then return nil, "loadScript(\"" .. path .. "\", \"bt\") error: File not found" end
        return load(selftest_src, "@selftest.lua", "t", W.env)
      end
      if path == "/SCRIPTS/TOOLS/TimeSync/update.lua" then
        if opts.no_update then return nil, "loadScript(\"" .. path .. "\", \"bt\") error: File not found" end
        return load(update_src, "@update.lua", "t", W.env)
      end
      if path ~= "/SCRIPTS/TOOLS/TimeSync/link.lua" then return nil, "loadScript(\"" .. tostring(path) .. "\") error: File not found" end
      if opts.no_link then return nil, "loadScript(\"" .. path .. "\", \"bt\") error: File not found" end
      return load(link_src, "@link.lua", "t", W.env)
    end,
    STDSIZE = 0, MIDSIZE = 2, DBLSIZE = 3, SMLSIZE = 1, BOLD = 5,
    COLOR_THEME_PRIMARY1 = 1, COLOR_THEME_SECONDARY1 = 4, COLOR_THEME_WARNING = 10,
    COLOR_THEME_DISABLED = 11, COLOR_THEME_ACTIVE = 9,
    LCD_W = LCD.w, LCD_H = LCD.h,
  })
  W.env = env

  W.tool = load(opts.src or main_src, "@color.lua", "t", env)()
  W.mode = "idle"

  -- what EdgeTX does after run() returns 0: re-evaluate function params of visible objects
  local function eval(o, k)
    local v = o.p[k]
    if type(v) == "function" then
      W.mode = "param"
      local ok, r, r2 = pcall(v)
      W.mode = "idle"
      if not ok then error(r, 0) end
      if k == "size" and (math.type(r) ~= "integer" or math.type(r2) ~= "integer") then
        error("mock EdgeTX: size() must return two integers", 0)
      end
      v = r
    end
    o.cur[k] = v
    log_text(v)
    return v
  end
  local function refresh(list)
    for _, o in ipairs(list) do
      if o.alive then
        local vis = o.p.visible == nil or eval(o, "visible")
        o.cur.visible = vis and true or false
        if vis then
          for _, k in ipairs({ "text", "title", "subtitle", "value", "color", "active", "get", "size" }) do
            if o.p[k] ~= nil then eval(o, k) end
          end
          refresh(o.children)
        end
      end
    end
  end
  -- Every object fits (checked after each refresh): no widget wider than MAXW, nor than its box's
  -- inner width (box w - 2 * PAD_OUTLINE with a flexFlow, lua_lvgl_widget.cpp:1542-1557; x + w
  -- without one), hidden ones too, since they show later in states a test may not reach; a
  -- FLOW_ROW's shown widths plus flexPad between them fit its inner width (LVGL's flex layout
  -- skips hidden objects, so only shown ones count in a row's sum).
  W.fit_runs, W.fit_bad = 0, {}
  local function bad(msg)
    if W.fit_bad[msg] then return end
    W.fit_bad[msg] = true
    if W.fit_quiet then return end -- a test that expects misfits counts them itself
    check(false, "layout " .. LCD.w .. "x" .. LCD.h .. ": " .. msg)
  end
  local function fit(list, room, flow, pad, where)
    local sum, n = 0, 0
    for _, o in ipairs(list) do
      if o.alive then
        local shown = o.cur.visible ~= false
        local w = o.p.w or (o.kind == "toggle" and TOGGLE_W) or nil
        local name = where .. " > " .. o.kind .. " '" .. tostring(o.cur.text or o.p.text or "") .. "'"
        if not w then
          bad(name .. ": no width")
        else
          local x = flow == nil and (o.p.x or 0) or 0
          if x + w > room then bad(string.format("%s: %d wide at %d, room %d", name, w, x, room)) end
          if w > MAXW then bad(string.format("%s: %d wide, over W = %d", name, w, MAXW)) end
          if shown then sum, n = sum + w, n + 1 end
          if FULL[o.kind] then
            fit(o.children, o.p.flexFlow and (w - 2 * PAD.OUTLINE) or w, o.p.flexFlow, o.p.flexPad or PAD.OUTLINE, name)
          end
        end
      end
    end
    if flow == lv.FLOW_ROW and n > 0 and sum + (n - 1) * pad > room then
      bad(string.format("%s: a row of %d needs %d, room %d", where, n, sum + (n - 1) * pad, room))
    end
  end
  W.refresh = function()
    refresh(W.roots)
    W.fit_runs = W.fit_runs + 1
    for _, pg in ipairs(W.roots) do
      if pg.alive then fit(pg.children, LCD.w - 2 * PAD.OUTLINE, pg.p.flexFlow, pg.p.flexPad or PAD.OUTLINE, "page '" ..
        tostring(pg.cur.subtitle or pg.p.subtitle or "") .. "'") end
    end
  end

  function W.init()
    W.mode = "run"
    W.tool.init()
    W.mode = "idle"
  end

  function W.tick(n)
    for _ = 1, n or 1 do
      C.mem_guard()
      W.now = W.now + 5
      W.rx, W.later = ring(W.rx .. W.later), ""
      if #W.modals == 0 then -- an open modal pauses run()
        W.mode = "run"
        local r = W.tool.run(0)
        W.mode = "idle"
        W.runs[#W.runs + 1] = r
        if r == 0 then W.refresh() end
      end
    end
  end

  -- objects currently shown (alive, and every ancestor visible)
  function W.shown(kind)
    local out = {}
    local function walk(list)
      for _, o in ipairs(list) do
        if o.alive and o.cur.visible ~= false then
          if not kind or o.kind == kind then out[#out + 1] = o end
          walk(o.children)
        end
      end
    end
    walk(W.roots)
    return out
  end
  function W.text_of(o) return o.cur.text or o.p.text end
  function W.screen_text()
    local t = {}
    for _, o in ipairs(W.shown()) do
      local s = o.cur.text or o.cur.title or o.cur.subtitle
      if type(s) == "string" and s ~= "" then t[#t + 1] = s end
    end
    return table.concat(t, "\n")
  end
  function W.find(kind, needle)
    for _, o in ipairs(W.shown(kind)) do
      local s = W.text_of(o)
      if s == needle or (needle and has(s, needle)) then return o end
    end
  end
  local function callback(f, ...)
    W.mode = "callback"
    local r = table.pack(f(...))
    W.mode = "idle"
    return table.unpack(r, 1, r.n)
  end
  -- the keyboard (open/close below) closes when another object gets the focus
  function W.press(text)
    local b = W.find("button", text)
    if not check(b ~= nil, "button '" .. text .. "' shown") then return end
    if b.cur.active == false then check(false, "button '" .. text .. "' is inactive") return end
    if W.kb then W.close_keyboard() end
    return callback(b.p.press)
  end
  function W.back()
    local pg = W.roots[1]
    callback(pg.p.back)
  end
  -- The text keyboard: a tap on a shown, active textEdit opens it (an inactive one is disabled:
  -- no click). It is not modal: run() keeps running meanwhile (W.tick).
  function W.open_keyboard(te)
    if not te.alive or te.cur.visible == false or te.cur.active == false then return false end
    if W.kb then W.close_keyboard() end
    W.kb = { te = te, text = te.cur.value or "" }
    return true
  end
  -- Editing ends (check-mark key, or the focus moves): the textarea takes at most `length`
  -- bytes (strncpy), EdgeTX trims trailing spaces, and set() runs only if the text changed
  -- (libui/textedit.cpp:82-107; lua_lvgl_widget.cpp LvglWidgetTextEdit::build).
  function W.close_keyboard(typed)
    local kb = W.kb
    W.kb = nil
    local te = kb.te
    local s = string.sub(typed or kb.text, 1, te.p.length or 32)
    if s == (te.cur.value or "") then return end
    s = string.gsub(s, " +$", "")
    if te.alive then callback(te.p.set, s) end
  end
  function W.type_into(te, s)
    if not check(W.open_keyboard(te), "textEdit can be edited") then return end
    W.close_keyboard(s)
  end
  function W.modal() return W.modals[#W.modals] end
  function W.close_modal(how, arg)
    local m = table.remove(W.modals)
    m.alive = false
    if how == "confirm" and m.p.confirm then callback(m.p.confirm) end
    if how == "cancel" and m.p.cancel then callback(m.p.cancel) end
    if how == "set" then callback(m.p.set, arg) end
  end
  function W.sent(cmdpat)
    local n = 0
    for _, l in ipairs(W.esp.log) do if string.find(l, cmdpat) then n = n + 1 end end
    return n
  end
  function W.all_runs_zero()
    for _, r in ipairs(W.runs) do if r ~= 0 then return false end end
    return true
  end
  return W
end

-- ---------------------------------------------------------------------------------------------
-- 1. shape, init: drain the ring, send HELLO

local stale = string.rep("x", 300) .. "\nTS1 0001 OK 1 1.0.0 XIAO 5*E360\n" .. string.rep("\n", 40) .. "partial"
local W = new_world({ stale = stale })
check(type(W.tool) == "table" and type(W.tool.init) == "function" and type(W.tool.run) == "function", "tool table")
eq(W.tool.useLvgl, true, "useLvgl = true")
W.init()
eq(#W.tx, 2, "init: two lines sent")
eq(W.esp.log[1], "RXWIN 0", "init: RXWIN 0 first (whole replies, whatever window an earlier client left)")
eq(W.esp.log[2], "HELLO", "init: then HELLO")
check(string.match(W.tx[2], "^TS1 %x%x%x%x HELLO%*%x%x%x%x\n$") ~= nil, "init: HELLO line shape")
-- the ring held only stale bytes before HELLO: after init it holds exactly the two replies (RXWIN's is
-- ignored: this fake ESP32 predates RXWIN and answers ER UNKNOWN)
check(string.match(W.rx, "^TS1 %x%x%x%x ER UNKNOWN%*%x%x%x%x\nTS1 %x%x%x%x OK 1 1%.0%.0 XIAO 5%*%x%x%x%x\n$") ~= nil,
  "init: stale bytes drained, replies kept")
check(W.reads <= 9, "init: drain is bounded (" .. W.reads .. " reads)")
count("ui: init")

-- 2. status screen
W.tick(3)
check(W.roots[1] and W.roots[1].kind == "page", "status: a page")
eq(W.roots[1].cur.subtitle, "ESP32 firmware 1.0.0 (XIAO)", "status: subtitle from HELLO")
W.tick(45) -- > 2 s: STATUS asked
local s = W.screen_text()
check(has(s, "Clock: synced by NTP"), "status: synced")
check(has(s, "ESP32 time: 2025-12-06 05:4"), "status: ESP32 time formatted")
check(has(s, "UTC"), "status: UTC marked")
check(has(s, "Last sync: 2025-12-06 05:30:00 UTC"), "status: last sync")
check(has(s, "Network: home (secrets.h), -61 dBm"), "status: network, source, rssi")
check(has(s, "NTP server: pool.ntp.org"), "status: ntp")
check(has(s, "Wi-Fi: off"), "status: wifi")
check(has(s, "Portal password: set"), "status: ppw")
check(has(s, "Radio clock: 2025-12-06 06:46:40"), "status: radio clock")
check(not has(s, "No answer"), "status: no 'No answer' while it answers")
for _, b in ipairs({ "Sync now", "Networks", "Portal password", "Wipe" }) do check(W.find("button", b), "status: button " .. b) end
-- STATUS about every 2 s
local before = W.sent("^STATUS")
W.tick(200) -- 10 s
local polls = W.sent("^STATUS") - before
check(polls >= 4 and polls <= 6, "status: polled about every 2 s (" .. polls .. " in 10 s)")
-- the ESP32 clock ticks on between polls
W.esp.utc = 1765000000 + 100
W.tick(41)
check(has(W.screen_text(), "ESP32 time: 2025-12-06 05:48:2"), "status: new utc shown")
-- after 2038-01-19 the ESP32's 32-bit utc/last go negative (spec §4): shown as invalid, the reply is
-- not refused (no "versions differ?"), and the rest of the page stays
W.esp.utc, W.esp.last = -2147483000, math.mininteger -- -2^31 (a literal would be a float here)
W.tick(41)
s = W.screen_text()
check(has(s, "ESP32 time: invalid"), "status: negative utc shown as invalid")
check(has(s, "Last sync: invalid"), "status: negative last shown as invalid")
check(has(s, "Network: home (secrets.h), -61 dBm"), "status: negative utc: the rest still shown")
check(not has(s, "versions differ"), "status: negative utc is not a bad reply")
W.esp.utc, W.esp.last = 1765000000 + 100, -1
W.tick(41)
s = W.screen_text()
check(has(s, "ESP32 time: 2025-12-06 05:4"), "status: valid utc with a negative last")
check(has(s, "Last sync: invalid"), "status: negative last alone shown as invalid")
W.esp.last = 1764999000
W.tick(41)
check(has(W.screen_text(), "Last sync: 2025-12-06 05:30:00 UTC"), "status: last sync back")
-- pend
W.esp.pend = "1" W.tick(41)
check(has(W.screen_text(), "Changes wait for the running sync attempt"), "status: pending shown")
W.esp.pend = "0"
count("ui: status")

-- Sync now
W.press("Sync now")
W.tick(2)
eq(W.sent("^SYNC$"), 1, "sync: SYNC sent")
check(has(W.screen_text(), "Sync started"), "sync: result shown")
-- every ER code gets a human message
local CODES = { "CRC", "FORMAT", "VERSION", "UNKNOWN", "ARGS", "RATE", "WAIT", "BUSY", "PORTAL", "RANGE",
  "NOSCAN", "SCAN", "NONETS", "SSID", "PASS", "FULL", "NOSUCH", "EDGE", "PPWLEN", "PPWCHARS", "FIXED",
  "STORE", "UNAVAIL", "INTERNAL", "NOPORTAL", "NOOTA", "SIZE", "NOSESS", "GAP", "IMAGE", "FLASH", "HASH",
  "VERIFY", "STATE" }
for _, code in ipairs(CODES) do
  local n = (code == "CRC" or code == "FORMAT") and 3 or ((code == "RATE" or code == "WAIT") and 6 or 1)
  local f = {}
  for i = 1, n do f[i] = code end
  W.esp.force.SYNC = f
  W.press("Sync now")
  W.tick(150)
  local msg = W.screen_text()
  check(not has(msg, "answered error " .. code) and not has(msg, "Sync started"), "ER " .. code .. " has a human message")
  W.esp.force.SYNC = nil
end
count("ui: ER messages")

-- 3. networks
W.press("Networks")
W.tick(15)
eq(W.roots[1].cur.subtitle, "Networks (tried top first)", "nets: page")
local netreqs = {}
for _, l in ipairs(W.esp.log) do if string.match(l, "^NET ") then netreqs[#netreqs + 1] = l end end
check(#netreqs == 5 and netreqs[1] == "NET 0" and netreqs[5] == "NET 4", "nets: NET 0..4, one per request")
s = W.screen_text()
check(has(s, "1. home") and has(s, "2. hotspot") and has(s, "3. cafe") and has(s, "4. home") and has(s, "5. work"), "nets: all 5 listed")
local sl = W.find("label", "secrets.h (read-only)")
check(sl and sl.cur.color == 11, "nets: secrets.h entries greyed")
check(has(s, "duplicate above: never tried"), "nets: unused duplicate marked")
local ups = 0
for _, b in ipairs(W.shown("button")) do if W.text_of(b) == "Up" then ups = ups + 1 end end
eq(ups, 3, "nets: Up/Down/Forget only on the 3 portal entries")
count("ui: networks")

-- Up on "work" (row 5 -> the third Up button), with one ER WAIT the client rides out
W.esp.force.UP = { "WAIT" }
local upbtns = {}
for _, b in ipairs(W.shown("button")) do if W.text_of(b) == "Up" then upbtns[#upbtns + 1] = b end end
local clears = W.clears
W.delay = true
W.mode = "callback" upbtns[3].p.press() W.mode = "idle"
W.tick(30)
W.delay = false
eq(W.sent("^UP 2 776F726B$"), 2, "up: UP 2 work sent, and re-sent once after ER WAIT")
eq(W.esp.portal[2].ssid, "work", "up: moved on the ESP32")
s = W.screen_text()
check(has(s, "Moved up") and has(s, "4. work"), "up: list re-read")
eq(W.clears - clears, 1, "up: one rebuild (the new list replaces the old one when complete)")

-- while the list is re-read, the old one stays shown with its buttons inactive
W.esp.drop = 1 -- NET 0's reply lost: the read takes a second
W.press("Reload")
W.tick(2)
s = W.screen_text()
check(has(s, "Reading the list... (0 of 0)") and has(s, "4. work"), "reload: old list shown while reading")
local upb = W.find("button", "Up")
check(upb and upb.cur.active == false, "reload: Up inactive while reading")
W.tick(30)
check(not has(W.screen_text(), "Reading the list"), "reload: done")
upb = W.find("button", "Up")
check(upb and upb.cur.active == true, "reload: Up active again")

-- Forget "cafe" (first P row): confirm first
local fbtn = W.find("button", "Forget")
W.mode = "callback" fbtn.p.press() W.mode = "idle"
check(W.modal() and W.modal().kind == "confirm", "forget: confirm opened")
check(has(W.modal().p.message, "cafe"), "forget: confirm names the network")
W.tick(5)
eq(W.sent("^FORGET"), 0, "forget: nothing sent while asking")
W.close_modal("cancel")
W.tick(5)
eq(W.sent("^FORGET"), 0, "forget: nothing sent after cancel")
W.press("Forget")
W.close_modal("confirm")
W.tick(20)
eq(W.sent("^FORGET 0 63616665$"), 1, "forget: FORGET 0 cafe sent after confirm")
check(not has(W.screen_text(), ". cafe") and has(W.screen_text(), "Forgotten: cafe."), "forget: gone from the list")
count("ui: networks")

-- 4. add by name
W.press("Add by name")
W.tick(2)
eq(W.roots[1].cur.subtitle, "Add a network", "add: page")
check(has(W.screen_text(), "hidden network can be added, but it is never joined"), "add: hidden-network note")
check(has(W.screen_text(), "VISIBLE"), "add: visible-password warning")
check(has(W.screen_text(), "check-mark key"), "add: keyboard close hint")
local tes = W.shown("textEdit")
eq(#tes, 2, "add: SSID and password fields")
local PASSWORD = "Sup3rSecretPw!"
-- validation: no SSID
W.press("Save") W.tick(2)
eq(W.sent("^ADD"), 0, "add: empty SSID not sent")
check(has(W.screen_text(), "SSID"), "add: SSID message")
W.type_into(tes[1], "lab")
W.tick(2)
-- no password, not open
W.press("Save") W.tick(2)
eq(W.sent("^ADD"), 0, "add: no password not sent")
W.type_into(tes[2], "short")
W.tick(2)
W.press("Save") W.tick(2)
eq(W.sent("^ADD"), 0, "add: 5-char password not sent")
check(has(W.screen_text(), "8-63 characters"), "add: password rule shown")
W.type_into(tes[2], PASSWORD)
W.tick(2)
check(has(W.screen_text(), "Password typed: 14 characters"), "add: length shown")
eq(tes[2].cur.value, "", "add: the password field shows nothing after editing")
W.press("Save")
W.tick(20)
eq(W.sent("^ADD 6C6162 " .. L.enc_text(PASSWORD) .. "$"), 1, "add: ADD lab <hex password> sent")
eq(W.esp.portal[#W.esp.portal].pass, PASSWORD, "add: ESP32 got the password")
eq(W.roots[1].cur.subtitle, "Networks (tried top first)", "add: back on the list")
check(has(W.screen_text(), "Added at the bottom"), "add: result shown")
-- open network by name
W.press("Add by name") W.tick(2)
tes = W.shown("textEdit")
W.type_into(tes[1], "lab2")
local tg = W.shown("toggle")[1]
W.mode = "callback" tg.p.set(1) W.mode = "idle"
W.tick(2)
eq(#W.shown("textEdit"), 1, "add open: password field hidden")
W.press("Save") W.tick(20)
eq(W.sent("^ADD 6C616232 %-$"), 1, "add open: ADD lab2 - sent")
count("ui: add by name")

-- EdgeTX's TextEdit trims trailing spaces and caps at its length; the warning says so, and
-- names the keys its keyboard lacks
W.press("Add by name") W.tick(2)
s = W.screen_text()
check(has(s, "drops trailing spaces") and has(s, "no ^ ` | ~ keys") and has(s, "setup portal"),
  "add: trailing-space / missing-keys warning")
tes = W.shown("textEdit")
W.type_into(tes[1], "lab3  ")
W.type_into(tes[2], string.rep("p", 70))
W.tick(2)
check(has(W.screen_text(), "Password typed: 64 characters"), "add: capped at the field's length")
W.type_into(tes[2], "password1   ")
W.tick(2)
check(has(W.screen_text(), "Password typed: 9 characters"), "add: trailing spaces trimmed")
-- while ADD is in flight the fields and Save are inactive: the keyboard is not modal, and the
-- reply rebuilds the page (a field open then would be deleted under the keyboard)
W.esp.drop = 1 -- the first reply is lost: ADD stays in flight for a second
W.press("Save")
W.tick(1)
check(tes[1].cur.active == false and tes[2].cur.active == false, "add in flight: fields inactive")
check(W.find("button", "Save").cur.active == false, "add in flight: Save inactive")
check(not W.open_keyboard(tes[2]), "add in flight: no keyboard opens")
W.tick(30)
eq(W.sent("^ADD 6C616233 " .. L.enc_text("password1") .. "$"), 2, "add in flight: re-sent once, trimmed")
eq(W.roots[1].cur.subtitle, "Networks (tried top first)", "add in flight: list after the reply")
-- the page was left (and entered again) before the reply: the reply doesn't navigate
table.remove(W.esp.portal) -- room for one more
W.press("Add by name") W.tick(2)
tes = W.shown("textEdit")
W.type_into(tes[1], "lab5") W.type_into(tes[2], "password5")
W.esp.drop = 1
W.press("Save") W.tick(1)
W.press("Cancel") W.tick(1)
W.press("Add by name") W.tick(30)
eq(W.roots[1].cur.subtitle, "Add a network", "add left: the late reply doesn't navigate")
-- (the mock ESP32 has no replay cache: the re-sent ADD finds it saved)
check(has(W.screen_text(), "Already saved with this password"), "add left: the result is still shown")
W.press("Cancel") W.tick(15)
-- no reply at all: active again after the TIMEOUT
W.press("Add by name") W.tick(2)
tes = W.shown("textEdit")
W.type_into(tes[1], "lab4") W.type_into(tes[2], "password4")
W.esp.online = false
W.press("Save")
W.tick(1)
check(tes[2].cur.active == false, "add timeout: inactive while waiting")
W.tick(70)
check(tes[2].cur.active == true and W.find("button", "Save").cur.active == true, "add timeout: active again")
check(has(W.screen_text(), "No reply yet: the ESP32 is busy") and has(W.screen_text(), "may still do it"),
  "add timeout: explained (busy for now: under 15 s of silence)")
check(W.open_keyboard(tes[2]), "add timeout: the keyboard opens again")
W.close_keyboard("")
W.esp.online = true
W.press("Cancel") W.tick(15)
count("ui: add by name")

-- 5. add from scan (5 portal entries now: forget one via the ESP32 state directly)
table.remove(W.esp.portal)
W.press("Reload") W.tick(15)
W.press("Add from scan")
W.tick(60)
eq(W.sent("^SCAN$"), 1, "scan: SCAN sent")
check(W.sent("^SCANR 0$") >= 2, "scan: SCANR 0 polled while RUN")
eq(W.sent("^SCANR 2$"), 1, "scan: entries read")
check(has(W.screen_text(), "3 networks heard"), "scan: results")
check(has(W.screen_text(), "Caf?? *  -80 dBm  open"), "scan: non-ASCII SSID shown safely")
W.press("Choose a network")
check(W.modal() and W.modal().kind == "menu", "scan: menu opened")
eq(#W.modal().p.values, 3, "scan: 3 choices")
W.close_modal("set", 2)
W.tick(2)
eq(W.roots[1].cur.subtitle, "Add a network", "scan: add page")
check(has(W.screen_text(), "Network: home"), "scan: chosen SSID fixed")
eq(#W.shown("textEdit"), 1, "scan: only the password field")
W.type_into(W.shown("textEdit")[1], "homepassword")
W.press("Save") W.tick(20)
eq(W.sent("^ADD 686F6D65 686F6D6570617373776F7264$"), 1, "scan: ADD home <hex> sent")
check(has(W.screen_text(), "Already saved with this password"), "scan: SAME result shown")
count("ui: add from scan")

-- 6. portal password
W.back() W.tick(2)
eq(W.roots[1].cur.title, "TimeSync", "back to status")
W.press("Portal password")
W.tick(45)
check(has(W.screen_text(), "Portal password: set"), "ppw: state")
tes = W.shown("textEdit")
eq(#tes, 2, "ppw: two fields")
local PPW = "newportalpw"
W.type_into(tes[1], PPW) W.type_into(tes[2], "different1")
W.tick(2)
W.press("Set password") W.tick(5)
eq(W.sent("^PPWSET"), 0, "ppw: mismatch not sent")
check(has(W.screen_text(), "differ"), "ppw: mismatch message")
W.type_into(tes[1], "short") W.type_into(tes[2], "short") W.tick(2)
W.press("Set password") W.tick(5)
eq(W.sent("^PPWSET"), 0, "ppw: short not sent")
W.type_into(tes[1], "caf\xC3\xA9pass") W.type_into(tes[2], "caf\xC3\xA9pass") W.tick(2)
W.press("Set password") W.tick(5)
eq(W.sent("^PPWSET"), 0, "ppw: non-ASCII not sent")
W.type_into(tes[1], PPW) W.type_into(tes[2], PPW) W.tick(2)
check(has(W.screen_text(), "they match"), "ppw: match shown")
W.press("Set password") W.tick(10)
eq(W.sent("^PPWSET " .. L.enc_text(PPW) .. "$"), 1, "ppw: PPWSET sent")
eq(W.esp.ppw_value, PPW, "ppw: ESP32 got it")
check(has(W.screen_text(), "Portal password set"), "ppw: result")
W.press("Clear password")
check(W.modal() and W.modal().kind == "confirm", "ppw clear: confirm")
local m = W.modal().p.message
check(has(m, "OPEN first setup") and has(m, "anyone in range who saves a network first"), "ppw clear: warning text")
W.tick(5)
eq(W.sent("^PPWCLR"), 0, "ppw clear: nothing before confirm")
W.close_modal("confirm")
W.tick(50)
eq(W.sent("^PPWCLR$"), 1, "ppw clear: PPWCLR sent")
check(has(W.screen_text(), "none: the next portal is an OPEN first setup"), "ppw clear: state refreshed")
-- compiled-in password
W.esp.ppw = "COMPILED" W.tick(45)
check(has(W.screen_text(), "compiled into the firmware"), "ppw compiled: explained")
eq(#W.shown("textEdit"), 0, "ppw compiled: no fields")
check(W.find("button", "Set password") == nil, "ppw compiled: no set button")
W.esp.ppw = "SET"
count("ui: portal password")

-- 7. wipe
W.back() W.tick(2)
W.press("Wipe")
check(W.modal() and W.modal().kind == "confirm", "wipe: confirm")
check(has(W.modal().p.message, "secrets.h stay") and has(W.modal().p.message, "OPEN first setup") and
  has(W.modal().p.message, "late retry goes back to its default"), "wipe: warning text")
W.tick(5)
eq(W.sent("^WIPE"), 0, "wipe: nothing before confirm")
W.close_modal("cancel") W.tick(5)
eq(W.sent("^WIPE"), 0, "wipe: nothing after cancel")
W.press("Wipe")
W.close_modal("confirm") W.tick(5)
eq(W.sent("^WIPE ERASE$"), 1, "wipe: WIPE ERASE sent after confirm")
check(has(W.screen_text(), "Wiped"), "wipe: result")
eq(#W.esp.portal, 0, "wipe: done on the ESP32")
count("ui: wipe")

-- 7b. open the setup portal: confirm, lost OK + ER PORTAL on the retry = success, reconnect
W.tick(45)
check(W.find("button", "Open setup portal"), "portal: button on status")
W.press("Open setup portal")
check(W.modal() and W.modal().kind == "confirm", "portal: confirm")
local pm = W.modal().p.message
check(has(pm, "TimeSync-Setup") and has(pm, "minutes") and has(pm, "portal open") and has(pm, "power-toggle"), "portal: confirm text")
W.tick(5)
eq(W.sent("^PORTAL"), 0, "portal: nothing before confirm")
W.close_modal("cancel") W.tick(5)
eq(W.sent("^PORTAL"), 0, "portal: nothing after cancel")
W.press("Open setup portal")
W.esp.drop = 1 -- the OK gets lost
W.close_modal("confirm")
W.tick(25)
eq(W.sent("^PORTAL OPEN$"), 2, "portal: PORTAL OPEN sent, re-sent after the lost OK")
s = W.screen_text()
check(has(s, "Setup portal open: join the Wi-Fi TimeSync-Setup (TX16S-TimeSync on v0.1.0)"),
  "portal: success shown after ER PORTAL on the retry (both access point names)")
check(has(s, "Setup portal open on the ESP32"), "portal: portal-open state shown")
check(not has(s, "Clock:"), "portal: stale status hidden")
local hb = W.sent("^HELLO")
W.tick(100)
check(W.sent("^HELLO") > hb, "portal: keeps polling HELLO")
check(has(W.screen_text(), "Setup portal open on the ESP32"), "portal: still open while ER PORTAL")
check(not has(W.screen_text(), "No answer"), "portal: no 'No answer' hints")
W.esp.portal_mode = false -- the portal closed, the ESP32 restarted
W.tick(100)
s = W.screen_text()
check(not has(s, "Setup portal open on the ESP32") and has(s, "Clock: synced"), "portal: reconnected")
check(has(s, "The ESP32 is back"), "portal: back message")
-- ER BUSY / NOPORTAL
W.esp.force.PORTAL = { "NOPORTAL" }
W.press("Open setup portal") W.close_modal("confirm") W.tick(5)
check(has(W.screen_text(), "Wipe, or hold BOOT"), "portal: NOPORTAL explained")
W.esp.force.PORTAL = { "BUSY" }
W.press("Open setup portal") W.close_modal("confirm") W.tick(5)
check(has(W.screen_text(), "Wi-Fi is busy"), "portal: BUSY explained")
W.esp.force.PORTAL = nil
count("ui: portal")

-- passwords never in any text the UI showed, nor kept in the client
for _, secret in ipairs({ PASSWORD, PPW, "homepassword" }) do
  local leaked
  for _, t in ipairs(W.texts) do if has(t, secret) then leaked = t end end
  check(leaked == nil, "secret '" .. secret .. "' never shown (" .. tostring(leaked) .. ")")
end
eq(W.esp.bad_requests, 0, "every line the tool sent is a valid request")
check(W.all_runs_zero(), "run() returned 0 every time so far (" .. #W.runs .. " runs)")
count("ui: secrets")

-- quit: back on the status page closes the tool
W.back()
W.tick(1)
eq(W.runs[#W.runs], 1, "back on status: run returns 1 (tool closes)")
count("ui: quit")

-- 8. no answer, then the ESP32 appears
local N = new_world({})
N.esp.online = false
N.init()
N.tick(59) -- just under 3 s: HELLO tried 3 times, behind one RXWIN 0
eq(#N.tx, 4, "no answer: RXWIN 0, then HELLO sent 3 times")
check(string.match(N.tx[1], "^TS1 %x%x%x%x RXWIN 0%*%x%x%x%x\n$") ~= nil, "no answer: RXWIN 0 first")
N.tick(1) -- 3 s: no reply, but that is "busy" for 15 s (a sync attempt's start): HELLO again, no hints
s = N.screen_text()
check(not has(s, "No answer") and has(s, "No reply yet: the ESP32 may be busy"), "no answer: busy, not gone, at 3 s")
check(N.roots[1].cur.subtitle ~= "What to check", "no answer: What to check not yet at 3 s")
check(#N.tx == 5 and N.tx[5] ~= N.tx[2] and string.find(N.tx[5], " HELLO%*"), "no answer: HELLO again with a new id")
eq(#N.tx - 1, 4, "no answer: no second RXWIN (nothing came cut)")
N.tick(234) -- 14.7 s: still busy
check(not has(N.screen_text(), "No answer"), "no answer: still busy just under 15 s")
N.tick(6) -- 15 s without any reply: now it is no answer
table.remove(N.tx, 1) -- (the lines checked below are the HELLOs)
s = N.screen_text()
check(has(s, "No answer from the ESP32"), "no answer: shown")
check(has(s, "AUX2 = LUA"), "no answer: AUX2 hint")
check(has(s, "GPIO6") and has(s, "GPIO20"), "no answer: wiring hint")
check(has(s, "AUX1"), "no answer: power hint")
check(has(s, "115200"), "no answer: baud hint")
check(not has(s, "Clock:"), "no answer: data hidden")
check(N.tx[1] == N.tx[2] and N.tx[2] == N.tx[3], "no answer: same line each time")
check(#N.tx >= 4 and N.tx[4] ~= N.tx[1], "no answer: keeps asking with a new id")
eq(N.roots[1].cur.subtitle, "What to check", "no answer: What to check opened by itself")
local h0 = N.sent("^HELLO")
N.tick(200) -- 10 s
eq(h0, 0, "no answer: nothing reached the ESP32 meanwhile")
check(#N.tx >= 6, "no answer: the page keeps sending HELLO (" .. #N.tx .. " lines)")
-- Back while it still doesn't answer: Status with the button; the page doesn't open again by itself
N.press("Back")
N.tick(400)
check(N.find("button", "Sync now") ~= nil, "no answer: Status stays after Back (the page opens once per session)")
check(has(N.screen_text(), "No answer from the ESP32 on AUX2. The tool keeps asking."), "no answer: said on Status")
check(not has(N.screen_text(), "garbled"), "no answer: not garbled")
N.press("What to check") N.tick(2)
eq(N.roots[1].cur.subtitle, "What to check", "What to check: the button opens it")
N.esp.online = true
N.tick(60)
s = N.screen_text()
check(has(s, "Found the ESP32 (firmware 1.0.0)."), "no answer: found")
check(not has(s, "No answer from the ESP32 on AUX2"), "no answer: the no-answer line goes")
local after = N.sent("^HELLO")
N.tick(100)
eq(N.sent("^HELLO"), after, "no answer: no more HELLO once found")
N.press("Back") N.tick(50)
s = N.screen_text()
check(not has(s, "No answer") and has(s, "Clock: synced"), "no answer: recovers")
-- STATUS unanswered later (HELLO known): the button on Status, the page not by itself
N.esp.online = false
N.tick(400)
check(N.find("button", "Sync now") ~= nil, "no answer again: Status stays")
check(not has(N.screen_text(), "Clock:"), "no answer again: data hidden")
N.press("What to check") N.tick(2)
eq(N.roots[1].cur.subtitle, "What to check", "What to check: opens again")
-- HELLO at most every 2 s on the page, also when the answers come at once
local busy = {}
for i2 = 1, 40 do busy[i2] = "BUSY" end
N.esp.force.HELLO = busy
N.esp.online = true
local hp = N.sent("^HELLO")
N.tick(200)
local rate = N.sent("^HELLO") - hp
check(rate >= 4 and rate <= 6, "What to check: HELLO about every 2 s (" .. rate .. " in 10 s)")
N.esp.force.HELLO = nil
N.tick(60)
check(has(N.screen_text(), "Found the ESP32"), "What to check: found again")
check(N.all_runs_zero(), "no answer: run() returned 0")
count("ui: no answer")

-- 8b. garbled answers: lines that don't parse (wrong baud) and CRC errors are said apart
do
  local G = new_world({})
  G.init()
  G.tick(45)
  G.esp.online = false
  local real = G.tick
  -- garbage with line ends arrives instead of replies
  for _ = 1, 40 do -- 20 s: no clean reply for over 15 s
    G.rx = G.rx .. "\x8f\x13garbage\n"
    real(10)
  end
  s = G.screen_text()
  check(has(s, "No answer from the ESP32 on AUX2") and has(s, "Something answers, but garbled"), "garbled: said on Status")
  G.tick(400) -- the garbage stops, still no answer: what was heard stays said until a clean answer
  check(has(G.screen_text(), "Something answers, but garbled"), "garbled: stays until a clean answer")
  G.press("What to check") G.tick(2)
  check(has(G.screen_text(), "Something answers, but garbled: check the wiring and the baud rate (115200)."),
    "garbled: said on What to check")
  G.esp.online = true
  G.tick(60)
  check(not has(G.screen_text(), "garbled"), "garbled: gone once it answers")
  count("ui: no answer")
end

-- 9. noise on the line between replies doesn't disturb the tool
local Z = new_world({})
Z.init()
Z.rx = "boot log garbage\n\0\255\19TS1\r\n" .. Z.rx
Z.tick(45)
check(has(Z.screen_text(), "Clock: synced"), "noise: status still read")
count("ui: noise")

-- 9b. replies that arrive in pieces (serialRead returns partial lines) work the same
local T = new_world({ trickle = 7 })
T.init()
T.tick(60)
check(has(T.screen_text(), "Clock: synced"), "trickle: status read from partial lines")
T.press("Networks")
T.tick(60)
check(has(T.screen_text(), "5. work"), "trickle: list read from partial lines")
-- entering the page again starts from an empty list, not the one read last time
T.back() T.tick(2)
T.esp.drop = 1
T.press("Networks")
T.tick(2)
check(has(T.screen_text(), "Reading the list") and not has(T.screen_text(), "1. home"), "nets: no stale list on entry")
T.tick(30)
-- an empty list (NET 0 -> ER RANGE) is no error
T.esp.secrets, T.esp.portal = {}, {}
T.press("Reload")
T.tick(10)
s = T.screen_text()
check(has(s, "No network saved.") and not has(s, "Past the end"), "nets: empty list, no error")
count("ui: partial lines")

-- 9c. more than 511 stale bytes: the ring laps, only the newest (unread % 512) bytes are left
local junk = string.rep("y", 1000) .. "\nTS1 0001 OK 1 1.0.0 XIAO 5*E360\n"
local R = new_world({ stale = junk })
eq(R.rx, string.sub(junk, -(#junk % 512)), "ring: the mock keeps the newest unread % 512 bytes")
R.init()
R.tick(45)
check(has(R.screen_text(), "Clock: synced"), "ring: the tool copes with a lapped ring")
count("ui: ring")

-- 10. link.lua missing: an error page, no crash
local F = new_world({ no_link = true })
F.init()
F.tick(2)
check(has(F.screen_text(), "Can't load /SCRIPTS/TOOLS/TimeSync/link.lua"), "missing link.lua: explained")
eq(#F.tx, 0, "missing link.lua: nothing sent")
count("ui: missing link")

-- 11. the mock itself refuses what EdgeTX 2.12.6 lacks
do
  local env = C.sandbox({})
  for _, g in ipairs({ "os", "io", "utf8", "coroutine", "debug", "require", "serialGetPowr" }) do
    check(not pcall(function() return env[g] end), "sandbox has no " .. g)
  end
  -- optional APIs read as nil (absent in 2.12.6 / the simulator) unless a test hands them in
  for _, g in ipairs({ "serialGetLuaPort", "serialGetPower", "getRtcTime" }) do
    local ok, v = pcall(function() return env[g] end)
    check(ok and v == nil, "sandbox: optional " .. g .. " reads as nil")
  end
  check(not pcall(function() return ("x"):upper() end), "no string metatable")
  check(not pcall(function() return W.env.lvgl.rect end), "lvgl.rect not in 2.12.6")
  count("ui: sandbox")
end

-- ---------------------------------------------------------------------------------------------
-- 12. firmware update (spec §7): the Update page, confirm, transfer, result

local FOLDER = UPD.FOLDER
local NEWIMG = C.make_image({ size = 5000, version = "2.0.0", seed = 77 })
local function upd_world(o)
  o = o or {}
  local files = o.files or {
    [FOLDER .. "firmware-xiao_esp32c3.bin"] = NEWIMG,
    [FOLDER .. "firmware-supermini_esp32c3.bin"] = C.make_image({ size = 5000, board = "SUPERMINI" }),
    [FOLDER .. "merged-xiao_esp32c3.bin"] = C.make_image({ size = 5000, patch = { [24] = C.le32(0x3FCD5820) } }),
    [FOLDER .. "same.bin"] = C.make_image({ size = 4000, version = "1.0.0" }),
    [FOLDER .. "z-big.bin"] = C.make_image({ size = UPD.EST_RATE * 60 + 1, version = "3.0.0" }),
  }
  local U = new_world({ files = files, folder_missing = o.folder_missing, no_update = o.no_update })
  U.init()
  U.tick(45)
  return U
end

local function log_since(Wd, n0, pat)
  local c = 0
  for i = n0 + 1, #Wd.esp.log do if string.find(Wd.esp.log[i], pat) then c = c + 1 end end
  return c
end

do -- the page: UINFO, the list with verdicts, mismatches greyed and not selectable
  local U = upd_world()
  check(U.find("button", "Update firmware"), "update: button on the Status page")
  U.press("Update firmware")
  U.tick(3)
  eq(U.roots[1].cur.subtitle, "Update firmware", "update: page")
  eq(U.sent("^UINFO"), 1, "update: UINFO asked")
  local s = U.screen_text()
  check(has(s, "Running: 1.0.0 (XIAO, NMEA)"), "update: running firmware shown")
  check(has(s, "this ESP32 takes firmware-xiao_esp32c3.bin"), "update: which file to use")
  local b = U.find("button", "firmware-xiao_esp32c3.bin: 2.0.0")
  check(b ~= nil, "update: the good file is a button with its version")
  local sm = U.find("label", "firmware-supermini_esp32c3.bin: for SUPERMINI, this ESP32 is a XIAO")
  check(sm and sm.cur.color == 11, "update: the SuperMini image greyed with the reason")
  check(U.find("button", "firmware-supermini") == nil, "update: a mismatch is not selectable")
  check(U.find("label", "merged-xiao_esp32c3.bin: not a TimeSync app image (merged-*.bin"), "update: merged explained")
  check(not has(s, "more files not shown"), "update: all files shown")
  eq(U.F.open_handles, 0, "update: files closed after listing")
  -- the confirm: old -> new, duration, keep on; cancel sends nothing
  U.press("firmware-xiao_esp32c3.bin: 2.0.0")
  check(U.modal() and U.modal().kind == "confirm", "update: confirm")
  eq(U.modal().p.message, "Install 2.0.0 (now 1.0.0)? About 1 minute. Keep the radio on and this tool open " ..
    "until it shows the new version.", "update: confirm text")
  U.close_modal("cancel")
  U.tick(5)
  eq(U.sent("^UBEGIN"), 0, "update: nothing sent after cancel")
  -- reinstall of the running version
  U.press("same.bin: 1.0.0")
  check(has(U.modal().p.message, "1.0.0 is already installed. Reinstall? About 1 minute."), "update: reinstall asked")
  U.close_modal("cancel")
  U.press("z-big.bin: 3.0.0")
  check(has(U.modal().p.message, "Install 3.0.0 (now 1.0.0)? About 2 minutes."), "update: minutes, plural")
  U.close_modal("cancel")
  -- go: progress page, nothing else sent meanwhile
  U.press("firmware-xiao_esp32c3.bin: 2.0.0")
  local uinfo_id = tonumber(string.sub(U.tx[#U.tx], 5, 8), 16)
  U.close_modal("confirm")
  local n0, tx0 = #U.esp.log, #U.tx
  U.tick(1)
  eq(U.roots[1].cur.subtitle, "Updating the ESP32 firmware", "update: progress page")
  check(has(U.screen_text(), "Installing 2.0.0 (now 1.0.0)"), "update: what is installed")
  check(has(U.screen_text(), "EXIT held long") and has(U.screen_text(), "after 15 s"), "update: what closing the tool does")
  U.tick(4)
  local s2 = U.screen_text()
  check(has(s2, " of 4 KB ("), "update: progress in KB and %")
  local fill
  for _, o in ipairs(U.shown("rectangle")) do if o.p.filled then fill = o end end
  check(fill ~= nil, "update: a progress bar")
  check(U.find("button", "Cancel") ~= nil, "update: Cancel shown while sending")
  eq(tonumber(string.sub(U.tx[tx0 + 1], 5, 8), 16), L.next_id(uinfo_id), "update: UBEGIN's id follows the client's")
  -- after UAPPLY: no Cancel any more, the keep-open note instead
  local seen_apply
  for _ = 1, 60 do
    U.tick(1)
    if has(U.screen_text(), "Keep this tool open until it shows the new version") then
      seen_apply = true
      check(U.find("button", "Cancel") == nil, "update: no Cancel after UAPPLY")
      break
    end
  end
  check(seen_apply, "update: the keep-open note after UAPPLY")
  U.tick(60)
  check(has(U.screen_text(), "Updated: 1.0.0 -> 2.0.0"), "update: result shown")
  eq(U.find("label", "Updated: 1.0.0 -> 2.0.0").cur.color, 1, "update: success in the normal colour")
  eq(U.esp.received, NEWIMG, "update: the ESP32 got the file byte for byte")
  eq(U.esp.activated, "2.0.0", "update: activated")
  eq(log_since(U, n0, "^STATUS"), 0, "update: no STATUS while updating")
  eq(log_since(U, n0, "^UDATA"), (5000 + 155) // 156, "update: every chunk once")
  check(U.find("button", "Cancel") == nil, "update: no Cancel after the end")
  eq(U.esp.bad_requests, 0, "update: every line valid")
  eq(U.F.open_handles, 0, "update: file closed")
  -- ids go on after the transfer: the client's next request has a fresh id
  local last_id = tonumber(string.sub(U.tx[#U.tx], 5, 8), 16)
  local ntx = #U.tx
  U.press("Done")
  U.tick(50)
  eq(U.roots[1].cur.subtitle, "ESP32 firmware 2.0.0 (XIAO)", "update: HELLO again: the new version on Status")
  eq(tonumber(string.sub(U.tx[ntx + 1], 5, 8), 16), L.next_id(last_id), "update: the client goes on with the next id")
  check(U.all_runs_zero(), "update: run() returned 0")
  count("ui: update")
end

do -- cancel: inline question (no modal: the transfer goes on), UABORT, nothing activated
  local U = upd_world({ files = { [FOLDER .. "firmware-xiao_esp32c3.bin"] = C.make_image({ size = 60000, version = "2.0.0" }) } })
  U.press("Update firmware") U.tick(3)
  U.press("firmware-xiao_esp32c3.bin: 2.0.0") U.close_modal("confirm")
  U.tick(25)
  local pt = U.screen_text()
  check(has(pt, " KB/s, about ") and has(pt, " left"), "progress: rate and time left (" .. pt .. ")")
  U.press("Cancel")
  U.tick(1)
  check(U.modal() == nil, "cancel: asked inline, not in a modal")
  check(has(U.screen_text(), "Cancel the update?"), "cancel: question shown")
  local sent = U.sent("^UDATA")
  U.tick(3)
  check(U.sent("^UDATA") > sent, "cancel: the transfer goes on while asking")
  U.press("No, go on") U.tick(1)
  check(not has(U.screen_text(), "Cancel the update?"), "cancel: question gone after 'No'")
  -- the back button asks too
  U.back() U.tick(1)
  eq(U.roots[1].cur.subtitle, "Updating the ESP32 firmware", "cancel: back doesn't leave while updating")
  check(has(U.screen_text(), "Cancel the update?"), "cancel: back asks to cancel")
  U.esp.drop = 1 -- the UABORT reply is lost: the tool waits for it a while
  U.press("Yes, cancel")
  U.tick(2)
  check(has(U.screen_text(), "Stopping..."), "cancel: stopping")
  check(U.find("button", "Cancel") == nil, "cancel: no Cancel while stopping")
  U.tick(30)
  eq(U.sent("^UABORT"), 2, "cancel: UABORT sent (and re-sent after its lost reply)")
  eq(U.esp.sess, nil, "cancel: session discarded")
  eq(U.esp.activated, nil, "cancel: nothing activated")
  check(has(U.screen_text(), "Cancelled"), "cancel: result shown")
  eq(U.find("label", "Cancelled").cur.color, 10, "cancel: result in the warning colour")
  local udata = U.sent("^UDATA")
  U.tick(20)
  eq(U.sent("^UDATA"), udata, "cancel: no more data")
  U.back() U.tick(2)
  eq(U.roots[1].cur.title, "TimeSync", "cancel: back leaves once over")
  check(U.roots[1].cur.subtitle ~= "Updating the ESP32 firmware", "cancel: left the progress page")
  eq(U.F.open_handles, 0, "cancel: file closed")
  count("ui: update")
end

do -- BUSY: retried, said on screen
  local U = upd_world()
  U.esp.busy_n = 2
  U.press("Update firmware") U.tick(3)
  U.press("firmware-xiao_esp32c3.bin: 2.0.0") U.close_modal("confirm")
  U.tick(5)
  check(has(U.screen_text(), "Wi-Fi is busy (a sync is running); retrying..."), "busy: shown")
  U.tick(150)
  check(has(U.screen_text(), "Updated: 1.0.0 -> 2.0.0"), "busy: then updated")
  eq(U.sent("^UBEGIN"), 3, "busy: UBEGIN retried")
  -- a question left open when the transfer ends goes away
  U.back() U.tick(2)
  U.press("Update firmware") U.tick(3)
  U.press("firmware-xiao_esp32c3.bin: 2.0.0") U.close_modal("confirm")
  U.tick(2)
  U.press("Cancel")
  U.tick(80)
  check(has(U.screen_text(), "Updated: 2.0.0 -> 2.0.0"), "open question: the transfer ended")
  check(not has(U.screen_text(), "Cancel the update?"), "open question: gone at the end")
  count("ui: update")
end

do -- an error from the ESP32 ends it with the reason
  local U = upd_world()
  U.esp.max = 4500 -- UINFO says 4500 now: the 5000-byte file is refused before UBEGIN
  U.press("Update firmware") U.tick(3)
  check(U.find("label", "firmware-xiao_esp32c3.bin: too big: max 4500 bytes"), "too big: refused in the list")
  check(U.find("button", "firmware-xiao") == nil, "too big: not selectable")
  U.esp.max = 1310720
  U.press("Reload") U.tick(3)
  U.press("firmware-xiao_esp32c3.bin: 2.0.0") U.close_modal("confirm")
  U.esp.force.UEND = { "HASH" }
  U.tick(80)
  check(has(U.screen_text(), "The file is damaged"), "ER HASH: explained")
  eq(U.esp.activated, nil, "ER HASH: nothing activated")
  eq(U.sent("^UAPPLY"), 0, "ER HASH: no UAPPLY")
  count("ui: update")
end

do -- too old, no slot, no answer, empty and missing folder, missing update.lua
  local U = upd_world()
  U.esp.force.UINFO = { "UNKNOWN" }
  U.press("Update firmware") U.tick(3)
  check(has(U.screen_text(), "This firmware is too old to update from the radio: flash it over USB once."), "too old")
  U.esp.max = 0
  U.press("Reload") U.tick(3)
  check(has(U.screen_text(), "no OTA slot"), "no slot")
  U.esp.max = 1310720
  U.esp.online = false
  U.press("Reload") U.tick(70)
  check(has(U.screen_text(), "Asking the ESP32...") and has(U.screen_text(), "No reply yet"),
    "no answer: UINFO asked again while under 15 s (busy)")
  local uinfos = 0
  for _, l in ipairs(U.tx) do if string.find(l, " UINFO%*") then uinfos = uinfos + 1 end end
  check(uinfos >= 4, "no answer: UINFO sent again after its 3 tries (" .. uinfos .. " lines)")
  U.tick(250)
  check(has(U.screen_text(), "No answer from the ESP32. See What to check on the Status page."), "no answer")
  U.esp.online = true
  U.press("Reload") U.tick(3)
  check(U.find("button", "firmware-xiao_esp32c3.bin: 2.0.0"), "reload: list again")
  U.esp.force.UINFO = { "PORTAL" }
  U.press("Reload") U.tick(3)
  check(has(U.screen_text(), "setup portal is open"), "portal open: explained")
  local E = upd_world({ files = { [FOLDER .. "readme.txt"] = "x" } })
  E.press("Update firmware") E.tick(3)
  check(has(E.screen_text(), "No .bin file in /SCRIPTS/TOOLS/TimeSync/update/: copy firmware-xiao_esp32c3.bin into it."),
    "empty folder: path shown")
  local M2 = upd_world({ folder_missing = true })
  M2.press("Update firmware") M2.tick(3)
  check(has(M2.screen_text(), "The folder /SCRIPTS/TOOLS/TimeSync/update/ is missing on the SD card"),
    "missing folder: path shown")
  local N2 = upd_world({ no_update = true })
  N2.press("Update firmware") N2.tick(3)
  check(has(N2.screen_text(), "Can't load /SCRIPTS/TOOLS/TimeSync/update.lua: loadScript"), "missing update.lua: explained")
  check(has(N2.screen_text(), "File not found"), "missing update.lua: the reason")
  N2.back() N2.tick(3)
  check(has(N2.screen_text(), "Clock: synced"), "missing update.lua: the rest works")
  -- more files than listed
  local many = {}
  for i = 1, UPD.MAX_FILES + 2 do many[FOLDER .. string.format("f%02d.bin", i)] = "x" end
  local M3 = upd_world({ files = many })
  M3.press("Update firmware") M3.tick(3)
  check(has(M3.screen_text(), "(2 more files not shown)"), "many files: the rest counted")
  -- a rolled-back update is mentioned
  local R2 = upd_world()
  R2.esp.boot = "RB"
  R2.press("Update firmware") R2.tick(3)
  check(has(R2.screen_text(), "The last update was rolled back"), "boot RB: mentioned")
  count("ui: update")
end

-- ---------------------------------------------------------------------------------------------
-- 13. the Test page (selftest.lua) end to end, against a scripted ESP32

local TX = ST.TEXT
local DUMP = os.getenv("TSYNC_DUMP") -- set: print the pages' text (for docs and reviews)
local function dump(title, Wd)
  if DUMP then print("---- " .. title .. "\n" .. Wd.screen_text() .. "\n----") end
end

-- o.script: { {dt, function(E, d)} ... } applied dt ticks after SYNC; o.blinds: { {from, to} ... }
-- after SYNC without answers (the blocking scan).
local function test_world(o)
  o = o or {}
  local Tw = new_world({ rtc = o.rtc or (1765000000 + 3600), yml = o.yml, power = o.power, lua_port = o.lua_port,
    no_rtc_fn = o.no_rtc_fn, no_selftest = o.no_selftest, files = o.files, sensors = o.sensors,
    set_sensor = o.set_sensor, adjust_rtc = o.adjust_rtc, gps_mode = o.gps_mode })
  local E = Tw.esp
  E.utc_live = true
  for k, v in pairs(o.esp or {}) do E[k] = v end
  E.on_sync = function(e)
    e.sync_at = e.now()
    local d = e.diag
    d.win, d.res, d.att, d.cand, d.ncand, d.prio, d.rssi, d.ssid, d.fail, d.why, d.code =
      d.win + 1, "RUN", 0, 0, 0, 0, 0, "", "-", "-", 0
    e.state = "IDLE"
    e.steps = {}
    for i, st in ipairs(o.script or {}) do e.steps[i] = st end
    return { "OK", "STARTED" }
  end
  E.tick_hook = function(e)
    if not e.sync_at then return end
    while e.steps[1] and e.now() - e.sync_at >= e.steps[1][1] do table.remove(e.steps, 1)[2](e, e.diag) end
  end
  E.blind = function(e)
    if not e.sync_at then return false end
    local dt = e.now() - e.sync_at
    for _, b in ipairs(o.blinds or {}) do if dt >= b[1] and dt < b[2] then return true end end
    return false
  end
  Tw.init()
  Tw.tick(45)
  return Tw
end

local SUCCESS = {
  { 0, function(e) e.state = "CONNECT" end },
  { 400, function(e, d) d.att, d.cand, d.ncand, d.prio, d.rssi, d.ssid = 1, 1, 2, 1, -58, "home" end },
  { 700, function(e) e.state = "NTP" end },
  { 1000, function(e, d) e.state, d.res, e.synced, e.last = "DONE", "OK", "1", 1765000010 end },
}

local function wait_for(Wd, needle, max)
  for _ = 1, max or 4000 do
    if has(Wd.screen_text(), needle) then return true end
    Wd.tick(1)
  end
  return has(Wd.screen_text(), needle)
end

do -- success: button -> run -> phases -> clocks -> fine + the AUX1 hint
  local Tw = test_world({ script = SUCCESS, blinds = { { 50, 400 } } })
  check(Tw.find("button", "Test"), "test: button on Status")
  Tw.press("Test")
  Tw.tick(2)
  eq(Tw.roots[1].cur.subtitle, "Test", "test: page")
  local ra = Tw.find("button", "Run again")
  check(ra and ra.cur.active == false, "test: Run again inactive while running")
  check(wait_for(Tw, TX.blind), "test: the scan's silence explained")
  check(wait_for(Tw, "Joining \"home\" (#1 in the try order, -58 dBm): network 1 of 2 heard."), "test: joining shown")
  check(wait_for(Tw, "Joined \"home\": waiting for NTP..."), "test: NTP shown")
  check(wait_for(Tw, "Synced: NTP set the ESP32's clock (via \"home\")."), "test: synced shown")
  check(wait_for(Tw, ST.say("prove_hint", "AUX1")), "test: the GPS-port hint names AUX1")
  local s = Tw.screen_text()
  check(has(s, "Radio clock (local): 2025-12-06 06:4"), "test: radio local time")
  check(has(s, "(Time zone +1:00)"), "test: time zone from radio.yml")
  check(has(s, "Difference: 0 s (radio minus ESP32, +/-2 s)"), "test: difference")
  check(has(s, TX.fine), "test: verdict")
  check(has(s, "The link (AUX2) and the GPS stream (AUX1) are separate wires"), "test: separate wires said")
  check(Tw.find("button", "Run again").cur.active == true, "test: Run again active when done")
  check(Tw.find("button", "What to check") == nil, "test: no What to check when it answers")
  eq(Tw.sent("^SYNC$"), 1, "test: one SYNC")
  check(Tw.sent("^DIAG$") >= 3, "test: DIAG polled")
  check((Tw.esp.unheard or 0) > 0, "test: the scan's silence was there")
  eq(Tw.esp.bad_requests, 0, "test: every line valid")
  dump("Test page: success", Tw)
  -- Run again: a new run
  Tw.press("Run again")
  Tw.tick(30)
  eq(Tw.sent("^SYNC$"), 2, "test: Run again runs again")
  Tw.press("Back") Tw.tick(2)
  eq(Tw.roots[1].cur.subtitle, "ESP32 firmware 1.0.0 (XIAO)", "test: Back to Status")
  local n = #Tw.esp.log
  Tw.tick(400)
  check(log_since(Tw, n, "^DIAG") == 0 and log_since(Tw, n, "^SYNC") == 0, "test: nothing of the test once left")
  check(Tw.all_runs_zero(), "test: run() returned 0")
  count("ui: test")
end

do -- JOIN/PASS: both attempts fail; the reason and the advice
  local Tw = test_world({ esp = { synced = "0" }, blinds = { { 50, 400 }, { 3500, 3800 } }, script = {
    { 0, function(e) e.state = "CONNECT" end },
    { 400, function(e, d) d.att, d.cand, d.ncand, d.prio, d.rssi, d.ssid = 1, 1, 1, 2, -70, "home" end },
    { 1400, function(e, d) e.state, d.fail, d.why, d.code = "IDLE", "JOIN", "PASS", 202 end },
    { 3450, function(e, d) e.state, d.att, d.cand, d.ncand = "CONNECT", 2, 0, 0 end },
    { 3800, function(e, d) d.cand, d.ncand = 1, 1 end },
    { 4800, function(e, d) e.state, d.res = "GAVEUP", "FAIL" end },
  } })
  Tw.press("Test")
  check(wait_for(Tw, "Attempt 1 failed: \"home\" refused the login: wrong password?"), "join/pass: attempt 1")
  check(has(Tw.screen_text(), "Next attempt in about 30 s (2 of 2)."), "join/pass: next attempt")
  check(wait_for(Tw, "Sync failed: \"home\" refused the login: wrong password? Add it again with the right one (Networks)."),
    "join/pass: failed with the reason")
  check(wait_for(Tw, TX.no_esp_time), "join/pass: no ESP32 time to compare")
  dump("Test page: JOIN/PASS failure", Tw)
  count("ui: test")
end

do -- the AUX1 watch: the radio 2 min off; EdgeTX corrects it
  local Tw = test_world({ rtc = 1765000000 + 3600 + 125, script = SUCCESS })
  Tw.press("Test")
  check(wait_for(Tw, "Difference: +2 min 05 s"), "watch: the difference")
  check(has(Tw.screen_text(), ST.say("corrects", "AUX1")), "watch: EdgeTX corrects this")
  check(wait_for(Tw, "Watching for EdgeTX to correct its clock from AUX1"), "watch: watching")
  Tw.tick(2000)
  Tw.rtc_adj = -125
  check(wait_for(Tw, ST.say("corrected", "AUX1")), "watch: corrected")
  check(has(Tw.screen_text(), "Difference: 0 s"), "watch: new difference")
  dump("Test page: AUX1 correction seen", Tw)
  count("ui: test")
end

do -- no getRtcTime: getDateTime gives the same; radio.yml warnings; old firmware; unknown time zone
  -- no port in GPS or LUA mode saved (a LUA port without GPS would be the LUA-only route, below)
  local Tw = test_world({ no_rtc_fn = true, script = SUCCESS, yml = yml(1, 0, 0, "TELEMETRY_IN", 1, "NONE") })
  Tw.press("Test")
  check(wait_for(Tw, ST.say("prove_hint", nil)), "no getRtcTime: done (no GPS port: 'the GPS wire')")
  local s = Tw.screen_text()
  check(has(s, "Difference: 0 s"), "no getRtcTime: same difference")
  check(has(s, TX.adjust_off), "yml: Adjust RTC off warned")
  check(has(s, "No port is set to GPS (AUX1: TELEMETRY_IN, AUX2: NONE;"), "yml: no GPS port warned")
  local O = test_world({ esp = { nodiag = true, synced = "0", last = 0 }, script = {
    { 0, function(e) e.state = "CONNECT" end }, { 900, function(e) e.state, e.synced, e.last = "DONE", "1", 9 end } } })
  O.esp.on_sync = (function(f) return function(e) local r = f(e) return r end end)(O.esp.on_sync)
  O.press("Test")
  check(wait_for(O, TX.old_fw), "old fw: said")
  check(wait_for(O, TX.synced_old), "old fw: synced from STATUS")
  local U = test_world({ yml = false, script = SUCCESS })
  U.press("Test")
  check(wait_for(U, "should be your Time zone setting"), "no radio.yml: both clocks, no difference")
  check(has(U.screen_text(), "Can't read /RADIO/radio.yml"), "no radio.yml: warned")
  check(not has(U.screen_text(), "Difference:"), "no radio.yml: no difference")
  count("ui: test")
end

do -- the HELLO of a run that gets no answer: the page says so and offers What to check; no auto-open
  local Tw = test_world({ esp = { online = false } })
  Tw.esp.online = true
  Tw.press("Test")
  Tw.esp.online = false
  check(wait_for(Tw, TX.stopped, 6000) or wait_for(Tw, TX.noanswer, 1), "silent ESP32: the run stops")
  eq(Tw.roots[1].cur.subtitle, "Test", "silent ESP32: no auto-open from the Test page")
  check(Tw.find("button", "What to check") ~= nil, "silent ESP32: What to check offered")
  Tw.press("What to check") Tw.tick(2)
  eq(Tw.roots[1].cur.subtitle, "What to check", "silent ESP32: What to check opens")
  count("ui: test")
end

do -- selftest.lua missing: explained, the rest works
  local Tw = test_world({ no_selftest = true })
  Tw.press("Test") Tw.tick(2)
  check(has(Tw.screen_text(), "Can't load /SCRIPTS/TOOLS/TimeSync/selftest.lua: loadScript"), "no selftest.lua: Test")
  Tw.press("Back") Tw.tick(2)
  Tw.esp.online = false
  Tw.tick(400)
  Tw.press("What to check") Tw.tick(2)
  check(has(Tw.screen_text(), "Can't load /SCRIPTS/TOOLS/TimeSync/selftest.lua"), "no selftest.lua: What to check")
  Tw.esp.online = true
  Tw.press("Back") Tw.tick(45)
  check(has(Tw.screen_text(), "Clock: synced"), "no selftest.lua: the rest works")
  count("ui: test")
end

do -- What to check: the marks from radio.yml, serialGetPower, serialGetLuaPort
  local Hw = test_world({ yml = yml(-5, -3, 1, "GPS", 0, "GPS"), power = function(p) return p == 0 end })
  Hw.esp.online = false
  Hw.tick(400)
  Hw.press("What to check") Hw.tick(2)
  local s = Hw.screen_text()
  check(has(s, ST.MARK.bad .. " 1. SYS > Hardware > Serial port: AUX1 = LUA while this tool runs"),
    "howto: no LUA port: the GPS port itself asked for the tool (one connector), marked bad")
  check(has(s, "no port is set to LUA (AUX1: GPS, AUX2: GPS)"), "howto: why")
  check(has(s, "Set AUX1 back to GPS after this tool") and not has(s, "AUX2 = LUA"), "howto: and back to GPS, never AUX2")
  check(has(s, ST.MARK.ok .. " 2. AUX1 Port power ON"), "howto: live power ok (over radio.yml's 0)")
  check(has(s, "EdgeTX 2.12 can't tell a script which port is in LUA mode"), "howto: the 2.12 limit")
  local bad = Hw.find("label", "AUX1 = LUA")
  eq(bad and bad.cur.color, 10, "howto: a bad mark in the warning colour")
  dump("What to check (2.12, one connector on the GPS port)", Hw)
  local H3 = test_world({ lua_port = function() return 1, "AUX2" end })
  H3.esp.online = false
  H3.tick(400)
  H3.press("What to check") H3.tick(2)
  s = H3.screen_text()
  check(has(s, ST.MARK.ok .. " 1. SYS > Hardware"), "howto 3.0: LUA port live")
  check(has(s, "The LUA mark is live from EdgeTX"), "howto 3.0: said")
  check(has(s, ST.MARK.bad .. "    AUX1 Port power ON") == false and has(s, ST.MARK.ok .. "    AUX1 Port power ON"),
    "howto 3.0: no serialGetPower: radio.yml's power 1")
  local H4 = test_world({ yml = false })
  H4.esp.online = false
  H4.tick(400)
  H4.press("What to check") H4.tick(2)
  s = H4.screen_text()
  check(has(s, "? 1. SYS > Hardware") and has(s, "can't check from here"), "howto: no radio.yml: ?")
  eq(H4.F.open_handles, 0, "howto: radio.yml closed")
  count("ui: howto")
end

do -- no request of the test while a firmware transfer owns the line
  local Tw = test_world({ script = SUCCESS, blinds = { { 50, 400 } },
    files = { [FOLDER .. "firmware-xiao_esp32c3.bin"] = C.make_image({ size = 5000, version = "2.0.0", seed = 5 }) } })
  Tw.press("Test")
  Tw.tick(120) -- mid-run, a request may be in flight
  Tw.press("Back") Tw.tick(2)
  Tw.press("Update firmware") Tw.tick(3)
  Tw.press("firmware-xiao_esp32c3.bin: 2.0.0") Tw.close_modal("confirm")
  local n0 = #Tw.esp.log
  local seen
  for _ = 1, 400 do
    Tw.tick(1)
    if has(Tw.screen_text(), "Updated: 1.0.0 -> 2.0.0") then seen = true break end
  end
  check(seen, "xfer: the update ran")
  local other = 0
  for i = n0 + 1, #Tw.esp.log do
    local l = Tw.esp.log[i]
    if not (string.find(l, "^U") or l == "HELLO") then other = other + 1 end
  end
  eq(other, 0, "xfer: no DIAG/SYNC/STATUS while the transfer owns the line")
  count("ui: test")
end

-- ---------------------------------------------------------------------------------------------
-- 14. layout at this screen size (the fit check runs after every refresh of every world above)

do -- the packing helper (color.lua's pack): greedy, in order, no row over room
  local pack = new_world({}).tool.pack
  local function str(r)
    local t = {}
    for i, row in ipairs(r) do t[i] = table.concat(row, ",") end
    return table.concat(t, "|")
  end
  eq(str(pack({ 110, 160, 160, 200 }, 754, 8)), "1,2,3,4", "pack: the 800x480 status row stays one row")
  eq(str(pack({ 110, 160, 160, 200 }, 436, 6)), "1,2|3,4", "pack: 480 wide: two rows")
  eq(str(pack({ 100, 100 }, 206, 6)), "1,2", "pack: an exact fit stays on the row")
  eq(str(pack({ 100, 100 }, 205, 6)), "1|2", "pack: one pixel short wraps")
  eq(str(pack({ 50, 500, 50 }, 300, 5)), "1|2|3", "pack: a widget wider than the room gets a row of its own")
  eq(str(pack({}, 300, 5)), "", "pack: nothing to pack")
  local seed, bad = 12345, 0
  for _ = 1, 300 do
    local ws, n = {}, 1 + seed % 9
    for i = 1, n do seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF ws[i] = 20 + (seed >> 8) % 400 end
    local room, pad = 200 + seed % 600, 2 + seed % 9
    local r, k = pack(ws, room, pad), 0
    for ri, row in ipairs(r) do
      local sum = 0
      for j, i in ipairs(row) do
        k = k + 1
        if i ~= k then bad = bad + 1 end -- in order, each once
        sum = sum + math.min(ws[i], room) + (j > 1 and pad or 0)
      end
      if sum > room then bad = bad + 1 end
      local nxt = r[ri + 1]
      if nxt and sum + pad + math.min(ws[nxt[1]], room) <= room then bad = bad + 1 end -- greedy
    end
    if k ~= n then bad = bad + 1 end
  end
  eq(bad, 0, "pack: 300 random cases fit, in order, greedy")
  count("layout: pack")
end

do -- what the pages look like here
  local Lw = new_world({})
  Lw.init() Lw.tick(45)
  local function row_of(text) local b = Lw.find("button", text) return b and b.parent end
  check(row_of("Test") ~= nil and row_of("Update firmware") ~= nil, "layout: status buttons shown")
  if WIDE then
    local r = row_of("Wipe")
    check(r ~= row_of("Test") and #r.children == 2 and r.children[2].kind == "label", "wide: a button and its text share a row")
  end
  for name, text in pairs({ Test = "Syncs now", ["Sync now"] = "Gets the time from the internet",
    Networks = "networks the ESP32 knows", ["Late retry"] = "try again every few minutes",
    ["Open setup portal"] = "own Wi-Fi (TimeSync-Setup)", ["Portal password"] = "password of that setup Wi-Fi",
    ["Update firmware"] = "from the SD card", Wipe = "Nothing on the radio changes" }) do
    check(Lw.find("button", name) and has(Lw.screen_text(), text), "layout: " .. name .. " says what it does")
  end
  Lw.press("Networks") Lw.tick(15)
  local up = Lw.find("button", "Up")
  if WIDE then
    eq(#up.parent.children, 5, "800x480: a portal entry is one row (name, tags, Up, Down, Forget)")
  else
    local l = Lw.find("label", "3. cafe: open")
    check(l ~= nil and l.parent == Lw.roots[1], "narrow: an entry's name and tags on one line")
    eq(#up.parent.children, 3, "narrow: Up/Down/Forget on the entry's second line")
  end
  Lw.press("Add by name") Lw.tick(2)
  local tes = Lw.shown("textEdit")
  eq(#tes, 2, "layout: two fields on the add page")
  for _, te in ipairs(tes) do
    if NARROW then
      check(te.parent.p.flexFlow == 1 and te.p.w == te.parent.p.w - 2 * PAD.OUTLINE,
        "narrow: the label above its field, the field full width")
    else
      check(te.parent.p.flexFlow == 0 and te.p.w == 400, "wide: the field (400) beside its label")
    end
  end
  check(Lw.fit_runs > 0 and next(Lw.fit_bad) == nil, "layout: checked, and everything fits")
  count("layout: pages")
end

if not WIDE then -- the fit check has teeth: the old fixed 760-pixel width overflows this screen
  local src = (string.gsub(main_src, "W = LCD_W %- 40", "W = 760"))
  check(src ~= main_src, "mutant: W fixed at 760")
  local M = new_world({ src = src })
  M.fit_quiet = true
  M.init() M.tick(45)
  check(next(M.fit_bad) ~= nil, "the fit check catches a 760-wide layout at " .. LCD.w .. "x" .. LCD.h)
  count("layout: pages")
end

-- ---------------------------------------------------------------------------------------------
-- 16. port roles from the settings: swapped ports, GPS only, LUA only, no power switch

local OK, BAD = ST.MARK.ok, ST.MARK.bad

local function howto_text(o)
  local Hw = test_world(o)
  Hw.esp.online = false
  Hw.tick(400)
  local status = Hw.screen_text()
  Hw.press("What to check") Hw.tick(2)
  return Hw.screen_text(), status
end

do -- GPS on AUX2, LUA on AUX1: no false alarm anywhere, every text names the real port
  local Tw = test_world({ yml = yml(1, 0, 1, "LUA", 0, "GPS", 1), script = SUCCESS, rtc = 1765000000 + 3600 + 125 })
  Tw.press("Test")
  check(wait_for(Tw, "Difference: +2 min 05 s"), "swapped: the difference")
  local s = Tw.screen_text()
  check(has(s, ST.say("corrects", "AUX2")), "swapped: 'the GPS stream on AUX2'")
  check(not has(s, "No port is set to GPS") and not has(s, "not GPS"), "swapped: no GPS warning")
  check(has(s, "The link (AUX1) and the GPS stream (AUX2) are separate wires"), "swapped: the wires named")
  check(wait_for(Tw, "Watching for EdgeTX to correct its clock from AUX2"), "swapped: watching AUX2")
  local asked
  local h, st = howto_text({ yml = yml(1, 0, 1, "LUA", 0, "GPS", 0), power = function(p) asked = p return true end })
  check(has(st, "No answer from the ESP32 on AUX1. The tool keeps asking."), "swapped: Status names AUX1")
  check(has(h, "No answer from the ESP32 on AUX1. Check"), "swapped: What to check names AUX1")
  check(has(h, OK .. " 1. SYS > Hardware > Serial port: AUX1 = LUA"), "swapped: LUA on AUX1 is fine")
  check(has(h, OK .. " 2. AUX2 = GPS"), "swapped: GPS on AUX2 is fine")
  eq(asked, 1, "swapped: serialGetPower(1), the GPS port's")
  check(has(h, OK .. "    AUX2 Port power ON: the ESP32 takes its power from AUX2."), "swapped: AUX2's power")
  check(has(h, "-> 1 kOhm -> AUX1 RX") and has(h, "AUX1's 5V (and CS, if any) stay unconnected"), "swapped: wiring names AUX1")
  check(not has(h, BAD), "swapped: no bad mark")
  count("ports")
end

do -- GPS only (no port in LUA mode): one connector on the GPS port: that port goes to LUA for the tool
  local h = howto_text({ yml = yml(1, 0, 1, "NONE", 0, "GPS", 1) })
  check(has(h, BAD .. " 1. SYS > Hardware > Serial port: AUX2 = LUA while this tool runs"), "GPS only: AUX2 itself to LUA")
  check(has(h, "no port is set to LUA (AUX1: NONE, AUX2: GPS)"), "GPS only: why")
  check(has(h, "Set AUX2 back to GPS after this tool") and has(h, "Two connectors: set the link's AUX port (not AUX2)"),
    "GPS only: back to GPS afterwards; two connectors still served")
  check(not has(h, "AUX1 = LUA") and not has(h, "AUX1 RX"), "GPS only: the other port never asked for")
  check(has(h, OK .. " 2. AUX2 Port power ON"), "GPS only: radio.yml's power ON (no serialGetPower)")
  check(has(h, "Wiring (one connector)") and has(h, "-> 1 kOhm -> AUX2 RX"), "GPS only: one connector on AUX2")
  count("ports")
end

-- the LUA-only route: LUA port, no GPS port: tsync.lua (a Global Function) sets the clock
local GF_YML = "customFn: \r\n   0: \r\n      swtch: \"ON\"\r\n      func: PLAY_SCRIPT\r\n      def: \"tsync,1,On\"\r\n"
local DATE = { { name = "RSSI", id = 0xF101, instance = 0 }, { name = "Date", id = 0x5453, instance = 1, unit = 39 } }

do -- LUA only, all set up: the Test page reads TIME, says what tsync will do, sets the clock on demand
  local Tw = test_world({ yml = yml(1, 0, 1, "NONE", 0, "LUA", 1) .. GF_YML, script = SUCCESS,
    rtc = 1765000000 + 3600 - 185, sensors = DATE })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.can_push), "LUA only: done, the push offered")
  local s = Tw.screen_text()
  check(has(s, "Difference: -3 min 05 s") and has(s, ST.TEXT.corrects_link), "LUA only: the verdict")
  check(not has(s, "GPS (") and not has(s, "Watching") and not has(s, "GPS stream"), "LUA only: no GPS port asked or watched")
  check(has(s, "LUA-only route: tsync"), "LUA only: the route said")
  check(not has(s, "One connector, normally on GPS"), "LUA only, no GPS mode: no GPS-route note")
  local n = #Tw.esp.log
  Tw.press("Set the clock now")
  check(wait_for(Tw, ST.TEXT.pushed), "LUA only: EdgeTX set its clock: " .. Tw.screen_text())
  eq(#Tw.pushes, 2, "LUA only: date and time pushed")
  local p = Tw.pushes
  check(p[1].id == 0x5453 and p[1].sub == 0 and p[1].inst == 1 and p[1].unit == 39 and p[1].name == "Date" and
    p[1].v & 0xFF == 0xFF and p[2].v & 0xFF == 0, "LUA only: tsync's sensor, date then time")
  local cmds = {}
  for i = n + 1, #Tw.esp.log do cmds[#cmds + 1] = Tw.esp.log[i] end
  check(string.find(table.concat(cmds, ","), "^TIME") ~= nil, "LUA only: a fresh TIME before the push: " .. table.concat(cmds, ","))
  check(has(Tw.screen_text(), "Difference: 0 s"), "LUA only: the clock now right")
  check(not has(Tw.screen_text(), "Set the clock now"), "LUA only: the button gone")
  count("ports")
end

do -- LUA only, nothing set up: the warnings, the checklist, and the push refused
  local Tw = test_world({ yml = yml(1, 0, 0, "NONE", 0, "LUA"), script = SUCCESS, rtc = 1765000000 + 3600 - 185 })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.can_push), "LUA only, bare: done")
  local s = Tw.screen_text()
  check(has(s, ST.TEXT.adjust_off_link) and has(s, string.format(ST.TEXT.no_gf, "none found")) and
    has(s, ST.TEXT.no_sensor_warn), "LUA only, bare: the three warnings")
  Tw.press("Set the clock now")
  check(wait_for(Tw, ST.TEXT.no_sensor), "LUA only, bare: no sensor, no push")
  eq(#Tw.pushes, 0, "LUA only, bare: nothing sent")
  local h = howto_text({ yml = yml(1, 0, 0, "NONE", 0, "LUA") })
  check(has(h, OK .. " 1. SYS > Hardware > Serial port: AUX2 = LUA") and not has(h, "= GPS"), "LUA only: no GPS port asked")
  check(has(h, BAD .. " 3. SYS > Radio Settings > GPS: Adjust RTC ON"), "LUA only: Adjust RTC")
  check(has(h, BAD .. " 4. SYS > Global Functions: switch ON, Lua Script, tsync."), "LUA only: the GF")
  check(has(h, BAD .. " 5. This model: a Date sensor") and has(h, "Discover new sensors"), "LUA only 2.12: discovery")
  check(not has(h, "Create the Date sensor"), "LUA only 2.12: no create button")
  check(not has(h, "Port power is OFF"), "LUA only: no false power alarm")
  count("ports")
end

-- the shown labels' texts by colour: warn (COLOR_THEME_WARNING), grey (COLOR_THEME_DISABLED), plain (none)
local function by_color(Tw)
  local out = { warn = {}, grey = {}, plain = {}, other = {} }
  for _, o in ipairs(Tw.shown("label")) do
    local s = Tw.text_of(o)
    if type(s) == "string" and s ~= "" then
      local c = o.cur.color
      local k = (c == nil and "plain") or (c == 10 and "warn") or (c == 11 and "grey") or "other"
      out[k][#out[k] + 1] = s
    end
  end
  for k, v in pairs(out) do out[k] = table.concat(v, "\n") end
  return out
end

do -- a radio with GPS mode (e.g. the TX16S MK3) and its one connector switched to LUA for the tool (the
  -- recommended install: AUX1 normally GPS): the page leads with that route in the normal colour, and
  -- what only the LUA-only route needs (the Global Function, the Date sensor) is grey, never red
  local Y = yml(1, 0, 1, "LUA", 1, "NONE", 0)
  local Tw = test_world({ yml = Y, script = SUCCESS, rtc = 1765000000 + 3600 - 185, gps_mode = true })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.can_push), "GPS mode, LUA port: done")
  local s = Tw.screen_text()
  local c = by_color(Tw)
  local lead = string.format(ST.TEXT.one_connector, "AUX1")
  check(has(c.plain, lead), "GPS mode, LUA port: the one-connector route, normal colour: " .. c.plain)
  eq(c.warn, "", "GPS mode, LUA port: nothing in red")
  check(has(c.grey, ST.TEXT.lua_only_needs) and has(c.grey, string.format(ST.TEXT.no_gf, "none found")) and
    has(c.grey, ST.TEXT.no_sensor_warn), "GPS mode, LUA port: the LUA-only route's needs in grey: " .. c.grey)
  local at = string.find(s, lead, 1, true)
  check(at ~= nil and at < string.find(s, ST.TEXT.lua_only_needs, 1, true) and
    at < string.find(s, "On the LUA-only route tsync", 1, true), "GPS mode, LUA port: the GPS route leads: " .. s)
  check(has(s, string.format(ST.TEXT.corrects_either, "AUX1")), "GPS mode, LUA port: the verdict names both routes")
  dump("Test, GPS mode, one connector on AUX1 (LUA for the tool), nothing for tsync", Tw)
  local h = howto_text({ yml = Y, gps_mode = true })
  check(has(h, "One connector, normally on GPS (the usual install)? Set AUX1 back"),
    "GPS mode, LUA port: What to check leads with it")
  check(not has(h, BAD .. " 4.") and not has(h, BAD .. " 5.") and has(h, "only needed for the LUA-only route"),
    "GPS mode, LUA port: What to check: 4 and 5 not marked bad")
  check(has(h, OK .. " 3. SYS > Radio Settings > GPS: Adjust RTC ON"), "GPS mode, LUA port: Adjust RTC on")
  -- Adjust RTC OFF stays an error: no route sets the clock without it
  Y = yml(1, 0, 0, "LUA", 1, "NONE", 0)
  Tw = test_world({ yml = Y, script = SUCCESS, rtc = 1765000000 + 3600 - 185, gps_mode = true })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.can_push), "GPS mode, Adjust RTC off: done")
  c = by_color(Tw)
  eq(c.warn, ST.TEXT.adjust_off_any, "GPS mode, Adjust RTC off: that alone in red")
  check(has(c.plain, string.format(ST.TEXT.one_connector, "AUX1")), "GPS mode, Adjust RTC off: the route still leads")
  h = howto_text({ yml = Y, gps_mode = true })
  check(has(h, BAD .. " 3. SYS > Radio Settings > GPS: Adjust RTC ON"), "GPS mode, Adjust RTC off: What to check: bad")
  -- a radio without GPS mode: the LUA-only route is the only one: its needs stay errors
  Tw = test_world({ yml = yml(1, 0, 1, "LUA", 1, "NONE", 0), script = SUCCESS, rtc = 1765000000 + 3600 - 185 })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.can_push), "no GPS mode, LUA port: done")
  c = by_color(Tw)
  check(has(c.warn, string.format(ST.TEXT.no_gf, "none found")) and has(c.warn, ST.TEXT.no_sensor_warn),
    "no GPS mode, LUA port: the needs in red: " .. c.warn)
  check(not has(Tw.screen_text(), "One connector, normally on GPS"), "no GPS mode, LUA port: no GPS route")
  check(has(c.grey, "LUA-only route: tsync"), "no GPS mode, LUA port: the route said")
  dump("Test, no GPS mode, LUA port, nothing for tsync", Tw)
  count("ports")
end

do -- a firmware without TIME (v0.1.0): tsync can't work, the Test page says to update
  local Tw = test_world({ yml = yml(1, 0, 1, "NONE", 0, "LUA", 1) .. GF_YML, script = SUCCESS,
    rtc = 1765000000 + 3600 - 185, sensors = DATE, esp = { notime = true } })
  Tw.press("Test")
  check(wait_for(Tw, ST.TEXT.no_time_link), "no TIME: update said: " .. Tw.screen_text())
  check(not has(Tw.screen_text(), "Set the clock now"), "no TIME: nothing to push with")
  count("ports")
end

do -- EdgeTX 3.0: the checklist creates the sensor (model.setSensor)
  local Hw = test_world({ yml = yml(1, 0, 1, "NONE", 0, "LUA", 1) .. GF_YML, set_sensor = true,
    sensors = { { name = "RSSI", id = 0xF101, instance = 0 } } })
  Hw.esp.online = false
  Hw.tick(400)
  Hw.press("What to check") Hw.tick(2)
  check(has(Hw.screen_text(), "create it with the button below"), "3.0: offered")
  Hw.press("Create the Date sensor") Hw.tick(2)
  local v = Hw.set_sensor and Hw.set_sensor.v or {}
  check(Hw.set_sensor and Hw.set_sensor.i == 1 and v.id == 0x5453 and v.subId == 0 and v.instance == 1 and
    v.unit == 39 and v.name == "Date", "3.0: tsync's sensor in the first free slot")
  check(has(Hw.screen_text(), OK .. " 5. This model: a Date sensor"), "3.0: the list says it now")
  check(not has(Hw.screen_text(), "Create the Date sensor"), "3.0: the button gone")
  count("ports")
end

do -- a radio without a switchable port power (no serialGetPower, or nil for the port)
  local h = howto_text({ yml = yml(1, 0, 1, "GPS", 0, "LUA") })
  check(has(h, "?    AUX1 Port power ON") and has(h, "not switchable on this radio (or the simulator): check your wiring"),
    "no serialGetPower: not switchable, check the wiring")
  check(not has(h, "Port power is OFF"), "no serialGetPower: radio.yml's power 0 is no alarm")
  h = howto_text({ yml = yml(1, 0, 1, "GPS", 1, "LUA"), power = function() return nil end })
  check(has(h, "?    AUX1 Port power ON") and has(h, "AUX1 has no switchable power here: check your wiring"),
    "serialGetPower nil for the port: no switch there")
  h = howto_text({ yml = yml(1, 0, 1, "GPS", 1, "LUA"), power = function() return false end })
  check(has(h, BAD .. "    AUX1 Port power ON") and has(h, "AUX1's Port power is OFF"), "serialGetPower false: OFF")
  count("ports")
end

-- ---------------------------------------------------------------------------------------------
-- 15. silences (spec §5, When the ESP32 can't answer): busy for 15 s, not gone

-- the ESP32 hears nothing for n ticks from now (a sync attempt's blocking scan); requests sent meanwhile get no reply
local function go_blind(Wb, n)
  local untl = Wb.now + n
  Wb.esp.blind = function() return Wb.now < untl end
end
local function seen(Wb, needle)
  for _, t in ipairs(Wb.texts) do if has(t, needle) then return true end end
  return false
end

do -- Sync now: an 8 s silence right after OK STARTED says "Sync attempt starting...", never "No answer"
  local Y = new_world({})
  Y.init() Y.tick(45)
  Y.esp.on_sync = function(e) go_blind(Y, 800) return { "OK", "STARTED" } end
  Y.press("Sync now")
  Y.tick(80) -- 4 s: the first STATUS after it went unanswered (3 tries)
  local s = Y.screen_text()
  check(has(s, "Sync attempt starting... the ESP32 can't answer meanwhile"), "sync silence: explained as the start")
  check(not has(s, "No answer"), "sync silence: no 'No answer'")
  Y.tick(160) -- 12 s: answering again
  s = Y.screen_text()
  check(not has(s, "No answer") and not has(s, "Sync attempt starting") and has(s, "Clock: synced"), "sync silence: over")
  check(Y.roots[1].cur.subtitle ~= "What to check", "sync silence: What to check not opened")
  eq(Y.sent("^SYNC$"), 1, "sync silence: SYNC sent once")
  -- the same silence without SYNC first: "busy", not the sync text
  go_blind(Y, 800)
  Y.tick(160)
  s = Y.screen_text()
  check(has(s, "No reply yet: the ESP32 may be busy") and not has(s, "No answer"), "silence: busy for now")
  -- and 15 s of it: no answer
  go_blind(Y, 2000)
  Y.tick(400)
  check(has(Y.screen_text(), "No answer from the ESP32 on AUX2"), "silence: no answer after 15 s")
  count("silence")
end

do -- the first network added to an empty list: its window's silence on the Networks page
  local A = new_world({})
  A.esp.secrets, A.esp.portal, A.esp.state, A.esp.synced = {}, {}, "NONETS", "0"
  A.init() A.tick(45)
  A.press("Networks") A.tick(15)
  check(has(A.screen_text(), "No network saved."), "empty list: shown")
  A.esp.on_add = function() go_blind(A, 700) end -- the window opens at once: 7 s of silence
  A.press("Add by name") A.tick(2)
  local tes = A.shown("textEdit")
  A.type_into(tes[1], "lab") A.type_into(tes[2], "password1")
  A.press("Save") A.tick(80)
  local s = A.screen_text()
  eq(A.roots[1].cur.subtitle, "Networks (tried top first)", "empty list: back on the list")
  check(has(s, "Sync attempt starting..."), "empty list: the silence explained")
  check(not has(s, "No answer"), "empty list: no 'No answer'")
  A.tick(200)
  s = A.screen_text()
  check(has(s, "1. lab") and not has(s, "No answer") and not has(s, "Sync attempt starting"), "empty list: read after it")
  eq(A.sent("^ADD "), 1, "empty list: ADD sent once")
  count("silence")
end

do -- SCAN: a lost OK is asked again (a repeat gets OK RUN); the give-up counts from the OK
  local Q = new_world({})
  Q.init() Q.tick(45)
  Q.press("Networks") Q.tick(15)
  go_blind(Q, 400) -- 4 s: SCAN goes unanswered 3 times, then once more
  Q.esp.scan_hold = 23 -- then the scan runs ~12 s (SCANR every 0.5 s): longer than 15 s from the first SCAN
  Q.press("Add from scan")
  Q.tick(120)
  check(has(Q.screen_text(), "Scanning..."), "scan silence: still scanning at 6 s")
  check(not has(Q.screen_text(), "No answer"), "scan silence: no 'No answer'")
  Q.tick(300)
  check(has(Q.screen_text(), "3 networks heard"), "scan silence: done after a lost OK and a 12 s scan")
  check(not has(Q.screen_text(), "didn't finish"), "scan silence: no give-up")
  eq(Q.sent("^SCAN$"), 1, "scan silence: one SCAN reached the ESP32 (the blind ones count nothing)")
  -- ER BUSY (a sync is due): SCAN again every second, for up to 15 s
  Q.esp.force.SCAN = { "BUSY", "BUSY", "BUSY" }
  Q.press("Scan again") Q.tick(30)
  check(has(Q.screen_text(), "Wi-Fi is busy (a sync attempt): waiting to scan..."), "scan busy: waiting")
  Q.tick(100)
  eq(Q.sent("^SCAN$"), 5, "scan busy: SCAN again after each BUSY")
  check(has(Q.screen_text(), "3 networks heard"), "scan busy: then it scans")
  local busy = {}
  for i = 1, 30 do busy[i] = "BUSY" end
  Q.esp.force.SCAN = busy
  Q.press("Scan again") Q.tick(340)
  check(has(Q.screen_text(), "Wi-Fi is busy (a sync attempt or a scan runs)"), "scan busy: gives up after 15 s")
  Q.esp.force.SCAN = nil
  count("silence")
end

do -- the 15 s count from the first unanswered request, not from the last reply: a page that sends
  -- nothing for a while (Networks, after its list loaded) must not call the next silence "No answer"
  local I = new_world({})
  I.init() I.tick(45)
  I.press("Networks") I.tick(15)
  I.tick(600) -- 30 s on the list: nothing sent, nothing heard
  go_blind(I, 800) -- then a sync attempt's start (the window's next attempt): 8 s of silence
  I.press("Add from scan")
  I.tick(80) -- 4 s: SCAN's 3 tries went unanswered
  local s = I.screen_text()
  check(not has(s, "No answer"), "idle, then a silence: not 'No answer' at 4 s")
  check(has(s, "No reply yet") and has(s, "Scanning..."), "idle, then a silence: busy")
  I.tick(300)
  check(has(I.screen_text(), "3 networks heard"), "idle, then a silence: the scan done")
  count("silence")
end

do -- a changing command that meets a silence (the window's next attempt starting): it is not re-sent
  -- (a new id could run it twice), but its TIMEOUT before 15 s is "busy, may still happen", not "No answer"
  local F = new_world({})
  F.init() F.tick(45)
  F.press("Networks") F.tick(15)
  check(has(F.screen_text(), ". cafe"), "changing silence: list shown")
  go_blind(F, 700)
  F.press("Forget") F.close_modal("confirm")
  F.tick(80) -- 4 s: FORGET's 3 tries went unanswered
  local s = F.screen_text()
  check(not has(s, "No answer"), "changing silence: no 'No answer'")
  check(has(s, "may still"), "changing silence: said it may still happen")
  check(not has(s, "Asking again"), "changing silence: not 'asking again' (it isn't re-sent)")
  F.tick(200)
  s = F.screen_text()
  check(not has(s, "No answer") and has(s, ". cafe"), "changing silence: the list read again after it")
  count("silence")
end

do -- RXWIN 0: before the first request, and after a timeout that ended in a cut reply
  local R = new_world({})
  R.esp.has_rxwin, R.esp.window = true, 24 -- a monochrome session left its window
  R.init() R.tick(45)
  eq(R.esp.log[1], "RXWIN 0", "rxwin: RXWIN 0 first")
  eq(R.esp.window, 0, "rxwin: the window reset")
  check(has(R.screen_text(), "Clock: synced"), "rxwin: whole replies")
  local n0 = R.sent("^RXWIN 0$")
  R.tick(200)
  eq(R.sent("^RXWIN 0$"), n0, "rxwin: not again while replies come whole")
  R.esp.window = 24 -- a bench client sets one meanwhile
  R.tick(100)
  eq(R.sent("^RXWIN 0$"), n0 + 1, "rxwin: again after the cut reply's timeout")
  eq(R.esp.window, 0, "rxwin: reset again")
  local st0 = R.sent("^STATUS$")
  R.tick(100)
  check(R.sent("^STATUS$") > st0 and has(R.screen_text(), "Clock: synced") and not has(R.screen_text(), "No reply yet"),
    "rxwin: answers again")
  eq(R.esp.bad_requests, 0, "rxwin: every line the tool sent is valid")
  -- a firmware without RXWIN answers ER UNKNOWN (the default fake): ignored, as checked at init; ER PORTAL too
  local P = new_world({})
  P.esp.portal_mode = true
  P.init() P.tick(10)
  check(has(P.screen_text(), "Setup portal open on the ESP32"), "rxwin: ER PORTAL to it ignored, HELLO's taken")
  count("silence")
end

-- ---------------------------------------------------------------------------------------------
-- 17. Late retry (RETRY, RETRYSET)

do
  local R = new_world({})
  R.init() R.tick(45)
  eq(R.sent("^RETRY"), 0, "late: Status doesn't ask while the sync is fine")
  R.press("Late retry")
  R.tick(5)
  eq(R.roots[1].cur.subtitle, "Late retry", "late: page")
  local s = R.screen_text()
  check(has(s, "Late retry: off") and has(s, "Try again every 30 minutes") and has(s, "Wi-Fi off after 90 seconds"),
    "late: the values")
  check(has(s, "in flight") and has(s, "telemetry loss is possible") and has(s, "Off by default"), "late: the warning")
  check(not has(s, "not saved yet"), "late: nothing changed yet")
  local function change(k, i, n)
    local b = {}
    for _, o in ipairs(R.shown("button")) do if R.text_of(o) == "Change" then b[#b + 1] = o end end
    eq(#b, 2, "late: two Change buttons")
    R.mode = "callback" b[k].p.press() R.mode = "idle"
    check(R.modal() and R.modal().kind == "menu", "late: a menu")
    eq(#R.modal().p.values, n, "late: its choices")
    local at = R.modal().p.get()
    R.close_modal("set", i)
    R.tick(1)
    return at
  end
  local function toggle(v)
    local tg = R.shown("toggle")[1]
    R.mode = "callback" tg.p.set(v) R.mode = "idle"
    R.tick(1)
  end
  toggle(1)
  eq(change(1, 1, 11), 5, "late: the menu starts at the value now (30 min)")
  eq(change(2, 9, 9), 5, "late: the menu starts at the value now (90 s)")
  s = R.screen_text()
  check(has(s, "Late retry: on") and has(s, "every 5 minutes") and has(s, "after 150 seconds") and has(s, "not saved yet"),
    "late: changed on the page")
  eq(R.sent("^RETRYSET"), 0, "late: nothing sent before Save")
  -- refused: the values stay, unsaved; WAIT is ridden out
  for _, x in ipairs({ { "BUSY", "firmware update" }, { "STORE", "nothing changed" }, { "UNAVAIL", "the late retry can't be changed" },
    { "RANGE", "refused these values" }, { "UNKNOWN", "no late retry: update it" } }) do
    R.esp.force.RETRYSET = { x[1] }
    R.press("Save") R.tick(3)
    s = R.screen_text()
    check(has(s, x[2]) and has(s, "every 5 minutes") and has(s, "not saved yet"), "late: ER " .. x[1])
  end
  eq(R.esp.late[1], 0, "late: still off on the ESP32")
  R.esp.force.RETRYSET = { "WAIT" }
  local n0 = R.sent("^RETRYSET 1 5 150$")
  R.press("Save") R.tick(1)
  check(R.find("button", "Save").cur.active == false and R.shown("toggle")[1].cur.active == false, "late: inactive while saving")
  R.tick(20)
  eq(R.sent("^RETRYSET 1 5 150$") - n0, 2, "late: RETRYSET, again after ER WAIT")
  s = R.screen_text()
  check(has(s, "Saved: late retry on, every 5 min, 150 s at most.") and not has(s, "not saved yet"), "late: saved")
  -- no reply: the ESP32's own values are read again
  toggle(0)
  R.esp.drop = 3
  R.press("Save") R.tick(80)
  s = R.screen_text()
  check(has(s, "may still do it") and has(s, "Late retry: off") and not has(s, "not saved yet"), "late: no reply: read again")
  eq(R.esp.log[#R.esp.log], "RETRY", "late: RETRY after the TIMEOUT")
  R.press("Save") R.tick(5)
  check(has(R.screen_text(), "Saved: late retry off."), "late: saved off")
  -- left while saving: the reply touches no page, its result is said
  toggle(1)
  R.esp.drop = 1
  R.press("Save") R.tick(1) R.press("Back") R.tick(30)
  check(R.find("button", "Sync now") ~= nil and has(R.screen_text(), "Saved: late retry on"), "late: left while saving")
  -- a value between two choices stays until another is picked
  R.esp.late = { 1, 31, 149 }
  R.press("Late retry") R.tick(5)
  check(has(R.screen_text(), "every 31 minutes") and has(R.screen_text(), "after 149 seconds"), "late: 31, 149")
  eq(change(1, 5, 11), 5, "late: the menu starts at the choice below")
  R.press("Back") R.tick(3)
  eq(R.esp.bad_requests, 0, "late: every line valid")
  check(R.all_runs_zero(), "late: run() returned 0")
  count("ui: late retry")
end

do -- an older firmware; no answer, then Try again
  local R = new_world({})
  R.esp.noretry = true
  R.init() R.tick(45)
  R.press("Late retry") R.tick(5)
  check(has(R.screen_text(), "This ESP32 firmware has no late retry: update it."), "late: older firmware")
  check(R.find("button", "Save") == nil and #R.shown("toggle") == 0, "late: older firmware: nothing to change")
  R.esp.noretry, R.esp.online = nil, false
  R.press("Try again") R.tick(200)
  check(has(R.screen_text(), "Asking the ESP32") and has(R.screen_text(), "No reply yet"), "late: a silence is said")
  R.tick(150)
  check(has(R.screen_text(), "No answer from the ESP32."), "late: no answer")
  R.esp.online = true
  R.press("Try again") R.tick(5)
  check(has(R.screen_text(), "Late retry: off") and R.find("button", "Save") ~= nil, "late: answers again")
  count("ui: late retry")
end

do -- Status after it gave up: says whether a late retry follows, asks RETRY once
  local function status(late, synced, noretry)
    local R = new_world({})
    R.esp.state, R.esp.synced, R.esp.late, R.esp.noretry = "GAVEUP", synced, late, noretry
    R.init() R.tick(200)
    return R, R.sent("^RETRY$"), has(R.screen_text(), "gave up for now, late retry every " .. late[2] .. " min"),
      has(R.screen_text(), "gave up (no network answered)")
  end
  local R, asked, later, gave = status({ 1, 45, 90 }, "0")
  check(asked == 1 and later and not gave, "status, GAVEUP: a late retry follows")
  R.press("Wipe") R.close_modal("confirm") R.tick(100)
  check(has(R.screen_text(), "gave up (no network answered)"), "status, GAVEUP: the wipe switched it off")
  R, asked, later, gave = status({ 0, 45, 90 }, "0")
  check(asked == 1 and not later and gave, "status, GAVEUP: late retry off")
  R, asked, later, gave = status({ 1, 45, 90 }, "0", true)
  check(asked == 1 and not later and gave, "status, GAVEUP: older firmware")
  R, asked, later, gave = status({ 1, 45, 90 }, "1")
  check(asked == 0 and not later and gave, "status, GAVEUP after a sync: no late retry")
  -- an error isn't "no late retry": asked again, and STATUS goes on meanwhile
  R = new_world({})
  R.esp.state, R.esp.synced, R.esp.late, R.esp.force.RETRY = "GAVEUP", "0", { 1, 45, 90 }, {}
  for i = 1, 200 do R.esp.force.RETRY[i] = "INTERNAL" end
  R.init() R.tick(200)
  local r0, s0 = R.sent("^RETRY$"), R.sent("^STATUS$")
  R.tick(400)
  local r1, s1 = R.sent("^RETRY$") - r0, R.sent("^STATUS$") - s0
  check(r1 >= 1 and s1 >= r1 - 1 and s1 >= 1, "status, GAVEUP: RETRY refused: both go on: " .. r1 .. " " .. s1)
  R.esp.force.RETRY = nil
  R.tick(600)
  check(has(R.screen_text(), "late retry every 45 min"), "status, GAVEUP: answered later: said")
  count("ui: late retry")
end

print(string.format("  Lua heap high-water mark: %d KB (harness included)", C.mem_peak_kb // 1))
C.report("test_color")
