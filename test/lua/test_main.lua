-- test/lua/test_main.lua: loads radio/SCRIPTS/TOOLS/TimeSync/main.lua in a mocked EdgeTX 2.12.6
-- (lvgl widget tree, serial port, clock) and drives its screens against a fake ESP32 that answers
-- like the fixture of test/vectors/lua_link.txt. Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local MAIN = C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/main.lua"
local LINK = C.link_path
local main_src = C.read_file(MAIN)
local link_src = C.read_file(LINK)
local L = C.load_link() -- for the fake ESP32 (its own copy)
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local function has(s, needle) return type(s) == "string" and string.find(s, needle, 1, true) ~= nil end

-- ---------------------------------------------------------------------------------------------
-- header and shape

do
  local p = string.find(main_src, "-- TNS|TimeSync|TNE", 1, true)
  check(p ~= nil and p < 1024, "TNS|TimeSync|TNE header within the first 1024 bytes")
  for _, full in ipairs({ main_src, link_src }) do
    local src = string.gsub(full, "%-%-[^\n]*", "") -- code only (comments may mention s:sub)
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
    ppw = "SET", pend = "0",
    secrets = { { ssid = "home", pass = "homepassword" }, { ssid = "hotspot", pass = "" } },
    portal = { { ssid = "cafe", pass = "" }, { ssid = "home", pass = "homepassword" },
      { ssid = "work", pass = "workpassword" } },
    scan = { { ssid = "cafe", rssi = -50, open = "1" }, { ssid = "home", rssi = -61, open = "0" },
      { ssid = "Caf\xC3\xA9 *", rssi = -80, open = "1" } },
    scan_state = "none", log = {}, force = {}, bad_requests = 0, drop = 0, portal_mode = false,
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
  function E.answer(line)
    local fr = L.parse(line, "request")
    if not fr then E.bad_requests = E.bad_requests + 1 return nil end
    local cmd, f = fr.word, fr.fields
    E.log[#E.log + 1] = cmd .. (#f > 0 and (" " .. table.concat(f, " ")) or "")
    if E.portal_mode then return { "ER", "PORTAL" } end
    local forced = E.force[cmd]
    if forced and #forced > 0 then return { "ER", table.remove(forced, 1) } end
    if cmd == "HELLO" then return { "OK", "1", "1.0.0", "XIAO", "5" } end
    if cmd == "STATUS" then
      return { "OK", E.synced, tostring(E.utc), tostring(E.last), E.state, E.wifi, E.ppw, "S", "-61",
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
    if cmd == "SYNC" then return { "OK", "STARTED" } end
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
  message = keys(BASE_KEYS, WIN_KEYS, { "title", "message", "details" }),
}
local INT_KEYS = { x = true, y = true, w = true, h = true, length = true, flexPad = true, font = true, flexFlow = true }
local FULL = { box = true, page = true } -- full metatable: child constructors available
local MODAL = { confirm = true, menu = true, message = true }

-- The AUX2 receive buffer: a 512-byte circular DMA ring without overflow detection
-- (boards/generic_stm32/aux_ports.cpp:32-37, stm32_serial_driver.cpp stm32_serial_get_byte). When
-- more than 512 bytes are unread, the writer laps the reader: the reader then sees only the
-- newest (unread % 512) bytes.
local RING = 512
local function ring(rx)
  if #rx <= RING then return rx end
  local keep = #rx % RING
  return keep == 0 and "" or string.sub(rx, -keep)
end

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
  local function fail(msg) error("mock EdgeTX: " .. msg, 3) end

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
  for _, k in ipairs({ "label", "box", "button", "toggle", "textEdit", "page", "confirm", "menu", "message" }) do
    lv[k] = ctor(k)
  end
  lv.FLOW_ROW, lv.FLOW_COLUMN = 0, 1
  lv.PAD_TINY, lv.PAD_SMALL, lv.PAD_MEDIUM, lv.PAD_LARGE, lv.PAD_OUTLINE, lv.PAD_BORDER = 2, 4, 6, 8, 10, 12
  lv.PAGE_BODY_HEIGHT, lv.UI_ELEMENT_HEIGHT = 390, 32
  setmetatable(lv, { __index = function(_, k) error("lvgl." .. tostring(k) .. " is not in EdgeTX 2.12.6 (or the mock)", 2) end })

  local env = C.sandbox({
    lvgl = lv,
    serialRead = serialRead,
    serialWrite = serialWrite,
    getTime = function() return W.now end,
    getDateTime = function()
      return { year = 2025, mon = 12, day = 6, hour = 6, min = 46, sec = 40, hour12 = 6, suffix = "am" }
    end,
    loadScript = function(path, mode)
      if mode ~= nil then fail("loadScript mode not expected") end
      if path ~= "/SCRIPTS/TOOLS/TimeSync/link.lua" then return nil, "loadScript(\"" .. tostring(path) .. "\") error: File not found" end
      if opts.no_link then return nil, "loadScript(\"" .. path .. "\", \"bt\") error: File not found" end
      return load(link_src, "@link.lua", "t", W.env)
    end,
    STDSIZE = 0, MIDSIZE = 2, DBLSIZE = 3, SMLSIZE = 1, BOLD = 5,
    COLOR_THEME_PRIMARY1 = 1, COLOR_THEME_SECONDARY1 = 4, COLOR_THEME_WARNING = 10,
    COLOR_THEME_DISABLED = 11, COLOR_THEME_ACTIVE = 9,
    LCD_W = 800, LCD_H = 480,
  })
  W.env = env

  W.tool = load(main_src, "@main.lua", "t", env)()
  W.mode = "idle"

  -- what EdgeTX does after run() returns 0: re-evaluate function params of visible objects
  local function eval(o, k)
    local v = o.p[k]
    if type(v) == "function" then
      W.mode = "param"
      local ok, r = pcall(v)
      W.mode = "idle"
      if not ok then error(r, 0) end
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
          for _, k in ipairs({ "text", "title", "subtitle", "value", "color", "active", "get" }) do
            if o.p[k] ~= nil then eval(o, k) end
          end
          refresh(o.children)
        end
      end
    end
  end
  W.refresh = function() refresh(W.roots) end

  function W.init()
    W.mode = "run"
    W.tool.init()
    W.mode = "idle"
  end

  function W.tick(n)
    for _ = 1, n or 1 do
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
eq(#W.tx, 1, "init: one line sent")
eq(W.esp.log[1], "HELLO", "init: it is HELLO")
check(string.match(W.tx[1], "^TS1 %x%x%x%x HELLO%*%x%x%x%x\n$") ~= nil, "init: HELLO line shape")
-- the ring held only stale bytes before HELLO: after init it holds exactly the HELLO reply
check(string.match(W.rx, "^TS1 %x%x%x%x OK 1 1%.0%.0 XIAO 5%*%x%x%x%x\n$") ~= nil, "init: stale bytes drained, reply kept")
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
  "STORE", "UNAVAIL", "INTERNAL", "NOPORTAL" }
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
check(has(W.screen_text(), "No answer from the ESP32"), "add timeout: explained")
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
check(has(W.modal().p.message, "secrets.h stay") and has(W.modal().p.message, "OPEN first setup"), "wipe: warning text")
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
check(has(pm, "TX16S-TimeSync") and has(pm, "minutes") and has(pm, "portal open") and has(pm, "power-toggle"), "portal: confirm text")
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
check(has(s, "Setup portal open: join the Wi-Fi TX16S-TimeSync"), "portal: success shown after ER PORTAL on the retry")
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
N.tick(59) -- just under 3 s: HELLO tried 3 times
eq(#N.tx, 3, "no answer: HELLO sent 3 times")
N.tick(1) -- 3 s: gave up, a new HELLO goes out
s = N.screen_text()
check(has(s, "No answer from the ESP32"), "no answer: shown")
check(has(s, "AUX2 = LUA"), "no answer: AUX2 hint")
check(has(s, "GPIO6") and has(s, "GPIO20"), "no answer: wiring hint")
check(has(s, "AUX1"), "no answer: power hint")
check(has(s, "115200"), "no answer: baud hint")
check(not has(s, "Clock:"), "no answer: data hidden")
check(N.tx[1] == N.tx[2] and N.tx[2] == N.tx[3], "no answer: same line each time")
check(#N.tx >= 4 and N.tx[4] ~= N.tx[1], "no answer: keeps asking with a new id")
N.esp.online = true
N.tick(120)
s = N.screen_text()
check(not has(s, "No answer") and has(s, "Clock: synced"), "no answer: recovers")
check(N.all_runs_zero(), "no answer: run() returned 0")
count("ui: no answer")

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

-- 9c. more than 512 stale bytes: the ring laps, only the newest (unread % 512) bytes are left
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
  for _, g in ipairs({ "os", "io", "utf8", "coroutine", "debug", "serialGetLuaPort", "require" }) do
    check(not pcall(function() return env[g] end), "sandbox has no " .. g)
  end
  check(not pcall(function() return ("x"):upper() end), "no string metatable")
  check(not pcall(function() return W.env.lvgl.rect end), "lvgl.rect not in 2.12.6")
  count("ui: sandbox")
end

C.report("test_main")
