-- TimeSync firmware update over the Lua link (docs/lua-link.md §7): the image checks of §7.1, a
-- base64 encoder, and the sender of §7.3 as a non-blocking state machine. Pure Lua 5.3: no EdgeTX
-- call is made here; the file system (io.open/read/seek/close, fstat, dir), the serial port and
-- the clock are injected, so test/lua can run it on a host Lua.
--
-- Written for EdgeTX 2.12.6's Lua: 5.3.6 with LUA_32BITS (32-bit integers), integer maths only,
-- no string metatable (string.sub(s, ...), never s:sub()). EdgeTX's io: io.read(f, n) needs n
-- (it returns "" without it), io.seek(f, offset) is absolute and returns 0 on success, dir()
-- returns nothing when the folder can't be opened.
--
-- Loaded by color.lua: local upd = loadScript("/SCRIPTS/TOOLS/TimeSync/update.lua")()

local M = {}

local byte, char, sub, find, format, match, lower = string.byte, string.char, string.sub,
  string.find, string.format, string.match, string.lower

M.FOLDER = "/SCRIPTS/TOOLS/TimeSync/update/"
M.CHUNK = 156         -- bytes per UDATA (spec §7.2)
M.HEAD = 352          -- bytes checked before anything is sent (§7.1)
M.HASH = 32           -- the appended SHA-256 at the end of the image
M.MIN_SIZE = 384      -- UBEGIN's smallest size
M.DESC_AT = 288       -- the TimeSync descriptor: 64 bytes
M.WINDOW = 4          -- UDATA lines unanswered at most (§7.3 rule 2)
M.TIMEOUT = 100       -- ticks: 1 s without the reply to the oldest unanswered chunk
M.MAX_RESTARTS = 5    -- restarts in a row without progress, then give up (§7.3 rule 3)
M.FIFO_CAP = 480      -- the radio's 512-byte TX FIFO, with a margin (§7.3 rule 4)
M.DRAIN = 110         -- bytes per 10 ms tick the UART surely sends (11 bytes/ms; 115200 baud: 11.52)
M.BUSY_RETRY = 200    -- ticks between UBEGINs while the ESP32's Wi-Fi is busy
M.BUSY_GIVEUP = 18000 -- ticks (3 minutes) of ER BUSY, then give up
M.HELLO_FIRST = 20    -- ticks from UAPPLY's OK to the first HELLO: the ESP32 restarts ~0.1 s after the OK
                      -- and is up ~0.5 s later; a HELLO it misses times out (1 s) and goes again, so the
                      -- second comes at ~1.2 s, inside the 2 s that a trial boot holds its first sync attempt
                      -- for the confirmation (spec §7.4; before: the first at 1 s, the second at ~2 s)
M.HELLO_EVERY = 100   -- ticks between HELLOs after UAPPLY
M.REBOOT_WAIT = 3000  -- ticks (30 s) to wait for the restarted ESP32
M.SILENCE = 1500      -- ticks: no reply at all for 15 s = no answer (spec §5): until then a TIMEOUT
                      -- is a busy ESP32 (a sync attempt's start: ~3-8 s, at most ~11 s)
M.MAX_FILES = 20      -- files listed (each costs two small reads)
M.EST_RATE = 4000     -- bytes/s for the "about N minutes" estimate (test/lua models ~4.1 KB/s)

-- ---------------------------------------------------------------------------------------------
-- base64 (RFC 4648: A-Z a-z 0-9 + /, '=' padding, no line breaks, unused bits zero)

local ALPHA = {}
do
  local abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
  for i = 1, 64 do ALPHA[i - 1] = byte(abc, i) end
end

function M.b64(s)
  local out, n = {}, #s
  local full = n - n % 3
  for i = 1, full, 3 do
    local a, b, c = byte(s, i, i + 2)
    local v = (a << 16) | (b << 8) | c
    out[#out + 1] = char(ALPHA[v >> 18], ALPHA[(v >> 12) & 63], ALPHA[(v >> 6) & 63], ALPHA[v & 63])
  end
  local rest = n - full
  if rest == 1 then
    local v = byte(s, n) << 16
    out[#out + 1] = char(ALPHA[v >> 18], ALPHA[(v >> 12) & 63]) .. "=="
  elseif rest == 2 then
    local v = (byte(s, n - 1) << 16) | (byte(s, n) << 8)
    out[#out + 1] = char(ALPHA[v >> 18], ALPHA[(v >> 12) & 63], ALPHA[(v >> 6) & 63]) .. "="
  end
  return table.concat(out)
end

-- ---------------------------------------------------------------------------------------------
-- The image (§7.1)

-- The length of chunk k's UDATA line (LF included): "TS1 XXXX UDATA <k> <base64>*XXXX\n".
function M.udata_len(k, size)
  local n = math.min(M.CHUNK, size - M.CHUNK * k)
  return 15 + #tostring(k) + 1 + (n + 2) // 3 * 4 + 6
end

-- Chunk k of count is a sector chunk when the ESP32 writes flash while handling it: the last
-- chunk, or the one that fills a 4 KB sector.
function M.is_sector(k, count)
  return k == count - 1 or (M.CHUNK * (k + 1)) // 4096 > (M.CHUNK * k) // 4096
end

local function u16(s, o) return byte(s, o + 1) | (byte(s, o + 2) << 8) end

local BOARDS = { XIAO = true, SUPERMINI = true, OTHER = true }
local VARIANTS = { NMEA = true, CRSF = true, NOLINK = true } -- NOLINK: built without the Lua link

-- The 64-byte descriptor: "TSYNC-IMAGE 1 <board> <variant> <version>", then NULs to the end.
-- Returns {board=, variant=, version=} or nil.
function M.parse_desc(d)
  if #d ~= 64 then return nil end
  local nul = find(d, "\0", 1, true)
  if not nul then return nil end
  if find(d, "[^\0]", nul) then return nil end
  local board, variant, version = match(sub(d, 1, nul - 1), "^TSYNC%-IMAGE 1 (%u+) (%u+) ([^ ]+)$")
  if not board or not BOARDS[board] or not VARIANTS[variant] then return nil end
  if #version > 32 then return nil end
  for i = 1, #version do
    local b = byte(version, i)
    if b < 0x21 or b > 0x7E or b == 0x2A then return nil end
  end
  return { board = board, variant = variant, version = version }
end

M.MERGED = "not a TimeSync app image (merged-*.bin starts with the bootloader: use firmware-<env>.bin)"
M.UPDATEBIN = "not a TimeSync app image (update-*.bin is for USB at 0xe000: use firmware-<env>.bin)"
-- update-*.bin starts with boot_app0.bin (the otadata): this entry (sequence 1, its CRC), then 0xFF
local OTADATA_APP0 = "\1\0\0\0" .. string.rep("\255", 24) .. "\x9A\x98\x43\x47"

-- Checks the first 352 bytes and the size against the running firmware (a UINFO reply:
-- board, variant, max). Returns {ok=true, board=, variant=, version=} or {ok=false, why=}.
function M.check_head(head, size, info)
  local function bad(why) return { ok = false, why = why } end
  if size < M.MIN_SIZE or #head < M.HEAD then return bad("too small (" .. size .. " bytes)") end
  if sub(head, 1, 32) == OTADATA_APP0 then return bad(M.UPDATEBIN) end
  if byte(head, 1) ~= 0xE9 then return bad("not an ESP32 firmware image") end
  local segs = byte(head, 2)
  if segs < 1 or segs > 16 then return bad("not an ESP32 firmware image (segment count)") end
  if u16(head, 12) ~= 0x0005 then return bad("not for an ESP32-C3 (chip id " .. u16(head, 12) .. ")") end
  if byte(head, 24) ~= 1 then return bad("no SHA-256 appended (not a release build)") end
  -- The first segment's load address and length, unsigned 32-bit (§7.1). Compared as 16-bit
  -- halves: a 32-bit Lua integer is signed (LUA_32BITS), so a length >= 2^31 would read negative.
  local addr_hi, len_lo, len_hi = u16(head, 26), u16(head, 28), u16(head, 30)
  if addr_hi < 0x3C00 or addr_hi > 0x3C7F then return bad(M.MERGED) end -- 0x3C000000-0x3C7FFFFF
  if len_hi == 0 and len_lo < 320 then return bad(M.MERGED) end
  if sub(head, 33, 36) ~= "\x32\x54\xCD\xAB" then return bad(M.MERGED) end
  local d = M.parse_desc(sub(head, M.DESC_AT + 1, M.DESC_AT + 64))
  if not d then return bad("not a TimeSync image (no TimeSync descriptor)") end
  if d.variant ~= info.variant then
    if d.variant == "NOLINK" then return bad("built without the Lua link: you'd lose this tool's access") end
    if d.variant == "CRSF" then return bad("CRSF build (it has no Lua link: flash it over USB)") end
    return bad(d.variant .. " build, this ESP32 runs " .. info.variant)
  end
  if d.board ~= info.board then return bad("for " .. d.board .. ", this ESP32 is a " .. info.board) end
  local max = tonumber(info.max) or 0
  if size > max then return bad("too big: max " .. max .. " bytes") end
  d.ok = true
  return d
end

-- Reads a file's head and last 32 bytes (two small reads) and checks it. The verdict also has
-- path, size and hash (the last 32 bytes, raw).
function M.check_file(fs, path, info)
  local st = fs.fstat(path)
  local size = st and st.size
  if not size then return { ok = false, why = "can't read the file", path = path } end
  if size < M.MIN_SIZE then return { ok = false, why = "too small (" .. size .. " bytes)", path = path, size = size } end
  local f = fs.open(path, "rb")
  if not f then return { ok = false, why = "can't open the file", path = path, size = size } end
  local head = fs.read(f, M.HEAD) or ""
  local tail = ""
  if fs.seek(f, size - M.HASH) == 0 then tail = fs.read(f, M.HASH) or "" end
  fs.close(f)
  local v
  if #head < M.HEAD or #tail ~= M.HASH then
    v = { ok = false, why = "can't read the file" }
  else
    v = M.check_head(head, size, info)
  end
  v.path, v.size, v.hash = path, size, tail
  return v
end

-- The *.bin files of the folder, sorted by name, each with its verdict (and .name).
-- nil if the folder can't be opened; else the list (at most MAX_FILES) and the number found.
function M.list(fs, info)
  local it = fs.dir(M.FOLDER)
  if not it then return nil, 0 end
  local names = {}
  for name in it do
    -- "._x.bin": macOS metadata next to the real file
    if #name > 4 and lower(sub(name, -4)) == ".bin" and sub(name, 1, 2) ~= "._" then
      names[#names + 1] = name
    end
  end
  table.sort(names)
  local out = {}
  for i = 1, math.min(#names, M.MAX_FILES) do
    local v = M.check_file(fs, M.FOLDER .. names[i], info)
    v.name = names[i]
    out[i] = v
  end
  return out, #names
end

-- Whole minutes a transfer of size bytes takes, at least 1.
function M.minutes(size)
  return math.max(1, (size + M.EST_RATE * 60 - 1) // (M.EST_RATE * 60))
end

-- ---------------------------------------------------------------------------------------------
-- The sender (§7.3)
--
--   local t = upd.new_transfer{ link = link, fs = fs, file = verdict, old = "1.0.0", id = client.id,
--                               port = { read = serialRead, write = serialWrite, time = getTime } }
--   t.step()            -- from run(): reads replies, sends what may be sent; never blocks
--   t.cancel()          -- UABORT (only before UAPPLY); false if too late
--   t.phase             -- begin, data, end, apply, reboot, aborting, done
--   t.result            -- once done: {kind = updated|rolledback|stale|noanswer|failed|cancelled, text = ...}
--   t.next_id()         -- the request id the caller's client goes on with
--
-- While it runs, nothing else may use the serial port: it owns the line (a client of its own for
-- the single requests, its own reader for the UDATA pipeline). UDATA ids come from the same
-- counter, so every line has a fresh id.

local IMAGE_TEXT = {
  MAGIC = "not an ESP32 image", CHIP = "not for an ESP32-C3", NOHASH = "no SHA-256 appended",
  SEGMENT = M.MERGED, APPDESC = M.MERGED, DESC = "no TimeSync descriptor",
  BOARD = "built for another board", VARIANT = "built for another variant",
}

function M.new_transfer(o)
  local L, port, fs, file = o.link, o.port, o.fs, o.file
  local size = file.size
  local t = {
    phase = "begin", size = size, count = (size + M.CHUNK - 1) // M.CHUNK, base = 0, next = 0,
    old = o.old, new = file.version, note = nil, applying = false, result = nil,
    stats = { lines = 0, restarts = 0, max_fifo = 0, bytes = 0 },
  }
  local now = port.time()
  t.t0 = now

  -- The TX FIFO estimate: bytes written minus what the UART surely sent since the last write.
  -- getTime() counts 10 ms ticks, so d ticks between two readings may be as little as d - 1
  -- ticks of real time: only those count.
  local fifo_at, fifo_t = 0, now
  local function fifo(at)
    return math.max(0, fifo_at - M.DRAIN * math.max(0, at - fifo_t - 1))
  end
  local function write(s, at)
    fifo_at, fifo_t = fifo(at) + #s, at
    if fifo_at > t.stats.max_fifo then t.stats.max_fifo = fifo_at end
    t.stats.bytes = t.stats.bytes + #s
    port.write(s)
  end

  local c = L.new_client({ read = port.read, write = function(s) write(s, now) end, time = port.time })
  c.id = o.id
  local function take_id()
    local id = c.id
    c.id = L.next_id(id)
    return id
  end
  function t.next_id() return c.id end

  -- the file: only the chunk being sent is read, sequentially; a restart seeks
  local f, fpos
  local function close_file()
    if f then fs.close(f) f = nil end
  end
  local function read_chunk(k)
    if not f then
      f = fs.open(file.path, "rb")
      if not f then return nil end
      fpos = 0
    end
    if fpos ~= k then
      if fs.seek(f, M.CHUNK * k) ~= 0 then return nil end
    end
    local s = fs.read(f, M.CHUNK)
    fpos = k + 1
    if not s or #s ~= math.min(M.CHUNK, size - M.CHUNK * k) then return nil end
    return s
  end

  -- UDATA in flight, oldest first, and by id
  local inflight, byid, asm = {}, {}, L.assembler()
  local streak, rs_base = 0, -1

  local function forget()
    for i = 1, #inflight do byid[inflight[i].id] = nil end
    inflight = {}
  end

  local function finish(kind, text)
    close_file()
    t.phase, t.result, t.note = "done", { kind = kind, text = text }, nil
  end

  local abort_sent
  local function fail(text)
    close_file()
    forget() -- (the client is idle here: fail() runs from its callbacks or the UDATA reader)
    t.result, t.note = { kind = "failed", text = text }, nil
    if t.applying then t.phase = "done" else t.phase, abort_sent = "aborting", false end
  end

  local function er_text(res)
    return "error " .. tostring(res.err) .. (res.detail and (" " .. res.detail) or "")
  end

  local on_ubegin, on_uend, on_uapply

  local function ubegin()
    c.request("UBEGIN", { tostring(size), L.enc_text(file.hash) }, on_ubegin)
  end

  local function restart(n)
    if n > rs_base then streak = 0 end
    streak = streak + 1
    rs_base = n
    if streak > M.MAX_RESTARTS then
      fail("No progress: the ESP32 stopped taking data (" .. M.MAX_RESTARTS .. " retries). Check the wiring, then try again.")
      return
    end
    t.stats.restarts = t.stats.restarts + 1
    forget()
    t.base, t.next = n, n
  end

  local function to_end()
    t.phase = "end"
    c.request("UEND", {}, on_uend)
  end

  on_ubegin = function(res)
    if t.phase ~= "begin" then return end
    if res.ok == "1" then
      if res.chunk ~= tostring(M.CHUNK) or L.dec_int(res.count) ~= t.count then
        fail("The ESP32 answered UBEGIN with an unexpected chunk size or count: firmware and tool differ?")
        return
      end
      t.phase, t.note, t.t_data = "data", nil, now
      return
    end
    if res.err == "BUSY" then
      t.busy_since = t.busy_since or now
      if now - t.busy_since >= M.BUSY_GIVEUP then
        fail("Wi-Fi stayed busy for 3 minutes: try again once the sync is over.")
        return
      end
      t.note, t.retry_at = "Wi-Fi is busy (a sync is running); retrying...", now + M.BUSY_RETRY
      return
    end
    if res.err == "SIZE" then
      fail("Too big for the ESP32's update slot (max " .. tostring(res.detail) .. " bytes).")
    elseif res.err == "NOOTA" then
      fail("The ESP32 has no update slot (its partition table): flash it over USB.")
    elseif res.err == "FLASH" then
      fail("The ESP32 couldn't open its update slot (flash error): nothing changed.")
    elseif res.err == "TIMEOUT" then
      -- busy, not gone, until 15 s without any reply (c.heard): UBEGIN again (spec §7: a repeat
      -- restarts the session at chunk 0)
      if now - c.heard < M.SILENCE then
        t.note, t.retry_at = "No reply yet: the ESP32 may be busy (a sync attempt starting); retrying...", now
        return
      end
      fail("No answer from the ESP32.")
    else
      fail("The ESP32 refused to start the update: " .. er_text(res) .. ".")
    end
  end

  local function on_data_line(line)
    local fr = L.parse_reply(line)
    if not fr then return end
    local e = byid[fr.id]
    if not e then return end -- foreign, or a late reply to a line forgotten by a restart
    local res = L.decode_frame("UDATA", fr)
    if not res then return end -- malformed: a lost reply (spec §7.3 rule 3), the timer handles it
    if res.ok == "1" then
      local n = L.dec_int(res.next)
      if n > t.next then return end -- more than was sent: nonsense
      -- the ESP32 answers in order, and OK n to chunk k always has n > k: so the line answered
      -- and every older one are now below base
      if n > t.base then t.base = n end
      while inflight[1] and inflight[1].seq < t.base do
        byid[inflight[1].id] = nil
        table.remove(inflight, 1)
      end
      return
    end
    local err = res.err
    if err == "GAP" then
      local n = L.dec_int(res.detail or "", 0) -- >= 0 (decode_frame checks it too)
      if n and n <= t.next then restart(n) end
    elseif err == "CRC" or err == "FORMAT" then
      -- like a lost reply: the next ER GAP or the oldest line's 1 s timeout restarts. Not at
      -- once: if the damaged line was a repeat, a later line in flight may be the sector chunk
      -- the ESP32 is writing now, and new lines would overflow its RX FIFO (spec §7.3 rule 3).
      return
    elseif err == "IMAGE" then
      fail("The ESP32 refused the image: " .. (IMAGE_TEXT[res.detail or ""] or tostring(res.detail)) ..
        ". Nothing was written.")
    elseif err == "FLASH" then
      fail("Writing the ESP32's flash failed: the old firmware stays.")
    elseif err == "NOSESS" then
      fail("The ESP32 ended the update session (nothing for 15 s?): the old firmware stays.")
    elseif err == "ARGS" then
      fail("The ESP32 refused a data line (a bug in this tool?): the old firmware stays.")
    else
      fail("The ESP32 stopped the transfer: " .. er_text(res) .. ".")
    end
  end

  local function data_step()
    for _ = 1, L.MAX_READS do
      local s = port.read()
      if s == nil or s == "" then break end
      local lines = asm.feed(s)
      for i = 1, #lines do
        on_data_line(lines[i])
        if t.phase ~= "data" then return end
      end
    end
    if t.base >= t.count then
      close_file()
      to_end()
      return
    end
    local first = inflight[1]
    if first and now - first.t >= M.TIMEOUT then
      restart(t.base)
      if t.phase ~= "data" then return end
    end
    while #inflight < M.WINDOW and t.next < t.count do
      local last = inflight[#inflight]
      if last and last.sector then break end -- the ESP32 writes flash: nothing until its reply
      local k = t.next
      if fifo(now) + M.udata_len(k, size) > M.FIFO_CAP then break end
      local data = read_chunk(k)
      if not data then
        fail("Can't read " .. tostring(file.name or file.path) .. " at chunk " .. k .. ".")
        return
      end
      local e = { seq = k, id = take_id(), sector = M.is_sector(k, t.count), t = now }
      write(L.encode_request(e.id, "UDATA", { tostring(k), M.b64(data) }), now)
      t.stats.lines = t.stats.lines + 1
      inflight[#inflight + 1] = e
      byid[e.id] = e
      t.next = k + 1
    end
  end

  on_uend = function(res)
    if t.phase ~= "end" then return end
    if res.ok == "1" then
      t.phase, t.applying = "apply", true
      c.request("UAPPLY", {}, on_uapply)
    elseif res.err == "GAP" and L.dec_int(res.detail or "", 0) then
      t.phase = "data"
      asm = L.assembler() -- a fragment left from the data phase would spoil the next reply
      restart(L.dec_int(res.detail, 0))
    elseif res.err == "HASH" then
      fail("The file is damaged (its SHA-256 doesn't match): copy it to the SD card again.")
    elseif res.err == "VERIFY" then
      fail("The ESP32's check of the written image failed: the old firmware stays.")
    elseif res.err == "NOSESS" then
      fail("The ESP32 ended the update session (nothing for 15 s?): the old firmware stays.")
    elseif res.err == "TIMEOUT" then
      fail("No answer from the ESP32 to UEND.")
    else
      fail("The ESP32 didn't accept the image: " .. er_text(res) .. ".")
    end
  end

  local hello_at, hello_busy, on_hello, on_uinfo
  local function to_reboot()
    t.phase, t.reboot_t = "reboot", now
    hello_at, hello_busy = now + M.HELLO_FIRST, false
  end

  on_uapply = function(res)
    if t.phase ~= "apply" then return end
    -- ok also when a re-sent UAPPLY found the restarted ESP32 without a session (link.lua: the
    -- first one worked)
    if res.ok == "1" then
      to_reboot()
    elseif res.err == "TIMEOUT" then
      to_reboot() -- it may have restarted: what runs after the restart tells
    elseif res.err == "STORE" then
      fail("The ESP32 couldn't switch to the new firmware: the old one stays.")
    else
      fail("The ESP32 didn't activate the new firmware: " .. er_text(res) .. ". The old one stays.")
    end
  end

  on_hello = function(res)
    hello_busy = false
    if res.err == "TIMEOUT" then hello_at, t.uinfo_err = now, nil return end
    t.phase = "info"
    c.request("UINFO", {}, on_uinfo)
  end

  local function uinfo_failed(err)
    finish("noanswer", "The ESP32 restarted but didn't answer UINFO (" .. tostring(err) ..
      "): check its version on the Status page.")
  end

  -- Past the 30 s, but a reply came less than 15 s ago (the confirming HELLO, then the boot's sync
  -- attempt silenced the ESP32): keep asking, up to 15 s more.
  local function reboot_over()
    local d = now - t.reboot_t
    return d >= M.REBOOT_WAIT and (now - c.heard >= M.SILENCE or d >= M.REBOOT_WAIT + M.SILENCE)
  end

  on_uinfo = function(res)
    if res.ok ~= "1" then
      -- e.g. ER CRC: the line arrived damaged and confirmed nothing, or no answer while the
      -- confirmed firmware's first sync attempt starts. HELLO again a second later while the 30 s
      -- last (spec §7.3 rule 5): giving up now could leave the new firmware unconfirmed (it rolls
      -- back after 5 minutes).
      if now - t.reboot_t < M.REBOOT_WAIT or (res.err == "TIMEOUT" and not reboot_over()) then
        t.phase, t.uinfo_err = "reboot", res.err
        hello_at = now + M.HELLO_EVERY
        return
      end
      uinfo_failed(res.err)
      return
    end
    t.info = res
    -- spec §7.3 rule 5: one rule for every client
    if res.fw == t.new and res.boot == "NEW" then
      finish("updated", "Updated: " .. tostring(t.old) .. " -> " .. res.fw)
    elseif res.boot == "RB" and res.fw == t.old then
      finish("rolledback", "The new firmware didn't start: the ESP32 runs its old firmware " .. res.fw ..
        " again (rolled back).")
    else
      finish("stale", "The ESP32 still runs " .. res.fw .. ": the update didn't take.")
    end
  end

  -- From run(): one bounded step.
  function t.step(at)
    now = at or port.time()
    local ph = t.phase
    if ph == "done" then return end
    if ph == "data" then data_step() return end
    c.poll(now)
    ph = t.phase
    if ph == "data" then data_step() return end -- UBEGIN or UEND (GAP) just answered
    if ph == "begin" then
      if t.retry_at == nil and t.started == nil then
        t.started = true
        ubegin()
      elseif t.retry_at and now >= t.retry_at and c.idle() then
        t.retry_at = nil
        ubegin()
      end
    elseif ph == "aborting" then
      if not abort_sent then
        if fifo(now) + 40 <= M.FIFO_CAP then -- a UABORT line is 26 bytes
          abort_sent = true
          c.request("UABORT", {}, function() t.phase = "done" end)
        end
      end
    elseif ph == "reboot" then
      if not hello_busy and now >= hello_at then
        if reboot_over() then
          if t.uinfo_err then uinfo_failed(t.uinfo_err) return end
          finish("noanswer", "No answer after the restart. Keep this tool open: the ESP32 answers " ..
            "once it is up, and if the new firmware's link doesn't work it rolls back by itself " ..
            "within 5 minutes.")
          return
        end
        hello_busy = true
        c.request("HELLO", {}, on_hello)
      end
    end
  end

  -- Cancel = UABORT, at any point before UAPPLY. False if it is too late (or over).
  function t.cancel()
    if t.applying or t.phase == "done" or t.phase == "aborting" then return false end
    close_file()
    forget()
    c.cancel_all()
    t.result, t.note = { kind = "cancelled", text = "Cancelled: the ESP32 discards what it got and keeps its firmware." }, nil
    t.phase, abort_sent = "aborting", false
    return true
  end

  -- bytes done, total, bytes/s (nil until measurable), seconds left (nil until measurable)
  function t.progress(at)
    at = at or now
    local done = math.min(t.base * M.CHUNK, size)
    local rate, eta
    if t.t_data and at - t.t_data >= 100 and done > 0 then
      rate = done * 100 // (at - t.t_data)
      if rate > 0 then eta = (size - done) // rate end
    end
    return done, size, rate, eta
  end

  function t.busy() return t.phase ~= "done" end

  return t
end

return M
