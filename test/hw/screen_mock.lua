-- The screen half of test/hw/edgetx_shim.lua for `tools/lua_bench.py screens`: it lets the REAL tool
-- (main.lua, which loads color.lua or mono.lua and its pages) run headless, and reads back the text
-- each screen shows. Loaded with dofile by the shim:
--   local SCR = dofile(".../screen_mock.lua")(kind)   -- kind "color" or "mono"
-- It sets the globals the tool needs (lvgl for "color" only: main.lua picks the tool by it; lcd and
-- the EVT_VIRTUAL_* keys for both) and returns:
--   SCR.event(tok)  -> the event for run() (mono keys), after applying a colour one (press, menu, confirm)
--   SCR.paused()    -> true while a colour modal (confirm/menu) is open: EdgeTX does not call run() then
--   SCR.text()      -> the screen as lines of text (a label in COLOR_THEME_WARNING starts "[red] ", one in
--                      COLOR_THEME_DISABLED "[grey] ")
-- Events (one per step, from Python): "-" none; "KENTER" "KEXIT" "KNEXT" "KPREV" (a key: run(event));
-- "P<hex of a button's text>" presses the first visible, active button with that text; "M<n>" picks value n
-- of the open lvgl.menu; "C" confirms the open lvgl.confirm, "X" dismisses it; "B" is the page's back.
-- The lvgl model is permissive (test/lua/test_color.lua checks the API strictly); what it keeps from
-- EdgeTX 2.12.6: function params (text, visible, active, title, subtitle) are re-read after every run(), as
-- the GUI does; lvgl.clear() drops the page; a confirm or menu is modal and pauses run() until it closes.

return function(kind)
  local SCR = {}
  local K = { ENTER = 0x61, EXIT = 0x62, NEXT = 0x63, PREV = 0x64 }
  EVT_VIRTUAL_ENTER, EVT_VIRTUAL_EXIT, EVT_VIRTUAL_NEXT, EVT_VIRTUAL_PREV = K.ENTER, K.EXIT, K.NEXT, K.PREV
  STDSIZE, SMLSIZE, MIDSIZE, DBLSIZE, BOLD, INVERS, BLINK = 0, 1, 2, 3, 5, 0x10, 0x20
  COLOR_THEME_PRIMARY1, COLOR_THEME_SECONDARY1, COLOR_THEME_ACTIVE, COLOR_THEME_WARNING, COLOR_THEME_DISABLED =
    1, 4, 9, 10, 11
  UNIT_DATETIME = 39

  -- ------------------------------------------------------------------------------- mono: lcd
  local drawn, title = {}, nil
  lcd = {
    clear = function() drawn, title = {}, nil end,
    drawScreenTitle = function(t) title = t end,
    drawText = function(x, y, t, flags)
      drawn[#drawn + 1] = { x = x, y = y, t = tostring(t), inv = flags and (flags & 0x10) ~= 0 }
    end,
    drawLine = function() end, drawFilledRectangle = function() end, drawRectangle = function() end,
  }
  if kind == "mono" then
    LCD_W, LCD_H = 128, 64
    SCR.paused = function() return false end
    SCR.event = function(tok)
      local k = string.match(tok, "^K(%u+)$")
      return k and K[k] or 0
    end
    SCR.text = function()
      table.sort(drawn, function(a, b) return a.y < b.y or (a.y == b.y and a.x < b.x) end)
      local o = { "# " .. (title or "(no title drawn)") }
      for _, d in ipairs(drawn) do o[#o + 1] = (d.inv and "> " or "  ") .. d.t end
      return o
    end
    return SCR
  end

  -- ----------------------------------------------------------------------------- colour: lvgl
  LCD_W, LCD_H = 480, 272
  local roots, modal = {}, nil
  local OBJ = {}
  OBJ.__index = function(_, k)
    if k == "set" then return function(self, t) for kk, v in pairs(t) do self.p[kk] = v end end end
    if k == "show" or k == "hide" or k == "close" then return function() end end
    if k == "clear" then return function(self) self.children = {} end end
    return function(self, params) -- a child constructor: label, box, button, ...
      local o = setmetatable({ kind = k, p = params or {}, children = {} }, OBJ)
      self.children[#self.children + 1] = o
      return o
    end
  end
  local lv = { FLOW_ROW = 0, FLOW_COLUMN = 1, PAD_TINY = 2, PAD_SMALL = 4, PAD_MEDIUM = 6, PAD_LARGE = 8,
    PAD_OUTLINE = 2, PAD_BORDER = 2, PAGE_BODY_HEIGHT = 227, UI_ELEMENT_HEIGHT = 32 }
  local function new(k, params)
    local o = setmetatable({ kind = k, p = params or {}, children = {} }, OBJ)
    if k == "confirm" or k == "menu" or k == "message" then
      modal = o
    else
      roots[#roots + 1] = o
    end
    return o
  end
  setmetatable(lv, { __index = function(_, k) return function(a, b) return new(k, b or a) end end })
  lv.clear = function() roots = {} end
  lv.set = function(o, t) for kk, v in pairs(t) do o.p[kk] = v end end
  lvgl = lv

  local function val(v)
    if type(v) == "function" then
      local ok, r = pcall(v)
      if not ok then return "<param error: " .. tostring(r) .. ">" end
      return r
    end
    return v
  end
  local function shown(o) local v = val(o.p.visible) return v == nil or v == true end

  local buttons
  local function walk(o, out, depth)
    if not shown(o) then return end
    local p, pad = o.p, string.rep("  ", depth)
    if o.kind == "page" then
      out[#out + 1] = "# " .. tostring(val(p.title)) .. (p.subtitle and (" / " .. tostring(val(p.subtitle))) or "")
    elseif o.kind == "label" then
      local t = val(p.text)
      -- the colour the screen shows it in, where it means something: errors and greyed notes
      local c = val(p.color)
      local tag = (c == COLOR_THEME_WARNING and "[red] ") or (c == COLOR_THEME_DISABLED and "[grey] ") or ""
      if t ~= nil and t ~= "" then out[#out + 1] = pad .. tag .. tostring(t) end
    elseif o.kind == "button" then
      local active = val(p.active)
      local t = tostring(val(p.text))
      out[#out + 1] = pad .. "[" .. t .. "]" .. (active == false and " (off)" or "")
      if active ~= false then buttons[#buttons + 1] = { t = t, o = o } end
    elseif o.kind == "toggle" then
      out[#out + 1] = pad .. "<toggle " .. tostring(val(p.get)) .. ">"
    elseif o.kind == "textEdit" then
      out[#out + 1] = pad .. "<edit '" .. tostring(val(p.value)) .. "'>"
    end
    for _, c in ipairs(o.children) do walk(c, out, o.kind == "page" and depth or depth + 1) end
  end

  SCR.text = function()
    local out = {}
    buttons = {}
    for _, r in ipairs(roots) do walk(r, out, 0) end
    if modal then
      local m = modal.p
      out[#out + 1] = "## " .. modal.kind .. ": " .. tostring(val(m.title)) ..
        (m.message and (": " .. tostring(val(m.message))) or "")
      for i, v in ipairs(m.values or {}) do out[#out + 1] = "  " .. i .. ". " .. tostring(v) end
    end
    return out
  end
  SCR.paused = function() return modal ~= nil and modal.kind ~= "message" end
  SCR.event = function(tok)
    local what, rest = string.sub(tok, 1, 1), string.sub(tok, 2)
    if what == "P" then
      local want = {}
      for i = 1, #rest, 2 do want[#want + 1] = string.char(tonumber(string.sub(rest, i, i + 1), 16)) end
      want = table.concat(want)
      SCR.text() -- the buttons on the screen now
      for _, b in ipairs(buttons) do
        if b.t == want then b.o.p.press() return 0 end
      end
      print("screens: no button '" .. want .. "' on this screen")
    elseif what == "M" and modal and modal.kind == "menu" then
      local m = modal
      modal = nil
      if m.p.set then m.p.set(tonumber(rest)) end
    elseif what == "C" and modal then
      local m = modal
      modal = nil
      if m.p.confirm then m.p.confirm() end
    elseif what == "X" and modal then
      local m = modal
      modal = nil
      if m.p.cancel then m.p.cancel() end
    elseif what == "B" then
      for _, r in ipairs(roots) do
        if r.kind == "page" and r.p.back then r.p.back() break end
      end
    elseif tok ~= "-" then
      print("screens: event '" .. tok .. "' does nothing here")
    end
    return 0
  end
  return SCR
end
