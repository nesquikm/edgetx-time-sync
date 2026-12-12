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
-- lbaselib.c in the v2.12.6 tree). io is left out on purpose: it exists
-- on the radio, but the tool must not need it.
local BASE = { "assert", "collectgarbage", "error", "getmetatable", "ipairs", "next", "pairs",
  "pcall", "print", "rawequal", "rawlen", "rawget", "rawset", "select", "setmetatable",
  "tonumber", "tostring", "type", "xpcall" }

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
    __index = function(_, k) error("global '" .. tostring(k) .. "' does not exist in EdgeTX 2.12.6 (or the mock)", 2) end,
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

-- TSYNC_UPDATE / TSYNC_MAIN override update.lua's / main.lua's path (mutation testing a copy).
C.update_path = os.getenv("TSYNC_UPDATE") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/update.lua")
C.main_path = os.getenv("TSYNC_MAIN") or (C.root .. "/radio/SCRIPTS/TOOLS/TimeSync/main.lua")

function C.load_update()
  local env = C.sandbox()
  return C.loadfile_in(C.update_path, env)()
end

-- EdgeTX has no string metatable (LUA_ENABLE_STRLIB_MT is never defined): s:sub() must fail.
-- Called by each test file after it has read its input files.
function C.drop_string_metatable()
  debug.setmetatable("", nil)
  assert(not pcall(function() return ("x"):sub(1) end), "string metatable still present")
end

-- A 32-bit integer build is required: EdgeTX uses LUA_32BITS.
assert(math.maxinteger == 2147483647, "needs a LUA_32BITS Lua build")

return C
