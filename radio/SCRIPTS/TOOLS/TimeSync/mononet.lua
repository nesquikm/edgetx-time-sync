-- TimeSync monochrome tool, pages Networks and Setup portal (loaded by mono.lua, which passes T).
-- No adding: a monochrome radio has no text entry (add networks in the setup portal).
local T = ...
local wrap = T.wrap

local function hex(f) -- "-" or uppercase hex -> text (printable ASCII, '?' else)
  if f == "-" then return "" end
  return (string.gsub(f, "%x%x", function(h)
    local v = tonumber(h, 16)
    return (v < 32 or v > 126) and "?" or string.char(v)
  end))
end

-- Networks: the list (NET 0, 1, ... until complete); ENTER on a portal entry (not secrets.h)
-- opens it: Up, Down, Forget (confirmed), Back.
local ACTIONS = { "Up", "Down", "Forget", "Back" }
local nets = { pick = true }

function nets.open()
  local P = T.P
  P.loading, P.list, P.e, P.confirm = {}, nil, nil, nil
end

function nets.lines(o)
  local P = T.P
  local e = P.e
  if e then
    o[1] = string.sub(e.ssid, 1, T.COLS)
    if P.confirm then wrap(o, "Forget it? ENTER: yes, EXIT: no") return end
    for _, a in ipairs(ACTIONS) do o[#o + 1] = a end
  else
    o[1] = "Add: setup portal"
    if not P.list then wrap(o, P.msg or "Reading the list...") return end
    if #P.list == 0 then wrap(o, "No network saved.") end
    for i, n in ipairs(P.list) do
      o[#o + 1] = string.sub(i .. (n.src == "S" and "*" or " ") .. n.ssid, 1, T.COLS)
    end
    wrap(o, "* = secrets.h (fixed)")
  end
  if P.msg then wrap(o, P.msg) end
end

function nets.step()
  local P = T.P
  if not T.idle() or not P.loading then return end
  local i = #P.loading
  T.request("NET", tostring(i), function(res)
    local n = res.ok and T.int(res.f[2])
    if res.err == "RANGE" or (n and n <= i) then
      P.list, P.loading = P.loading, nil
    elseif n then
      P.loading[i + 1] = { src = res.f[3], slot = res.f[4], raw = res.f[7], ssid = hex(res.f[7]) }
      if n == i + 1 then P.list, P.loading = P.loading, nil end
    else
      P.loading, P.msg = nil, T.err(res.ok and { err = "BADREPLY" } or res)
    end
  end)
end

function nets.enter()
  local P = T.P
  if not T.idle() then return end
  local e = P.e
  if not e then
    e = P.list and P.list[P.sel - 1]
    if e and e.src == "P" then P.e, P.sel, P.top, P.msg = e, 2, 1, nil end
    return
  end
  local a = P.confirm and "Forget" or ACTIONS[P.sel - 1]
  if a == "Back" then nets.open() return end
  if a == "Forget" and not P.confirm then P.confirm = true return end
  if not a then return end
  P.confirm = nil
  T.request(string.upper(a), e.slot .. " " .. e.raw, function(res)
    if res.ok then nets.open() P.sel = 1 else P.msg = T.err(res) end
  end)
end

function nets.back() -- EXIT: out of the confirmation, then out of the entry; true = handled
  local P = T.P
  if P.confirm then P.confirm = nil return true end
  if P.e then nets.open() return true end
end

local portal = {}

function portal.lines(o)
  local P = T.P
  if P.msg then wrap(o, P.msg) return end
  wrap(o, "Opens the ESP32's Wi-Fi TimeSync-Setup (TX16S-TimeSync on v0.1.0) for about 5 min: add networks " ..
    "there with a phone.")
  wrap(o, "ENTER: open it, EXIT: back")
end

function portal.enter()
  local P = T.P
  if P.msg then return end
  if T.request("PORTAL", "OPEN", function(res)
    P.msg = res.ok and "Portal open: join TimeSync-Setup (TX16S-TimeSync on v0.1.0) with a phone. The ESP32 " ..
      "restarts when it closes." or
      T.err(res)
  end) then P.msg = "Opening..." end
end

return { nets = nets, portal = portal }
