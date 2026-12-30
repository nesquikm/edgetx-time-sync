-- TimeSync colour tool: manage the ESP32 time-sync board over the Lua link (docs/lua-link.md §6).
-- SD card: /SCRIPTS/TOOLS/TimeSync/main.lua (the launcher: it loads this file where the lvgl module
-- exists, mono.lua otherwise) + color.lua + link.lua + update.lua + selftest.lua. EdgeTX 2.12.6+,
-- any colour screen (800x480, 480x272, 480x320, 320x480, 320x240).
-- Set the AUX port the ESP32 is wired to = LUA in SYS -> Hardware first. One connector on the GPS
-- port route: that port is GPS, so switch it to LUA for the tool and back to GPS afterwards; on the
-- LUA-only route it stays LUA (the background script /SCRIPTS/FUNCTIONS/tsync.lua sets the clock);
-- with two connectors the link's port is LUA and the NMEA one GPS. Which port has which role is read
-- from the radio's settings, never assumed.
--
-- EdgeTX 2.12.6 facts this file relies on (file:line in the v2.12.6 tree):
--  * The lvgl module exists on colour radios only (lua/CMakeLists.txt:45-49 compiles
--    api_colorlcd_lvgl.cpp for colorlcd, api_stdlcd.cpp otherwise): main.lua picks this file only
--    when the global is there, so a B&W radio never compiles it (it would need about 200 KB).
--  * Layout: LCD_W/LCD_H are globals on every radio (lua/api_general.cpp:3409-3410), lvgl.page is
--    always the full screen (lua_lvgl_widget.cpp:2698-2701), and only FLOW_ROW/FLOW_COLUMN are
--    exported (api_colorlcd_lvgl.cpp:1362-1363: no wrap flow). So rows are packed here (pack/rows):
--    a row that would exceed the width W goes on into another FLOW_ROW box. A box with flexFlow
--    pads its content by PAD_OUTLINE on each side (lua_lvgl_widget.cpp:1542-1557), flexPad goes
--    between children; the PAD_* values scale with the screen (libui/etx_lv_theme.h:58-91).
--    Widths are the 800x480 ones; narrower screens (W < 600) stack label/field pairs and wrap.
--  * The tool table is read for init, run and useLvgl only (gui/colorlcd/standalone_lua.cpp:91-106).
--  * run() must return 0: only then are function-valued widget params re-evaluated
--    (standalone_lua.cpp:277-309). A non-zero number closes the tool; we return 1 only when the
--    user leaves the Status page with RTN / the back button.
--  * lvgl.clear()/build are never called from widget callbacks or param functions; callbacks set
--    S.dirty / S.screen and run() rebuilds (lua_lvgl_widget.cpp:854-877).
--  * An open modal (lvgl.confirm/menu) pauses run(): the ModalWindow constructor sets OPAQUE and
--    pushes a layer (libui/modal_window.cpp:49-55), and only the topmost opaque layer
--    (Layer::getFirstOpaque, libui/layer.cpp:82-90) gets checkEvents (libui/mainwindow.cpp:54-70). The client only
--    measures time in poll(), so a reply that arrived meanwhile is read before any timeout.
--  * The text keyboard is NOT modal (keyboard_base.cpp: no layer of its own): run() and the param
--    functions go on while it is open, and a rebuild then would delete the textEdit under it.
--    So the add page makes its fields inactive while ADD is in flight (its reply rebuilds), and
--    the Networks page re-reads its list without rebuilding until the new list is complete.
--  * serialRead() without argument returns up to and including the first '\n' or '\r', possibly a
--    partial line, "" when nothing waits (lua/api_general.cpp:2429-2476); serialRead(n) returns up
--    to n bytes. serialWrite(s) returns nothing (api_general.cpp:2411-2428).
--  * serialSetPower is never called: the ESP32 is assumed powered from the port it is on (the GPS
--    port with two connectors), which the user switches on. serialGetPower(<that port's number>) (api_general.cpp:2487-2505; nothing for a
--    port without a power switch) is only read for the What-to-check list, guarded: it exists only
--    where some AUX port has a switchable 5 V, and never in the simulator (api_general.cpp:3241-3244).
--  * The Test page (selftest.lua) reads the radio clock with getRtcTime() (RTCLOCK is defined on
--    the TX16S MK3; api_general.cpp:259-275, 3180-3182), guarded, else with getDateTime()
--    (api_general.cpp:250). Both are LOCAL time: g_rtcTime holds UTC + the Time zone (rtc.cpp
--    rtcAdjust), and no Lua API gives the Time zone. So it reads the saved settings, /RADIO/radio.yml (sdcard.h:71), with
--    io.open/read/close: top-level timezone/timezoneMinutes (offset = h*3600 + m*15*60,
--    strhelpers.cpp:1335), adjustRTC, and the serialPort block (yaml_datastructs_tx16smk3.cpp:367,
--    391, 392, 437; yaml_datastructs_funcs.cpp:2571-2626). EdgeTX corrects its clock from the GPS
--    at most once a minute and only beyond 20 s (rtc.cpp:450-495): the Test watches for that.
--    getTxGPS() is not used: this firmware's GGA always says fix 0, and EdgeTX takes fix and
--    satellites from GGA only (gps_nmea.cpp:255-257), so it reads the same with or without a GPS.
--    It only tells whether the radio has GPS mode at all: it returns nil without INTERNAL_GPS
--    (api_general.cpp:1464-1483). There a LUA port with no GPS port may be a one-connector GPS
--    route user who switched the port to LUA for the tool (the TX16S MK3's recommended install), so
--    the Test page leads with that route and shows what only the LUA-only route needs in grey.
--  * lvgl.textEdit has no password mode and in 2.12.6 the keyboard's Enter key does nothing
--    (gui/colorlcd/libui/keyboard_base.cpp:68,106): the screens say so. Its `set` runs only when
--    editing ends with a changed text, and gets it with trailing spaces trimmed
--    (libui/textedit.cpp:82-107). The LVGL 8.3 text keyboard has no ^ ` | ~ keys
--    (lv_keyboard.c default maps). lvgl.set(te,{value=..}) does not
--    refresh a textEdit (lua_lvgl_widget.h:811-833), so values are functions.
--  * Lua 5.3 with LUA_32BITS: integer maths only ('//', '%'); no string metatable (string.sub(s),
--    never s:sub()); no os/utf8/coroutine/debug.
--  * Firmware update (docs/lua-link.md §7, update.lua): io.open/read/seek/close, fstat and dir are
--    handed to update.lua (lua/api_filesystem.cpp: dir() returns nothing for a missing folder), and
--    io.open/read/close to selftest.lua for radio.yml. io.read(f, n) always gets its n.
--    While a transfer runs it owns the serial port: nothing else is sent, and its page asks
--    inline (no modal: a modal would pause run() and the transfer) before cancelling.
--
-- EdgeTX 3.0 notes (from v3.0.0-rc1; the script runs unchanged there):
--  * lvgl.textEdit gains placeholder= and an enter= callback, and the keyboard's Enter key works;
--    the "close the keyboard with its check-mark key" hint could then mention Enter.
--  * serialGetLuaPort() is added (port number 0 AUX1 / 1 AUX2 / 2 USB-VCP and name of the LUA
--    port, nil if none). Not in 2.12.6: the What-to-check list calls it only `if serialGetLuaPort`
--    and otherwise finds the LUA port in radio.yml.
--  * Serial internals (512-byte AUX RX ring, 256-byte serialRead) are unchanged.

local LINK_PATH = "/SCRIPTS/TOOLS/TimeSync/link.lua"
local UPDATE_PATH = "/SCRIPTS/TOOLS/TimeSync/update.lua"
local SELFTEST_PATH = "/SCRIPTS/TOOLS/TimeSync/selftest.lua"
local HOWTO_EVERY = 200 -- ticks between HELLOs on the What-to-check page
local W, IW, NARROW, BAR -- layout, from LCD_W (set_layout): page content width, a box's inner one
local STATUS_EVERY = 200 -- ticks (10 ms): poll STATUS about every 2 s while shown
local SCAN_POLL = 50 -- ticks between SCANR 0 while the scan runs
local SCAN_GIVEUP = 1500 -- ticks from SCAN's OK: the firmware ends a link scan after 12 s
-- No reply at all for this long = "No answer from the ESP32" (spec §5, When the ESP32 can't
-- answer): a sync attempt's start keeps the ESP32 silent for ~3-8 s, at most ~11 s, after SYNC,
-- after a network is added to an empty list, at power-up, 30 s after a failed attempt and at a late retry.
local SILENCE = 1500

local link, client, fatal
local ensure_ports -- reads the ports' roles once the ESP32 fails to answer (below the Test page)
local upd, upd_err -- update.lua, loaded when the Update page is first opened
local stm, st_err -- selftest.lua, loaded when the Test or What-to-check page is first opened

-- UI and protocol state. Passwords are NOT kept in here: see pw / ppw1 / ppw2 below.
local S = {
  screen = "status", shown = nil, dirty = true, quit = false,
  msg = "", hello = nil, status = nil, status_t = 0, noanswer = false, last_poll = nil,
  quiet = false, grace = nil, -- quiet: the last request went unanswered, < 15 s of silence so far;
  -- grace: until this tick a silence is a sync attempt starting (after SYNC, or a list change that opens a window)
  portal_open = false,
  nets = nil, nets_n = 0, nets_loading = false, nets_restarts = 0, loading = nil, loading_n = 0,
  scan = nil, add = nil, gen = 0, saving = false,
  upd = nil, xfer = nil, ask_cancel = false,
  late = nil, retry = nil, -- the Late retry page; RETRY's last answer (false: that firmware has none)
  test = nil, garbled = false, howto_shown = false, howto = nil, howto_found = nil, howto_last = nil,
}
-- Secrets being typed: locals, set by the textEdit callbacks, cleared right after sending or
-- when the screen is left. Never shown in a label (only their length is).
local pw, ppw1, ppw2

-- ---------------------------------------------------------------------------------------------
-- Layout: every width derives from LCD_W, rows are packed to fit (see the header).

local TOGGLE_ROOM = 80 -- room for a toggle: TOGGLE_W is 52 scaled (libui/toggleswitch.h:51), 72 at 800 wide

local function set_layout()
  W = LCD_W - 40 -- 760 on the 800-wide screen, as before
  IW = W - 2 * lvgl.PAD_OUTLINE -- inside a box of width W with a flexFlow
  NARROW = W < 600
  BAR = math.min(600, W - 4) -- the progress bar's length
end

-- Greedy packing, pure: widths -> rows of their indexes, each row's widths plus pad between them
-- at most room. A width over room counts as room (rows() clamps the widget to it).
local function pack(widths, room, pad)
  local out, row, used = {}, nil, 0
  for i, w in ipairs(widths) do
    if w > room then w = room end
    if row and used + pad + w <= room then
      row[#row + 1] = i
      used = used + pad + w
    else
      row = { i }
      out[#out + 1] = row
      used = w
    end
  end
  return out
end

-- Widgets { kind, params [, width when params has no w] } into as many FLOW_ROW boxes of width
-- o.w (W) as they need, in parent. o.pad: flexPad (PAD_MEDIUM); o.visible: for every box.
local function rows(parent, items, o)
  o = o or {}
  local w = o.w or W
  local pad = o.pad or lvgl.PAD_MEDIUM
  local room = w - 2 * lvgl.PAD_OUTLINE
  local widths = {}
  for i, it in ipairs(items) do
    local p = it[2]
    if p.w and p.w > room then p.w = room end
    widths[i] = p.w or it[3] or 0
  end
  for _, r in ipairs(pack(widths, room, pad)) do
    local box = parent:box({ flexFlow = lvgl.FLOW_ROW, w = w, flexPad = pad, visible = o.visible })
    for _, i in ipairs(r) do box[items[i][1]](box, items[i][2]) end
  end
end

-- A label and its textEdit te: side by side (240 + 400) when wide, stacked at full width when
-- narrow. o.w: the width available (W); o.visible.
local function field(parent, text, te, o)
  o = o or {}
  local w = o.w or W
  if NARROW then
    local col = parent:box({ flexFlow = lvgl.FLOW_COLUMN, w = w, visible = o.visible })
    local inner = w - 2 * lvgl.PAD_OUTLINE
    col:label({ text = text, w = inner })
    te.w = inner
    col:textEdit(te)
  else
    te.w = 400
    rows(parent, { { "label", { text = text, w = 240 } }, { "textEdit", te } }, o)
  end
end

-- The ports' roles, once the radio's settings were read (by selftest.lua: on the Test or
-- What-to-check page, or when a request first goes unanswered): S.ports = { gps = "AUX1" | "AUX2" | nil, lua = "AUX1" | "AUX2" | nil }.
-- port_text("lua") -> "AUX2", or "the LUA port" while unknown.
local function port_text(role)
  local p = S.ports
  return (p and p[role]) or ("the " .. string.upper(role) .. " port")
end

-- Human text for every ER code (spec §3) and the client's own TIMEOUT/BADREPLY.
local ERRORS = {
  CRC = "The request was damaged on the way (CRC): check the wiring.",
  FORMAT = "The ESP32 found the request malformed: check the wiring.",
  VERSION = "The ESP32 speaks another protocol version: update the tool or the firmware.",
  UNKNOWN = "The ESP32 firmware doesn't know this command: update it.",
  ARGS = "The ESP32 refused the request's fields (a bug in this tool?).",
  RATE = "Too many requests: try again in a second.",
  WAIT = "The ESP32 is still writing to flash: try again.",
  BUSY = "Wi-Fi is busy (a sync attempt or a scan runs): try again later.",
  PORTAL = "The Wi-Fi setup portal is open: nothing works here until it closes (the ESP32 restarts then).",
  RANGE = "Past the end of the list.",
  NOSCAN = "No scan made yet: scan first.",
  SCAN = "The scan failed: scan again.",
  NONETS = "No network known: add one first.",
  SSID = "The network name (SSID) must be 1-31 bytes.",
  PASS = "The password must be empty (open network), 8-63 characters, or 64 hex digits.",
  FULL = "The portal list holds 5 networks: forget one first.",
  NOSUCH = "That entry changed meanwhile: the list was read again.",
  EDGE = "It can't move further.",
  PPWLEN = "The portal password must be 8-63 characters.",
  PPWCHARS = "The portal password may only use printable ASCII characters.",
  FIXED = "The portal password is compiled into the firmware (TSYNC_PORTAL_PASSWORD): it can only be changed there.",
  STORE = "Writing to the ESP32's flash failed: nothing changed.",
  UNAVAIL = "The ESP32's saved settings are unreadable: nothing can be changed (Wipe recovers).",
  INTERNAL = "The ESP32 hit an internal error (a firmware bug).",
  NOPORTAL = "The setup portal can't run (unusable stored setup password, or a firmware self-check failed): Wipe, or hold BOOT, to recover.",
  NOOTA = "The ESP32 has no update slot: flash it over USB.",
  SIZE = "The firmware file is too big for the ESP32's update slot.",
  NOSESS = "The ESP32 has no update in progress (it ended after 15 s without data).",
  GAP = "The ESP32 missed a piece of the firmware.",
  IMAGE = "The ESP32 refused the firmware file.",
  FLASH = "Writing the ESP32's flash failed: its old firmware stays.",
  HASH = "The firmware file is damaged (SHA-256 mismatch): copy it again.",
  VERIFY = "The ESP32's check of the new firmware failed: its old firmware stays.",
  STATE = "The ESP32 isn't ready to activate the new firmware.",
  TIMEOUT = "No answer from the ESP32.",
  BADREPLY = "The ESP32's answer made no sense to this tool (firmware and tool versions differ?).",
}

local function err_text(res)
  -- a TIMEOUT before 15 s of silence (send: S.noanswer false): the ESP32 is busy, most likely a sync
  -- attempt starting, and runs the request once it is back (spec §5)
  if res.err == "TIMEOUT" and not S.noanswer then
    return "No reply yet: the ESP32 is busy (a sync attempt starting?) and may still do it. Check, then try again."
  end
  local t = ERRORS[res.err] or ("The ESP32 answered error " .. tostring(res.err) .. ".")
  if res.err == "VERSION" and res.detail then
    t = t .. " (it speaks version " .. res.detail .. ", this tool 1)"
  end
  return t
end

-- SSIDs may hold any byte: show printable ASCII, '?' for the rest (the fonts lack most glyphs).
local function shown_ssid(s)
  return (string.gsub(s, "[^\32-\126]", "?"))
end

local function int(s)
  return link.dec_int(s) or 0
end

local function go(screen, msg)
  if screen ~= S.screen then
    S.gen = S.gen + 1 -- results of the previous screen's list reads are dropped
    pw, ppw1, ppw2 = nil, nil, nil
  end
  S.screen, S.msg, S.dirty = screen, msg or "", true
end

-- Every request goes through here: tracks whether the ESP32 answers at all, and whether its
-- setup portal is open (then every request gets ER PORTAL until it restarts).
-- No reply is "busy", not "gone", until SILENCE ticks passed without any reply (client.heard):
-- only then S.noanswer (the "No answer" hints, What to check). patient = true (commands safe to
-- run twice: HELLO, STATUS, NET, RETRY, SCAN, SCANR, SYNC, UINFO): a TIMEOUT before that sends the
-- request again (a new id) instead of reaching cb.
local send
send = function(cmd, fields, cb, patient)
  if S.xfer and not S.xfer.handed then return nil end -- the update transfer owns the line
  local noise0 = client.stats.noise
  local ok, why = client.request(cmd, fields, function(res, req)
    if res.err == "TIMEOUT" then
      local silent = getTime() - client.heard >= SILENCE
      -- (quiet: asking again; a request that isn't re-sent says so in its own message, err_text)
      S.noanswer, S.quiet = silent, not silent and patient == true
      if silent then
        ensure_ports() -- the hints name the LUA port
      elseif patient then
        send(cmd, fields, cb, patient)
        return
      end
    else
      S.noanswer, S.quiet = false, false
    end
    -- something answers, but not in frames we can read: lines that don't parse, CRC errors
    if res.err == "BADREPLY" or res.err == "CRC" or res.err == "FORMAT" or
        (res.err == "TIMEOUT" and client.stats.noise > noise0) then
      S.garbled = true
    elseif res.ok == "1" then
      S.garbled = false
    end
    if res.err == "PORTAL" then
      S.portal_open, S.hello = true, nil -- HELLO again once it is back
    elseif res.ok == "1" and cmd ~= "PORTAL" and S.portal_open then
      S.portal_open = false
      S.msg = "The ESP32 is back (the setup portal closed)."
    end
    if cb then cb(res, req) end
  end)
  if not ok then S.msg = "Can't send " .. cmd .. " (" .. tostring(why) .. ")." end
  return ok
end

-- ---------------------------------------------------------------------------------------------
-- Status

local function on_status(res)
  if res.ok == "1" then
    S.status, S.status_t = res, getTime()
  elseif res.err ~= "TIMEOUT" and res.err ~= "PORTAL" then
    S.msg = err_text(res)
  end
end

-- HELLO's answer. The first time HELLO gets no answer at all on the Status page (15 s without any
-- reply: send), the What-to-check page opens by itself (once per session; later from its button).
local function on_hello(res)
  if res.ok == "1" then
    S.hello, S.retry = res, nil -- (the settings may have changed in the setup portal)
  elseif res.err == "TIMEOUT" and S.noanswer and not S.howto_shown and S.screen == "status" then
    S.howto_shown = true
    go("howto")
  end
end

local function poll_status(now)
  if not client.idle() then return end
  if S.last_poll and now - S.last_poll < STATUS_EVERY then return end
  S.last_poll = now
  if not S.hello then
    send("HELLO", {}, on_hello, true)
  elseif S.retry == nil and not S.retry_later and S.status and S.status.state == "GAVEUP" and S.status.synced == "0" then
    -- gave up without a sync: is a late retry on? (asked until it is answered)
    send("RETRY", {}, function(res)
      if res.ok == "1" then S.retry = res elseif res.err == "UNKNOWN" or res.err == "BADREPLY" then S.retry = false
      else S.retry_later = true end -- not answered: STATUS first, then ask again
      if S.retry ~= nil then S.last_poll = nil end
    end, true)
  else
    S.retry_later = nil
    send("STATUS", {}, on_status, true)
  end
end

-- A list change opens a sync window when the schedule had nothing to do (NONETS: the first network
-- added) or had given up (GAVEUP; spec §4 ADD): its attempt's start silences the ESP32 like SYNC.
-- An empty Networks list read last counts as NONETS too.
local function window_opens()
  local state = S.status and S.status.state
  if state == "NONETS" or state == "GAVEUP" or (S.nets and S.nets_n == 0 and not S.nets_loading) then
    S.grace = getTime() + SILENCE
  end
end

-- While requests go unanswered but not yet for SILENCE: what the silence probably is.
local function quiet_text()
  if not S.quiet or S.noanswer or S.portal_open then return "" end
  if S.grace and getTime() < S.grace then
    return "Sync attempt starting... the ESP32 can't answer meanwhile (a few seconds, at most ~11 s)."
  end
  return "No reply yet: the ESP32 may be busy (a sync attempt starting). Asking again..."
end

local STATE_TEXT = {
  IDLE = "a sync attempt is due", CONNECT = "joining Wi-Fi", NTP = "waiting for NTP",
  DONE = "done", GAVEUP = "gave up (no network answered)", NONETS = "no network known",
}
local WIFI_TEXT = { OFF = "off", SYNC = "on for a sync attempt", SCAN = "on for a scan" }
local PPW_TEXT = {
  COMPILED = "compiled into the firmware",
  SET = "set",
  OPEN = "none: the next portal is an OPEN first setup",
  LOCKED = "unreadable: the portal refuses to open (set a new one or Wipe)",
}

local function st(k) return S.status and S.status[k] end

-- utc and last are 32-bit signed: negative after 2038-01-19 03:14:07 UTC (spec §4, Year 2038)
local WRAPPED = "invalid (the ESP32's 32-bit clock wrapped after 2038-01-19)"

local function esp_now()
  local utc = int(st("utc"))
  if utc <= 0 then return utc end -- 0: not synced; negative: wrapped
  return utc + (getTime() - S.status_t) // 100 -- tick on between polls
end

local STATUS_ROWS = {
  function()
    if not S.status then return "Asking the ESP32..." end
    return st("synced") == "1" and "Clock: synced by NTP" or "Clock: not synced since power-up"
  end,
  function()
    local t = esp_now()
    if t < 0 then return "ESP32 time: " .. WRAPPED end
    return "ESP32 time: " .. (t > 0 and (link.fmt_utc(t) .. " UTC") or "-")
  end,
  function()
    local last = int(st("last"))
    if last == 0 then return "Last sync: never" end
    if last < 0 then return "Last sync: " .. WRAPPED end
    local ago = esp_now() - last
    local s = "Last sync: " .. link.fmt_utc(last) .. " UTC"
    if ago >= 0 then s = s .. string.format(" (%d min ago)", ago // 60) end
    return s
  end,
  function()
    if S.retry and S.retry.on == "1" and st("state") == "GAVEUP" and st("synced") == "0" then
      return "Sync schedule: gave up for now, late retry every " .. S.retry.min .. " min"
    end
    return "Sync schedule: " .. (STATE_TEXT[st("state") or ""] or "-")
  end,
  function()
    local src = st("src")
    if not src or src == "-" then return "Network: none" end
    return string.format("Network: %s (%s), %d dBm", shown_ssid(st("ssid")),
      src == "S" and "secrets.h" or "portal list", int(st("rssi")))
  end,
  function()
    local ntp = st("ntp")
    if not ntp or ntp == "-" then return "NTP server: none yet" end
    if ntp == "?" then return "NTP server: (name not shown)" end
    return "NTP server: " .. ntp
  end,
  function() return "Wi-Fi: " .. (WIFI_TEXT[st("wifi") or ""] or "-") end,
  function() return "Portal password: " .. (PPW_TEXT[st("ppw") or ""] or "-") end,
  function()
    if st("pend") == "1" then return "Changes wait for the running sync attempt to end." end
    return ""
  end,
  function()
    local d = getDateTime()
    return string.format("Radio clock: %04d-%02d-%02d %02d:%02d:%02d", d.year, d.mon, d.day,
      d.hour, d.min, d.sec)
  end,
}

local GARBLED = "Something answers, but garbled: check the wiring and the baud rate (115200)."

local function do_sync()
  send("SYNC", {}, function(res)
    if res.ok == "1" then
      S.msg = res.result == "STARTED" and "Sync started: watch the status." or
        "A sync attempt is already running."
      S.last_poll, S.grace = nil, getTime() + SILENCE
    else
      S.msg = err_text(res)
    end
  end, true)
end

local function do_wipe()
  lvgl.confirm({
    title = "Wipe",
    message = "Erase the portal's network list and the portal password? Networks from " ..
      "secrets.h stay. The late retry goes back to its default. The next portal session is an " ..
      "OPEN first setup: whoever saves a network first chooses the password.",
    confirm = function()
      send("WIPE", { "ERASE" }, function(res)
        S.msg = res.ok == "1" and "Wiped: portal list and portal password erased, late retry at its default." or
          err_text(res)
        S.last_poll, S.retry = nil, nil
      end)
    end,
  })
end

-- PORTAL OPEN: the ESP32 opens its Wi-Fi access point; afterwards every request gets ER PORTAL
-- until it restarts. The firmware's default TSYNC_PORTAL_TIMEOUT_S is 300 s (src/config.h). The access
-- point's name is the default build's (TSYNC_PORTAL_SSID); firmware v0.1.0 still used TX16S-TimeSync.
local PORTAL_SSID = "TimeSync-Setup (TX16S-TimeSync on v0.1.0)"
local PORTAL_TEXT = "The ESP32 opens its Wi-Fi access point " .. PORTAL_SSID .. " for up to 5 minutes " ..
  "after the last page load (10 at most, default build); the link answers 'portal open' until the " ..
  "ESP32 restarts. Wired = physical access: this replaces the power-toggle trick. Open it now?"

local function do_portal()
  lvgl.confirm({
    title = "Open setup portal",
    message = PORTAL_TEXT,
    confirm = function()
      send("PORTAL", { "OPEN" }, function(res)
        if res.ok == "1" then
          S.portal_open, S.hello = true, nil
          S.msg = "Setup portal open: join the Wi-Fi " .. PORTAL_SSID .. " with a phone. This tool " ..
            "reconnects by itself after the ESP32 restarts."
        else
          S.msg = err_text(res)
        end
        S.last_poll = nil
      end)
    end,
  })
end

local function msg_label(pg)
  pg:label({ text = quiet_text, w = W, color = COLOR_THEME_WARNING })
  pg:label({ text = function() return S.msg end, w = W, color = COLOR_THEME_WARNING })
end

-- A button with what it does in grey: beside it, or above it on a narrow screen (with keys only, the
-- page scrolls just far enough to show the button, so a text below it could stay hidden).
local function action(pg, name, text, press)
  local b = { text = name, w = 250, press = function() press() return 0 end }
  if NARROW then
    pg:label({ w = W, color = COLOR_THEME_DISABLED, text = name .. ": " .. text })
    pg:button(b)
  else
    rows(pg, { { "button", b }, { "label", { w = IW - lvgl.PAD_MEDIUM - 250, color = COLOR_THEME_DISABLED, text = text } } })
  end
end

-- The Status page's buttons, Wipe last. Those that switch Wi-Fi on say so.
local ACTIONS = {
  { "Test", "Syncs now, shows every step, then checks the radio's clock. Switches Wi-Fi on: not in flight.",
    function() go("test") end },
  { "Sync now", "Gets the time from the internet now. Switches Wi-Fi on: not in flight.", do_sync },
  { "Networks", "The Wi-Fi networks the ESP32 knows: add, forget, change their order. A scan switches Wi-Fi on, " ..
    "and so can a change to the list: not in flight.", function() go("nets") end },
  { "Late retry", "If the sync after power-up failed, try again every few minutes. Off by default.",
    function() go("late") end },
  { "Open setup portal", "Switches on the ESP32's own Wi-Fi (TimeSync-Setup), to set it up from a phone. Not in flight.", do_portal },
  { "Portal password", "The password of that setup Wi-Fi.", function() go("ppw") end },
  { "Update firmware", "Installs new ESP32 firmware from the SD card. Takes about 4 minutes.",
    function() go("update") end },
  { "Wipe", "Erases the ESP32's saved networks and portal password and resets the late retry. Asks first. " ..
    "Nothing on the radio changes.", do_wipe },
}

local function build_status()
  local pg = lvgl.page({
    title = "TimeSync",
    subtitle = function()
      if S.hello then return "ESP32 firmware " .. S.hello.fw .. " (" .. S.hello.board .. ")" end
      return S.ports and S.ports.lua and ("Lua link on " .. S.ports.lua) or "Lua link"
    end,
    back = function() S.quit = true end,
    flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, color = COLOR_THEME_WARNING, visible = function() return S.portal_open end,
    text = "Setup portal open on the ESP32 (Wi-Fi " .. PORTAL_SSID .. "): the link answers 'portal open' " ..
      "until the portal closes and the ESP32 restarts. Reconnecting by itself." })
  local hints = pg:box({ flexFlow = lvgl.FLOW_COLUMN, w = W,
    visible = function() return S.noanswer and not S.portal_open end })
  hints:label({ w = IW, color = COLOR_THEME_WARNING,
    text = function() return "No answer from the ESP32 on " .. port_text("lua") .. ". The tool keeps asking." end })
  hints:label({ w = IW, color = COLOR_THEME_WARNING, text = GARBLED, visible = function() return S.garbled end })
  hints:button({ text = "What to check", w = 250, press = function() go("howto") return 0 end })
  local data = pg:box({ flexFlow = lvgl.FLOW_COLUMN, w = W,
    visible = function() return not S.noanswer and not S.portal_open end })
  for _, f in ipairs(STATUS_ROWS) do data:label({ text = f, w = IW }) end
  msg_label(pg)
  for _, a in ipairs(ACTIONS) do action(pg, a[1], a[2], a[3]) end
end

-- ---------------------------------------------------------------------------------------------
-- Networks: read NET 0..n-1, one entry per request.

local load_nets

-- The new list is read into S.loading while the page keeps showing S.nets (its buttons
-- inactive); it replaces S.nets, with one rebuild, when complete or on an error.
local function loaded()
  S.nets, S.nets_n, S.nets_loading, S.dirty = S.loading, S.loading_n, false, true
  S.loading = nil
end

local function net_entry(i, gen)
  send("NET", { tostring(i) }, function(res)
    if gen ~= S.gen then return end
    if res.ok ~= "1" then
      if not (res.err == "RANGE" and i == 0) then S.msg = err_text(res) end -- RANGE at 0: empty
      loaded()
      return
    end
    local n = int(res.n)
    if i > 0 and n ~= S.loading_n then -- the list changed while being read: start again (bounded)
      if S.nets_restarts < 3 then S.nets_restarts = S.nets_restarts + 1 load_nets(true) return end
    end
    S.loading_n = n
    S.loading[i + 1] = res
    if i + 1 < n then
      net_entry(i + 1, gen)
    else
      loaded()
    end
  end, true)
end

load_nets = function(restart)
  if not restart then S.nets_restarts = 0 end
  S.gen = S.gen + 1
  S.loading, S.loading_n, S.nets_loading = {}, 0, true
  net_entry(0, S.gen)
end

local function idle_list() return not S.nets_loading end

local function change(cmd, e, okmsg)
  send(cmd, { e.slot, link.enc_text(e.ssid) }, function(res)
    if res.ok == "1" then
      S.msg = okmsg
      window_opens()
    else
      S.msg = err_text(res)
    end
    if S.screen == "nets" then load_nets() end
  end)
end

local function do_forget(e)
  lvgl.confirm({
    title = "Forget network",
    message = "Forget \"" .. shown_ssid(e.ssid) .. "\"? Its saved password is erased from the ESP32.",
    confirm = function() change("FORGET", e, "Forgotten: " .. shown_ssid(e.ssid) .. ".") end,
  })
end

local function portal_count()
  local c = 0
  for _, e in ipairs(S.nets or {}) do if e.src == "P" then c = c + 1 end end
  return c
end

local function build_nets()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Networks (tried top first)",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, text = function()
    if S.nets_loading then
      return string.format("Reading the list... (%d of %d)", #(S.loading or {}), S.loading_n)
    end
    if S.nets_n == 0 then return "No network saved." end
    local max = S.hello and int(S.hello.maxnets) or 5
    local s = string.format("%d networks; portal list %d of %d.", S.nets_n, portal_count(), max)
    if portal_count() >= max then s = s .. " Full: forget one to add another." end
    return s
  end })
  for _, e in ipairs(S.nets or {}) do
    local name = string.format("%d. %s", int(e.i) + 1, shown_ssid(e.ssid))
    local tags = {}
    if e.src == "S" then tags[#tags + 1] = "secrets.h (read-only)" end
    if e.open == "1" then tags[#tags + 1] = "open" end
    if e.used == "0" then tags[#tags + 1] = "duplicate above: never tried" end
    local grey = e.src == "S" or e.used == "0"
    local color = grey and COLOR_THEME_DISABLED or nil
    local items = {}
    if e.src == "P" then
      items = {
        { "button", { text = "Up", w = 70, active = idle_list,
          press = function() change("UP", e, "Moved up.") return 0 end } },
        { "button", { text = "Down", w = 80, active = idle_list,
          press = function() change("DOWN", e, "Moved down.") return 0 end } },
        { "button", { text = "Forget", w = 90, active = idle_list,
          press = function() do_forget(e) return 0 end } },
      }
    end
    if NARROW then -- two lines: the name with its tags, then the buttons
      local t = #tags > 0 and (name .. ": " .. table.concat(tags, ", ")) or name
      pg:label({ text = t, w = W, color = color })
      if #items > 0 then rows(pg, items, { pad = lvgl.PAD_SMALL }) end
    else
      table.insert(items, 1, { "label", { text = name, w = 300, color = color } })
      table.insert(items, 2, { "label", { text = table.concat(tags, ", "), w = (e.src == "P") and 190 or 440,
        color = color } })
      rows(pg, items, { pad = lvgl.PAD_SMALL })
    end
  end
  -- above the buttons: with keys only, the page scrolls no further than the last button
  pg:label({ w = W, color = COLOR_THEME_DISABLED,
    text = "The ESP32 tries the networks in range from the top: Up and Down change the order." })
  pg:label({ w = W, color = COLOR_THEME_DISABLED,
    text = "Add from scan: switches Wi-Fi on for a few seconds and lists the networks in range. " ..
      "Add by name: type the name, for a network that isn't in range now. " ..
      "After a failed sync, or with no network saved before, a change starts a sync (Wi-Fi on)." })
  pg:label({ w = W, color = COLOR_THEME_DISABLED,
    text = "Networks from secrets.h are compiled into the firmware: change them there." })
  msg_label(pg)
  rows(pg, {
    { "button", { text = "Add from scan", w = 200, press = function() go("scan") return 0 end } },
    { "button", { text = "Add by name", w = 200, press = function()
      S.add = { ssid = "", fixed = false, open = false }
      go("add")
      return 0
    end } },
    { "button", { text = "Reload", w = 140, press = function() load_nets() return 0 end } },
  })
end

-- ---------------------------------------------------------------------------------------------
-- Add from scan: SCAN, poll SCANR 0 while it runs, read the entries, pick one.

local function scan_entry(i, gen)
  send("SCANR", { tostring(i) }, function(res)
    local sc = S.scan
    if gen ~= S.gen or not sc then return end
    if res.ok ~= "1" then sc.state, S.msg, S.dirty = "error", err_text(res), true return end
    if res.run == "1" then sc.next_t = getTime() + SCAN_POLL return end
    local n = int(res.n)
    sc.n = n
    if res.ssid and int(res.i) == i then sc.list[i + 1] = res end
    if res.ssid and i + 1 < n then
      sc.state = "reading"
      scan_entry(i + 1, gen)
    else
      sc.state, S.dirty = "done", true
    end
  end, true)
end

-- SCAN: its OK comes once Wi-Fi has started (up to ~1 s), and a repeat gets OK RUN too, so a
-- TIMEOUT sends it again (send's patience). ER BUSY (a sync is due or running, e.g. right after
-- Sync now): SCAN again every second for up to SILENCE ticks from the first one. The give-up
-- (SCAN_GIVEUP) counts from the OK, when the scan really runs.
local function scan_send(gen)
  send("SCAN", {}, function(res)
    local sc = S.scan
    if gen ~= S.gen or not sc then return end
    local now = getTime()
    if res.ok == "1" then
      sc.state, sc.t0, sc.next_t = "running", now, now + SCAN_POLL
    elseif res.err == "BUSY" and now - sc.asked < SILENCE then
      sc.state, sc.next_t = "busy", now + 100
    else
      sc.state, S.msg, S.dirty = "error", err_text(res), true
    end
  end, true)
end

local function start_scan()
  S.gen = S.gen + 1
  S.scan = { state = "starting", list = {}, n = 0, asked = getTime() }
  S.dirty = true
  scan_send(S.gen)
end

local function poll_scan(now)
  local sc = S.scan
  if not sc or not client.idle() then return end
  if sc.state == "busy" and now >= sc.next_t then
    sc.state = "starting"
    scan_send(S.gen)
    return
  end
  if sc.state ~= "running" then return end
  if now - sc.t0 > SCAN_GIVEUP then
    sc.state, S.msg, S.dirty = "error", "The scan didn't finish: scan again.", true
    return
  end
  if now >= sc.next_t then
    sc.next_t = now + SCAN_POLL
    scan_entry(0, S.gen)
  end
end

local function scan_label(e)
  return string.format("%s  %d dBm%s", shown_ssid(e.ssid), int(e.rssi), e.open == "1" and "  open" or "")
end

local function pick(e)
  S.add = { ssid = e.ssid, fixed = true, open = e.open == "1" }
  go("add")
end

local function build_scan()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Add from scan",
    back = function() go("nets") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, text = function()
    local sc = S.scan
    if not sc then return "" end
    if sc.state == "busy" then
      return "Wi-Fi is busy (a sync attempt): waiting to scan..."
    elseif sc.state == "starting" or sc.state == "running" then
      return "Scanning... (Wi-Fi is on for a few seconds)"
    elseif sc.state == "reading" then
      return string.format("Reading the results... (%d of %d)", #sc.list, sc.n)
    elseif sc.state == "done" then
      if #sc.list == 0 then return "No network heard (hidden networks are not listed)." end
      return string.format("%d networks heard, strongest first:", #sc.list)
    end
    return "The scan didn't work."
  end })
  local sc = S.scan
  if sc and sc.state == "done" and #sc.list > 0 then
    local values = {}
    for i, e in ipairs(sc.list) do values[i] = scan_label(e) end
    pg:button({ text = "Choose a network", w = math.min(300, W), press = function()
      lvgl.menu({ title = "Networks in range", values = values,
        get = function() return 1 end,
        set = function(i) local e = S.scan and S.scan.list[i] if e then pick(e) end end })
      return 0
    end })
    for _, v in ipairs(values) do pg:label({ text = v, w = W }) end
  end
  msg_label(pg)
  rows(pg, {
    { "button", { text = "Scan again", w = 200, press = function() S.msg = "" start_scan() return 0 end } },
    { "button", { text = "Back", w = 140, press = function() go("nets") return 0 end } },
  })
end

-- ---------------------------------------------------------------------------------------------
-- Add (from the scan or by name): SSID, password, ADD.

local function valid_ssid(s)
  return #s >= 1 and #s <= 31 and not string.find(s, "\0", 1, true)
end

local function valid_pass(p)
  if p == "" then return true end
  if #p == 64 then return string.match(p, "^%x+$") ~= nil end
  return #p >= 8 and #p <= 63 and not string.find(p, "\0", 1, true)
end

local VISIBLE_WARNING = "Careful: what you type is VISIBLE on screen while the keyboard is open " ..
  "(EdgeTX has no password field). Close the keyboard with its check-mark key (Enter does " ..
  "nothing in EdgeTX 2.12). The field then shows --- again; the password is kept until you save. " ..
  "EdgeTX drops trailing spaces, and its keyboard has no ^ ` | ~ keys: for such a password " ..
  "use the Wi-Fi setup portal."

local function not_saving() return not S.saving end

local function do_add()
  local a = S.add
  if not valid_ssid(a.ssid) then S.msg = ERRORS.SSID return end
  local p = a.open and "" or (pw or "")
  if not a.open and p == "" then
    S.msg = "Type the password, or tick \"Open network\"." return
  end
  if not valid_pass(p) then S.msg = ERRORS.PASS return end
  local gen = S.gen
  local ok = send("ADD", { link.enc_text(a.ssid), link.enc_text(p) }, function(res)
    S.saving = false
    if res.ok == "1" then
      local m = { ADDED = "Added at the bottom of the portal list.",
        UPDATED = "Password of a saved network changed; its place is kept.",
        SAME = "Already saved with this password: nothing changed." }
      if res.result ~= "SAME" then window_opens() end
      if gen == S.gen then go("nets", m[res.result]) else S.msg = m[res.result] end
    else
      S.msg = err_text(res)
    end
  end)
  p, pw = nil, nil -- the hex copy lives in the client only until the reply
  -- Until the reply (or TIMEOUT): fields and Save inactive, so no keyboard is open when the
  -- reply rebuilds the page, and no second ADD goes out.
  if ok then S.msg, S.saving = "Saving...", true end
end

local function build_add()
  local a = S.add
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Add a network",
    back = function() go("nets") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  if a.fixed then
    pg:label({ text = "Network: " .. shown_ssid(a.ssid), w = W, font = MIDSIZE })
  else
    field(pg, "Network name (SSID):", { value = function() return S.add and S.add.ssid or "" end, length = 31,
      active = not_saving, set = function(s) if S.add then S.add.ssid = s end end })
    pg:label({ w = W, color = COLOR_THEME_DISABLED, text = "Type it exactly (case matters). A " ..
      "hidden network can be added, but it is never joined: the ESP32 joins only networks its scan hears." })
  end
  rows(pg, {
    { "toggle", { get = function() return (S.add and S.add.open) and 1 or 0 end,
      set = function(v) if S.add then S.add.open = v == 1 end if v == 1 then pw = nil end end }, TOGGLE_ROOM },
    { "label", { text = "Open network (no password)",
      w = math.min(400, IW - lvgl.PAD_MEDIUM - TOGGLE_ROOM) } },
  })
  field(pg, "Password:", { value = function() return "" end, length = 64, active = not_saving,
    set = function(s) pw = s end }, { visible = function() return not (S.add and S.add.open) end })
  pg:label({ w = W, text = function()
    if S.add and S.add.open then return "No password: anyone in range can join this network." end
    if not pw or pw == "" then return "No password typed yet." end
    return string.format("Password typed: %d characters.", #pw)
  end })
  pg:label({ text = VISIBLE_WARNING, w = W, color = COLOR_THEME_WARNING,
    visible = function() return not (S.add and S.add.open) end })
  msg_label(pg)
  rows(pg, {
    { "button", { text = "Save", w = 160, active = not_saving, press = function() do_add() return 0 end } },
    { "button", { text = "Cancel", w = 160, press = function() go("nets") return 0 end } },
  })
end

-- ---------------------------------------------------------------------------------------------
-- Portal password

local function valid_ppw(p)
  return #p >= 8 and #p <= 63 and string.match(p, "^[\32-\126]+$") ~= nil
end

local function do_ppw_set()
  local a, b = ppw1 or "", ppw2 or ""
  if a == "" then S.msg = "Type the new password twice." return end
  if a ~= b then S.msg = "The two passwords differ: type them again." return end
  if not valid_ppw(a) then
    S.msg = "The portal password must be 8-63 printable ASCII characters." return
  end
  send("PPWSET", { link.enc_text(a) }, function(res)
    S.msg = res.ok == "1" and "Portal password set." or err_text(res)
    S.last_poll = nil
  end)
  a, b, ppw1, ppw2 = nil, nil, nil, nil
end

local CLEAR_WARNING = "After a clear, the next Wi-Fi setup portal is an OPEN first setup: anyone " ..
  "in range who saves a network first also chooses the new portal password. Set a new password " ..
  "instead when you can. Clear it anyway?"

local function do_ppw_clear()
  lvgl.confirm({ title = "Clear the portal password", message = CLEAR_WARNING,
    confirm = function()
      send("PPWCLR", {}, function(res)
        S.msg = res.ok == "1" and "Portal password cleared: the next portal is an OPEN first setup." or
          err_text(res)
        S.last_poll = nil
      end)
    end })
end

local function build_ppw()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Portal password",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, text = function()
    local p = st("ppw")
    if p == "COMPILED" then
      return "The portal password is compiled into the firmware (TSYNC_PORTAL_PASSWORD): it " ..
        "can't be set or cleared here. Change it in the firmware build."
    end
    return "Portal password: " .. (PPW_TEXT[p or ""] or "asking the ESP32...")
  end })
  local edit = pg:box({ flexFlow = lvgl.FLOW_COLUMN, w = W,
    visible = function() return st("ppw") ~= "COMPILED" end })
  field(edit, "New password:", { value = function() return "" end, length = 63, set = function(s) ppw1 = s end },
    { w = IW })
  field(edit, "Repeat it:", { value = function() return "" end, length = 63, set = function(s) ppw2 = s end },
    { w = IW })
  edit:label({ w = IW, text = function()
    local a, b = ppw1 and #ppw1 or 0, ppw2 and #ppw2 or 0
    if a == 0 and b == 0 then return "8-63 printable ASCII characters, typed twice." end
    return string.format("Typed: %d and %d characters%s.", a, b,
      (a > 0 and ppw1 == ppw2) and ", they match" or "")
  end })
  edit:label({ text = VISIBLE_WARNING, w = IW, color = COLOR_THEME_WARNING })
  rows(edit, {
    { "button", { text = "Set password", w = 200, press = function() do_ppw_set() return 0 end } },
    { "button", { text = "Clear password", w = 200, press = function() do_ppw_clear() return 0 end } },
  }, { w = IW })
  msg_label(pg)
end

-- ---------------------------------------------------------------------------------------------
-- Late retry: RETRY reads the settings, RETRYSET saves them.

-- The choices; a value between them (set in the setup portal) is shown and kept until another is picked.
local LATE_MIN = { 5, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240 }
local LATE_CAP = { 30, 45, 60, 75, 90, 105, 120, 135, 150 }

-- Codes that mean something else here than ERRORS says
local LATE_ERRORS = {
  UNKNOWN = "This ESP32 firmware has no late retry: update it.",
  BUSY = "The ESP32 is busy with a firmware update: try again in a minute.",
  RANGE = "The ESP32 refused these values.",
  UNAVAIL = "The ESP32's saved settings can't be read, so the late retry can't be changed. Restart the ESP32 and try again. " ..
    "Wipe resets it too, but also erases the networks.",
}

local function late_err(res) return LATE_ERRORS[res.err] or err_text(res) end

local function load_late()
  local l = { state = "reading" }
  S.late, S.dirty = l, true
  send("RETRY", {}, function(res)
    if S.late ~= l then return end -- the page was left (or is reading again) meanwhile
    if res.ok == "1" then
      S.retry, l.saved, l.state = res, res, "ready"
      l.on, l.min, l.cap = res.on == "1", int(res.min), int(res.cap)
    else
      l.state, l.err = "error", late_err(res)
      if res.err == "UNKNOWN" then S.retry = false end
    end
    S.dirty = true
  end, true)
end

local function late_changed()
  local l, r = S.late, S.late.saved
  return (l.on ~= (r.on == "1") or l.min ~= int(r.min) or l.cap ~= int(r.cap))
end

local function save_late()
  local l = S.late
  local ok = send("RETRYSET", { l.on and "1" or "0", tostring(l.min), tostring(l.cap) }, function(res)
    l.saving = false
    if res.ok == "1" then
      S.retry, l.saved = res, res
      S.msg = res.on == "1" and string.format("Saved: late retry on, every %s min, %s s at most.", res.min, res.cap) or
        "Saved: late retry off."
    else
      S.msg = late_err(res)
      -- no usable reply: it may be saved or not, so show what the ESP32 has
      if res.err == "TIMEOUT" or res.err == "BADREPLY" then
        S.retry = nil
        if S.late == l and S.screen == "late" then load_late() end
      end
    end
  end)
  if ok then S.msg, l.saving = "Saving...", true end
end

local function late_idle() return S.late ~= nil and not S.late.saving end

-- One value of the page: its text and a Change button that opens the list of choices.
local function late_choice(pg, key, choices, unit, title, text)
  rows(pg, {
    { "label", { w = 440, text = function() return string.format(text, S.late[key] or 0) end } },
    { "button", { text = "Change", w = 130, active = late_idle, press = function()
      local l, values, at = S.late, {}, 1
      for i, v in ipairs(choices) do
        values[i] = v .. unit
        if v <= l[key] then at = i end
      end
      lvgl.menu({ title = title, values = values, get = function() return at end,
        set = function(i) if choices[i] then l[key] = choices[i] end end })
      return 0
    end } },
  })
end

local function build_late()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Late retry",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, text = "If the ESP32 gets no time after power-up, it gives up. With the late retry on, it then " ..
    "tries once more every few minutes until it has the time." })
  pg:label({ w = W, color = COLOR_THEME_WARNING, text = "A retry can switch Wi-Fi on in flight; a small telemetry " ..
    "loss is possible. Off by default." })
  local l = S.late
  if l.state == "reading" then
    pg:label({ w = W, text = "Asking the ESP32..." })
  elseif l.state == "error" then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = l.err })
  else
    rows(pg, {
      { "toggle", { active = late_idle, get = function() return S.late.on and 1 or 0 end,
        set = function(v) S.late.on = v == 1 end }, TOGGLE_ROOM },
      { "label", { w = math.min(400, IW - lvgl.PAD_MEDIUM - TOGGLE_ROOM),
        text = function() return S.late.on and "Late retry: on" or "Late retry: off" end } },
    })
    late_choice(pg, "min", LATE_MIN, " min", "Try again every", "Try again every %d minutes")
    late_choice(pg, "cap", LATE_CAP, " s", "Hard cap", "Hard cap: Wi-Fi off after %d seconds")
    pg:label({ w = W, color = COLOR_THEME_DISABLED,
      text = "A Wi-Fi scan still running at the cap can take up to ~10 s more." })
    pg:label({ w = W, text = function() return late_idle() and late_changed() and "Changed, not saved yet." or "" end })
  end
  msg_label(pg)
  local items = {}
  if l.state == "ready" then
    items[1] = { "button", { text = "Save", w = 160, active = late_idle, press = function() save_late() return 0 end } }
  elseif l.state == "error" then
    items[1] = { "button", { text = "Try again", w = 160, press = function() S.msg = "" load_late() return 0 end } }
  end
  items[#items + 1] = { "button", { text = "Back", w = 160, press = function() go("status") return 0 end } }
  rows(pg, items)
end

-- ---------------------------------------------------------------------------------------------
-- Firmware update (spec §7): UINFO, the files in the update folder, confirm, transfer, result.

local ENVS = { XIAO = "xiao_esp32c3", SUPERMINI = "supermini_esp32c3" }

local function the_fs()
  return { open = io.open, read = io.read, seek = io.seek, close = io.close, fstat = fstat, dir = dir }
end

local function load_upd()
  if upd or upd_err then return upd end
  local chunk, err = loadScript(UPDATE_PATH)
  if chunk then upd = chunk() else upd_err = tostring(err) end
  return upd
end

local function read_folder()
  local u = S.upd
  u.files, u.found = upd.list(the_fs(), u.info)
  u.state, S.dirty = "list", true
end

local function ask_uinfo()
  local gen = S.gen
  S.upd = { state = "asking" }
  send("UINFO", {}, function(res)
    if gen ~= S.gen then return end -- the page was left meanwhile
    local u = S.upd
    if res.ok == "1" then
      u.info = res
      if int(res.max) == 0 then u.state, S.dirty = "noslot", true return end
      read_folder()
    elseif res.err == "UNKNOWN" then
      u.state, S.dirty = "old", true
    elseif res.err == "TIMEOUT" then
      u.state, S.dirty = "noanswer", true
    else
      u.state, u.msg, S.dirty = "error", err_text(res), true
    end
  end, true)
end

local function xfer_active() return S.xfer ~= nil and S.xfer.busy() end

local function start_update(v)
  local info = S.upd and S.upd.info
  if not info then return end
  client.cancel_all() -- nothing else may use the line now (nothing is in flight here anyway)
  S.xfer = upd.new_transfer({
    link = link, fs = the_fs(), file = v, old = info.fw, id = client.id,
    port = { read = function() return serialRead() end, write = function(s) serialWrite(s) end, time = getTime },
  })
  S.ask_cancel = false
  go("updating")
end

local function confirm_update(v)
  local info = S.upd.info
  local mins = upd.minutes(v.size)
  local q
  if v.version == info.fw then
    q = v.version .. " is already installed. Reinstall?"
  else
    q = "Install " .. v.version .. " (now " .. info.fw .. ")?"
  end
  lvgl.confirm({
    title = "Update firmware",
    message = q .. " About " .. mins .. (mins == 1 and " minute" or " minutes") .. ". Keep the radio on and this tool " ..
      "open until it shows the new version.",
    confirm = function() start_update(v) end,
  })
end

local function build_update()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Update firmware",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  if not upd then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = "Can't load " .. UPDATE_PATH .. ": " .. tostring(upd_err) })
    return
  end
  local u = S.upd
  local info = u.info
  if info then
    pg:label({ w = W, text = "Running: " .. info.fw .. " (" .. info.board .. ", " .. info.variant .. ")" })
    if info.boot == "RB" then
      pg:label({ w = W, color = COLOR_THEME_WARNING,
        text = "The last update was rolled back: that firmware didn't start or its link didn't answer." })
    end
  end
  local st = u.state
  if st == "asking" then
    pg:label({ w = W, text = "Asking the ESP32..." })
  elseif st == "noanswer" then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = ERRORS.TIMEOUT .. " See What to check on the Status page." })
  elseif st == "old" then
    pg:label({ w = W, color = COLOR_THEME_WARNING,
      text = "This firmware is too old to update from the radio: flash it over USB once." })
  elseif st == "noslot" then
    pg:label({ w = W, color = COLOR_THEME_WARNING,
      text = "This ESP32 has no OTA slot (its partition table): flash it over USB." })
  elseif st == "error" then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = u.msg or "" })
  elseif st == "list" then
    local env = ENVS[info.board]
    local want = "firmware-" .. (env or "<env>") .. ".bin"
    if not u.files then
      pg:label({ w = W, color = COLOR_THEME_WARNING, text = "The folder " .. upd.FOLDER ..
        " is missing on the SD card: create it and copy " .. want .. " into it." })
    elseif #u.files == 0 then
      pg:label({ w = W, color = COLOR_THEME_WARNING, text = "No .bin file in " .. upd.FOLDER ..
        ": copy " .. want .. " into it." })
    else
      pg:label({ w = W, text = "Files in " .. upd.FOLDER .. " (this ESP32 takes " .. want .. "):" })
      for _, v in ipairs(u.files) do
        if v.ok then
          pg:button({ text = v.name .. ": " .. v.version, w = W,
            press = function() confirm_update(v) return 0 end })
        else
          pg:label({ w = W, color = COLOR_THEME_DISABLED, text = v.name .. ": " .. v.why })
        end
      end
      if u.found > #u.files then
        pg:label({ w = W, color = COLOR_THEME_DISABLED,
          text = string.format("(%d more files not shown)", u.found - #u.files) })
      end
    end
  end
  msg_label(pg)
  rows(pg, {
    { "button", { text = "Reload", w = 160, press = function() ask_uinfo() S.dirty = true return 0 end } },
    { "button", { text = "Back", w = 160, press = function() go("status") return 0 end } },
  })
end

local PHASE_TEXT = {
  begin = "Starting...", data = "Sending the firmware...", ["end"] = "The ESP32 checks the new firmware...",
  apply = "Activating the new firmware...", reboot = "The ESP32 restarts...",
  info = "Asking the new firmware...", aborting = "Stopping...",
}

local function can_cancel()
  local x = S.xfer
  return x ~= nil and x.busy() and not x.applying and x.phase ~= "aborting"
end

local function progress_text()
  local x = S.xfer
  if not x then return "" end
  local done, total, rate, eta = x.progress(getTime())
  local s = string.format("%d of %d KB (%d%%)", done // 1024, total // 1024, done * 100 // total)
  if rate and x.phase == "data" then
    s = s .. string.format(", %d.%d KB/s", rate // 1024, rate % 1024 * 10 // 1024)
    if eta then s = s .. string.format(", about %d:%02d left", eta // 60, eta % 60) end
  end
  return s
end

local function build_updating()
  local x = S.xfer
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Updating the ESP32 firmware",
    back = function()
      if xfer_active() then S.ask_cancel = can_cancel() else go("status") end
    end,
    flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, font = MIDSIZE, text = "Installing " .. tostring(x.new) .. " (now " .. tostring(x.old) .. ")" })
  pg:label({ w = W, visible = xfer_active, text = function()
    return S.xfer.note or PHASE_TEXT[S.xfer.phase] or ""
  end })
  local bar = pg:box({ w = BAR + 4, h = 28, visible = xfer_active })
  bar:rectangle({ x = 0, y = 0, w = BAR + 4, h = 28, thickness = 2, color = COLOR_THEME_SECONDARY1 })
  bar:rectangle({ x = 2, y = 2, w = 1, h = 24, filled = true, color = COLOR_THEME_ACTIVE, size = function()
    local done, total = S.xfer.progress(getTime())
    return math.max(1, done * BAR // total), 24
  end })
  pg:label({ w = W, visible = xfer_active, text = progress_text })
  pg:label({ w = W, color = COLOR_THEME_WARNING, visible = function() return xfer_active() and not S.xfer.applying end,
    text = "Keep the radio on and this tool open. If the tool is closed (EXIT held long), the ESP32 " ..
      "discards the partial update by itself after 15 s and keeps its old firmware." })
  pg:label({ w = W, color = COLOR_THEME_WARNING, visible = function() return xfer_active() and S.xfer.applying end,
    text = "Keep this tool open until it shows the new version: the ESP32 keeps the new firmware " ..
      "only once it answers here (otherwise it goes back to the old one within 5 minutes)." })
  pg:button({ text = "Cancel", w = 200, visible = function() return can_cancel() and not S.ask_cancel end,
    press = function() S.ask_cancel = can_cancel() return 0 end })
  local ask = pg:box({ flexFlow = lvgl.FLOW_COLUMN, w = W,
    visible = function() return S.ask_cancel and can_cancel() end })
  ask:label({ w = IW, color = COLOR_THEME_WARNING,
    text = "Cancel the update? The ESP32 discards what it got and keeps its old firmware." })
  rows(ask, {
    { "button", { text = "Yes, cancel", w = 200, press = function()
      S.ask_cancel = false
      if S.xfer then S.xfer.cancel() end
      return 0
    end } },
    { "button", { text = "No, go on", w = 200, press = function() S.ask_cancel = false return 0 end } },
  }, { w = IW })
  pg:label({ w = W, font = MIDSIZE, visible = function() return not xfer_active() end, text = function()
    local res = S.xfer and S.xfer.result
    return res and res.text or ""
  end, color = function()
    local res = S.xfer and S.xfer.result
    return (res and res.kind == "updated") and COLOR_THEME_PRIMARY1 or COLOR_THEME_WARNING
  end })
  pg:button({ text = "Done", w = 200, visible = function() return not xfer_active() end,
    press = function() go("status") return 0 end })
end

-- One step of the transfer from run(). Once it has ended, the line is the client's again, with
-- the ids where the transfer left them.
local function xfer_step()
  local x = S.xfer
  x.step()
  if not x.busy() then
    x.handed = true
    client.id = x.next_id()
    S.hello, S.status, S.last_poll = nil, nil, nil -- the firmware may have changed: HELLO again
  end
end

-- ---------------------------------------------------------------------------------------------
-- Test (selftest.lua): a sync on demand followed through DIAG/STATUS, the radio clock against the
-- ESP32's, and whether EdgeTX takes the time from the GPS port. What to check: the checklist when the
-- ESP32 doesn't answer.

local function load_st()
  if stm or st_err then return stm end
  local chunk, err = loadScript(SELFTEST_PATH)
  if chunk then stm = chunk() stm.use(link) else st_err = tostring(err) end
  return stm
end

local function radio_clock()
  return stm.radio_local_secs({ rtc = getRtcTime, dt = getDateTime }) -- getRtcTime: nil where RTCLOCK isn't
end

-- The ports' roles from the settings just read (S.ports, see port_text).
local function learn_ports(yml)
  local r = stm.roles(yml, serialGetLuaPort)
  S.ports = { gps = r.gps, lua = (r.lua == "AUX1" or r.lua == "AUX2") and r.lua or nil }
end

ensure_ports = function()
  if not S.ports and load_st() then learn_ports(stm.read_settings(the_fs())) end
end

-- The Date sensor tsync.lua sends to, in the current model (selftest.lua M.SENSOR): its slot or nil,
-- and the first free slot.
local function date_sensor()
  return stm.find_sensor(model.getSensor)
end

-- tsync.lua's push (the LUA-only route), from the tool: GF scripts are paused while it runs, so
-- the two values are the same ones tsync would send (date, then time, UNIT_DATETIME). EdgeTX's
-- rtcAdjust decides: more than 20 s off, once a minute; else it ignores them (the page says so).
local function push_time(d, t)
  local sn = stm.SENSOR
  setTelemetryValue(sn.id, sn.subId, sn.instance, d, UNIT_DATETIME, 0, "Date")
  setTelemetryValue(sn.id, sn.subId, sn.instance, t, UNIT_DATETIME, 0, "Date")
end

-- true where EdgeTX has a GPS mode (getTxGPS() is nil without INTERNAL_GPS: see the header)
local function has_gps_mode()
  return getTxGPS ~= nil and getTxGPS() ~= nil
end

local function start_test()
  if not load_st() or xfer_active() then return end
  local yml = stm.read_settings(the_fs())
  learn_ports(yml)
  S.test = stm.new_test({
    send = send, idle = client.idle, time = getTime, clock = radio_clock,
    settings = yml, hello = S.hello ~= nil, sensor = date_sensor, push = push_time, gps_mode = has_gps_mode(),
  })
end

local function test_text(block)
  return function() return S.test and S.test.text(block) or "" end
end
local function test_busy() return S.test ~= nil and S.test.busy() end

local function wires_text()
  local p = S.ports or {}
  if S.test and S.test.link then
    -- with GPS mode the one-connector GPS route leads (the "lead" block): this is the alternative
    return (S.test.either and "On the LUA-only route" or "LUA-only route:") ..
      " tsync (a Global Function) sets the clock; it is paused while this tool is open."
  end
  if p.lua and p.gps then -- two connectors: GPS on one AUX port, LUA on the other
    return "The link (" .. p.lua .. ") and the GPS stream (" .. p.gps ..
      ") are separate wires: the ESP32 keeps sending NMEA to the radio during this test."
  end
  return "One connector: while its port is LUA, EdgeTX reads no time from it; set it back to GPS " ..
    "after this tool if that is your route."
end

local function build_test()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "Test",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  if not stm then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = "Can't load " .. SELFTEST_PATH .. ": " .. tostring(st_err) })
    pg:button({ text = "Back", w = 160, press = function() go("status") return 0 end })
    return
  end
  pg:label({ w = W, text = test_text("phase") })
  pg:button({ text = "What to check", w = 250, visible = function() return S.noanswer and not test_busy() end,
    press = function() go("howto") return 0 end })
  pg:label({ w = W, text = test_text("clock") })
  pg:label({ w = W, text = test_text("gps") })
  pg:button({ text = "Set the clock now", w = math.min(300, W),
    visible = function() return S.test ~= nil and S.test.can_push == true and not test_busy() end,
    press = function() S.test.push() return 0 end })
  -- a radio with GPS mode, a LUA port, no GPS port: the one-connector GPS route leads, in the normal
  -- colour; what only the LUA-only route needs is grey (selftest.lua settings_warnings)
  pg:label({ w = W, text = test_text("lead") })
  pg:label({ w = W, color = COLOR_THEME_WARNING, text = test_text("warn") })
  pg:label({ w = W, color = COLOR_THEME_DISABLED, text = test_text("note") })
  pg:label({ w = W, color = COLOR_THEME_DISABLED, text = wires_text() })
  rows(pg, {
    { "button", { text = "Run again", w = 200, active = function() return not test_busy() end,
      press = function() if not test_busy() then start_test() end return 0 end } },
    { "button", { text = "Back", w = 160, press = function() go("status") return 0 end } },
  })
end

local function enter_howto()
  S.howto, S.howto_found, S.howto_last = nil, nil, nil
  if not load_st() then return end
  local yml = stm.read_settings(the_fs())
  learn_ports(yml)
  local slot, free = date_sensor()
  S.howto_free = (not slot and model.setSensor) and free or nil
  S.howto = stm.howto({ yml = yml, lua_port = serialGetLuaPort, get_power = serialGetPower,
    sensor = slot or false, can_create = S.howto_free ~= nil, gps_mode = has_gps_mode() })
end

-- EdgeTX 3.0: create tsync's Date sensor in the current model (model.setSensor, api_model.cpp).
local function create_sensor()
  local sn = stm.SENSOR
  local ok = model.setSensor(S.howto_free, { name = "Date", unit = UNIT_DATETIME, id = sn.id, subId = sn.subId,
    instance = sn.instance })
  enter_howto()
  if not ok then S.howto[#S.howto + 1] = { mark = "bad", text = "EdgeTX refused to create the sensor." } end
  S.dirty = true
end

-- HELLO every ~2 s while the page is shown, until the ESP32 answers.
local function poll_howto(now)
  if S.howto_found or not client.idle() then return end
  if S.howto_last and now - S.howto_last < HOWTO_EVERY then return end
  S.howto_last = now
  send("HELLO", {}, function(res)
    if res.ok == "1" then S.hello, S.howto_found = res, res.fw end
  end)
end

local function build_howto()
  local pg = lvgl.page({
    title = "TimeSync", subtitle = "What to check",
    back = function() go("status") end, flexFlow = lvgl.FLOW_COLUMN,
  })
  pg:label({ w = W, font = MIDSIZE, color = COLOR_THEME_PRIMARY1,
    visible = function() return S.howto_found ~= nil end,
    text = function() return "Found the ESP32 (firmware " .. tostring(S.howto_found) .. ")." end })
  pg:label({ w = W, color = COLOR_THEME_WARNING, visible = function() return S.howto_found == nil end,
    text = "No answer from the ESP32 on " .. port_text("lua") .. ". Check, top to bottom (asking every 2 s):" })
  pg:label({ w = W, color = COLOR_THEME_WARNING, text = GARBLED,
    visible = function() return S.garbled and S.howto_found == nil end })
  if not S.howto then
    pg:label({ w = W, color = COLOR_THEME_WARNING, text = "Can't load " .. SELFTEST_PATH .. ": " .. tostring(st_err) })
  else
    for _, l in ipairs(S.howto) do
      local mark = l.mark and stm.MARK[l.mark]
      pg:label({ w = W, text = (mark and (mark .. " ") or "    ") .. l.text,
        color = l.mark == "bad" and COLOR_THEME_WARNING or nil })
    end
  end
  if S.howto_free then
    pg:button({ text = "Create the Date sensor", w = math.min(320, W), press = function() create_sensor() return 0 end })
  end
  pg:button({ text = "Back", w = 160, press = function() go("status") return 0 end })
end

-- ---------------------------------------------------------------------------------------------

local BUILD = { status = build_status, nets = build_nets, scan = build_scan, add = build_add, ppw = build_ppw,
  update = build_update, updating = build_updating, test = build_test, howto = build_howto,
  late = build_late }

local function build()
  lvgl.clear()
  local entering = S.screen ~= S.shown
  S.shown, S.dirty = S.screen, false
  if entering then
    if S.screen == "nets" then S.nets, S.nets_n = {}, 0 load_nets() end
    if S.screen == "scan" then start_scan() S.dirty = false end
    if S.screen == "add" and not S.add then S.add = { ssid = "", fixed = false, open = false } end
    if S.screen == "update" then
      S.upd = { state = "asking" }
      if load_upd() then ask_uinfo() end
    end
    if S.screen == "test" then start_test() end
    if S.screen == "late" then load_late() S.dirty = false end
    if S.screen == "howto" then enter_howto() end
  end
  BUILD[S.screen]()
end

local function init()
  set_layout()
  local chunk, err = loadScript(LINK_PATH)
  if not chunk then fatal = tostring(err) return end
  link = chunk()
  -- Drain what piled up in the LUA port's RX ring while no script read it (a 512-byte ring, at most 511
  -- unread, no overflow detection): serialRead(n) with n > 0 returns up to n bytes (api_general.cpp:2467-2470).
  for _ = 1, 8 do
    local s = serialRead(256)
    if s == nil or s == "" then break end
  end
  client = link.new_client({
    read = function() return serialRead() end,
    write = function(s) serialWrite(s) end,
    time = getTime,
    whole = true, -- RXWIN 0 before the first request (link.lua)
  })
  S.last_poll = getTime()
  send("HELLO", {}, on_hello, true)
end

local function run(event, touch)
  if fatal then
    if not S.shown then
      S.shown = "fatal"
      local pg = lvgl.page({ title = "TimeSync", back = function() S.quit = true end,
        flexFlow = lvgl.FLOW_COLUMN })
      pg:label({ text = "Can't load " .. LINK_PATH .. ": " .. fatal, w = W, color = COLOR_THEME_WARNING })
    end
    return S.quit and 1 or 0
  end
  if S.xfer and not S.xfer.handed then
    xfer_step() -- it owns the line: no other request meanwhile
  else
    client.poll()
    local now = getTime()
    if S.screen == "status" or S.screen == "ppw" then poll_status(now) end
    if S.screen == "scan" then poll_scan(now) end
    if S.screen == "test" and S.test and not xfer_active() then S.test.step(now) end
    if S.screen == "howto" then poll_howto(now) end
  end
  if S.quit then return 1 end
  if S.dirty or S.screen ~= S.shown then build() end
  return 0
end

-- pack is not for EdgeTX (it reads init, run and useLvgl only): test/lua checks it directly.
return { init = init, run = run, useLvgl = true, pack = pack }
