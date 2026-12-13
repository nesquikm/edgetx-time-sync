-- The EdgeTX API a standalone script needs, on a host Lua 5.3 built with LUA_32BITS, for
-- tools/lua_bench.py: it runs test/hw/lbench.lua (or any {init, run} script) in lockstep with the
-- Python side, which owns the serial device, the clock and the radio's TX FIFO model.
--   lua edgetx_shim.lua <sd root> <script, SD path> <rx ring bytes>
-- Per step Python writes one line:  I|R <ticks> <hex of the bytes that arrived, or ->
--   I = call init() (first step), R = call run(0)
-- and the shim answers with lines:  L <log line>  (LBENCH.log, drained)
--                                   K <key> <value>  (LBENCH.kv, once LBENCH.done)
--                                   E <run's return> <hex of what the script wrote, or -> <progress> <rx overruns>
-- EdgeTX semantics kept (lua/api_general.cpp, lua/api_filesystem.cpp, thirdparty/Lua/src/liolib.c @v2.12.6):
--   serialRead([n]): pops from the receive ring up to n bytes, or with n = 0/none up to and including
--     the first LF or CR; at most 256 (LUA_FIFO_SIZE) a call; "" if nothing waits.
--   The receive ring: a circular DMA buffer of <rx ring bytes> (512 on colour radios): it is empty when
--     read and write positions meet, so it holds one byte less; bytes past that wrap over unread ones,
--     with no error (counted here as overruns).
--   serialWrite(s): queued as is (the Python side applies the 512-byte TX FIFO and the baud rate).
--   getTime(): 10 ms ticks. io.open(path, mode) on the SD root; io.read(f, n) needs n; io.seek(f, off)
--     is absolute and returns 0 (FR_OK); io.close(f); fstat(path) -> {size=}; dir(path) -> iterator or
--     nothing. loadScript(path) -> chunk or nil, err. No string metatable.

local root, script, ringsize = arg[1], arg[2], tonumber(arg[3] or "512")
assert(math.maxinteger == 2147483647, "need a LUA_32BITS build, like EdgeTX's")
local stdin, stdout = io.stdin, io.stdout
local real_open, popen, fmt, byte, char = io.open, io.popen, string.format, string.byte, string.char

-- ------------------------------------------------------------------------------- serial port
local ring, wpos, rpos, overruns, written = {}, 0, 0, 0, {}
local function ring_push(s)
  for i = 1, #s do
    ring[wpos] = byte(s, i)
    wpos = (wpos + 1) % ringsize
    if wpos == rpos then
      -- the writer caught up with the reader: everything unread now reads as an empty ring
      overruns = overruns + 1
    end
  end
end
function serialRead(n)
  n = n or 0
  local out = {}
  while rpos ~= wpos and #out < 256 do
    local b = ring[rpos]
    rpos = (rpos + 1) % ringsize
    out[#out + 1] = char(b)
    if n == 0 then
      if b == 10 or b == 13 then break end
    elseif #out >= n then
      break
    end
  end
  return table.concat(out)
end
function serialWrite(s) if s and #s > 0 then written[#written + 1] = s end end

local ticks = 0
function getTime() return ticks end

-- --------------------------------------------------------------------------------- files
local function sd(path) return root .. path end
local edge_io = {}
function edge_io.open(path, mode)
  local f = real_open(sd(path), mode or "r")
  return f
end
function edge_io.read(f, n)
  if not n or n <= 0 then return "" end
  return f:read(n) or ""
end
function edge_io.seek(f, off)
  local ok = f:seek("set", off)
  return ok and 0 or 1
end
function edge_io.close(f) return f:close() end
function edge_io.write(f, ...) return f:write(...) end
io = edge_io

function fstat(path)
  local f = real_open(sd(path), "rb")
  if not f then return nil end
  local size = f:seek("end")
  f:close()
  if not size then return nil end
  return { size = size, attrib = 0 }
end

function dir(path)
  local p = sd(path)
  local probe = real_open(p, "rb")
  if probe == nil then return nil end -- a missing folder (a folder itself opens on macOS/Linux)
  probe:close()
  local h = popen('ls -1a "' .. p .. '" 2>/dev/null')
  local names = {}
  for l in h:lines() do names[#names + 1] = l end
  h:close()
  local i = 0
  return function()
    i = i + 1
    return names[i]
  end
end

function loadScript(path)
  return loadfile(sd(path))
end

local loglines = {}
print = function(...)
  local t = table.pack(...)
  for i = 1, t.n do t[i] = tostring(t[i]) end
  loglines[#loglines + 1] = table.concat(t, " ", 1, t.n)
end

getmetatable("").__index = nil -- EdgeTX has no string metatable: s:sub() must fail

-- ------------------------------------------------------------------------------- lockstep
local hex, unhex
hex = function(s)
  local t = {}
  for i = 1, #s do t[i] = fmt("%02X", byte(s, i)) end
  return table.concat(t)
end
unhex = function(h)
  if h == "-" then return "" end
  local t = {}
  for i = 1, #h, 2 do t[#t + 1] = char(tonumber(string.sub(h, i, i + 1), 16)) end
  return table.concat(t)
end

local chunk, err = loadScript(script)
if not chunk then
  stdout:write("L can't load " .. script .. ": " .. tostring(err) .. "\nE 1 - 0 0\n")
  stdout:flush()
  return
end
local tool = chunk()
local kv_sent = false

while true do
  local line = stdin:read("l")
  if not line then break end
  local what, t, rx = string.match(line, "^(%u) (%d+) (%S+)$")
  if not what then break end
  ticks = tonumber(t)
  ring_push(unhex(rx))
  local ret = 0
  local ok, e = pcall(function()
    if what == "I" then
      if tool.init then tool.init() end
    else
      ret = tool.run(0) or 0
    end
  end)
  if not ok then
    loglines[#loglines + 1] = "script error: " .. tostring(e)
    ret = 1
  end
  local B = LBENCH or { log = {} }
  for i = 1, #B.log do loglines[#loglines + 1] = B.log[i] end
  if LBENCH then LBENCH.log = {} end
  for i = 1, #loglines do stdout:write("L ", loglines[i], "\n") end
  loglines = {}
  if B.done and not kv_sent then
    kv_sent = true
    for k, v in pairs(B.kv or {}) do stdout:write("K ", k, " ", tostring(v), "\n") end
  end
  local out = table.concat(written)
  written = {}
  stdout:write(fmt("E %d %s %d %d\n", ret, #out > 0 and hex(out) or "-", B.progress or 0, overruns))
  stdout:flush()
end
