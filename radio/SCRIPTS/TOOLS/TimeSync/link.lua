-- TimeSync Lua link, protocol v1 (docs/lua-link.md): the radio side of the line format and a
-- non-blocking request/reply client. Pure Lua 5.3: no EdgeTX call is made here; serial I/O and
-- the clock are injected (new_client), so test/lua can run it on a host Lua.
--
-- Written for EdgeTX 2.12.6's Lua: 5.3.6 with LUA_32BITS (32-bit integers, single-precision
-- floats), so all arithmetic is integer ('//', '%', '&'), never '/'. No string metatable on the
-- radio: string.sub(s, ...), never s:sub(...). No os/utf8/coroutine/debug.
--
-- Loaded by color.lua: local link = loadScript("/SCRIPTS/TOOLS/TimeSync/link.lua")()

local M = {}

local byte, char, sub, find, format, match = string.byte, string.char, string.sub, string.find,
  string.format, string.match

M.VERSION = "1"
M.MAX_REQUEST_LINE = 240 -- bytes, LF included
M.MAX_REPLY_LINE = 200   -- bytes, LF included
M.MAX_REQUEST_FIELDS = 4
M.MAX_REPLY_FIELDS = 12
M.MAX_FIELD = 128
M.MAX_DATA_FIELD = 208   -- UDATA's data field (its 2nd), spec §7.2: base64 of a 156-byte chunk
M.TIMEOUT = 100          -- ticks of 10 ms: 1 s
M.MAX_TRIES = 3          -- sends of the same line before giving up
M.CUT_QUIET = 10         -- ticks without a byte: a line begun before them is cut, not arriving
M.IDLE_GAP = 500         -- ticks without a line sent: a silence heard before them is over (c.heard)
M.RATE_DELAY = 100       -- ER RATE: re-send after 1 s
M.WAIT_DELAY = 50        -- ER WAIT: re-send after 0.5 s
M.MAX_WAITS = 5          -- RATE/WAIT re-sends per request
M.MAX_READS = 16         -- serialRead() calls per poll (a 512-byte RX ring: at most 511 unread)
M.SETTLE = 20            -- ticks a lone LF holds a timeout off: the pin switch's, its reply 100 ms behind it

-- ---------------------------------------------------------------------------------------------
-- CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, not reflected, no final XOR.

function M.crc16(s)
  local crc = 0xFFFF
  for i = 1, #s do
    crc = crc ~ (byte(s, i) << 8)
    for _ = 1, 8 do
      if crc & 0x8000 ~= 0 then
        crc = ((crc << 1) ~ 0x1021) & 0xFFFF
      else
        crc = (crc << 1) & 0xFFFF
      end
    end
  end
  return crc
end

function M.hex4(n)
  return format("%04X", n & 0xFFFF)
end

-- ---------------------------------------------------------------------------------------------
-- Fields

-- A field: 1..max (default 128) bytes of 0x21..0x7E except '*'.
function M.is_field(f, max)
  if type(f) ~= "string" then return false end
  local n = #f
  if n < 1 or n > (max or M.MAX_FIELD) then return false end
  for i = 1, n do
    local b = byte(f, i)
    if b < 0x21 or b > 0x7E or b == 0x2A then return false end
  end
  return true
end

-- Text -> field: uppercase hex, two digits per byte; "" -> "-".
function M.enc_text(s)
  if s == "" then return "-" end
  local t = {}
  for i = 1, #s do t[i] = format("%02X", byte(s, i)) end
  return table.concat(t)
end

local function hexval(b)
  if b >= 0x30 and b <= 0x39 then return b - 0x30 end
  if b >= 0x41 and b <= 0x46 then return b - 0x41 + 10 end
  return nil -- lowercase is refused
end

-- Field -> text: "-" or uppercase even-length hex. nil if malformed.
function M.dec_text(f)
  if type(f) ~= "string" then return nil end
  if f == "-" then return "" end
  local n = #f
  if n == 0 or n % 2 ~= 0 then return nil end
  local t = {}
  for i = 1, n, 2 do
    local hi, lo = hexval(byte(f, i)), hexval(byte(f, i + 1))
    if not hi or not lo then return nil end
    t[#t + 1] = char(hi * 16 + lo)
  end
  return table.concat(t)
end

-- Integer field: decimal, optional '-', no leading zeros, no "-0", no '+', 32-bit signed,
-- within [lo, hi] when given. Built digit by digit: tonumber() of a too-large decimal gives a
-- float on a LUA_32BITS build, and comparing strings is the only safe range check.
function M.dec_int(f, lo, hi)
  if type(f) ~= "string" then return nil end
  local neg = sub(f, 1, 1) == "-"
  local digits = neg and sub(f, 2) or f
  if not match(digits, "^%d+$") then return nil end
  if #digits > 1 and sub(digits, 1, 1) == "0" then return nil end
  if neg and digits == "0" then return nil end
  if #digits > 10 then return nil end
  if #digits == 10 and digits > (neg and "2147483648" or "2147483647") then return nil end
  local v = 0
  for i = 1, #digits do
    local d = byte(digits, i) - 0x30
    if neg then v = v * 10 - d else v = v * 10 + d end -- negative accumulation reaches -2^31
  end
  if lo and v < lo then return nil end
  if hi and v > hi then return nil end
  return v
end

-- The longest field i (1-based) of request cmd may be: only UDATA's data field is longer.
function M.field_max(cmd, i)
  if cmd == "UDATA" and i == 2 then return M.MAX_DATA_FIELD end
  return M.MAX_FIELD
end

local function is_hex4(s)
  return #s == 4 and match(s, "^[0-9A-F][0-9A-F][0-9A-F][0-9A-F]$") ~= nil
end

-- ---------------------------------------------------------------------------------------------
-- Frames: TS1 <id> <word> [<field> ...]*<crc>\n

-- Any frame (request or reply) from an id and its tokens (word first). No checks: see encode_request.
function M.encode_frame(id, tokens)
  local body = "TS" .. M.VERSION .. " " .. M.hex4(id) .. " " .. table.concat(tokens, " ")
  return body .. "*" .. M.hex4(M.crc16(body)) .. "\n"
end

-- A request line, or nil + reason. fields are already encoded (use enc_text for text).
function M.encode_request(id, cmd, fields)
  fields = fields or {}
  if math.type(id) ~= "integer" or id < 0 or id > 0xFFFF then return nil, "id" end
  if type(cmd) ~= "string" or not match(cmd, "^[A-Z]+$") or #cmd > 8 then return nil, "command" end
  if #fields > M.MAX_REQUEST_FIELDS then return nil, "fields" end
  local tokens = { cmd }
  for i = 1, #fields do
    if not M.is_field(fields[i], M.field_max(cmd, i)) then return nil, "field" end
    tokens[i + 1] = fields[i]
  end
  local line = M.encode_frame(id, tokens)
  if #line > M.MAX_REQUEST_LINE then return nil, "length" end
  return line
end

-- Parses one line (its trailing LF optional) against the rules of spec §2.
-- kind = "reply" (word OK/ER, <= 200 bytes, <= 12 fields) or "request" (word A-Z 1..8 letters,
-- <= 240 bytes, <= 4 fields). Returns {id=<int>, word=<string>, fields={...}} or nil + reason.
function M.parse(line, kind)
  if type(line) ~= "string" then return nil, "type" end
  local reply = kind ~= "request"
  local maxline = reply and M.MAX_REPLY_LINE or M.MAX_REQUEST_LINE
  local maxfields = reply and M.MAX_REPLY_FIELDS or M.MAX_REQUEST_FIELDS
  if sub(line, -1) == "\n" then line = sub(line, 1, -2) end
  local n = #line
  if n + 1 > maxline then return nil, "length" end
  for i = 1, n do
    local b = byte(line, i)
    if b < 0x20 or b > 0x7E then return nil, "byte" end
  end
  -- the last '*', then exactly 4 uppercase hex digits
  local star
  for i = n, 1, -1 do
    if byte(line, i) == 0x2A then star = i break end
  end
  if not star or star ~= n - 4 then return nil, "crc position" end
  local crc = sub(line, star + 1)
  if not is_hex4(crc) then return nil, "crc form" end
  local body = sub(line, 1, star - 1)
  if M.crc16(body) ~= tonumber(crc, 16) then return nil, "crc" end
  -- exactly one space between parts: split and refuse empty parts
  local tokens = {}
  local pos = 1
  while true do
    local sp = find(body, " ", pos, true)
    local tok = sub(body, pos, (sp or 0) - 1)
    if tok == "" then return nil, "spaces" end
    tokens[#tokens + 1] = tok
    if not sp then break end
    pos = sp + 1
  end
  if #tokens < 3 then return nil, "short" end
  if tokens[1] ~= "TS" .. M.VERSION then return nil, "magic" end
  if not is_hex4(tokens[2]) then return nil, "id" end
  local word = tokens[3]
  if reply then
    if word ~= "OK" and word ~= "ER" then return nil, "word" end
  else
    if #word > 8 or not match(word, "^[A-Z]+$") then return nil, "word" end
  end
  if #tokens - 3 > maxfields then return nil, "fields" end
  local fields = {}
  for i = 4, #tokens do
    if not M.is_field(tokens[i], M.field_max(word, i - 3)) then return nil, "field" end -- word OK/ER: 128
    fields[#fields + 1] = tokens[i]
  end
  return { id = tonumber(tokens[2], 16), word = word, fields = fields }
end

function M.parse_reply(line)
  return M.parse(line, "reply")
end

-- ---------------------------------------------------------------------------------------------
-- Decoding replies per command (spec §4). Every value is a string; text fields are unescaped.
-- An ER reply decodes to ok=0, err=<CODE> [, detail=<field>].

local INT32 = { -2147483648, 2147483647 }
local NONNEG = { 0, 2147483647 }
local T = {
  flag = function(f) if f == "0" or f == "1" then return f end end,
  int = function(f) if M.dec_int(f, INT32[1], INT32[2]) then return f end end,
  uint = function(f) if M.dec_int(f, NONNEG[1], NONNEG[2]) then return f end end,
  text = M.dec_text,
  field = function(f) return f end, -- already checked by the parser
  word = function(f) if match(f, "^[A-Z]+$") then return f end end,
}
local function enum(...)
  local set = {}
  for _, v in ipairs({ ... }) do set[v] = true end
  return function(f) if set[f] then return f end end
end
local function lit(w, v)
  return function(f) if f == w then return v end end
end

-- cmd -> list of alternative layouts; each layout is a list of {key, checker}. Integers are >= 0
-- (T.uint) except utc, last (negative after 2038-01-19: shown as invalid) and rssi (spec §2).
local BOARD = enum("XIAO", "SUPERMINI", "OTHER")
local function range(lo, hi)
  return function(f) if M.dec_int(f, lo, hi) then return f end end
end
-- RETRY and RETRYSET: the late retry's settings (on, every min minutes, hard cap in seconds)
local LATE = { { { "on", T.flag }, { "min", range(5, 240) }, { "cap", range(30, 150) } } }
local SCHEMA = {
  HELLO = { { { "proto", T.uint }, { "fw", T.field }, { "board", BOARD }, { "maxnets", T.uint } } },
  STATUS = { {
    { "synced", T.flag }, { "utc", T.int }, { "last", T.int },
    { "state", enum("IDLE", "CONNECT", "NTP", "DONE", "GAVEUP", "NONETS") },
    { "wifi", enum("OFF", "SYNC", "SCAN") },
    { "ppw", enum("COMPILED", "SET", "OPEN", "LOCKED") },
    { "src", enum("S", "P", "-") }, { "rssi", T.int }, { "ssid", T.text }, { "ntp", T.field },
    { "flash", T.uint }, { "pend", T.flag },
  } },
  NET = { {
    { "i", T.uint }, { "n", T.uint }, { "src", enum("S", "P") }, { "slot", T.uint },
    { "open", T.flag }, { "used", T.flag }, { "ssid", T.text },
  } },
  SCAN = { { { "run", lit("RUN", "1") } } },
  SCANR = {
    { { "run", lit("RUN", "1") } },
    { { "n", T.uint } },
    { { "n", T.uint }, { "i", T.uint }, { "rssi", T.int }, { "open", T.flag }, { "ssid", T.text } },
  },
  ADD = { { { "result", enum("ADDED", "UPDATED", "SAME") }, { "slot", T.uint } } },
  UP = { { { "slot", T.uint } } },
  DOWN = { { { "slot", T.uint } } },
  FORGET = { {} },
  SYNC = { { { "result", enum("STARTED", "RUNNING") } } },
  DIAG = { {
    { "win", T.uint }, { "res", enum("-", "RUN", "OK", "FAIL") }, { "att", T.uint }, { "max", T.uint },
    { "cand", T.uint }, { "ncand", T.uint }, { "prio", T.uint }, { "rssi", T.int }, { "ssid", T.text },
    { "fail", enum("-", "RADIO", "NONE", "JOIN", "NTP", "WINDOW") },
    { "why", enum("-", "PASS", "NOAP", "TIMEOUT", "OTHER") }, { "code", T.uint },
  } },
  PPWSET = { {} },
  PPWCLR = { {} },
  WIPE = { {} },
  RETRY = LATE,
  RETRYSET = LATE,
  PORTAL = { {} }, -- PORTAL OPEN -> OK; the ESP32 then opens its setup portal
  -- firmware update (spec §7.2)
  UINFO = { {
    { "fw", T.field }, { "board", BOARD }, { "variant", enum("NMEA") }, -- only an NMEA build has the link
    { "max", T.uint }, { "boot", enum("NEW", "RB", "-") }, { "sess", enum("IDLE", "RECV", "READY") },
  } },
  UBEGIN = { { { "chunk", T.uint }, { "count", T.uint } } },
  UDATA = { { { "next", T.uint } } },
  UEND = { {} },
  UAPPLY = { {} },
  UABORT = { {} },
  -- TIME: utc > 0 and age = hours since the sync, 0..9; or utc 0 = no time to use (never set the
  -- clock from it) and age 0 = the ESP32 still tries (or a late retry is scheduled), 1 = it gave up
  -- for this power-up
  TIME = { { { "utc", function(f) if M.dec_int(f, 1) then return f end end },
    { "age", function(f) if M.dec_int(f, 0, 9) then return f end end } },
    { { "utc", function(f) if f == "0" then return f end end },
      { "age", function(f) if M.dec_int(f, 0, 1) then return f end end } } },
  -- RXWIN: the reply window now in force, 0 (whole replies) or 16..200 (spec §3.1)
  RXWIN = { { { "w", function(f)
    local v = M.dec_int(f, 0, 200)
    if v and (v == 0 or v >= 16) then return f end
  end } } },
}
M.COMMANDS = SCHEMA
local ER_NUMBER = { GAP = true, SIZE = true, VERSION = true }

-- Decodes a parsed reply frame for cmd: a table of strings, or nil + reason.
function M.decode_frame(cmd, fr)
  local f = fr.fields
  if fr.word == "ER" then
    if #f < 1 or #f > 2 or not T.word(f[1]) then return nil, "er" end
    -- ER GAP <next>, ER SIZE <max>, ER VERSION <v>: the number is there and >= 0 (spec §2)
    if ER_NUMBER[f[1]] and not T.uint(f[2]) then return nil, "er" end
    return { ok = "0", err = f[1], detail = f[2] }
  end
  local alts = SCHEMA[cmd]
  if not alts then return nil, "command" end
  for _, layout in ipairs(alts) do
    if #layout == #f then
      local out = { ok = "1" }
      for i, kc in ipairs(layout) do
        local v = kc[2](f[i])
        if v == nil then out = nil break end
        out[kc[1]] = v
      end
      if out then return out end
    end
  end
  return nil, "layout"
end

-- Decodes a reply line for cmd: a table of strings (see decode_frame), or nil + reason.
function M.decode(cmd, line)
  local fr, why = M.parse_reply(line)
  if not fr then return nil, why end
  return M.decode_frame(cmd, fr)
end

-- ---------------------------------------------------------------------------------------------
-- Line assembler: serialRead() hands out partial lines and stops at '\n' or '\r'.

local MAX_LINE = M.MAX_REPLY_LINE - 1 -- bytes kept per line, LF excluded

function M.assembler()
  local a = { buf = "", skipping = false }
  -- Feeds one chunk; returns the complete, non-empty lines of at most 199 bytes it ended.
  function a.feed(chunk)
    local out = {}
    local s = chunk or ""
    while true do
      local p = find(s, "[\r\n]")
      if not p then
        if not a.skipping then
          a.buf = a.buf .. s
          if #a.buf > MAX_LINE then a.buf = "" a.skipping = true end
        end
        return out
      end
      if not a.skipping then
        local l = a.buf .. sub(s, 1, p - 1)
        if #l > 0 and #l <= MAX_LINE then out[#out + 1] = l end
      end
      a.buf, a.skipping = "", false
      s = sub(s, p + 1)
    end
  end
  return a
end

-- ---------------------------------------------------------------------------------------------
-- Client: one request in flight, FIFO queue behind it, completed via callbacks from poll().
--
--   local c = link.new_client{ read = serialRead, write = serialWrite, time = getTime }
--   c.request("STATUS", {}, function(res, req) ... end)   -- res: decode() table, or
--                                                       --   {ok="0", err="TIMEOUT"|"BADREPLY"}
--   c.poll()                                            -- from run(): never blocks
--
-- Ids: pseudo-random start from the clock, then +1 per request, FFFF -> 0001 (0000 unused).
-- Timeout 1 s: re-send the same line, MAX_TRIES sends in all. ER CRC/FORMAT: re-send at once
-- (counts as a try). ER RATE/WAIT: re-send the same line after 1 s/0.5 s (MAX_WAITS times).
-- A re-send (spec §3): an earlier send of the line got no reply, ER CRC or ER FORMAT (req.tries > 1;
-- RATE/WAIT re-sends don't count). PORTAL OPEN answered ER PORTAL, or UAPPLY answered ER NOSESS, to
-- a re-send: success {ok="1", already="1"} (the lost OK had opened the portal / restarted the ESP32).
-- Lines that don't parse, and replies with another id, are ignored.
-- c.heard: when the current silence began, for the 15 s rule of spec §5 ("no reply at all"): the
-- time of the last line that parsed (any id: a late reply also proves the ESP32 is there), or of
-- the first line sent after it or after a pause of more than M.IDLE_GAP without sending, whichever
-- is later. A tool that sent nothing for a minute has not heard a minute of silence: the count
-- starts with the first request that goes unanswered.
-- port.whole = true (the colour tool): RXWIN 0 goes out before the first request, and again before
-- the re-send after a timeout that ended in a cut reply (a line starting "TS" without its LF: a
-- paced first piece, from a window a monochrome tool or a bench client left, spec §3.1). It is not
-- waited for: the ESP32 handles lines in order, so the window is 0 before the next line is read;
-- its reply (OK, ER UNKNOWN on a firmware without pacing, ER PORTAL ...) is ignored like any other id.
-- A lone LF (a read of just "\n", not the end of a CR LF line) is the ESP32's pin switch: the reply comes
-- 100 ms after it (spec §1.1). At a timeout less than M.SETTLE after one, the re-send waits until then
-- (once per send): sent during the switch's wait it got a reply of its own (bench, 2026-12-14).

function M.next_id(id)
  if id >= 0xFFFF then return 1 end
  return id + 1
end

local RESENT_OK = { PORTAL = "PORTAL", UAPPLY = "NOSESS" }

function M.new_client(port)
  local c = {
    queue = {}, cur = nil, asm = M.assembler(),
    stats = { sent = 0, noise = 0, foreign = 0, timeouts = 0 },
  }
  local t0 = port.time()
  c.id = (t0 * 7919) % 0xFFFF + 1 -- 1..FFFF; the first request uses this one
  c.heard, c.answered, c.sent_t = t0, true, t0
  c.need_win = port.whole == true

  local function transmit(req, now)
    if c.answered or now - c.sent_t > M.IDLE_GAP then c.heard = now end -- see c.heard above
    c.answered, c.sent_t, c.lf, c.cr = false, now, nil, false
    if c.need_win then -- RXWIN 0 first (see above): its own id, its reply ignored
      c.need_win = false
      port.write(M.encode_request(c.id, "RXWIN", { "0" }))
      c.id = M.next_id(c.id)
      c.stats.sent = c.stats.sent + 1
    end
    port.write(req.line)
    c.stats.sent = c.stats.sent + 1
    req.deadline = now + M.TIMEOUT
    req.resend_at, req.settled = nil, false
  end

  local function start_next(now)
    while not c.cur and #c.queue > 0 do
      local req = table.remove(c.queue, 1)
      req.id = c.id
      c.id = M.next_id(c.id)
      req.line = M.encode_request(req.id, req.cmd, req.fields)
      req.tries, req.waits = 1, 0
      c.cur = req
      transmit(req, now)
    end
  end

  local function finish(res)
    local req = c.cur
    c.cur = nil
    req.line = nil -- may hold a password (hex): drop it now
    req.fields = nil
    if req.cb then req.cb(res, req) end
  end

  local function handle(line, now)
    local fr = M.parse_reply(line)
    if not fr then c.stats.noise = c.stats.noise + 1 return end
    c.heard, c.answered = now, true
    local req = c.cur
    if not req or fr.id ~= req.id then c.stats.foreign = c.stats.foreign + 1 return end
    if req.resend_at then return end -- already answered with RATE/WAIT; a re-send is due
    if fr.word == "ER" then
      local code = fr.fields[1]
      -- PORTAL OPEN whose OK got lost: the re-sent line finds the portal open and gets ER PORTAL.
      -- UAPPLY whose OK got lost: the re-sent line reaches the restarted ESP32, no session. That
      -- is the success we asked for.
      if code ~= nil and code == RESENT_OK[req.cmd] and req.tries > 1 then
        finish({ ok = "1", already = "1" })
        return
      end
      if (code == "CRC" or code == "FORMAT") and req.tries < M.MAX_TRIES then
        req.tries = req.tries + 1
        transmit(req, now)
        return
      end
      if (code == "RATE" or code == "WAIT") and req.waits < M.MAX_WAITS then
        req.waits = req.waits + 1
        req.resend_at = now + (code == "RATE" and M.RATE_DELAY or M.WAIT_DELAY)
        return
      end
    end
    local res = M.decode_frame(req.cmd, fr)
    if not res then res = { ok = "0", err = "BADREPLY" } end
    finish(res)
  end

  -- Queues a request; returns true, or nil + reason if it can't be encoded (nothing queued).
  function c.request(cmd, fields, cb)
    fields = fields or {}
    local ok, why = M.encode_request(0, cmd, fields)
    if not ok then return nil, why end
    c.queue[#c.queue + 1] = { cmd = cmd, fields = fields, cb = cb }
    start_next(port.time())
    return true
  end

  -- Reads what has arrived (bounded), handles replies and timers. Never waits.
  function c.poll(now)
    now = now or port.time()
    for _ = 1, M.MAX_READS do
      local s = port.read()
      if s == nil or s == "" then break end
      c.rx_t = now
      local e = byte(s, -1)
      if e == 10 and #s == 1 and not c.cr then c.lf = now end
      c.cr = e == 13
      local lines = c.asm.feed(s)
      for i = 1, #lines do handle(lines[i], now) end
    end
    local req = c.cur
    if req then
      if req.resend_at then
        if now >= req.resend_at then transmit(req, now) end
      elseif now >= req.deadline and c.lf and not req.settled and now - c.lf < M.SETTLE then
        req.settled, req.deadline = true, c.lf + M.SETTLE -- the switch's LF: the reply is on its way
      elseif now >= req.deadline then
        -- a cut reply (a piece without its LF) never ends now: drop it, or it spoils the next
        -- reply's line; with port.whole the next send resets the window that cut it. Not while bytes
        -- still come (a whole reply that is arriving right now, e.g. late after a hold-up: its re-send
        -- has the same id, so its rest still answers the request).
        local a = c.asm
        if sub(a.buf, 1, 2) == "TS" and now - (c.rx_t or now) >= M.CUT_QUIET then
          c.need_win = port.whole == true
          a.buf = ""
        end
        if req.tries < M.MAX_TRIES then
          req.tries = req.tries + 1
          transmit(req, now)
        else
          c.stats.timeouts = c.stats.timeouts + 1
          finish({ ok = "0", err = "TIMEOUT" })
        end
      end
    end
    start_next(now)
  end

  -- True when nothing is in flight or queued.
  function c.idle()
    return c.cur == nil and #c.queue == 0
  end

  -- Forgets the queue and the request in flight (its late reply is then ignored as foreign).
  -- No callback is called.
  function c.cancel_all()
    c.queue = {}
    if c.cur then c.cur.line = nil c.cur.fields = nil end
    c.cur = nil
  end

  return c
end

-- ---------------------------------------------------------------------------------------------
-- Unix seconds -> "YYYY-MM-DD hh:mm:ss" (UTC), integer-only civil-from-days (H. Hinnant).
-- Every intermediate value stays far below 2^31 for times up to 2106.

function M.civil(t)
  local days, secs = t // 86400, t % 86400
  local z = days + 719468
  local era = z // 146097
  local doe = z - era * 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local d = doy - (153 * mp + 2) // 5 + 1
  local m = mp < 10 and mp + 3 or mp - 9
  local y = yoe + era * 400 + (m <= 2 and 1 or 0)
  return y, m, d, secs // 3600, secs % 3600 // 60, secs % 60
end

function M.fmt_utc(t)
  return format("%04d-%02d-%02d %02d:%02d:%02d", M.civil(t))
end

return M
