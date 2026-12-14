-- test/lua/test_link.lua: link.lua against test/vectors/lua_link.txt, plus the client state
-- machine with mocked serial and clock. Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local recs = C.vectors()
local L = C.load_link()
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local function split_spaces(s)
  local t, pos = {}, 1
  while true do
    local sp = string.find(s, " ", pos, true)
    t[#t + 1] = string.sub(s, pos, (sp or 0) - 1)
    if not sp then return t end
    pos = sp + 1
  end
end

local function same_list(a, b)
  if #a ~= #b then return false end
  for i = 1, #a do if a[i] ~= b[i] then return false end end
  return true
end

local function kv_parse(raw)
  local t = {}
  local pos = 1
  while true do
    local semi = string.find(raw, ";", pos, true)
    local item = string.sub(raw, pos, (semi or 0) - 1)
    local eqp = assert(string.find(item, "=", 1, true), "bad kv " .. raw)
    t[C.unescape(string.sub(item, 1, eqp - 1))] = C.unescape(string.sub(item, eqp + 1))
    if not semi then return t end
    pos = semi + 1
  end
end

local function same_table(a, b)
  for k, v in pairs(a) do if b[k] ~= v then return false end end
  for k, v in pairs(b) do if a[k] ~= v then return false end end
  return true
end

local function show(t)
  local ks = {}
  for k in pairs(t or {}) do ks[#ks + 1] = k end
  table.sort(ks)
  local o = {}
  for _, k in ipairs(ks) do o[#o + 1] = k .. "=" .. tostring(t[k]) end
  return table.concat(o, ";")
end

local function word_of(tokens)
  return tokens[1] == "OK" or tokens[1] == "ER"
end

-- ---------------------------------------------------------------------------------------------
-- 1. vectors

for _, r in ipairs(recs) do
  local f, where = r.f, "vectors line " .. r.line .. " (" .. r.kind .. ")"
  if r.kind == "crc" then
    eq(L.hex4(L.crc16(f[1])), f[2], where)
    count("crc")
  elseif r.kind == "hex" then
    eq(L.enc_text(f[1]), f[2], where .. " encode")
    eq(L.dec_text(f[2]), f[1], where .. " decode")
    check(L.is_field(f[2]), where .. " is a field")
    count("hex")
  elseif r.kind == "badhex" then
    eq(L.dec_text(f[1] or ""), nil, where)
    -- also refused where a text field is expected inside a reply (NET ssid)
    if L.is_field(f[1] or "") then
      local line = L.encode_frame(3, { "OK", "0", "1", "P", "0", "0", "1", f[1] })
      eq(L.decode("NET", line), nil, where .. " in NET")
    end
    count("badhex")
  elseif r.kind == "int" then
    local v = L.dec_int(f[1])
    check(math.type(v) == "integer" and tostring(v) == f[2], where .. ": " .. f[1])
    count("int")
  elseif r.kind == "badint" then
    eq(L.dec_int(f[1] or ""), nil, where .. ": " .. tostring(f[1]))
    count("badint")
  elseif r.kind == "frame" then
    local line, id, tokens = f[1], tonumber(f[2], 16), split_spaces(f[3])
    eq(L.encode_frame(id, tokens), line, where .. " encode")
    local kind = word_of({ tokens[1] }) and "reply" or "request"
    local fr = L.parse(line, kind)
    if check(fr ~= nil, where .. " parse") then
      eq(fr.id, id, where .. " id")
      local got = { fr.word }
      for _, x in ipairs(fr.fields) do got[#got + 1] = x end
      check(same_list(got, tokens), where .. " tokens")
    end
    if kind == "request" then
      local fields = {}
      for i = 2, #tokens do fields[#fields + 1] = tokens[i] end
      eq(L.encode_request(id, tokens[1], fields), line, where .. " encode_request")
    end
    count("frame")
  elseif r.kind == "reject" then
    eq(L.parse_reply(f[1]), nil, where .. " reply parser")
    eq(L.parse(f[1], "request"), nil, where .. " request parser")
    count("reject")
  elseif r.kind == "decode" then
    local got, why = L.decode(f[2], f[1])
    local want = kv_parse(r.raw[3])
    check(got ~= nil and same_table(got, want),
      where .. ": got " .. (got and show(got) or ("nil " .. tostring(why))) .. " want " .. show(want))
    count("decode")
  elseif r.kind == "baddecode" then
    local got = L.decode(f[2], f[1])
    check(got == nil, where .. ": decoded to " .. show(got))
    count("baddecode")
  elseif r.kind == "x" then
    local req, rep = f[1], f[2]
    local fr = L.parse(req, "request")
    local cmd = "HELLO"
    if fr then
      cmd = fr.word
      eq(L.encode_request(fr.id, fr.word, fr.fields), req, where .. " request = encoder output")
      count("x request encoded")
    else
      count("x request malformed")
    end
    if rep ~= "-" then
      local rf = L.parse_reply(rep)
      if check(rf ~= nil, where .. " reply parses") then
        if fr then eq(rf.id, fr.id, where .. " reply id") end
        local d, why = L.decode(cmd, rep)
        check(d ~= nil, where .. " reply decodes for " .. cmd .. ": " .. tostring(why))
        if not fr then check(d and d.ok == "0", where .. " malformed request gets ER") end
      end
      count("x reply decoded")
    else
      check(fr == nil, where .. " only malformed requests go unanswered")
      count("x no reply")
    end
  elseif r.kind == "pace" then
    -- reply pacing (spec §3.1): pieces of at most W bytes (TIME and RXWIN, and any reply of at most
    -- 30 bytes: one whole piece) that joined are one reply to the request, decoded as without pacing
    local w = tonumber(f[1])
    local fr = L.parse(f[2], "request")
    if check(fr ~= nil, where .. " request parses") then
      local joined = table.concat(f, "", 3)
      local exempt = fr.word == "TIME" or fr.word == "RXWIN" or #joined <= 30
      for i = 3, #f do
        if exempt then
          eq(#f, 3, where .. " " .. fr.word .. " reply is one piece")
        elseif i < #f then
          eq(#f[i], w, where .. " piece " .. (i - 2) .. " is W bytes")
        else
          check(#f[i] >= 1 and #f[i] <= w, where .. " last piece is 1..W bytes")
        end
      end
      local rf = L.parse_reply(joined)
      if check(rf ~= nil, where .. " joined pieces parse") then
        eq(rf.id, fr.id, where .. " reply id")
        local d, why = L.decode(fr.word, joined)
        check(d ~= nil, where .. " reply decodes for " .. fr.word .. ": " .. tostring(why))
      end
    end
    count("pace")
  elseif r.kind ~= "resend" and r.kind ~= "udatalost" then -- resend: with the client, below;
    -- udatalost: with the sender, in test_update.lua
    check(false, where .. ": unknown record kind")
  end
end

-- vector-set sanity: every kind present
for _, k in ipairs({ "crc", "hex", "badhex", "int", "badint", "frame", "reject", "decode", "baddecode",
  "x reply decoded", "pace" }) do
  check((C.counts[k] or 0) > 0, "vectors contain " .. k)
end

-- ---------------------------------------------------------------------------------------------
-- 2. extra unit checks (mutation killers and edges the vectors don't pin)

eq(L.encode_request(1, "HELLO", {}), "TS1 0001 HELLO*59C2\n", "encode HELLO")
eq(L.encode_request(1, "hello", {}), nil, "lowercase command refused")
eq(L.encode_request(1, "ABCDEFGHI", {}), nil, "9-letter command refused")
check(L.encode_request(1, "ABCDEFGH", {}) ~= nil, "8-letter command accepted")
eq(L.parse(L.encode_frame(1, { "ABCDEFGHI" }), "request"), nil, "9-letter command refused by the parser")
check(L.parse(L.encode_frame(1, { "ABCDEFGH" }), "request") ~= nil, "8-letter command parses")
eq(L.encode_request(1, "ADD", { "a*b" }), nil, "'*' in a field refused")
eq(L.encode_request(1, "ADD", { "a b" }), nil, "space in a field refused")
eq(L.encode_request(1, "ADD", { "" }), nil, "empty field refused")
eq(L.encode_request(1, "ADD", { string.rep("A", 129) }), nil, "129-byte field refused")
check(L.encode_request(1, "ADD", { string.rep("A", 128) }) ~= nil, "128-byte field accepted")
eq(L.encode_request(1, "X", { "1", "2", "3", "4", "5" }), nil, "5 request fields refused")
check(L.encode_request(1, "X", { "1", "2", "3", "4" }) ~= nil, "4 request fields accepted")
eq(L.encode_request(0x10000, "X", {}), nil, "id > FFFF refused")
check(L.is_field("!") and L.is_field("~") and not L.is_field("\127") and not L.is_field(" "), "field charset edges")
-- line lengths: reply <= 200 bytes incl. LF, request <= 240
do
  -- "TS1 0001 OK <a> <b>*XXXX\n" is 19 + a + b bytes; "TS1 0001 ADD <a> <b>*XXXX\n" 20 + a + b
  local l200 = L.encode_frame(1, { "OK", string.rep("A", 100), string.rep("B", 81) })
  eq(#l200, 200, "200-byte reply built")
  check(L.parse_reply(l200) ~= nil, "200-byte reply accepted")
  local l201 = L.encode_frame(1, { "OK", string.rep("A", 100), string.rep("B", 82) })
  eq(#l201, 201, "201-byte reply built")
  eq(L.parse_reply(l201), nil, "201-byte reply refused")
  local r240 = L.encode_request(1, "ADD", { string.rep("A", 120), string.rep("B", 100) })
  eq(r240 and #r240, 240, "240-byte request built")
  check(L.parse(r240 or "", "request") ~= nil, "240-byte request parses")
  eq(L.encode_request(1, "ADD", { string.rep("A", 121), string.rep("B", 100) }), nil, "241-byte request refused")
  eq(L.parse(L.encode_frame(1, { "ADD", string.rep("A", 121), string.rep("B", 100) }), "request"), nil,
    "241-byte request line refused by the parser")
  -- 12 reply fields ok, 13 refused
  local t = { "OK" }
  for i = 1, 12 do t[#t + 1] = tostring(i) end
  check(L.parse_reply(L.encode_frame(2, t)) ~= nil, "12 reply fields accepted")
  t[#t + 1] = "13"
  eq(L.parse_reply(L.encode_frame(2, t)), nil, "13 reply fields refused")
end
-- the CRC is the LAST '*' (a '*' in a field is refused, not mistaken for the CRC)
eq(L.parse_reply("TS1 0001 OK*59C2*" .. L.hex4(L.crc16("TS1 0001 OK*59C2")) .. "\n"), nil, "'*' before the crc refused")
-- the trailing LF is optional to the parser, a CR is not a valid byte
check(L.parse_reply("TS1 0026 OK*F02D") ~= nil, "reply without LF parses")
eq(L.parse_reply("TS1 0026 OK*F02D\r\n"), nil, "CR inside a line refused")
-- decoded ints
eq(L.decode("STATUS", "TS1 0002 OK 1 1765000000 1764999000 DONE OFF SET S -61 686F6D65 pool.ntp.org 0 0*7F2F\n").utc,
  "1765000000", "utc string")
eq(L.dec_int("-1", 0), nil, "range lo")
eq(L.dec_int("6", nil, 5), nil, "range hi")
eq(L.dec_int("2147483646"), 2147483646, "big int")
eq(L.dec_int("1000000000"), 1000000000, "10 digits")
eq(L.dec_int("-1000000000"), -1000000000, "-10 digits")
eq(L.dec_int("10"), 10, "10")
eq(L.dec_text("0A"), "\n", "hex digit A")
eq(L.dec_text("af"), nil, "lowercase hex refused")
eq(L.enc_text("\n\255"), "0AFF", "enc uppercase")
-- ER with a non-word code, and too many ER fields
eq(L.decode("NET", L.encode_frame(8, { "ER", "R1" })), nil, "ER code must be letters")
eq(L.decode("NET", L.encode_frame(8, { "ER", "RANGE", "a", "b" })), nil, "ER takes <= 2 fields")
eq(L.decode("NOSUCHCMD", L.encode_frame(8, { "OK" })), nil, "unknown command not decoded")

-- UDATA's data field (its 2nd) may be 1..208 bytes; every other field stays <= 128 (spec §2, §7.2)
do
  local d208, d209 = string.rep("A", 208), string.rep("A", 209)
  local l = L.encode_request(1, "UDATA", { "5993", d208 })
  eq(l and #l, 234, "UDATA: the longest line is 234 bytes")
  check(L.parse(l or "", "request") ~= nil, "UDATA: 208-byte data field parses")
  eq(L.encode_request(1, "UDATA", { "5993", d209 }), nil, "UDATA: 209-byte data field refused")
  eq(L.parse(L.encode_frame(1, { "UDATA", "0", d209 }), "request"), nil, "UDATA: 209 refused by the parser")
  eq(L.encode_request(1, "UDATA", { d208, "0" }), nil, "UDATA: only the 2nd field is long")
  eq(L.parse(L.encode_frame(1, { "UDATA", string.rep("1", 129), "0" }), "request"), nil,
    "UDATA: a 129-byte 1st field refused by the parser")
  eq(L.encode_request(1, "UDATA", { "0", "A", d208 }), nil, "UDATA: a long 3rd field refused")
  eq(L.parse(L.encode_frame(1, { "UDATA", "0", "A", string.rep("B", 129) }), "request"), nil,
    "UDATA: a long 3rd field refused by the parser")
  eq(L.encode_request(1, "UBEGIN", { "1000", string.rep("A", 129) }), nil, "UBEGIN: 2nd field stays <= 128")
  eq(L.parse(L.encode_frame(1, { "UBEGIN", "1000", string.rep("A", 129) }), "request"), nil,
    "UBEGIN: 129-byte 2nd field refused by the parser")
  check(L.encode_request(1, "UBEGIN", { "1000", string.rep("A", 128) }) ~= nil, "UBEGIN: 128 ok")
  eq(L.parse_reply(L.encode_frame(1, { "OK", "1", string.rep("A", 129) })), nil, "replies: fields stay <= 128")
  eq(L.field_max("UDATA", 2), 208, "field_max UDATA 2")
  eq(L.field_max("UDATA", 1), 128, "field_max UDATA 1")
  eq(L.field_max("UDATA", 3), 128, "field_max UDATA 3")
  eq(L.field_max("ADD", 2), 128, "field_max ADD 2")
  eq(L.is_field(d208), false, "is_field default max 128")
  eq(L.is_field(d208, 208), true, "is_field max 208")
  eq(L.is_field(d209, 208), false, "is_field 209 > 208")
end
-- update replies: every shape, ER for each update command, CRSF variant
do
  -- only an NMEA build has the link (spec §7.2): any other variant is a malformed reply
  for _, v in ipairs({ "CRSF", "NOLINK", "nmea", "NMEAX" }) do
    eq(L.decode("UINFO", L.encode_frame(5, { "OK", "2.0.0", "XIAO", v, "1310720", "-", "IDLE" })), nil,
      "UINFO: variant " .. v .. " refused")
  end
  eq(L.decode("UINFO", L.encode_frame(5, { "OK", "2.0.0", "XIAO", "NMEA", "1310720", "-", "idle" })), nil,
    "UINFO: lowercase sess refused")
  for _, cmd in ipairs({ "UINFO", "UBEGIN", "UDATA", "UEND", "UAPPLY", "UABORT" }) do
    check(L.COMMANDS[cmd] ~= nil, "schema for " .. cmd)
    local e = L.decode(cmd, L.encode_frame(6, { "ER", "NOSESS" }))
    eq(e and e.err, "NOSESS", "ER decodes for " .. cmd)
  end
  eq(L.decode("UEND", L.encode_frame(6, { "OK" })).ok, "1", "UEND OK")
  eq(L.decode("UBEGIN", L.encode_frame(6, { "OK", "156", "-1" })), nil, "UBEGIN: negative count refused")
  eq(L.decode("UDATA", L.encode_frame(6, { "ER", "GAP", "12" })).detail, "12", "GAP detail")
end
-- DIAG: every enum value of res/fail/why decodes, a neighbour of each doesn't, the 12 fields are typed
do
  local function diag(over)
    local t = { "OK", "2", "RUN", "2", "3", "1", "2", "1", "-61", "686F6D65", "JOIN", "PASS", "15" }
    for k, v in pairs(over or {}) do t[k] = v end
    return L.decode("DIAG", L.encode_frame(7, t))
  end
  for _, v in ipairs({ "-", "RUN", "OK", "FAIL" }) do eq(diag({ [3] = v }) and diag({ [3] = v }).res, v, "DIAG res " .. v) end
  for _, v in ipairs({ "-", "RADIO", "NONE", "JOIN", "NTP", "WINDOW" }) do
    eq(diag({ [11] = v }) and diag({ [11] = v }).fail, v, "DIAG fail " .. v)
  end
  for _, v in ipairs({ "-", "PASS", "NOAP", "TIMEOUT", "OTHER" }) do
    eq(diag({ [12] = v }) and diag({ [12] = v }).why, v, "DIAG why " .. v)
  end
  for i, bad in pairs({ [2] = "-1", [3] = "DONE", [4] = "-1", [5] = "-1", [6] = "-1", [7] = "-1", [8] = "-1",
    [9] = "x", [10] = "686f", [11] = "TIMEOUT", [12] = "JOIN", [13] = "-1" }) do
    eq(diag({ [i] = bad }), nil, "DIAG field " .. (i - 1) .. " refuses " .. bad)
  end
  eq(diag({ [9] = "-2147483648" }).rssi, "-2147483648", "DIAG rssi is a signed int")
  eq(diag().ssid, "home", "DIAG ssid is text")
  local e = L.decode("DIAG", L.encode_frame(7, { "ER", "UNKNOWN" }))
  eq(e and e.err, "UNKNOWN", "DIAG: ER UNKNOWN from an older firmware decodes")
  count("DIAG schema")
end

-- civil time
eq(L.fmt_utc(0), "1970-01-01 00:00:00", "epoch")
eq(L.fmt_utc(1765000000), "2025-12-06 05:46:40", "fixture utc")
eq(L.fmt_utc(1764999000), "2025-12-06 05:30:00", "fixture last")
eq(L.fmt_utc(951782400), "2000-02-29 00:00:00", "2000 leap day")
eq(L.fmt_utc(1709251199), "2024-02-29 23:59:59", "2024 leap day end")
eq(L.fmt_utc(2147483647), "2038-01-19 03:14:07", "int32 max")
do -- against naive day counting, every 3 days 1970..2038
  local mdays = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }
  local y, m, d, day, bad = 1970, 1, 1, 0, 0
  while day < 24850 do
    local s = string.format("%04d-%02d-%02d 12:34:56", y, m, d)
    if day % 3 == 0 and L.fmt_utc(day * 86400 + 45296) ~= s then bad = bad + 1 end
    day = day + 1
    local leap = (y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0
    local ml = (m == 2 and leap) and 29 or mdays[m]
    d = d + 1
    if d > ml then d, m = 1, m + 1 end
    if m > 12 then m, y = 1, y + 1 end
  end
  eq(bad, 0, "civil dates vs naive count")
end

-- assembler
do
  local a = L.assembler()
  check(same_list(a.feed("TS1 00"), {}), "partial: nothing yet")
  check(same_list(a.feed("01 OK*X\r"), { "TS1 0001 OK*X" }), "CR ends a line")
  check(same_list(a.feed("\n"), {}), "the LF after CR is an empty line, dropped")
  check(same_list(a.feed("a\nb\n\nc"), { "a", "b" }), "several lines in one chunk")
  check(same_list(a.feed("\n"), { "c" }), "rest completed")
  local long = string.rep("x", 199)
  check(same_list(a.feed(long .. "\n"), { long }), "199-byte line kept")
  check(same_list(a.feed(string.rep("y", 150)), {}), "long line, part 1")
  check(same_list(a.feed(string.rep("y", 50)), {}), "long line, part 2 (200 bytes): dropped")
  check(same_list(a.feed("yyy\nok\n"), { "ok" }), "the line after a dropped one is kept")
  check(same_list(a.feed(string.rep("z", 200) .. "\nok2\n"), { "ok2" }), "200 bytes in one chunk dropped")
end
count("unit checks")

-- ---------------------------------------------------------------------------------------------
-- 3. client state machine with a mocked port

local function mock_port(t0)
  local p = { now = t0 or 1234, rx = "", tx = {}, reads = 0 }
  p.time = function() C.mem_guard() return p.now end
  p.write = function(s) p.tx[#p.tx + 1] = s end
  p.read = function() -- serialRead(): up to and including the first \n or \r, <= 256 bytes
    p.reads = p.reads + 1
    if p.rx == "" then return "" end
    local e = string.find(p.rx, "[\r\n]")
    local n = math.min(e or #p.rx, 256)
    local s = string.sub(p.rx, 1, n)
    p.rx = string.sub(p.rx, n + 1)
    return s
  end
  return p
end

local function reply(id, ...)
  return L.encode_frame(id, { ... })
end

local function new(t0)
  local p = mock_port(t0)
  local c = L.new_client(p)
  local results = {}
  local function req(cmd, fields)
    return c.request(cmd, fields or {}, function(res, r) results[#results + 1] = { res = res, req = r } end)
  end
  return p, c, results, req
end

local function idof(line) return tonumber(string.sub(line, 5, 8), 16) end

-- The resend vectors (spec §3): the same records tools/lua_link.py checks. Every send is answered
-- at once as listed (a missing answer: no reply); the clock moves one tick at a time, and a poll
-- that sends something is followed by another one at the same tick.
local function split_bar(s)
  local t, pos = {}, 1
  while true do
    local b = string.find(s, "|", pos, true)
    t[#t + 1] = string.sub(s, pos, (b or 0) - 1)
    if not b then return t end
    pos = b + 1
  end
end

for _, r in ipairs(recs) do
  if r.kind == "resend" then
    local f, where = r.f, "vectors line " .. r.line .. " (resend " .. r.f[1] .. " / " .. r.f[2] .. ")"
    local tokens, answers = split_spaces(f[1]), split_bar(f[2])
    local want = {}
    if f[3] ~= "-" then
      for _, d in ipairs(split_spaces(f[3])) do want[#want + 1] = math.tointeger(tonumber(d) * 100) end
    end
    local p, c, res, req = new(1000)
    local cmd = table.remove(tokens, 1)
    req(cmd, tokens)
    local answered, sent_at = 0, {}
    for _ = 1, 2000 do
      while answered < #p.tx do
        answered = answered + 1
        sent_at[answered] = p.now
        local a = answers[answered]
        if a and a ~= "-" then p.rx = p.rx .. L.encode_frame(idof(p.tx[answered]), split_spaces(a)) end
      end
      if #res > 0 then break end
      local before = #p.tx
      c.poll()
      if #p.tx == before and #res == 0 then p.now = p.now + 1 end
    end
    local got = res[1] and res[1].res
    local wantres = kv_parse(r.raw[4])
    check(#res == 1 and same_table(got, wantres), where .. ": got " .. show(got) .. " want " .. show(wantres))
    local gaps = {}
    for i = 2, #sent_at do gaps[#gaps + 1] = sent_at[i] - sent_at[i - 1] end
    check(same_list(gaps, want), where .. ": sends " .. table.concat(gaps, " ") .. " ticks apart, want " ..
      table.concat(want, " "))
    local same = true
    for i = 2, #p.tx do if p.tx[i] ~= p.tx[1] then same = false end end
    check(same, where .. ": the same line every time")
    count("resend")
  end
end
check((C.counts.resend or 0) > 0, "vectors contain resend")

do -- basic exchange, id from clock
  local p, c, res, req = new(1234)
  local start = c.id
  check(start >= 1 and start <= 0xFFFF, "start id in 1..FFFF")
  req("HELLO")
  eq(#p.tx, 1, "basic: sent at once")
  eq(p.tx[1], L.encode_request(start, "HELLO", {}), "basic: line")
  p.rx = reply(start, "OK", "1", "1.0.0", "XIAO", "5")
  c.poll()
  eq(#res, 1, "basic: completed")
  eq(res[1].res.fw, "1.0.0", "basic: decoded")
  check(c.idle(), "basic: idle after")
  eq(res[1].req.line, nil, "basic: line dropped after completion")
  count("client")
end

do -- different clocks give different start ids; all valid
  local seen, okr = {}, true
  for _, t in ipairs({ 0, 1, 2, 65535, 65536, 2147483647, 123456789 }) do
    local _, c = new(t)
    if c.id < 1 or c.id > 0xFFFF then okr = false end
    seen[c.id] = true
  end
  check(okr, "start ids in range for all clocks")
  local n = 0
  for _ in pairs(seen) do n = n + 1 end
  check(n >= 5, "start ids vary with the clock")
  count("client")
end

do -- timeout: same line re-sent, 3 sends, then TIMEOUT
  local p, c, res, req = new(100)
  req("STATUS")
  p.now = 199 c.poll()
  eq(#p.tx, 1, "timeout: nothing before 1 s")
  p.now = 200 c.poll()
  eq(#p.tx, 2, "timeout: re-sent at 1 s")
  eq(p.tx[2], p.tx[1], "timeout: same line, same id")
  p.now = 300 c.poll()
  eq(#p.tx, 3, "timeout: third send")
  eq(p.tx[3], p.tx[1], "timeout: still the same line")
  p.now = 399 c.poll()
  eq(#res, 0, "timeout: not yet given up")
  p.now = 400 c.poll()
  eq(#p.tx, 3, "timeout: no 4th send")
  eq(#res, 1, "timeout: gave up after 3 tries")
  eq(res[1].res.err, "TIMEOUT", "timeout: err")
  eq(res[1].res.ok, "0", "timeout: ok=0")
  count("client")
end

do -- answer to the 2nd try
  local p, c, res, req = new(0)
  req("NET", { "0" })
  p.now = 100 c.poll()
  local id = idof(p.tx[1])
  p.rx = reply(id, "OK", "0", "1", "S", "0", "0", "1", "686F6D65")
  p.now = 150 c.poll()
  eq(#res, 1, "retry: completed by the reply to try 2")
  eq(res[1].res.ssid, "home", "retry: decoded")
  count("client")
end

do -- foreign id and noise ignored
  local p, c, res, req = new(0)
  req("HELLO")
  local id = idof(p.tx[1])
  local other = L.next_id(id)
  p.rx = "garbage from a boot log\n" .. "\0\255\19TS1\n" .. reply(other, "OK", "1", "x", "XIAO", "5") ..
    string.sub(reply(id, "OK", "1", "y", "XIAO", "5"), 1, -6) .. "0000\n" -- bad crc, our id
  c.poll()
  eq(#res, 0, "noise: nothing completed")
  check(c.stats.foreign == 1 and c.stats.noise >= 3, "noise: counted (" .. c.stats.foreign .. "/" .. c.stats.noise .. ")")
  -- every reject vector line, with our id where it has one, is ignored too
  for _, r in ipairs(recs) do
    if r.kind == "reject" then p.rx = p.rx .. r.f[1] end
  end
  for _ = 1, 10 do c.poll() end
  eq(#res, 0, "noise: reject vectors ignored")
  p.rx = reply(id, "OK", "1", "z", "XIAO", "5")
  c.poll()
  eq(#res, 1, "noise: then our reply completes")
  eq(res[1].res.fw, "z", "noise: the right one")
  count("client")
end

-- Bench, 2026-12-13: framing-error junk on a real radio's port until the ESP32's pin switch
-- (auto mode: NMEA at 9600 read at 115200, ~120 bytes per 50 ms), then LF LF and the reply (spec §1.1).
-- The client takes the reply without a re-send; if the LFs were lost and the reply came glued to the
-- junk, a re-send gets it. Either way the right reply, never TIMEOUT.
do
  for _, kind in ipairs(C.JUNK_KINDS) do
    for _, lfs in ipairs({ "\n\n", "" }) do
      local p, c, res, req = new(1000)
      req("HELLO")
      local id = idof(p.tx[1])
      for i = 1, 6 do -- 0.3 s of junk before the switch
        p.rx = p.rx .. C.JUNK[kind](i, 120)
        c.poll()
        p.now = p.now + 5
      end
      p.rx = p.rx .. lfs .. reply(id, "OK", "1", "1.0.0", "XIAO", "5")
      local answered = 1
      for _ = 1, 400 do
        if #res > 0 then break end
        c.poll()
        while answered < #p.tx do -- a re-send: the pin has switched, the reply comes clean
          answered = answered + 1
          p.rx = p.rx .. reply(idof(p.tx[answered]), "OK", "1", "1.0.0", "XIAO", "5")
        end
        p.now = p.now + 1
      end
      local what = "junk before the switch (" .. kind .. (lfs == "" and ", LFs lost" or "") .. ")"
      check(#res == 1 and res[1].res.ok == "1" and res[1].res.fw == "1.0.0",
        what .. ": the reply taken: " .. tostring(res[1] and res[1].res.err))
      if lfs ~= "" and kind ~= "random" then eq(#p.tx, 1, what .. ": no re-send needed") end
      check(#p.tx <= 2, what .. ": one re-send at most (" .. #p.tx .. " sends)")
    end
  end
  count("client")
end

-- Bench, 2026-12-14: the pin switch's lone LF just before the 1 s timeout, the reply 100 ms after it
-- (spec §1.1). The re-send went out during the firmware's settle wait and got a reply of its own: a
-- wasted try and a second reply on the wire. A lone LF holds the timeout off for 200 ms, once per send.
do
  for _, off in ipairs({ 0, 5, 10, 15 }) do
    local p, c, res, req = new(1000)
    req("HELLO")
    while p.now < 1300 and #res == 0 do
      if p.now == 1100 - off then p.rx = p.rx .. "\n" end
      if p.now == 1100 - off + 10 then -- the reply, and one to each line read during the settle wait
        local out = "\n"
        for i = 1, #p.tx do out = out .. reply(idof(p.tx[i]), "OK", "1", "1.0.0", "XIAO", "5") end
        p.rx = p.rx .. out
      end
      c.poll()
      p.now = p.now + 5
    end
    local what = "settle LF " .. (off * 10) .. " ms before the timeout"
    eq(#p.tx, 1, what .. ": no re-send")
    check(#res == 1 and res[1].res.ok == "1" and res[1].res.fw == "1.0.0", what .. ": the reply taken")
  end
  -- CR LF line ends (NMEA, wrong wiring) are no switch, and a hold-off is once per send
  for _, noise in ipairs({ "$GPGGA,1*00\r\n", "\n" }) do
    local p, c, _, req = new(1000)
    req("HELLO")
    local sent = {}
    while p.now < 1400 do
      p.rx = p.rx .. noise
      local n = #p.tx
      c.poll()
      if #p.tx > n then sent[#sent + 1] = p.now end
      p.now = p.now + 5
    end
    local what = noise == "\n" and "LFs every 50 ms" or "CR LF noise"
    eq(sent[1], noise == "\n" and 1120 or 1100, what .. ": the re-send at " .. (noise == "\n" and "1.2 s" or "1 s"))
    eq(sent[2] and sent[2] - sent[1], noise == "\n" and 120 or 100, what .. ": the next one 1 s later (+ the hold-off)")
  end
  count("client")
end

do -- partial chunks reassembled over several polls; CRLF
  local p, c, res, req = new(0)
  req("HELLO")
  local id = idof(p.tx[1])
  local line = reply(id, "OK", "1", "1.0.0", "XIAO", "5")
  for i = 1, #line, 7 do
    p.rx = p.rx .. string.sub(line, i, i + 6)
    c.poll()
    if i + 7 <= #line then eq(#res, 0, "chunks: not complete at " .. i) end
  end
  eq(#res, 1, "chunks: complete")
  req("HELLO")
  local id2 = idof(p.tx[2])
  p.rx = string.sub(reply(id2, "OK", "1", "2", "XIAO", "5"), 1, -2) .. "\r\n"
  c.poll()
  eq(#res, 2, "CRLF: complete")
  eq(res[2].res.fw, "2", "CRLF: decoded")
  count("client")
end

do -- ER WAIT and ER RATE: re-send the same line after 0.5 s / 1 s
  local p, c, res, req = new(1000)
  req("UP", { "2", "776F726B" })
  local id = idof(p.tx[1])
  p.rx = reply(id, "ER", "WAIT")
  c.poll()
  eq(#res, 0, "WAIT: not completed")
  p.now = 1049 c.poll()
  eq(#p.tx, 1, "WAIT: not before 0.5 s")
  p.now = 1050 c.poll()
  eq(#p.tx, 2, "WAIT: re-sent at 0.5 s")
  eq(p.tx[2], p.tx[1], "WAIT: same line")
  p.rx = reply(id, "ER", "RATE")
  c.poll()
  p.now = 1149 c.poll()
  eq(#p.tx, 2, "RATE: not before 1 s")
  p.now = 1150 c.poll()
  eq(#p.tx, 3, "RATE: re-sent at 1 s")
  eq(p.tx[3], p.tx[1], "RATE: same line")
  p.rx = reply(id, "OK", "1")
  c.poll()
  eq(#res, 1, "WAIT/RATE: then OK")
  eq(res[1].res.slot, "1", "WAIT/RATE: decoded")
  -- timeout after a WAIT re-send still counts from that send
  req("SYNC")
  local id2 = idof(p.tx[4])
  p.rx = reply(id2, "ER", "WAIT") c.poll()
  p.now = p.now + 50 c.poll()
  eq(#p.tx, 5, "WAIT then: re-sent")
  p.now = p.now + 99 c.poll()
  eq(#p.tx, 5, "WAIT then: timeout counted from the re-send")
  p.now = p.now + 1 c.poll()
  eq(#p.tx, 6, "WAIT then: timeout re-send")
  count("client")
end

do -- WAIT is bounded
  local p, c, res, req = new(0)
  req("FORGET", { "1", "776F726B" })
  local id = idof(p.tx[1])
  for i = 1, L.MAX_WAITS do
    p.rx = reply(id, "ER", "WAIT") c.poll()
    p.now = p.now + 50 c.poll()
    eq(#p.tx, i + 1, "WAIT bound: re-send " .. i)
  end
  p.rx = reply(id, "ER", "WAIT") c.poll()
  eq(#res, 1, "WAIT bound: gives up")
  eq(res[1].res.err, "WAIT", "WAIT bound: reports WAIT")
  count("client")
end

do -- ER CRC: re-send at once, bounded by the tries; other ER completes at once
  local p, c, res, req = new(0)
  req("HELLO")
  local id = idof(p.tx[1])
  p.rx = reply(id, "ER", "CRC") c.poll()
  eq(#p.tx, 2, "CRC: re-sent at once")
  p.rx = reply(id, "ER", "FORMAT") c.poll()
  eq(#p.tx, 3, "FORMAT: re-sent at once")
  p.rx = reply(id, "ER", "CRC") c.poll()
  eq(#p.tx, 3, "CRC: no 4th send")
  eq(res[1] and res[1].res.err, "CRC", "CRC: reported after 3 tries")
  req("NET", { "9" })
  p.rx = reply(idof(p.tx[4]), "ER", "RANGE") c.poll()
  eq(res[2] and res[2].res.err, "RANGE", "RANGE: completes at once")
  eq(#p.tx, 4, "RANGE: no re-send")
  count("client")
end

do -- id wrap FFFF -> 0001, ids count up, one in flight, queue
  local p, c, res, req = new(0)
  c.id = 0xFFFE
  req("HELLO") req("STATUS") req("NET", { "0" })
  eq(#p.tx, 1, "queue: one in flight")
  eq(idof(p.tx[1]), 0xFFFE, "ids: FFFE")
  p.rx = reply(0xFFFE, "OK", "1", "1", "XIAO", "5") c.poll()
  eq(#p.tx, 2, "queue: next sent after the reply")
  eq(idof(p.tx[2]), 0xFFFF, "ids: FFFF")
  p.rx = reply(0xFFFF, "OK", "0", "0", "0", "NONETS", "OFF", "OPEN", "-", "0", "-", "-", "0", "0") c.poll()
  eq(idof(p.tx[3]), 0x0001, "ids: wrap to 0001")
  eq(string.sub(p.tx[3], 1, 14), "TS1 0001 NET 0", "ids: wrapped line")
  eq(res[2].res.state, "NONETS", "queue: STATUS decoded")
  -- a late duplicate of the previous reply (id FFFF) is ignored by the request in flight
  p.rx = reply(0xFFFF, "OK", "0", "0", "0", "NONETS", "OFF", "OPEN", "-", "0", "-", "-", "0", "0") c.poll()
  eq(#res, 2, "late duplicate ignored")
  eq(L.next_id(0xFFFF), 1, "next_id wrap")
  eq(L.next_id(0), 1, "next_id 0")
  eq(L.next_id(0x1233), 0x1234, "next_id +1")
  count("client")
end

do -- a reply that decodes badly for its command: BADREPLY; bad request: nothing sent
  local p, c, res, req = new(0)
  req("FORGET", { "1", "776F726B" })
  p.rx = reply(idof(p.tx[1]), "OK", "1") c.poll()
  eq(res[1] and res[1].res.err, "BADREPLY", "BADREPLY")
  local ok = req("ADD", { "a b" })
  eq(ok, nil, "bad field: refused")
  eq(#p.tx, 1, "bad field: nothing sent")
  check(c.idle(), "bad field: nothing queued")
  count("client")
end

do -- reads per poll are bounded; a reply that arrived during a modal wins over the timeout
  local p, c, res, req = new(0)
  req("HELLO")
  local id = idof(p.tx[1])
  p.rx = string.rep("noise\n", 40)
  p.reads = 0
  c.poll()
  eq(p.reads, L.MAX_READS, "reads per poll bounded")
  p.rx = reply(id, "OK", "1", "1", "XIAO", "5")
  p.now = 500 -- long after the deadline (run() was paused)
  for _ = 1, 4 do c.poll() end
  eq(#res, 1, "late poll: completed once")
  eq(res[1].res.ok, "1", "late poll: by the reply, not a timeout")
  count("client")
end

do -- PORTAL OPEN: a lost OK, the re-send gets ER PORTAL = success; on the first try it is an error
  local p, c, res, req = new(0)
  req("PORTAL", { "OPEN" })
  eq(p.tx[1], L.encode_request(idof(p.tx[1]), "PORTAL", { "OPEN" }), "portal: PORTAL OPEN line")
  check(string.match(p.tx[1], "^TS1 %x%x%x%x PORTAL OPEN%*%x%x%x%x\n$") ~= nil, "portal: line shape")
  p.now = 100 c.poll() -- the OK was lost: re-send
  eq(#p.tx, 2, "portal: re-sent")
  p.rx = reply(idof(p.tx[1]), "ER", "PORTAL") c.poll()
  eq(res[1] and res[1].res.ok, "1", "portal: ER PORTAL after a re-send is success")
  req("PORTAL", { "OPEN" })
  p.rx = reply(idof(p.tx[3]), "ER", "PORTAL") c.poll()
  eq(res[2] and res[2].res.err, "PORTAL", "portal: ER PORTAL on the first try is reported")
  req("STATUS")
  p.now = p.now + 100 c.poll()
  p.rx = reply(idof(p.tx[4]), "ER", "PORTAL") c.poll()
  eq(res[3] and res[3].res.err, "PORTAL", "portal: another command's ER PORTAL after a re-send stays an error")
  req("PORTAL", { "OPEN" })
  p.rx = reply(idof(p.tx[6]), "OK") c.poll()
  eq(res[4] and res[4].res.ok, "1", "portal: OK")
  eq(res[4] and res[4].res.already, nil, "portal: plain OK")
  eq(L.decode("PORTAL", L.encode_frame(9, { "OK", "OPEN" })), nil, "portal: OK with fields refused")
  local bz = L.decode("PORTAL", L.encode_frame(9, { "ER", "NOPORTAL" }))
  eq(bz and bz.err, "NOPORTAL", "portal: ER NOPORTAL decodes")
  count("client")
end

do -- cancel_all: no callback, late reply ignored
  local p, c, res, req = new(0)
  req("HELLO") req("STATUS")
  local id = idof(p.tx[1])
  c.cancel_all()
  check(c.idle(), "cancel: idle")
  p.rx = reply(id, "OK", "1", "1", "XIAO", "5") c.poll()
  p.now = 1000 c.poll()
  eq(#res, 0, "cancel: no callbacks")
  eq(#p.tx, 1, "cancel: nothing more sent")
  count("client")
end

do -- the whole fixture conversation through the client: each x record's reply completes it
  local p, c, res, req = new(0)
  local done = 0
  for _, r in ipairs(recs) do
    if r.kind == "x" then
      local fr = L.parse(r.f[1], "request")
      if fr and r.f[2] ~= "-" then
        c.id = fr.id
        local before = #res
        req(fr.word, fr.fields)
        eq(p.tx[#p.tx], r.f[1], "fixture via client: request line " .. r.line)
        p.rx = r.f[2]
        c.poll()
        if eq(#res, before + 1, "fixture via client: completed " .. r.line) then
          local got = res[#res].res
          check(got.err ~= "BADREPLY" and got.err ~= "TIMEOUT", "fixture via client: decoded " .. r.line)
          done = done + 1
        end
      end
    end
  end
  check(done > 40, "fixture via client: " .. done .. " exchanges")
  C.counts["client fixture exchanges"] = done
  count("client")
end

do -- heard: the time of the last line that parsed, any id (a late reply proves the ESP32 is there)
  local p, c, res, req = new(100)
  eq(c.heard, 100, "heard: starts at the client's creation")
  req("HELLO")
  p.now = 150 p.rx = "garbage\n" c.poll()
  eq(c.heard, 100, "heard: noise doesn't count")
  p.now = 160 p.rx = reply(0x1234, "OK", "1") c.poll()
  eq(c.heard, 160, "heard: a foreign reply counts")
  eq(#res, 0, "heard: ... without completing the request")
  local function run_to(t) while p.now < t do p.now = p.now + 10 c.poll() end end
  run_to(200) -- HELLO's re-send after the foreign reply: the silence counts from there
  eq(c.heard, 200, "heard: a send after a reply starts the silence")
  run_to(400) -- the last try, then TIMEOUT: unanswered re-sends don't restart the count
  eq(res[1] and res[1].res.err, "TIMEOUT", "heard: HELLO timed out")
  eq(c.heard, 200, "heard: unanswered re-sends don't restart the count")
  req("HELLO") -- right after the timeout: the same silence goes on
  eq(c.heard, 200, "heard: a request right after a timeout continues the silence")
  run_to(800)
  run_to(9000) req("HELLO") -- a minute later, nothing sent since: an idle spell isn't silence
  eq(c.heard, 9000, "heard: the first send after an idle spell starts the count")
  count("client")
end

do -- port.whole: RXWIN 0 before the first request only, its reply ignored
  local p = mock_port(0)
  p.whole = true
  local c = L.new_client(p)
  local res = {}
  c.request("HELLO", {}, function(r) res[#res + 1] = r end)
  eq(#p.tx, 2, "whole: two lines")
  local w = L.parse(p.tx[1], "request")
  check(w and w.word == "RXWIN" and w.fields[1] == "0" and #w.fields == 1, "whole: RXWIN 0 first")
  local h = L.parse(p.tx[2], "request")
  check(h and h.word == "HELLO" and h.id ~= w.id, "whole: then the request, its own id")
  p.rx = reply(w.id, "ER", "UNKNOWN") .. reply(h.id, "OK", "1", "1.0", "XIAO", "5") c.poll()
  eq(#res, 1, "whole: RXWIN's ER UNKNOWN ignored")
  eq(res[1].ok, "1", "whole: HELLO answered")
  c.request("STATUS", {}, function(r) res[#res + 1] = r end)
  eq(#p.tx, 3, "whole: no RXWIN before the second request")
  -- a timeout with nothing at all: re-sent as it was, no RXWIN
  p.now = 100 c.poll()
  eq(#p.tx, 4, "whole: plain re-send after a silent timeout")
  eq(p.tx[4], p.tx[3], "whole: the same line")
  -- a timeout that ended in a cut reply (a window someone else left): RXWIN 0, then the re-send;
  -- the cut piece is dropped, so the whole reply that follows parses
  local sid = idof(p.tx[3])
  local full = reply(sid, "OK", "1", "1765000000", "1764999000", "DONE", "OFF", "SET", "S", "-61", "686F6D65",
    "pool.ntp.org", "0", "0")
  p.rx = string.sub(full, 1, 24) c.poll()
  p.now = 200 c.poll()
  eq(#p.tx, 6, "whole: RXWIN 0 and the re-send after a cut reply")
  local w2 = L.parse(p.tx[5], "request")
  check(w2 and w2.word == "RXWIN" and w2.fields[1] == "0", "whole: RXWIN 0 again")
  eq(p.tx[6], p.tx[3], "whole: then the same line")
  p.rx = reply(w2.id, "OK", "0") .. full c.poll()
  eq(#res, 2, "whole: answered")
  eq(res[2].ok, "1", "whole: the whole reply parsed (no piece glued in front)")
  eq(res[2].state, "DONE", "whole: its fields")
  count("client")
end

do -- a reply arriving right at the deadline is not a cut one: its rest still answers the request
  local p = mock_port(0)
  p.whole = true
  local c = L.new_client(p)
  local res = {}
  c.request("STATUS", {}, function(r) res[#res + 1] = r end)
  local n0 = #p.tx
  local sid = idof(p.tx[n0])
  local full = reply(sid, "OK", "1", "1765000000", "1764999000", "DONE", "OFF", "SET", "S", "-61", "686F6D65",
    "pool.ntp.org", "0", "0")
  p.now = 100 p.rx = string.sub(full, 1, 40) c.poll() -- the deadline's poll reads the reply's start
  eq(#p.tx, n0 + 1, "arriving: just the re-send, no RXWIN 0 (nothing was cut)")
  p.now = 102 p.rx = string.sub(full, 41) c.poll()
  eq(#res, 1, "arriving: answered")
  eq(res[1] and res[1].ok, "1", "arriving: the reply kept whole")
  count("client")
end

do -- without port.whole (the update transfer's client, tools that set a window): no RXWIN, but a cut
   -- piece is still dropped at the timeout
  local p, c, res, req = new(0)
  req("STATUS")
  eq(#p.tx, 1, "not whole: no RXWIN")
  local sid = idof(p.tx[1])
  local full = reply(sid, "OK", "1", "1765000000", "1764999000", "DONE", "OFF", "SET", "S", "-61", "686F6D65",
    "pool.ntp.org", "0", "0")
  p.rx = string.sub(full, 1, 24) c.poll()
  p.now = 100 c.poll()
  eq(#p.tx, 2, "not whole: just the re-send")
  p.rx = full c.poll()
  eq(#res, 1, "not whole: answered") eq(res[1] and res[1].res.ok, "1", "not whole: parsed")
  count("client")
end

C.report("test_link")
