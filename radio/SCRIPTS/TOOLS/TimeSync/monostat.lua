-- TimeSync monochrome tool, pages Status and Sync now (loaded by mono.lua, which passes T).
local T = ...
local wrap, int = T.wrap, T.int

local function hex(f) -- "-" or uppercase hex -> text (printable ASCII, '?' else)
  if f == "-" then return "" end
  return (string.gsub(f, "%x%x", function(h)
    local v = tonumber(h, 16)
    return (v < 32 or v > 126) and "?" or string.char(v)
  end))
end

local STATE = { IDLE = "a sync is due", CONNECT = "joining Wi-Fi", NTP = "waiting for NTP", DONE = "done",
  GAVEUP = "gave up (no sync)", NONETS = "no network saved" }

local function ago(d)
  if d < 120 then return d .. " s ago" end
  if d < 7200 then return d // 60 .. " min ago" end
  if d < 172800 then return d // 3600 .. " h ago" end
  return d // 86400 .. " days ago"
end

local status = {}

function status.lines(o)
  local P = T.P
  local h, s = P.hello, P.st
  if T.oldfw() then wrap(o, "Update the ESP32 firmware: it can't send short replies (RXWIN).") end
  if T.quiet() then wrap(o, "No reply yet: busy? (a sync starting)") end
  if not s then wrap(o, P.msg or "Asking the ESP32...") return end
  if h then wrap(o, "Firmware " .. h[2] .. " " .. h[3]) end
  local u, last = int(s[2]) or 0, int(s[3]) or 0
  wrap(o, s[1] == "1" and "Synced" or "Not synced yet")
  if u > 0 then o[#o + 1] = string.format("UTC %02d:%02d:%02d", u % 86400 // 3600, u % 3600 // 60, u % 60) end
  if last > 0 and u >= last then wrap(o, "Last sync " .. ago(u - last)) end
  wrap(o, "Sync: " .. (STATE[s[4]] or s[4]))
  if P.late and s[4] == "GAVEUP" and s[1] == "0" then wrap(o, "Late retry every " .. P.late .. " min") end
  if s[9] ~= "-" then
    wrap(o, "Network " .. hex(s[9]) .. " " .. s[8] .. " dBm" .. (s[7] == "S" and " (secrets.h)" or ""))
  end
  if s[10] ~= "-" then wrap(o, "NTP " .. s[10]) end
  wrap(o, "Wi-Fi " .. string.lower(s[5]))
  if P.msg then wrap(o, P.msg) end
end

-- HELLO once, then STATUS about every 2 s; once it gave up without a sync: RETRY, until answered (is a late retry on?)
function status.step(now)
  local P = T.P
  if not T.idle() or now < P.t then return end
  P.t = now + 200
  if not P.hello then
    T.request("HELLO", nil, function(res) if res.ok then P.hello, P.t = res.f, 0 else P.msg = T.err(res) end end)
  elseif P.st and P.st[4] == "GAVEUP" and P.st[1] == "0" and P.late == nil and not P.later then
    P.t = 0
    T.request("RETRY", nil, function(res)
      if res.ok then P.late = res.f[1] == "1" and res.f[2] or false
      elseif res.err == "UNKNOWN" then P.late = false -- an older firmware
      else P.later, P.t = true, getTime() + 200 end -- not answered: STATUS first, then ask again
    end)
  else
    P.later = nil
    T.request("STATUS", nil, function(res)
      if res.ok then P.st, P.msg = res.f, nil else P.msg = T.err(res) end
    end)
  end
end

-- Sync now: SYNC, then STATUS every second. The ESP32 is silent while the attempt starts (~3-8 s,
-- at most ~11 s): mono.lua waits through it (no SYNC re-sent; TIMEOUT only after 15 s of silence).
local sync = {}

function sync.lines(o)
  local P = T.P
  wrap(o, P.msg or (P.started and "Syncing: 10 s to 3 min." or "Starting a sync..."))
  if P.state then wrap(o, "Sync: " .. (STATE[P.state] or P.state)) end
  if T.quiet() and not P.done then wrap(o, "The ESP32 doesn't answer while it scans: waiting.") end
end

function sync.step(now)
  local P = T.P
  if P.done or not T.idle() or now < P.t then return end
  P.t = now + 100
  if not P.started then
    T.request("SYNC", nil, function(res)
      if res.ok then P.started, P.since = true, getTime()
      else P.done, P.msg = true, T.err(res) end
    end)
    return
  end
  T.request("STATUS", nil, function(res)
    local t = getTime()
    if not res.ok then -- TIMEOUT: 15 s without any reply
      P.done, P.msg = true, res.err == "TIMEOUT" and "The ESP32 stopped answering." or T.err(res)
      return
    end
    local st = res.f[4]
    P.state = st
    if st == "IDLE" or st == "CONNECT" or st == "NTP" then P.seen = true end
    if (P.seen or t - P.since > 1000) and (st == "DONE" or st == "GAVEUP" or st == "NONETS") then
      P.done = true
      P.msg = st == "DONE" and res.f[1] == "1" and "Synced." or
        "Sync failed: is a saved network in range? Check its password in the setup portal."
    elseif t - P.since > 19000 then
      P.done, P.msg = true, "No result after 3 minutes."
    end
  end)
end

return { status = status, sync = sync }
