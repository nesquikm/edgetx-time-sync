-- TNS|TimeSync|TNE
-- TimeSync tool (docs/radio-tools.md): this launcher only picks the tool for the screen. EdgeTX
-- compiles a whole .lua before it runs it, and a monochrome radio has far less Lua memory than the
-- colour tool needs to compile, so each tool lives in its own file: color.lua where the lvgl module
-- exists (colour radios, EdgeTX 2.12.6+: lua/CMakeLists.txt:45-49), mono.lua otherwise.
local tool = lvgl and "color.lua" or "mono.lua"
local chunk, err = loadScript("/SCRIPTS/TOOLS/TimeSync/" .. tool)
if chunk then return chunk() end
return { run = function(event) -- a missing or broken file: say which, RTN/EXIT leaves
  lcd.clear()
  lcd.drawText(0, 0, "TimeSync: can't load", 0)
  lcd.drawText(0, 10, tool, 0)
  lcd.drawText(0, 20, string.sub(tostring(err), -21), 0)
  lcd.drawText(0, 40, "RTN/EXIT: leave", 0)
  return event == EVT_VIRTUAL_EXIT and 1 or 0
end }
