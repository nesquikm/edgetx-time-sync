-- TimeSync monochrome tool, page Late retry (loaded by mono.lua, which passes T): RETRY reads the
-- settings, RETRYSET saves them. No text entry: ENTER on a value takes the next choice.
local T = ...
local wrap, int = T.wrap, T.int

local MIN = { 5, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240 }
local CAP = { 30, 45, 60, 75, 90, 105, 120, 135, 150 }

local ERR = { UNKNOWN = "This ESP32 firmware has no late retry: update it over USB.",
  BUSY = "The ESP32 is busy with a firmware update: try again in a minute.",
  WAIT = "The ESP32 is still writing to flash: try again.",
  STORE = "Writing to the ESP32's flash failed: nothing changed.",
  UNAVAIL = "The ESP32's saved settings can't be read, so the late retry can't be changed: restart the ESP32, try again.",
  RANGE = "The ESP32 refused these values." }

local function err(res) return ERR[res.err] or T.err(res) end

-- The next choice after v, the first after the last (v may lie between two: set in the setup portal)
local function after(list, v)
  for _, c in ipairs(list) do if c > v then return c end end
  return list[1]
end

-- P.v: the values shown (nil: not read yet, or P.msg says why not); P.ask: RETRY is due
local late = { pick = true }

function late.open()
  local P = T.P
  P.v, P.msg, P.ask, P.sel, P.top = nil, nil, true, 1, 1
end

-- The reply of RETRY and RETRYSET: true if its values are usable
local function take(P, res)
  local on, min, cap = res.f[1], int(res.f[2]), int(res.f[3])
  if (on ~= "0" and on ~= "1") or not min or min < 5 or min > 240 or not cap or cap < 30 or cap > 150 then return end
  P.v = { on = on == "1", min = min, cap = cap }
  return true
end

function late.lines(o)
  local P = T.P
  local v = P.v
  if v then
    o[1] = "Late retry: " .. (v.on and "ON" or "OFF")
    o[2] = "Every: " .. v.min .. " min"
    o[3] = "Hard cap: " .. v.cap .. " s"
    o[4] = v.new and "Save (changed)" or "Save"
  end
  if T.quiet() then wrap(o, "No reply yet: busy? (a sync starting)") end
  if P.msg then wrap(o, P.msg) elseif not v then wrap(o, "Asking the ESP32...") end
  if not v then
    if P.msg then wrap(o, "ENTER: ask again") end
    return
  end
  wrap(o, "ENTER: change a line, or save.")
  wrap(o, "If the sync after power-up gave up: tries again until it has the time, Wi-Fi off at the hard cap " ..
    "(a scan can add ~10 s).")
  wrap(o, "Can switch Wi-Fi on in flight: a small telemetry loss is possible. Off by default.")
end

function late.step()
  local P = T.P
  if P.ask and T.request("RETRY", nil, function(res)
    if not (res.ok and take(P, res)) then P.msg = err(res.ok and { err = "BADREPLY" } or res) end
  end) then P.ask = nil end
end

function late.enter()
  local P = T.P
  local v = P.v
  if not T.idle() then return end
  if not v then late.open() return end
  if P.sel > 4 then return end
  if P.sel < 4 then
    if P.sel == 1 then v.on = not v.on
    elseif P.sel == 2 then v.min = after(MIN, v.min)
    else v.cap = after(CAP, v.cap) end
    v.new, P.msg = true, nil
    return
  end
  P.msg = "Saving..."
  T.request("RETRYSET", (v.on and "1 " or "0 ") .. v.min .. " " .. v.cap, function(res)
    if res.ok and take(P, res) then P.msg = "Saved." return end
    P.msg = err(res.ok and { err = "BADREPLY" } or res)
    -- no usable reply: it may be saved or not; ENTER reads what the ESP32 has
    if res.ok or res.err == "TIMEOUT" or res.err == "GARBLED" or res.err == "BADREPLY" then
      P.v, P.sel, P.top, P.msg = nil, 1, 1, P.msg .. " It may be saved or not."
    end
  end)
end

return { late = late }
