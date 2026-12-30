-- TimeSync monochrome tool (docs/radio-tools.md): the ESP32 over the Lua link (docs/lua-link.md) on
-- 128x64 and 212x64 screens. main.lua loads it where the lvgl module is missing. This file is the
-- core (the link, the menu, drawing); each page group is its own file, loaded when opened and
-- dropped when the menu shows: monostat.lua (Status, Sync now), monoclk.lua (Test clock), monochk.lua
-- (Setup check), mononet.lua (Networks, Setup portal), monolate.lua (Late retry), monohelp.lua (Help).
-- No link.lua: a B&W radio compiles every .lua itself, in a Lua heap of ~60-120 KB, so only what the page shown needs is in memory.
--
-- EdgeTX 2.12.6 facts (file:line in the v2.12.6 tree):
--  * B&W drawing: lcd.clear, lcd.drawText(x, y, text, flags), lcd.drawScreenTitle(title, i, n);
--    the standard font is 6 x 8 pixels (lua/api_stdlcd.cpp). Keys: EVT_VIRTUAL_* (lua_keys.jinja).
--  * No text entry: popupInput is compiled out (ENABLE_LUA_POPUP_INPUT, api_general.cpp:1862).
--  * The LUA port's receive ring holds 31 bytes and an overflow goes unnoticed: the tool asks for
--    replies in pieces of 24 bytes (RXWIN 24, then "+<offset>", spec §3.1), sends RXWIN before
--    anything else, again after a timeout that brought bytes but no reply, and again after 80 s
--    without a request (the ESP32's auto mode resets the window after 90 s), and drains the port
--    before each request. TIME is never paced, nor any reply of at most 30 bytes.
--  * A silence is a hold-up, not a lost line (spec §5: a sync attempt's start keeps the ESP32 from
--    answering for ~3-8 s, at most ~11 s): whatever is sent meanwhile is answered afterwards, back to
--    back, and more than 31 bytes of that is lost. So during a silence the tool sends the request
--    once more (an identical copy queued behind the first gets no reply of its own; never SYNC) and
--    no second "+" for the same piece (every copy would get it), and gives up only after 15 s
--    without any reply. A piece still missing 12 s after its "+" (longer than any hold-up) won't
--    come: RXWIN and the request again. The copy is not one of the 3 tries: the backlog it waits
--    for can overrun the ring once, and that must still leave two tries (spec §6.2). A reply's
--    start but never a whole reply after the 3 tries: "Garbled", not "No answer".
--  * A read of CR/LF only is not "bytes": the pin switch (spec §1.1) sends a lone LF and the reply 100 ms
--    later. Counted as bytes, an LF just before a timeout made a try, sent while the firmware waited and
--    answered on its own, right behind the first reply: 41 bytes, an overrun (bench, 2026-12-14). It
--    holds off the timeout instead (SETTLE, once per send; not the LF of a CR LF line end), and is no
--    reply for the "busy?" note either.
--  * While a tool runs, no other script does (lua/interface.cpp:1031-1034): tsync.lua is paused.
--  * loadScript(path) compiles a .lua (or loads its .luac) and returns the chunk; the chunk gets
--    its arguments as "..." (lua/api_general.cpp luaLoadScript).
--  * Integer maths only (LUA_32BITS); no string metatable (string.sub(s), never s:sub()).

local DIR = "/SCRIPTS/TOOLS/TimeSync/"
local WIN = 24
local SILENT = 1500 -- ticks without any reply: then TIMEOUT
local LOST = 1200 -- ticks without the piece a "+" asked for: past any hold-up, so it won't come
-- ticks without a request: the ESP32 may have handed its pin back to NMEA (auto mode, after 90 s), which
-- resets the window to 0 (spec §3.1 step 1): RXWIN again first
local IDLE = 8000
-- ticks a lone LF (CR/LF only) holds off a timeout: the ESP32's pin switch sends one, then the reply
-- 100 ms later (spec §1.1); 200 ms covers that wait and a slow read
local SETTLE = 20
local COLS = LCD_W // 6
local sub, fmt, match, byte = string.sub, string.format, string.match, string.byte

-- ---------------------------------------------------------------------------------------------
-- The link: one request at a time, RXWIN first, paced replies reassembled.

local rid = getTime() % 0xFFFF
local cur, rxbuf, winset, oldfw, last_t = nil, "", false, false, 0

local function crc(s)
  local c = 0xFFFF
  for i = 1, #s do
    c = c ~ (byte(s, i) << 8)
    for _ = 1, 8 do
      c = c << 1
      if c > 0xFFFF then c = (c ~ 0x1021) & 0xFFFF end
    end
  end
  return c
end

local function frame(id, body)
  local b = fmt("TS1 %04X %s", id, body)
  return b .. fmt("*%04X\n", crc(b))
end

-- The number of fields of each OK reply (spec §4); the pages check the values they use.
local SHAPE = { HELLO = 4, STATUS = 12, TIME = 2, NET = 7, SYNC = 1, UP = 1, DOWN = 1, FORGET = 0, PORTAL = 0,
  RETRY = 3, RETRYSET = 3 }

local function xmit(now)
  for _ = 1, 10 do -- drain
    local s = serialRead(64)
    if not s or s == "" then break end
  end
  rxbuf, cur.off, cur.dl, cur.got, cur.lf, cur.settled, cur.cr = "", 0, now + 100, false, nil, false, false
  if cur.need then -- RXWIN before the request (and after a timeout that brought bytes)
    if not cur.wid then rid = rid % 0xFFFF + 1 cur.wid = rid end
    serialWrite(frame(cur.wid, "RXWIN " .. WIN))
  else
    serialWrite(cur.line)
  end
end

-- Queue one request; cb(res): res = { ok = true, f = {fields} } or { err = "CODE" }.
-- The reply is dropped if the page changed meanwhile.
local P = {} -- the page shown (go, below)
local function request(cmd, args, cb)
  if cur then return false end
  local now = getTime()
  if now - last_t >= IDLE then winset = false end
  last_t = now
  rid = rid % 0xFFFF + 1
  local page = P
  cur = { cmd = cmd, id = rid, line = frame(rid, cmd .. (args and (" " .. args) or "")), tries = 1,
    cb = function(res) if P == page then cb(res) end end, waits = 0, need = cmd ~= "TIME" and not winset,
    heard = now }
  xmit(now)
  return true
end

local function finish(res)
  local r = cur
  cur = nil
  r.cb(res)
end

-- A whole line. true when it ended the request (or a step of it).
local function handle(l, now)
  local id, rest, c = match(l, "TS1 (%x%x%x%x) (.+)%*(%x%x%x%x)$")
  if not id or string.upper(id .. c) ~= id .. c or crc("TS1 " .. id .. " " .. rest) ~= tonumber(c, 16) then return end
  id = tonumber(id, 16)
  local f = {}
  for w in string.gmatch(rest, "[^ ]+") do f[#f + 1] = w end
  local word = table.remove(f, 1)
  if cur.need then
    if id ~= cur.wid then return end
    cur.need = false
    if word == "OK" then winset = true elseif f[1] == "UNKNOWN" then oldfw = true end
    xmit(now)
    return true
  end
  if id ~= cur.id or cur.again then return end
  if word == "ER" then
    local e = f[1] or "?"
    if (e == "CRC" or e == "FORMAT") and cur.tries < 3 then
      cur.tries = cur.tries + 1 xmit(now) return true
    end
    if (e == "RATE" or e == "WAIT") and cur.waits < 5 then
      cur.waits, cur.again = cur.waits + 1, now + (e == "RATE" and 100 or 50) return true
    end
    if e == "PORTAL" and cur.cmd == "PORTAL" and (cur.tries > 1 or cur.re) then finish({ ok = true, f = {} }) return true end
    finish({ err = e })
    return true
  end
  finish((word == "OK" and #f == SHAPE[cur.cmd]) and { ok = true, f = f } or { err = "BADREPLY" })
  return true
end

local function poll(now)
  if not cur then return end
  local got = false
  for _ = 1, 8 do
    local s = serialRead()
    if not s or s == "" then break end
    local e = byte(s, -1)
    if string.find(s, "[^\r\n]") then got, cur.got, cur.quiet = true, true, false
    elseif e == 10 and not cur.cr then cur.lf = now end -- (an LF right after a CR ends a CR LF line)
    cur.cr = e == 13
    rxbuf = rxbuf .. s
    local p = string.find(rxbuf, "TS1 ", 1, true)
    if p and p > 1 then rxbuf = sub(rxbuf, p) end -- noise in front of a reply
    if p then cur.heard, cur.ts = now, true end
    local l = match(rxbuf, "^(.*)[\r\n]$")
    if l or #rxbuf > 200 then rxbuf = "" end
    if l and l ~= "" and handle(l, now) then return end
  end
  local part = sub(rxbuf, 1, 4) == "TS1 "
  -- a reply's piece without its LF: ask for the rest (+<bytes so far>) once the piece is complete,
  -- once only (see the header)
  if part then
    if got then cur.dl = now + 100 end -- a reply coming in pieces: keep waiting (noise doesn't count)
    if #rxbuf - cur.off >= WIN then
      cur.off, cur.got = #rxbuf, false
      serialWrite("+" .. #rxbuf .. "\n")
    end
  end
  if cur.again then
    if now >= cur.again then cur.again = nil xmit(now) end
  elseif now >= cur.dl then
    -- a lone LF just now: the pin switch, its reply comes 100 ms after it (see the header)
    if cur.lf and not cur.settled and now - cur.lf < SETTLE then
      cur.settled, cur.dl = true, cur.lf + SETTLE
      return
    end
    -- a firmware that paced OK STARTED (0.2.0 development builds): its 24 bytes lack only the LF
    if part and cur.cmd == "SYNC" and handle(rxbuf, now) then return end
    -- bytes, but no reply: damaged, or cut (the ESP32 restarted: no window); or a "+" unanswered
    -- for longer than any hold-up lasts (lost on the wire, or the piece expired)
    if (cur.got or (part and now - cur.heard >= LOST)) and cur.tries < 3 then
      cur.tries, winset = cur.tries + 1, false
      cur.need = cur.cmd ~= "TIME"
      xmit(now)
      return
    elseif not cur.got and now - cur.heard < SILENT then -- silent: a hold-up (see the header)
      cur.quiet, cur.dl = true, now + 100
      if not (cur.re or part or cur.cmd == "SYNC") then
        cur.re = true -- a re-send (PORTAL above), not a try
        xmit(now)
      end
      return
    end
    -- bytes at the last try, and a reply's start ("TS1 ") among them at some try: the ESP32 answers,
    -- damaged; else (15 s of silence, or noise only, e.g. NMEA on a wrongly wired port) no answer
    finish({ err = (cur.got or part) and cur.ts and "GARBLED" or "TIMEOUT" })
  end
end

-- ---------------------------------------------------------------------------------------------
-- Shared with the page files (T, their argument)

local function int(f) return math.tointeger(tonumber(f or "")) end -- nil unless a 32-bit integer

local function wrap(out, text)
  while #text > COLS do
    local cut = COLS
    for i = COLS + 1, COLS // 2, -1 do
      if sub(text, i, i) == " " then cut = i - 1 break end
    end
    out[#out + 1] = sub(text, 1, cut)
    text = match(sub(text, cut + 1), "^ *(.*)$")
  end
  out[#out + 1] = text
end

local ERR = { TIMEOUT = "No answer from the ESP32: check the LUA port and wiring (Setup check).",
  GARBLED = "Garbled reply, 3 tries: the ESP32 answers, but its bytes arrive damaged. Try again; if it stays, " ..
  "check the wiring (Setup check).",
  BADREPLY = "Garbled reply: check the wiring.", PORTAL = "The setup portal is open: the ESP32 " ..
  "answers again after it restarts.", BUSY = "Wi-Fi is busy (a sync or scan): try again soon.",
  NONETS = "No network saved: add one in the setup portal.",
  UNKNOWN = "The ESP32 firmware doesn't know this command (v0.1.0 has no TIME): update it over USB." }

local T = { request = request, int = int, wrap = wrap, COLS = COLS,
  idle = function() return cur == nil end, oldfw = function() return oldfw end,
  quiet = function() return cur ~= nil and cur.quiet == true end, -- no reply for a while: busy?
  err = function(res) return ERR[res.err] or ("The ESP32 answered error " .. res.err .. ".") end }

-- ---------------------------------------------------------------------------------------------
-- Pages: a list of lines; NEXT/PREV scroll (or move the cursor), ENTER acts, EXIT goes back.

-- The menu: title, page name, the file with the page
local MENU = { { "Status", "status", "monostat" }, { "Test clock", "test", "monoclk" },
  { "Sync now", "sync", "monostat" }, { "Networks", "nets", "mononet" }, { "Setup portal", "portal", "mononet" },
  { "Setup check", "setup", "monochk" }, { "Late retry", "late", "monolate" },
  { "Help", "help", "monohelp" } }
local mod, mod_file, mod_err

-- Opens menu entry i (0: the menu itself). The page file is loaded unless it is already; the
-- menu drops it.
local function go(i, sel)
  local m = MENU[i]
  P = { i = i, sel = sel or 1, top = 1, t = 0, n = 0 }
  T.P = P
  if not m or m[3] ~= mod_file then
    mod, mod_file = nil, nil
    collectgarbage()
    if m then
      local chunk, e = loadScript(DIR .. m[3] .. ".lua")
      if chunk then mod, mod_file = chunk(T), m[3] else mod_err = m[3] .. ".lua: " .. tostring(e) end
    end
  end
  local pg = m and mod and mod[m[2]]
  if pg and pg.open then pg.open() end
end
T.go = go

local MENU_PAGE = { pick = true, lines = function(o) for k, m in ipairs(MENU) do o[k] = m[1] end end }
local NO_PAGE = { lines = function(o) wrap(o, "Can't load " .. tostring(mod_err)) end }

local function page()
  if P.i == 0 then return MENU_PAGE end
  return mod and mod[MENU[P.i][2]] or NO_PAGE
end

local function init()
  for _ = 1, 10 do
    local s = serialRead(64)
    if not s or s == "" then break end
  end
  go(0)
end

local function run(event)
  local now = getTime()
  local rows = (LCD_H - 8) // 8
  local pg = page()
  if event == EVT_VIRTUAL_EXIT then
    if P.i == 0 then return 1 end
    if not (pg.back and pg.back()) then go(0, P.i) end
  elseif event == EVT_VIRTUAL_ENTER then
    if P.i == 0 then go(P.sel) elseif pg.enter then pg.enter() end
  elseif event == EVT_VIRTUAL_NEXT or event == EVT_VIRTUAL_PREV then
    local d = event == EVT_VIRTUAL_NEXT and 1 or -1
    if pg.pick then
      P.sel = math.max(1, math.min(P.n, P.sel + d))
      if P.sel < P.top then P.top = P.sel elseif P.sel >= P.top + rows then P.top = P.sel - rows + 1 end
    else
      P.top = math.max(1, math.min(P.n - rows + 1, P.top + d))
    end
  end
  poll(now)
  pg = page()
  if pg.step then pg.step(now) end
  local o = {}
  pg.lines(o)
  P.n = #o
  lcd.clear()
  -- the menu is longer than a 64-pixel screen: its title shows "1/8"
  lcd.drawScreenTitle("TimeSync " .. (P.i > 0 and MENU[P.i][1] or ""), P.i == 0 and P.sel or 0, P.i == 0 and P.n or 0)
  for i = 0, rows - 1 do
    local l = o[P.top + i]
    if not l then break end
    lcd.drawText(0, 8 + i * 8, l, (pg.pick and P.top + i == P.sel) and INVERS or 0)
  end
  return 0
end

return { init = init, run = run }
