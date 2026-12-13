-- Bench driver for the colour tool's firmware update (docs/bench-test.md (f)): the radio's own
-- link.lua and update.lua, loaded and driven the way color.lua drives them, minus the screens.
-- It runs as a standalone script (return {init, run}) in two hosts:
--   * EdgeTX's own Lua (test/edgetx/bridge_serial.cpp, gtests-radio): a state made like
--     standalone_lua.cpp's, the real serialRead/serialWrite/getTime/io/fstat/dir/loadScript;
--   * a host Lua 5.3 (LUA_32BITS) under test/hw/edgetx_shim.lua (tools/lua_bench.py).
-- Both talk to a real ESP32 (or test/hw/esp32_emu.cpp) through a serial device.
--
-- What it does, as color.lua does it: init drains the port (serialRead(256) x 8), makes a client
-- (link.new_client with serialRead()/serialWrite/getTime, whole replies: RXWIN 0 first) and sends HELLO; then UINFO, the file list
-- of update.FOLDER with update.list(the_fs(), info), the transfer (client.cancel_all(),
-- update.new_transfer{..., id = client.id}, then t.step() once per run()), and after it the client
-- takes the line back with the transfer's next id and asks HELLO and UINFO again.
-- The knobs come from /SCRIPTS/TOOLS/TimeSync/lbench_cfg.lua (a table):
--   mode       "update" (default) or "info" (HELLO + UINFO only)
--   file       the file in update.FOLDER to install
--   cancel_at  percent: press Cancel once that much is confirmed
--   exit_at_apply  leave the tool the moment UAPPLY is answered (nothing confirms the new firmware)
--   force      start the transfer even if the tool's own head check refuses the file (to provoke the
--              ESP32's ER IMAGE): not something the real tool can do
--   followup_s how long HELLO is retried after the transfer (default 40)
-- What it found goes to the global LBENCH: log (lines, drained by the host), kv (results), done.
-- kv's times (ms from init): t_start_ms (the transfer made, UBEGIN next), t_data_start_ms (UBEGIN
-- answered: the data phase starts), t_data_end_ms, t_end_ms; line_bytes = bytes sent on the wire
-- (UDATA lines and the rest), not bytes written to flash; notes = how often the tool's note changed
-- (each logged: the first BUSY retry, a UBEGIN without reply; a run of identical retries is one change);
-- ubegins = UBEGIN lines sent (1 if the first was answered; each BUSY retry and no-reply re-send adds one).

local LINK_PATH = "/SCRIPTS/TOOLS/TimeSync/link.lua"
local UPDATE_PATH = "/SCRIPTS/TOOLS/TimeSync/update.lua"
local CFG_PATH = "/SCRIPTS/TOOLS/TimeSync/lbench_cfg.lua"

LBENCH = { log = {}, kv = {}, done = false, progress = 0 }
local B, kv = LBENCH, LBENCH.kv

local link, upd, client, cfg
local t0, state, x, deadline, hello_t, pct_logged = 0, "init", nil, 0, 0, -1

local function log(s)
  B.log[#B.log + 1] = string.format("%7d ms  %s", (getTime() - t0) * 10, s)
end

local function finish(why)
  if why then kv.end_reason = why end
  kv.elapsed_ms = tostring((getTime() - t0) * 10)
  B.done = true
  state = "end"
  log("done: " .. tostring(why))
end

local function the_fs()
  return { open = io.open, read = io.read, seek = io.seek, close = io.close, fstat = fstat, dir = dir }
end

local function info_kv(prefix, res)
  for _, k in ipairs({ "fw", "board", "variant", "max", "boot", "sess" }) do kv[prefix .. k] = res[k] end
end

local function req(cmd, cb)
  local ok, why = client.request(cmd, {}, cb)
  if not ok then finish("can't send " .. cmd .. ": " .. tostring(why)) end
end

-- After the transfer, or in mode "info": HELLO (re-tried until followup_s), then UINFO.
local function followup(prefix)
  state = "followup"
  deadline = getTime() + (cfg.followup_s or 40) * 100
  local function on_uinfo(res)
    if res.ok == "1" then
      info_kv(prefix, res)
      log("UINFO: fw " .. res.fw .. " boot " .. res.boot .. " sess " .. res.sess)
      finish("followup")
    else
      log("UINFO: " .. tostring(res.err))
      finish("followup UINFO " .. tostring(res.err))
    end
  end
  local function on_hello(res)
    if res.ok == "1" then
      kv[prefix .. "hello_fw"] = res.fw
      log("HELLO: fw " .. res.fw .. " board " .. res.board)
      req("UINFO", on_uinfo)
    elseif getTime() < deadline then
      log("HELLO: " .. tostring(res.err) .. ", again")
      hello_t = getTime() + 100
      state = "followup_wait"
    else
      finish("followup HELLO " .. tostring(res.err))
    end
  end
  B.followup_hello = function() req("HELLO", on_hello) end
  B.followup_hello()
end

local function start_transfer(v, info)
  log(string.format("transfer: %s, %d bytes, %s -> %s (about %d min)", v.name, v.size, info.fw,
    tostring(v.version), upd.minutes(v.size)))
  client.cancel_all() -- nothing else may use the line now (nothing is in flight here anyway)
  x = upd.new_transfer({
    link = link, fs = the_fs(), file = v, old = info.fw, id = client.id,
    port = { read = function() return serialRead() end, time = getTime, write = function(s)
      -- every UBEGIN sent (the first, each ER BUSY retry, each one re-sent after no reply): the note
      -- below changes once for a run of identical retries, so it can't count them
      if string.find(s, "^TS%d+ %x%x%x%x UBEGIN ") then kv.ubegins = tostring((tonumber(kv.ubegins) or 0) + 1) end
      serialWrite(s)
    end },
  })
  kv.t_start_ms = tostring((getTime() - t0) * 10)
  state = "xfer"
end

local function on_list(info)
  local files, found = upd.list(the_fs(), info)
  if not files then finish("no folder " .. upd.FOLDER) return end
  log(string.format("%d file(s) in %s", found, upd.FOLDER))
  local pick
  for _, v in ipairs(files) do
    log(string.format("  %s: %s", v.name, v.ok and ("ok " .. v.version) or ("refused: " .. tostring(v.why))))
    if v.name == cfg.file then pick = v end
  end
  if not pick then finish("file not listed: " .. tostring(cfg.file)) return end
  if not pick.ok then
    kv.tool_refused = tostring(pick.why)
    if not cfg.force then
      kv.result_kind = "refused"
      kv.result_text = pick.why
      followup("after_")
      return
    end
    -- force: what the ESP32 says about a file the tool would not send. The verdict lacks a version
    -- only when the head itself is bad; the transfer reads path/size/hash only.
    log("force: sending it anyway")
    pick.version = pick.version or "?"
  end
  start_transfer(pick, info)
end

local function init()
  t0 = getTime()
  local c = loadScript(CFG_PATH)
  cfg = c and c() or {}
  local chunk, err = loadScript(LINK_PATH)
  if not chunk then finish("can't load link.lua: " .. tostring(err)) return end
  link = chunk()
  chunk, err = loadScript(UPDATE_PATH)
  if not chunk then finish("can't load update.lua: " .. tostring(err)) return end
  upd = chunk()
  for _ = 1, 8 do
    local s = serialRead(256)
    if s == nil or s == "" then break end
  end
  client = link.new_client({
    read = function() return serialRead() end,
    write = function(s) serialWrite(s) end,
    time = getTime,
    whole = true, -- as color.lua: RXWIN 0 before the first request
  })
  log("mode " .. tostring(cfg.mode or "update") .. ", file " .. tostring(cfg.file))
  if cfg.mode == "info" then followup("after_") return end
  state = "hello"
  local tries = 0
  local function on_uinfo(res)
    if res.ok ~= "1" then finish("UINFO " .. tostring(res.err)) return end
    info_kv("before_", res)
    log("UINFO: fw " .. res.fw .. " board " .. res.board .. " variant " .. res.variant .. " max " .. res.max ..
      " boot " .. res.boot .. " sess " .. res.sess)
    on_list(res)
  end
  local function on_hello(res)
    if res.ok == "1" then
      log("HELLO: proto " .. res.proto .. " fw " .. res.fw .. " board " .. res.board)
      state = "uinfo"
      req("UINFO", on_uinfo)
      return
    end
    tries = tries + 1
    log("HELLO: " .. tostring(res.err))
    if tries >= 5 then finish("no answer to HELLO") return end
    req("HELLO", on_hello)
  end
  req("HELLO", on_hello)
end

local function run()
  if state == "end" then return 1 end
  local now = getTime()
  if state == "xfer" then
    x.step()
    local done, total = x.progress(now)
    B.progress = total > 0 and done * 100 // total or 0
    if B.progress // 10 > pct_logged // 10 and x.phase == "data" then
      pct_logged = B.progress
      local _, _, rate, eta = x.progress(now)
      log(string.format("%3d%%  %d/%d bytes  %s B/s  eta %s s  restarts %d  max fifo %d", B.progress, done, total,
        tostring(rate), tostring(eta), x.stats.restarts, x.stats.max_fifo))
    end
    if cfg.cancel_at and B.progress >= cfg.cancel_at and x.phase == "data" and not B.cancelled then
      B.cancelled = true
      log("Cancel pressed at " .. B.progress .. "%: " .. tostring(x.cancel()))
    end
    if cfg.exit_at_apply and x.phase == "reboot" then
      kv.result_kind, kv.result_text = "exited", "left the tool right after UAPPLY's answer"
      log("UAPPLY answered: leaving the tool now (nothing confirms the new firmware)")
      finish("exit_at_apply")
      return 1
    end
    if x.phase ~= B.phase then
      if B.phase == "data" then kv.t_data_end_ms = tostring((now - t0) * 10) end
      -- the data phase starts when UBEGIN is answered: the begin phase's wait (BUSY, a silence) is not
      -- transfer time (the throughput counts from here)
      if x.phase == "data" and not kv.t_data_start_ms then kv.t_data_start_ms = tostring((now - t0) * 10) end
      log("phase " .. x.phase .. (x.note and (" (" .. x.note .. ")") or ""))
      B.phase, B.note = x.phase, x.note
    end
    if x.note ~= B.note then -- e.g. the first ER BUSY to UBEGIN, a UBEGIN without reply (kv.ubegins counts each)
      B.note = x.note
      log("note: " .. tostring(x.note))
      kv.notes = tostring((tonumber(kv.notes) or 0) + 1)
    end
    if not x.busy() then
      client.id = x.next_id() -- the line is the client's again, with the ids where the transfer left them
      local r = x.result or {}
      kv.result_kind, kv.result_text = tostring(r.kind), tostring(r.text)
      -- line_bytes: what went out on the wire (UDATA lines and the rest), not what was written to flash
      kv.lines, kv.restarts, kv.max_fifo, kv.line_bytes = tostring(x.stats.lines), tostring(x.stats.restarts),
        tostring(x.stats.max_fifo), tostring(x.stats.bytes)
      kv.t_end_ms = tostring((now - t0) * 10)
      log("result: " .. kv.result_kind .. ": " .. kv.result_text)
      followup("after_")
    end
    return 0
  end
  client.poll(now)
  if state == "followup_wait" and now >= hello_t then
    state = "followup"
    B.followup_hello()
  end
  return state == "end" and 1 or 0
end

return { init = init, run = run }
