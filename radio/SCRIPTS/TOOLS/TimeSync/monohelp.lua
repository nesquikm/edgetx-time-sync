-- TimeSync monochrome tool, page Help (loaded by mono.lua, which passes T): what each menu entry
-- does. Text only: it asks the ESP32 nothing.
local T = ...

local TEXT = {
  "Status: the ESP32's firmware version, its time, the last sync and its Wi-Fi.",
  "Test clock: compares the radio's clock with the ESP32's. ENTER there sets it.",
  "Sync now: switches Wi-Fi on and gets the time from the internet. Not in flight.",
  "Networks: the Wi-Fi networks the ESP32 knows, tried from the top. Move or forget them. After a failed sync "
    .. "a change starts a new one: not in flight.",
  "Setup portal: switches on the ESP32's own Wi-Fi, to add networks from a phone. Not in flight.",
  "Setup check: the radio settings that a radio without GPS mode needs.",
  "Late retry: if the sync after power-up failed, try again every few minutes. Off by default.",
}

local help = {}

function help.lines(o)
  for i, s in ipairs(TEXT) do
    if i > 1 then o[#o + 1] = "" end
    T.wrap(o, s)
  end
end

return { help = help }
