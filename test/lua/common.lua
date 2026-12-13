-- Shared helpers for test/lua: a tiny check library, the vector reader, and an EdgeTX-like
-- sandbox (no os/io/utf8/coroutine/debug, no string metatable, unknown globals are errors).
-- Loaded by the test files with dofile(); the test files themselves may use io/os (the host does).

local C = {}

C.root = assert(os.getenv("TSYNC_ROOT"), "run through test/lua/run.sh (TSYNC_ROOT unset)")

-- ---------------------------------------------------------------------------------------------
-- checks

C.pass, C.fail, C.counts = 0, 0, {}

function C.check(cond, what)
  if cond then
    C.pass = C.pass + 1
  else
    C.fail = C.fail + 1
    io.stderr:write("FAIL: " .. tostring(what) .. "\n")
  end
  return cond
end

function C.eq(got, want, what)
  return C.check(got == want, string.format("%s: got %q, want %q", what, tostring(got), tostring(want)))
end

function C.count(kind)
  C.counts[kind] = (C.counts[kind] or 0) + 1
end

function C.report(name)
  local kinds = {}
  for k in pairs(C.counts) do kinds[#kinds + 1] = k end
  table.sort(kinds)
  for _, k in ipairs(kinds) do print(string.format("  %-22s %d", k, C.counts[k])) end
  print(string.format("%s: %d checks passed, %d failed", name, C.pass, C.fail))
  os.exit(C.fail == 0 and 0 or 1)
end

-- ---------------------------------------------------------------------------------------------
-- vectors (format: see the header of test/vectors/lua_link.txt)

function C.unescape(s)
  local out, i, n = {}, 1, #s
  while i <= n do
    local ch = string.sub(s, i, i)
    if ch == "\\" then
      local e = string.sub(s, i + 1, i + 1)
      if e == "\\" then out[#out + 1] = "\\" i = i + 2
      elseif e == "t" then out[#out + 1] = "\t" i = i + 2
      elseif e == "n" then out[#out + 1] = "\n" i = i + 2
      elseif e == "r" then out[#out + 1] = "\r" i = i + 2
      elseif e == "x" then
        local h = string.sub(s, i + 2, i + 3)
        assert(string.match(h, "^%x%x$"), "bad \\x escape in vectors: " .. s)
        out[#out + 1] = string.char(tonumber(h, 16))
        i = i + 4
      else
        error("unknown escape in vectors: " .. s)
      end
    else
      out[#out + 1] = ch
      i = i + 1
    end
  end
  return table.concat(out)
end

-- Records as {kind=, raw={fields as written}, f={fields unescaped}, line=<file line no>}.
function C.vectors()
  local path = C.root .. "/test/vectors/lua_link.txt"
  local fh = assert(io.open(path, "rb"))
  local recs, ln = {}, 0
  for line in fh:lines() do
    ln = ln + 1
    if line ~= "" and string.sub(line, 1, 1) ~= "#" then
      local raw, pos = {}, 1
      while true do
        local t = string.find(line, "\t", pos, true)
        raw[#raw + 1] = string.sub(line, pos, (t or 0) - 1)
        if not t then break end
        pos = t + 1
      end
      local kind = table.remove(raw, 1)
      local f = {}
      for i, r in ipairs(raw) do f[i] = C.unescape(r) end
      recs[#recs + 1] = { kind = kind, raw = raw, f = f, line = ln }
    end
  end
  fh:close()
  return recs
end

function C.read_file(path)
  local fh = assert(io.open(path, "rb"))
  local s = fh:read("a")
  fh:close()
  return s
end

-- ---------------------------------------------------------------------------------------------
-- sandbox

local function copy(t)
  local c = {}
  for k, v in pairs(t) do c[k] = v end
  return c
end

-- What every EdgeTX 2.12.6 Lua state has from the standard library (lua/CMakeLists.txt, linit.c,
-- lbaselib.c in the v2.12.6 tree). io is left out here: only the firmware update needs it, and
-- test_color hands color.lua a mocked io (open/read/seek/close), fstat and dir for that.
local BASE = { "assert", "collectgarbage", "error", "getmetatable", "ipairs", "next", "pairs",
  "pcall", "print", "rawequal", "rawlen", "rawget", "rawset", "select", "setmetatable",
  "tonumber", "tostring", "type", "xpcall" }

-- Globals a script may only test for (`if serialGetPower then`): EdgeTX defines them on some
-- builds and not on others, and reading an undefined global gives nil there. The sandbox gives
-- nil for these unless the test hands one in; any other unknown global is an error.
--   serialGetPower: on the radio in 2.12.6, nil in the simulator (api_general.cpp:3241)
--   serialGetLuaPort: EdgeTX 3.0 only
--   getRtcTime: only where RTCLOCK is defined (it is on the TX16S MK3)
--   lvgl: colour radios only (lua/CMakeLists.txt:45-49); nil on a B&W radio
C.OPTIONAL = { serialGetPower = true, serialGetLuaPort = true, getRtcTime = true, lvgl = true, getTxGPS = true }

-- A fresh global table: standard library + extra, and an error for any other global read or
-- any global write.
function C.sandbox(extra)
  local env = {}
  for _, k in ipairs(BASE) do env[k] = _G[k] end
  env.string = copy(string)
  env.math = copy(math)
  env.table = copy(table)
  if bit32 then env.bit32 = copy(bit32) end
  env._G = env
  for k, v in pairs(extra or {}) do env[k] = v end
  return setmetatable(env, {
    __index = function(_, k)
      if C.OPTIONAL[k] then return nil end
      error("global '" .. tostring(k) .. "' does not exist in EdgeTX 2.12.6 (or the mock)", 2) end,
    __newindex = function(_, k) error("script writes the global '" .. tostring(k) .. "'", 2) end,
  })
end

function C.loadfile_in(path, env)
  local src = C.read_file(path)
  local chunk, err = load(src, "@" .. path, "t", env)
  assert(chunk, err)
  return chunk
end

-- TSYNC_LINK overrides link.lua's path (used for mutation testing a copy).
C.link_path = os.getenv("TSYNC_LINK") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/link.lua")

function C.load_link()
  local env = C.sandbox()
  return C.loadfile_in(C.link_path, env)()
end

-- TSYNC_UPDATE / TSYNC_MAIN / TSYNC_COLOR / TSYNC_MONO override update.lua's, main.lua's (the
-- launcher), color.lua's / mono.lua's path (mutation testing a copy).
C.update_path = os.getenv("TSYNC_UPDATE") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/update.lua")
C.main_path = os.getenv("TSYNC_MAIN") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/main.lua")
C.color_path = os.getenv("TSYNC_COLOR") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/color.lua")
C.mono_path = os.getenv("TSYNC_MONO") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/mono.lua")

function C.load_update()
  local env = C.sandbox()
  return C.loadfile_in(C.update_path, env)()
end

-- TSYNC_SELFTEST overrides selftest.lua's path (mutation testing a copy).
C.selftest_path = os.getenv("TSYNC_SELFTEST") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/selftest.lua")

function C.load_selftest()
  local env = C.sandbox()
  return C.loadfile_in(C.selftest_path, env)()
end

-- EdgeTX has no string metatable (LUA_ENABLE_STRLIB_MT is never defined): s:sub() must fail.
-- Called by each test file after it has read its input files.
function C.drop_string_metatable()
  debug.setmetatable("", nil)
  assert(not pcall(function() return ("x"):sub(1) end), "string metatable still present")
end

-- ---------------------------------------------------------------------------------------------
-- firmware update helpers (test_update, test_color)

-- a strict base64 decoder (canonical: '=' padding, unused bits zero), as the ESP32's

local B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
local B64V = {}
for i = 1, 64 do B64V[string.byte(B64, i)] = i - 1 end

function C.unb64(s)
  local n = #s
  if n % 4 ~= 0 then return nil end
  local out = {}
  for i = 1, n, 4 do
    local c = { string.byte(s, i, i + 3) }
    local pad = 0
    if c[4] == 61 then pad = 1 if c[3] == 61 then pad = 2 end end
    if pad > 0 and i + 3 ~= n then return nil end
    local v = 0
    for j = 1, 4 - pad do
      local d = B64V[c[j]]
      if not d then return nil end
      v = (v << 6) | d
    end
    v = v << (6 * pad)
    if pad == 2 then
      if v & 0xFFFF ~= 0 then return nil end
      out[#out + 1] = string.char(v >> 16)
    elseif pad == 1 then
      if v & 0xFF ~= 0 then return nil end
      out[#out + 1] = string.char(v >> 16, (v >> 8) & 255)
    else
      out[#out + 1] = string.char(v >> 16, (v >> 8) & 255, v & 255)
    end
  end
  return table.concat(out)
end


function C.le32(v) return string.char(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >> 24) & 255) end

function C.desc(board, variant, version)
  local s = "TSYNC-IMAGE 1 " .. board .. " " .. variant .. " " .. version
  return s .. string.rep("\0", 64 - #s)
end

-- A synthetic app image: a valid head (§7.1), pseudo-random body, its last 32 bytes the "hash".
-- o: size, board, variant, version, seed, and overrides of the head: patch = {[offset] = bytes}
function C.make_image(o)
  o = o or {}
  local size = o.size or 20000
  local head = { "\xE9", string.char(o.segs or 4), string.rep("\0", 10), "\x05\x00", string.rep("\0", 9), "\x01",
    C.le32(0x3C000020), C.le32(0x2000), "\x32\x54\xCD\xAB", string.rep("\0", 252) }
  local h = table.concat(head)
  assert(#h == 288, "head layout " .. #h)
  h = h .. (o.desc or C.desc(o.board or "XIAO", o.variant or "NMEA", o.version or "2.0.0+abc1234"))
  for off, bytes in pairs(o.patch or {}) do
    h = string.sub(h, 1, off) .. bytes .. string.sub(h, off + #bytes + 1)
  end
  local parts, seed = { h }, o.seed or 7
  local left = size - #h
  while left > 0 do
    local n = math.min(4096, left)
    local t = {}
    for i = 1, n do
      seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
      t[i] = (seed >> 16) & 255
    end
    parts[#parts + 1] = string.char(table.unpack(t))
    left = left - n
  end
  local img = table.concat(parts)
  return string.sub(img, 1, size)
end

-- mocked EdgeTX file system (io.open/read/seek/close, fstat, dir: 2.12.6 semantics)

function C.new_fs(files, folder_missing, folder)
  local F = { files = files or {}, open_handles = 0, opens = 0, reads = 0, max_read = 0, bytes_read = 0,
    seeks = 0, errors = {} }
  local function err(m) F.errors[#F.errors + 1] = m error("mock io: " .. m, 3) end
  F.fs = {
    open = function(path, mode)
      if mode ~= "r" and mode ~= "rb" then err("io.open mode " .. tostring(mode)) end
      local content = F.files[path]
      if not content then return nil, path .. ": No such file or directory" end
      F.opens, F.open_handles = F.opens + 1, F.open_handles + 1
      return { path = path, content = content, pos = 0, open = true }
    end,
    read = function(h, n)
      if type(h) ~= "table" or not h.open then err("io.read on a closed or bad handle") end
      if math.type(n) ~= "integer" or n <= 0 then err("io.read(f, n) without a positive n returns \"\" in EdgeTX") end
      F.reads = F.reads + 1
      if n > F.max_read then F.max_read = n end
      local s = string.sub(h.content, h.pos + 1, h.pos + n)
      h.pos = h.pos + #s
      F.bytes_read = F.bytes_read + #s
      return s
    end,
    seek = function(h, off)
      if type(h) ~= "table" or not h.open then err("io.seek on a closed handle") end
      if math.type(off) ~= "integer" then err("io.seek offset") end
      F.seeks = F.seeks + 1
      if off < 0 or off > #h.content then return 1 end
      h.pos = off
      return 0
    end,
    close = function(h)
      if type(h) ~= "table" or not h.open then err("io.close twice") end
      h.open = false
      F.open_handles = F.open_handles - 1
    end,
    fstat = function(path)
      local c = F.files[path]
      if not c then return nil end
      return { size = #c, attrib = 32, time = { year = 2026 } }
    end,
    dir = function(path)
      if path ~= folder then err("dir(" .. tostring(path) .. ")") end
      if folder_missing then return nil end -- EdgeTX returns nothing when f_opendir fails
      local names = { ".", ".." }
      for p in pairs(F.files) do
        if string.sub(p, 1, #folder) == folder then names[#names + 1] = string.sub(p, #folder + 1) end
      end
      table.sort(names, function(a, b) return a > b end) -- FAT order is not sorted
      local i = 0
      return function() i = i + 1 return names[i] end
    end,
  }
  return F
end

-- Memory guard: a runaway test (or a mutant under test) stops at 512 MB of Lua heap instead of
-- eating the machine. Called from the mocks' clock/serial steps.
C.MEM_LIMIT_KB = 512 * 1024
C.mem_peak_kb = 0 -- the Lua heap's high-water mark seen by mem_guard (the test's heap included)
function C.mem_guard()
  local kb = collectgarbage("count")
  if kb > C.mem_peak_kb then C.mem_peak_kb = kb end
  if kb > C.MEM_LIMIT_KB then error("memory guard: Lua heap over " .. C.MEM_LIMIT_KB // 1024 .. " MB", 0) end
end

-- What a radio's LUA port may read before the ESP32's pin switch (audit of bench round 4, G4): in auto
-- mode (spec §1.1) the link's TX carries NMEA at 9600 until the first valid request, and the port runs at
-- 115200. A 9600 bit lasts 12 bit-times at 115200, so each low run reads as 0x00 with a framing error
-- (a break), if the UART delivers such bytes at all (the bench's Flipper drops them; an STM32 USART may
-- not); edges and clock skew give the high-bit patterns. ~2400 such bytes a second: ~120 per 50 ms.
-- C.JUNK[kind](i, n): n junk bytes for the i-th call. "random": any byte, LF/CR and "TS1 " included.
local FRAMING = { 0x00, 0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF }
C.JUNK = {
  nul = function(_, n) return string.rep("\0", n) end,
  framing = function(i, n)
    local t = {}
    for k = 1, n do t[k] = string.char(FRAMING[(i * 7 + k * 3) % #FRAMING + 1]) end
    return table.concat(t)
  end,
  random = function(i, n)
    local t, x = {}, (i * 0x9E3779B1 + 12345) & 0x7FFFFFFF
    for k = 1, n do
      x = (x * 1103515245 + 12345) & 0x7FFFFFFF
      local b = (x >> 16) & 0xFF
      if b == 0x41 then t[k] = "TS1 " elseif b == 0x42 then t[k] = "\n" else t[k] = string.char(b) end
    end
    return table.concat(t)
  end,
}
C.JUNK_KINDS = { "nul", "framing", "random" }

-- A 32-bit integer build is required: EdgeTX uses LUA_32BITS.
assert(math.maxinteger == 2147483647, "needs a LUA_32BITS Lua build")

return C
