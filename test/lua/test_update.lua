-- test/lua/test_update.lua: update.lua (docs/lua-link.md §7) on a host Lua: base64, the image
-- checks of §7.1, the file listing with a mocked EdgeTX io/fstat/dir, and the sender of §7.3
-- against a fake ESP32 over a strict model of the radio's serial port:
--   * TX FIFO 511 usable bytes (a 512-byte ring that keeps one slot free), drained by the UART at 115200 baud (11.52 bytes/ms); bytes that don't
--     fit are DROPPED (counted: normal operation must never drop one);
--   * the ESP32's 128-byte RX FIFO overflows while it writes flash (bytes lost, as with the IDF
--     driver), so a line sent after a sector chunk before its reply would be damaged; before each
--     sector write it first waits for the NMEA task (0..120 ms, deterministic, mean ~55 ms);
--   * RX: a 512-byte ring (laps are counted: must never happen);
--   * run() about every 50 ms (optionally jittered, at any phase of the 10 ms getTime() tick).
-- Run via test/lua/run.sh.

local C = dofile((os.getenv("TSYNC_ROOT") or ".") .. "/test/lua/common.lua")
local L = C.load_link()
local U = C.load_update()
C.drop_string_metatable()
local check, eq, count = C.check, C.eq, C.count

local function has(s, needle) return type(s) == "string" and string.find(s, needle, 1, true) ~= nil end

local unb64 = C.unb64

-- ---------------------------------------------------------------------------------------------
-- 1. base64

do
  local rfc = { { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" }, { "foob", "Zm9vYg==" },
    { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" } }
  for _, v in ipairs(rfc) do eq(U.b64(v[1]), v[2], "b64 RFC 4648 '" .. v[1] .. "'") end
  eq(U.b64("\xE9\x01\x02"), "6QEC", "b64 vector UDATA 5994")
  local all = {}
  for i = 0, 155 do all[#all + 1] = string.char(i) end
  local s156 = table.concat(all)
  -- the vectors' UDATA 0 line carries bytes 0..155
  local want
  for _, r in ipairs(C.vectors()) do
    if r.kind == "frame" and string.find(r.f[3], "^UDATA 0 ") then want = string.sub(r.f[3], 9) end
  end
  eq(U.b64(s156), want, "b64 of bytes 0..155 = the vectors' UDATA 0 field")
  eq(#U.b64(s156), 208, "156 bytes -> 208 characters")
  eq(U.b64("\255\255\255"), "////", "b64 high bits")
  eq(U.b64("\0\0\0"), "AAAA", "b64 zeros")
  eq(U.b64("\251\239\190"), "++++", "b64 '+'")
  -- every byte value, every length mod 3, round trip through the strict decoder
  local bad = 0
  local seed = 12345
  for len = 0, 160 do
    local t = {}
    for i = 1, len do
      seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
      t[i] = string.char((seed >> 16) & 255)
    end
    local s = table.concat(t)
    local e = U.b64(s)
    if unb64(e) ~= s or #e ~= (len + 2) // 3 * 4 or string.find(e, "[^A-Za-z0-9+/=]") then bad = bad + 1 end
  end
  for b = 0, 255 do
    for _, s in ipairs({ string.char(b), string.char(b, 255 - b), string.char(b, 0, 255 - b) }) do
      if unb64(U.b64(s)) ~= s then bad = bad + 1 end
    end
  end
  eq(bad, 0, "b64 round trips (strict decoder)")
  eq(unb64("Zh=="), nil, "the strict decoder refuses non-zero unused bits")
  count("base64")
end

-- ---------------------------------------------------------------------------------------------
-- 2. sector chunks

do
  eq(U.is_sector(25, 6000), false, "chunk 25 is no sector chunk")
  eq(U.is_sector(26, 6000), true, "chunk 26 fills the first 4 KB sector")
  eq(U.is_sector(0, 6000), false, "chunk 0 is no sector chunk")
  eq(U.is_sector(5999, 6000), true, "the last chunk is a sector chunk")
  eq(U.is_sector(0, 1), true, "a single chunk is the last")
  local bad, n = 0, 0
  for k = 0, 5999 do
    local crosses = (156 * (k + 1)) // 4096 > (156 * k) // 4096
    if U.is_sector(k, 6000) ~= (crosses or k == 5999) then bad = bad + 1 end
    if U.is_sector(k, 6000) then n = n + 1 end
  end
  eq(bad, 0, "is_sector = the spec's formula")
  eq(n, 6000 * 156 // 4096 + 1, "one sector chunk per 4 KB, plus the last")
  count("sector chunks")
end

local le32, desc, make_image = C.le32, C.desc, C.make_image

local INFO = { ok = "1", fw = "1.0.0", board = "XIAO", variant = "NMEA", max = "1310720", boot = "-", sess = "IDLE" }

-- ---------------------------------------------------------------------------------------------
-- 3. the descriptor and the head

do
  local d = U.parse_desc(desc("SUPERMINI", "CRSF", "1.1.0+1a2b3c4"))
  check(d and d.board == "SUPERMINI" and d.variant == "CRSF" and d.version == "1.1.0+1a2b3c4", "desc parsed")
  check(U.parse_desc(desc("OTHER", "NMEA", string.rep("v", 32))) ~= nil, "desc: 32-byte version")
  eq(U.parse_desc(desc("OTHER", "NMEA", string.rep("v", 33))), nil, "desc: 33-byte version refused")
  eq(U.parse_desc(desc("PICO", "NMEA", "1")), nil, "desc: unknown board")
  eq(U.parse_desc(desc("XIAO", "SERIAL", "1")), nil, "desc: unknown variant")
  eq(U.parse_desc(string.sub(desc("XIAO", "NMEA", "1"), 1, 63)), nil, "desc: 63 bytes")
  eq(U.parse_desc("TSYNC-IMAGE 1 XIAO NMEA " .. string.rep("v", 40)), nil, "desc: no NUL")
  eq(U.parse_desc(string.sub(desc("XIAO", "NMEA", "1.0"), 1, 63) .. "x"), nil, "desc: junk after the NULs")
  local s = "TSYNC-IMAGE 1 XIAO NMEA 1.0\0x"
  eq(U.parse_desc(s .. string.rep("\0", 64 - #s)), nil, "desc: a byte after the first NUL")
  eq(U.parse_desc(desc("XIAO", "NMEA", "1*0")), nil, "desc: '*' in the version")
  eq(U.parse_desc(desc("XIAO", "NMEA", "1\1270")), nil, "desc: DEL in the version")
  eq(U.parse_desc(desc("XIAO", "NMEA", "1\0310")), nil, "desc: control byte in the version")
  check(U.parse_desc(desc("XIAO", "NMEA", "!~")) ~= nil, "desc: version charset edges")
  eq(U.parse_desc(desc("XIAO", "NMEA", "1.0 x")), nil, "desc: a space in the version")
  eq(U.parse_desc(desc("XIAO", "NMEA", "")), nil, "desc: empty version")
  eq(U.parse_desc("TSYNC-IMAGE 2 XIAO NMEA 1.0" .. string.rep("\0", 37)), nil, "desc: descriptor version 2")
  eq(U.parse_desc("TSYNC-IMAGE 1  XIAO NMEA 1.0" .. string.rep("\0", 36)), nil, "desc: double space")
  eq(U.parse_desc("XSYNC-IMAGE 1 XIAO NMEA 1.0" .. string.rep("\0", 37)), nil, "desc: magic")
  eq(U.parse_desc("TSYNC-IMAGE 1 XIAO NMEA 1.0 " .. string.rep("\0", 36)), nil, "desc: trailing space")
  eq(U.parse_desc("TSYNC-IMAGE 1 XIAO NMEA" .. string.rep("\0", 41)), nil, "desc: no version")
  count("descriptor")

  local function verdict(o, info, size)
    local img = make_image(o)
    return U.check_head(string.sub(img, 1, 352), size or #img, info or INFO)
  end
  local v = verdict({})
  check(v.ok and v.board == "XIAO" and v.variant == "NMEA" and v.version == "2.0.0+abc1234", "head: ok")
  local function why(o, info, size)
    local r = verdict(o, info, size)
    return (not r.ok) and r.why or "OK"
  end
  check(has(why({ patch = { [0] = "\xE8" } }), "not an ESP32 firmware image"), "head: magic")
  check(has(why({ segs = 0 }), "segment count"), "head: 0 segments")
  check(has(why({ segs = 17 }), "segment count"), "head: 17 segments")
  eq(why({ segs = 16 }), "OK", "head: 16 segments")
  eq(why({ segs = 1 }), "OK", "head: 1 segment")
  check(has(why({ patch = { [12] = "\x00\x00" } }), "ESP32-C3"), "head: chip id ESP32")
  check(has(why({ patch = { [12] = "\x05\x01" } }), "ESP32-C3"), "head: chip id high byte")
  check(has(why({ patch = { [23] = "\x00" } }), "SHA-256"), "head: no hash appended")
  check(has(why({ patch = { [23] = "\x02" } }), "SHA-256"), "head: hash flag 2")
  -- a merged image starts with the bootloader: its first segment loads to RAM, no app descriptor
  check(has(why({ patch = { [24] = le32(0x3FCD5820) } }), "merged-*.bin"), "head: bootloader (RAM segment)")
  check(has(why({ patch = { [24] = le32(0x3BFFFFFF) } }), "merged-*.bin"), "head: segment below flash data")
  check(has(why({ patch = { [24] = le32(0x3C800000) } }), "merged-*.bin"), "head: segment above flash data")
  eq(why({ patch = { [24] = le32(0x3C000000) } }), "OK", "head: segment at 0x3C000000")
  eq(why({ patch = { [24] = le32(0x3C7FFFFF) } }), "OK", "head: segment at 0x3C7FFFFF")
  check(has(why({ patch = { [24] = le32(0xBC000020) } }), "merged-*.bin"), "head: address >= 2^31")
  check(has(why({ patch = { [28] = le32(319) } }), "merged-*.bin"), "head: first segment 319 bytes")
  eq(why({ patch = { [28] = le32(320) } }), "OK", "head: first segment 320 bytes")
  -- the length is unsigned 32-bit, as on the ESP32 and in tools/lua_link.py (spec §7.1): a 32-bit
  -- Lua integer reads 2^31 and up as negative, which must not refuse it
  eq(why({ patch = { [28] = le32(0x80000000) } }), "OK", "head: segment length 2^31")
  eq(why({ patch = { [28] = le32(0xFFFFFFFF) } }), "OK", "head: segment length 2^32 - 1")
  eq(why({ patch = { [28] = le32(0x00010000) } }), "OK", "head: segment length 2^16 (low half 0)")
  eq(why({ patch = { [28] = le32(0x0001013F) } }), "OK", "head: segment length 2^16 + 319")
  check(has(why({ patch = { [28] = le32(0) } }), "merged-*.bin"), "head: first segment 0 bytes")
  check(has(why({ patch = { [24] = le32(0x3C80FFFF) } }), "merged-*.bin"), "head: segment at 0x3C80FFFF")
  check(has(why({ patch = { [24] = le32(0x7C000000) } }), "merged-*.bin"), "head: address, high bit of the top half")
  check(has(why({ patch = { [24] = le32(0x3D000000) } }), "merged-*.bin"), "head: segment at 0x3D000000")
  check(has(why({ patch = { [32] = "\x32\x54\xCD\xAC" } }), "merged-*.bin"), "head: app desc magic")
  check(has(why({ patch = { [32] = "\x33" } }), "merged-*.bin"), "head: app desc magic, first byte")
  check(has(why({ desc = string.rep("\0", 64) }), "no TimeSync descriptor"), "head: no descriptor")
  eq(why({ board = "SUPERMINI" }), "for SUPERMINI, this ESP32 is a XIAO", "head: wrong board")
  check(has(why({ variant = "CRSF" }), "CRSF build"), "head: CRSF build")
  eq(why({ variant = "NOLINK" }), "built without the Lua link: you'd lose this tool's access", "head: NOLINK build")
  check(U.parse_desc(desc("XIAO", "NOLINK", "1.0")) ~= nil, "desc: NOLINK variant parses")
  check(has(why({}, { board = "XIAO", variant = "CRSF", max = "1310720" }), "NMEA build, this ESP32 runs CRSF"),
    "head: NMEA image onto a CRSF one")
  eq(why({ size = 20000 }, { board = "XIAO", variant = "NMEA", max = "19999" }), "too big: max 19999 bytes", "head: too big")
  eq(why({ size = 20000 }, { board = "XIAO", variant = "NMEA", max = "20000" }), "OK", "head: exactly max")
  eq(why({}, { board = "XIAO", variant = "NMEA", max = "0" }), "too big: max 0 bytes", "head: no slot")
  eq(why({ size = 384 }), "OK", "head: 384 bytes")
  check(has(why({ size = 384 }, nil, 383), "too small"), "head: 383 bytes")
  check(has(U.check_head(string.rep("\0", 351), 400, INFO).why, "too small"), "head: short head")
  count("head")
end

local function new_fs(files, missing) return C.new_fs(files, missing, U.FOLDER) end

-- ---------------------------------------------------------------------------------------------
-- 4. listing

do
  local P = U.FOLDER
  local good = make_image({ version = "2.0.0" })
  local files = {
    [P .. "firmware-xiao_esp32c3.bin"] = good,
    [P .. "B-UPPER.BIN"] = make_image({ version = "2.0.1" }),
    [P .. "merged-xiao_esp32c3.bin"] = make_image({ patch = { [24] = le32(0x3FCD5820) } }),
    -- boot_app0 (otadata: one entry, sequence 1 and its CRC; 0xFF elsewhere), then the app at 0x2000
    [P .. "update-xiao_esp32c3.bin"] = "\1\0\0\0" .. string.rep("\255", 24) .. "\x9A\x98\x43\x47" ..
      string.rep("\255", 0x1000 - 32) .. "\0\0\0\0" .. string.rep("\255", 0x1000 - 4) .. good,
    [P .. "firmware-supermini_esp32c3.bin"] = make_image({ board = "SUPERMINI" }),
    [P .. "firmware-xiao_esp32c3_crsf.bin"] = make_image({ variant = "CRSF" }),
    [P .. "tiny.bin"] = string.rep("\xE9", 100),
    [P .. "readme.txt"] = "hello",
    [P .. "._firmware-xiao_esp32c3.bin"] = string.rep("\0", 4096),
    [P .. ".bin"] = good,
    [P .. "notbin.binx"] = good,
    ["/elsewhere/firmware.bin"] = good,
  }
  local F = new_fs(files)
  local list, found = U.list(F.fs, INFO)
  eq(found, 7, "list: 7 .bin files (case-insensitive; no ._ files, no '.bin', no .binx)")
  local names = {}
  for i, v in ipairs(list) do names[i] = v.name end
  eq(table.concat(names, ","), "B-UPPER.BIN,firmware-supermini_esp32c3.bin,firmware-xiao_esp32c3.bin," ..
    "firmware-xiao_esp32c3_crsf.bin,merged-xiao_esp32c3.bin,tiny.bin,update-xiao_esp32c3.bin",
    "list: sorted by name")
  local by = {}
  for _, v in ipairs(list) do by[v.name] = v end
  check(by["firmware-xiao_esp32c3.bin"].ok and by["firmware-xiao_esp32c3.bin"].version == "2.0.0", "list: good one ok")
  eq(by["firmware-xiao_esp32c3.bin"].hash, string.sub(good, -32), "list: hash = the last 32 bytes")
  eq(by["firmware-xiao_esp32c3.bin"].size, #good, "list: size from fstat")
  eq(by["firmware-xiao_esp32c3.bin"].path, P .. "firmware-xiao_esp32c3.bin", "list: path")
  check(by["B-UPPER.BIN"].ok, "list: upper-case .BIN ok")
  check(has(by["merged-xiao_esp32c3.bin"].why, "merged-*.bin starts with the bootloader"), "list: merged explained")
  eq(by["update-xiao_esp32c3.bin"].why, U.UPDATEBIN, "list: update-*.bin explained")
  check(has(U.UPDATEBIN, "0xe000") and has(U.UPDATEBIN, "firmware-<env>.bin"), "update-*.bin: points to firmware-<env>.bin")
  eq(by["firmware-supermini_esp32c3.bin"].why, "for SUPERMINI, this ESP32 is a XIAO", "list: board")
  check(has(by["firmware-xiao_esp32c3_crsf.bin"].why, "CRSF build"), "list: CRSF")
  eq(by["tiny.bin"].why, "too small (100 bytes)", "list: too small (not even opened)")
  eq(F.open_handles, 0, "list: every file closed")
  eq(F.max_read, 352, "list: reads at most 352 bytes at once")
  eq(F.bytes_read, 6 * (352 + 32), "list: only head and tail read")
  eq(#F.errors, 0, "list: io used as EdgeTX allows")
  -- the folder missing: dir() returns nothing
  local list2, found2 = U.list(new_fs({}, true).fs, INFO)
  eq(list2, nil, "list: missing folder -> nil")
  eq(found2, 0, "list: missing folder -> 0 found")
  local list3 = U.list(new_fs({ [P .. "x.txt"] = "x" }).fs, INFO)
  eq(#list3, 0, "list: empty folder -> {}")
  -- more than MAX_FILES: only the first ones are checked
  local many = {}
  for i = 1, U.MAX_FILES + 3 do many[P .. string.format("f%02d.bin", i)] = "x" end
  local l4, f4 = U.list(new_fs(many).fs, INFO)
  eq(#l4, U.MAX_FILES, "list: capped")
  eq(f4, U.MAX_FILES + 3, "list: all counted")
  eq(l4[U.MAX_FILES].name, string.format("f%02d.bin", U.MAX_FILES), "list: the first ones by name")
  -- unreadable: fstat nil, open fails, short reads, seek fails
  local G = new_fs({ [P .. "a.bin"] = good })
  local fs2 = {}
  for k, f in pairs(G.fs) do fs2[k] = f end
  fs2.fstat = function() return nil end
  eq(U.check_file(fs2, P .. "a.bin", INFO).why, "can't read the file", "check_file: fstat nil")
  fs2.fstat = G.fs.fstat
  fs2.open = function() return nil, "denied" end
  eq(U.check_file(fs2, P .. "a.bin", INFO).why, "can't open the file", "check_file: open fails")
  fs2.open = G.fs.open
  fs2.seek = function() return 1 end
  eq(U.check_file(fs2, P .. "a.bin", INFO).why, "can't read the file", "check_file: seek fails")
  fs2.seek = G.fs.seek
  fs2.fstat = function() return { size = #good + 10 } end -- the file shrank meanwhile
  eq(U.check_file(fs2, P .. "a.bin", INFO).why, "can't read the file", "check_file: short tail")
  fs2.fstat = function() return { size = 400 } end
  local short = new_fs({ [P .. "a.bin"] = string.sub(good, 1, 300) })
  fs2.open, fs2.read, fs2.seek, fs2.close = short.fs.open, short.fs.read, short.fs.seek, short.fs.close
  eq(U.check_file(fs2, P .. "a.bin", INFO).why, "can't read the file", "check_file: short head")
  eq(G.open_handles + short.open_handles, 0, "check_file: closed on every path")
  eq(U.minutes(1), 1, "minutes: at least 1")
  eq(U.minutes(U.EST_RATE * 60), 1, "minutes: exactly one")
  eq(U.minutes(U.EST_RATE * 60 + 1), 2, "minutes: rounds up")
  count("listing")
end

-- ---------------------------------------------------------------------------------------------
-- the strict serial model + a fake ESP32 implementing §7.2

local RATE = 1152 -- bytes per 100 ms at 115200 8N1

local function new_sim(o)
  o = o or {}
  local S = {
    ms = o.t0_ms or 123457, -- real time; getTime() = ms // 10
    txq = {}, txq_off = 0, txq_bytes = 0, tx_acc = 0, dropped = 0, tx_max = 0, -- radio TX FIFO
    rx = "", rx_laps = 0,                                                     -- radio RX ring
    eq = {}, eq_off = 0, e_acc = 0,                                           -- ESP32 TX
    jitter = o.jitter, seed = 99, runs = 0, written = {}, written_at = {},
  }
  -- ---- the fake ESP32
  local E = {
    fw = o.fw or "1.0.0", board = o.board or "XIAO", variant = "NMEA", max = o.max or 1310720, boot = o.boot or "-",
    flash_from = 0, nmea_seed = 4242, nmea_total = 0,
    sess = nil, log = {}, line = "", hw = 0, busy_until = 0, offline_until = 0, overflows = 0,
    activated = nil, aborts = 0, flash_ms = o.flash_ms or 55, uend_ms = o.uend_ms or 900,
    boot_ms = o.boot_ms or 1500, busy_n = o.busy_n or 0, deferred = {}, damaged = 0,
    -- injections: functions (cmd, fields, n) -> true
    lose_req = o.lose_req, lose_rep = o.lose_rep, damage_req = o.damage_req, dup_rep = o.dup_rep,
    delay_rep = o.delay_rep, image_err = o.image_err, flash_err_at = o.flash_err_at, hash_bad = o.hash_bad,
    verify_bad = o.verify_bad, store_bad = o.store_bad, rollback = o.rollback, no_boot = o.no_boot,
    rewind_uend = o.rewind_uend, nosess_apply = o.nosess_apply,
    noota = o.noota, new_version = nil, counts = {},
  }
  S.esp = E
  local function emit(id, toks, extra_ms)
    local line = L.encode_frame(id, toks)
    local at = math.max(S.ms, E.busy_until) + (extra_ms or 0)
    E.deferred[#E.deferred + 1] = { at = at, line = line }
  end
  local function head_check(sess)
    local h = table.concat(sess.data)
    if E.image_err then return E.image_err end
    if string.byte(h, 1) ~= 0xE9 then return "MAGIC" end
    local d = U.parse_desc(string.sub(h, 289, 352))
    if not d then return "DESC" end
    if d.board ~= E.board then return "BOARD" end
    if d.variant ~= E.variant then return "VARIANT" end
    sess.version = d.version
    return nil
  end
  local function handle(line)
    local fr = L.parse(line, "request")
    if not fr then
      local id = string.match(line, "^TS%d (%x%x%x%x) ")
      E.damaged = E.damaged + 1
      if id and string.match(id, "^[0-9A-F]+$") then emit(tonumber(id, 16), { "ER", "CRC" }) end
      return
    end
    local cmd, f, id = fr.word, fr.fields, fr.id
    E.counts[cmd] = (E.counts[cmd] or 0) + 1
    local n = E.counts[cmd]
    E.log[#E.log + 1] = cmd .. " " .. (f[1] or "")
    if E.lose_req and E.lose_req(cmd, f, n) then return end
    local function reply(toks, extra)
      if E.lose_rep and E.lose_rep(cmd, f, n, toks) then return end
      local d = E.delay_rep and E.delay_rep(cmd, f, n) or 0
      emit(id, toks, (extra or 0) + d)
      if E.dup_rep and E.dup_rep(cmd, f, n) then emit(id, toks, (extra or 0) + d + 3) end
    end
    if E.damage_req and E.damage_req(cmd, f, n) then
      E.damaged = E.damaged + 1
      return reply({ "ER", "CRC" })
    end
    local s = E.sess
    if s then s.last = S.ms end
    if cmd == "HELLO" then return reply({ "OK", "1", E.fw, E.board, "5" }) end
    if cmd == "UINFO" then
      return reply({ "OK", E.fw, E.board, E.variant, tostring(E.max), E.boot,
        s and (s.ready and "READY" or "RECV") or "IDLE" })
    end
    if cmd == "UBEGIN" then
      if E.busy_n > 0 then E.busy_n = E.busy_n - 1 return reply({ "ER", "BUSY" }) end
      if E.noota then return reply({ "ER", "NOOTA" }) end
      local size = L.dec_int(f[1] or "")
      local hash = L.dec_text(f[2] or "")
      if #f ~= 2 or not size or not hash or #hash ~= 32 then return reply({ "ER", "ARGS" }) end
      if size < 384 or size > E.max then return reply({ "ER", "SIZE", tostring(E.max) }) end
      E.sess = { size = size, hash = hash, next = 0, count = (size + 155) // 156, data = {}, bytes = 0, last = S.ms }
      E.ubegins = (E.ubegins or 0) + 1
      return reply({ "OK", "156", tostring(E.sess.count) })
    end
    if cmd == "UDATA" then
      if not s then return reply({ "ER", "NOSESS" }) end
      local seq = L.dec_int(f[1] or "", 0)
      local data = f[2] and unb64(f[2])
      if #f ~= 2 or not seq or not data or seq >= s.count then return reply({ "ER", "ARGS" }) end
      if #data ~= math.min(156, s.size - 156 * seq) then return reply({ "ER", "ARGS" }) end
      if s.ready then return reply({ "OK", tostring(s.next) }) end
      if seq < s.next then return reply({ "OK", tostring(s.next) }) end
      if seq > s.next then return reply({ "ER", "GAP", tostring(s.next) }) end
      s.data[#s.data + 1] = data
      local before = s.bytes
      s.bytes = s.bytes + #data
      s.next = s.next + 1
      if before < 352 and s.bytes >= 352 then
        local why = head_check(s)
        if why then E.sess = nil return reply({ "ER", "IMAGE", why }) end
      end
      if s.bytes // 4096 > before // 4096 or s.next == s.count then
        if E.flash_err_at == seq then E.sess = nil return reply({ "ER", "FLASH" }) end
        -- first the wait for the NMEA task to queue a sentence pair (§5; the UART is still served),
        -- then erase + program: the RX FIFO overflows meanwhile
        E.nmea_seed = (E.nmea_seed * 1103515245 + 12345) & 0x7FFFFFFF
        local r = E.nmea_seed >> 8
        local wait = (r % 8 == 0) and (101 + r % 20) or (r % 91)
        E.nmea_total = E.nmea_total + wait
        E.flash_from = S.ms + wait
        E.busy_until = E.flash_from + E.flash_ms
        E.sectors = (E.sectors or 0) + 1
      end
      return reply({ "OK", tostring(s.next) })
    end
    if cmd == "UEND" then
      if not s then return reply({ "ER", "NOSESS" }) end
      if s.ready then return reply({ "OK" }) end
      if s.next < s.count then return reply({ "ER", "GAP", tostring(s.next) }) end
      if E.rewind_uend and not E.rewound then -- (as if the last two chunks had been lost)
        E.rewound = true
        s.next = s.next - 2
        s.bytes = s.bytes - #s.data[#s.data] - #s.data[#s.data - 1]
        s.data[#s.data], s.data[#s.data - 1] = nil, nil
        return reply({ "ER", "GAP", tostring(s.next) })
      end
      E.busy_until = S.ms + E.uend_ms
      local img = table.concat(s.data)
      s.data = { img }
      if E.hash_bad or string.sub(img, -32) ~= s.hash then E.sess = nil return reply({ "ER", "HASH" }) end
      if E.verify_bad then E.sess = nil return reply({ "ER", "VERIFY" }) end
      s.ready = true
      E.received = img
      return reply({ "OK" })
    end
    if cmd == "UAPPLY" then
      if E.nosess_apply then E.sess = nil s = nil end
      if not s then return reply({ "ER", "NOSESS" }) end
      if not s.ready then return reply({ "ER", "STATE" }) end
      if E.store_bad then E.sess = nil return reply({ "ER", "STORE" }) end
      E.activated = s.version
      E.sess = nil
      reply({ "OK" })
      E.reboot_at = S.ms + 5 -- once the reply is out
      return
    end
    if cmd == "UABORT" then
      E.sess = nil
      E.aborts = E.aborts + 1
      return reply({ "OK" })
    end
    return reply({ "ER", "UNKNOWN" })
  end
  -- bytes from the radio, as the ESP32's UART driver sees them
  local function esp_rx(bytes)
    if S.ms < E.offline_until or E.reboot_at then return end
    if S.ms >= E.flash_from and S.ms < E.busy_until then
      -- flash busy: the 128-byte HW FIFO fills, then the IDF driver loses bytes
      local room = 128 - E.hw
      if #bytes > room then
        E.overflows = E.overflows + 1
        bytes = string.sub(bytes, 1, math.max(room, 0))
        E.lost_line = true
      end
      E.hw = E.hw + #bytes
    end
    E.line = E.line .. bytes
    while true do
      local p = string.find(E.line, "\n", 1, true)
      if not p then break end
      local l = string.sub(E.line, 1, p - 1)
      E.line = string.sub(E.line, p + 1)
      if E.lost_line then E.lost_line = false end
      handle(l)
    end
  end
  local function esp_tick()
    if S.ms >= E.busy_until then E.hw = 0 end
    if E.sess and S.ms - E.sess.last >= 15000 then E.sess = nil E.timeouts = (E.timeouts or 0) + 1 end
    -- deferred replies become bytes on the wire
    local i = 1
    while i <= #E.deferred do
      local d = E.deferred[i]
      if S.ms >= d.at and S.ms >= E.busy_until then
        S.eq[#S.eq + 1] = d.line
        table.remove(E.deferred, i)
      else
        i = i + 1
      end
    end
    if E.reboot_at and S.ms >= E.reboot_at and #S.eq == 0 and #E.deferred == 0 then
      E.reboot_at = nil
      E.offline_until = S.ms + E.boot_ms
      E.line, E.deferred = "", {}
      E.reboots = (E.reboots or 0) + 1
      if E.no_boot then E.offline_until = S.ms + 10000000 end
      if E.rollback then E.boot = "RB" else E.fw, E.boot = E.activated, "NEW" end
    end
  end
  -- ---- one ms of wire time
  local function wire_ms()
    S.ms = S.ms + 1
    if S.ms % 64 == 0 then C.mem_guard() end
    -- radio -> ESP32
    if S.txq_bytes > 0 then
      S.tx_acc = S.tx_acc + RATE
      local n = S.tx_acc // 100
      S.tx_acc = S.tx_acc % 100
      while n > 0 and S.txq_bytes > 0 do
        local front = S.txq[1]
        local take = math.min(n, #front - S.txq_off)
        esp_rx(string.sub(front, S.txq_off + 1, S.txq_off + take))
        S.txq_off, n, S.txq_bytes = S.txq_off + take, n - take, S.txq_bytes - take
        if S.txq_off >= #front then table.remove(S.txq, 1) S.txq_off = 0 end
      end
    else
      S.tx_acc = 0
    end
    esp_tick()
    -- ESP32 -> radio
    if #S.eq > 0 and S.ms >= E.offline_until then
      S.e_acc = S.e_acc + RATE
      local n = S.e_acc // 100
      S.e_acc = S.e_acc % 100
      while n > 0 and #S.eq > 0 do
        local front = S.eq[1]
        local take = math.min(n, #front - S.eq_off)
        S.rx = S.rx .. string.sub(front, S.eq_off + 1, S.eq_off + take)
        S.eq_off, n = S.eq_off + take, n - take
        if S.eq_off >= #front then table.remove(S.eq, 1) S.eq_off = 0 end
      end
      if #S.rx > 512 then S.rx_laps = S.rx_laps + 1 S.rx = string.sub(S.rx, -(#S.rx % 512)) end
    else
      S.e_acc = 0
    end
  end
  -- ---- the radio side
  S.port = {
    time = function() return S.ms // 10 end,
    write = function(s)
      assert(type(s) == "string")
      S.written[#S.written + 1] = s
      S.written_at[#S.written] = S.ms
      local room = 511 - S.txq_bytes -- _fifo_full: (widx + 1) & (len - 1) == ridx
      if #s > room then
        S.dropped = S.dropped + #s - room
        s = string.sub(s, 1, room)
      end
      if #s > 0 then
        S.txq[#S.txq + 1] = s
        S.txq_bytes = S.txq_bytes + #s
      end
      if S.txq_bytes > S.tx_max then S.tx_max = S.txq_bytes end
    end,
    read = function()
      if S.rx == "" then return "" end
      local e = string.find(S.rx, "[\r\n]")
      local n = math.min(e or #S.rx, 256)
      local s = string.sub(S.rx, 1, n)
      S.rx = string.sub(S.rx, n + 1)
      return s
    end,
  }
  -- advance to the next run(): 50 ms, or jittered 25..75 ms
  function S.advance()
    local step = 50
    if S.jitter then
      S.seed = (S.seed * 1103515245 + 12345) & 0x7FFFFFFF
      step = 25 + (S.seed >> 8) % 51
    end
    for _ = 1, step do wire_ms() end
  end
  return S
end

-- Runs a transfer of img until done (or max_s of mock time). hooks.each(t, S) runs before each step.
local function run_transfer(o, img, hooks)
  hooks = hooks or {}
  local S = new_sim(o)
  local path = U.FOLDER .. "firmware-xiao_esp32c3.bin"
  local F = new_fs({ [path] = img })
  local info = { board = S.esp.board, variant = "NMEA", max = tostring(S.esp.max), fw = S.esp.fw }
  local v = U.check_file(F.fs, path, info)
  v.name = "firmware-xiao_esp32c3.bin"
  local t = U.new_transfer({ link = L, port = S.port, fs = F.fs, file = v, old = S.esp.fw, id = o.id or 0x1234 })
  local t0 = S.ms
  local max_ms = (o.max_s or 600) * 1000
  local phases = {}
  while t.busy() and S.ms - t0 < max_ms do
    if hooks.each then hooks.each(t, S) end
    if not t.busy() then break end
    t.step()
    phases[t.phase] = phases[t.phase] or (S.ms - t0)
    S.advance()
  end
  -- let the wire settle (late replies)
  for _ = 1, 40 do S.advance() end
  return { t = t, S = S, E = S.esp, F = F, ms = S.ms - t0, phases = phases, v = v }
end

local function common_checks(r, what)
  eq(r.S.dropped, 0, what .. ": no byte dropped by the TX FIFO")
  eq(r.S.rx_laps, 0, what .. ": the RX ring never lapped")
  eq(r.F.open_handles, 0, what .. ": the file is closed")
  eq(#r.F.errors, 0, what .. ": io used as EdgeTX allows")
  check(r.F.max_read <= 352, what .. ": no read larger than 352 bytes (" .. r.F.max_read .. ")")
  check(not r.t.busy(), what .. ": finished")
  for _, l in ipairs(r.S.written) do
    if not L.parse(l, "request") then check(false, what .. ": a malformed line was written: " .. l) break end
  end
end

-- the sector rule: after a sector chunk, nothing is written before its reply
local function sector_rule_kept(r)
  return r.E.overflows == 0
end

-- ---------------------------------------------------------------------------------------------
-- 5. happy path, timed: a 935 KB image

local BIG = make_image({ size = 935 * 1024, version = "2.0.0+abc1234", seed = 42 })
do
  local r = run_transfer({}, BIG)
  common_checks(r, "happy 935 KB")
  eq(r.t.result and r.t.result.kind, "updated", "happy: updated")
  eq(r.t.result and r.t.result.text, "Updated: 1.0.0 -> 2.0.0+abc1234", "happy: result text")
  check(r.E.received == BIG, "happy: the ESP32 received the file byte for byte")
  eq(r.E.activated, "2.0.0+abc1234", "happy: activated")
  eq(r.E.fw, "2.0.0+abc1234", "happy: the new firmware runs")
  eq(r.E.overflows, 0, "happy: the ESP32's RX FIFO never overflowed (sector rule kept)")
  eq(r.E.damaged, 0, "happy: no damaged line")
  eq(r.t.stats.restarts, 0, "happy: no restart")
  eq(r.t.stats.lines, (#BIG + 155) // 156, "happy: each chunk sent once")
  check(r.t.stats.max_fifo <= U.FIFO_CAP, "happy: the estimate stayed under the cap")
  check(r.S.tx_max <= 480, "happy: the real FIFO stayed under 480 bytes (" .. r.S.tx_max .. ")")
  eq(r.F.bytes_read, #BIG + 352 + 32, "happy: the file read once (plus head and tail)")
  local t_apply, t_hello
  for i, l in ipairs(r.S.written) do
    if has(l, " UAPPLY*") then t_apply = r.S.written_at[i] end
    if has(l, " HELLO*") and t_apply and not t_hello then t_hello = r.S.written_at[i] end
  end
  check(t_apply and t_hello and t_hello - t_apply >= 200 and t_hello - t_apply < 500,
    "happy: the first HELLO about 0.2 s after UAPPLY (" .. tostring(t_hello and t_apply and t_hello - t_apply) .. " ms)")
  local badlen = 0
  for _, l in ipairs(r.S.written) do
    local p = L.parse(l, "request")
    if p and p.word == "UDATA" and #l ~= U.udata_len(L.dec_int(p.fields[1]), #BIG) then badlen = badlen + 1 end
  end
  eq(badlen, 0, "happy: udata_len = the real line length, every chunk")
  eq(r.F.max_read, 352, "happy: largest read 352 bytes")
  check(r.E.nmea_total // r.E.sectors >= 45 and r.E.nmea_total // r.E.sectors <= 65,
    "happy: NMEA wait mean ~55 ms (" .. r.E.nmea_total // r.E.sectors .. " ms over " .. r.E.sectors .. " sectors)")
  check(r.S.tx_max <= 511, "happy: the mock ring holds 511")
  local data_ms = r.phases["end"] - (r.phases.data or 0)
  local rate = #BIG * 1000 // data_ms
  C.counts["modelled 935 KB: total s"] = r.ms // 1000
  C.counts["modelled 935 KB: data B/s"] = rate
  print(string.format("  modelled transfer of a 935 KB image: data %d.%d s (%d B/s), total %d.%d s incl. UEND/restart;" ..
    " %d sector writes, NMEA wait mean %d ms",
    data_ms // 1000, data_ms % 1000 // 100, rate, r.ms // 1000, r.ms % 1000 // 100, r.E.sectors,
    r.E.nmea_total // r.E.sectors))
  check(rate >= U.EST_RATE, "happy: the estimate for 'about N minutes' is not optimistic (" .. rate .. " B/s)")
  check(r.ms < 6 * 60 * 1000, "happy: under 6 minutes")
  -- progress reporting
  local done, total, brate, eta = r.t.progress()
  eq(done, #BIG, "progress: all done")
  eq(total, #BIG, "progress: total")
  check(brate and brate > 3000, "progress: a rate")
  eq(eta, 0, "progress: nothing left")
  count("transfer: happy")
end

-- the same with jittered run() intervals (25..75 ms at any phase of the 10 ms tick): never a drop
do
  local img = make_image({ size = 200000, seed = 3 })
  local r = run_transfer({ jitter = true }, img)
  common_checks(r, "jitter")
  eq(r.t.result and r.t.result.kind, "updated", "jitter: updated")
  check(r.E.received == img, "jitter: byte-identical")
  eq(r.E.overflows, 0, "jitter: sector rule kept")
  count("transfer: jitter")
end

-- progress while running: bytes, %, rate and ETA appear
do
  local img = make_image({ size = 100000, seed = 5 })
  local seen = {}
  run_transfer({}, img, { each = function(t)
    local done, total, rate, eta = t.progress()
    if t.phase == "data" and rate and eta and done > 0 and done < total then seen.mid = { done, rate, eta } end
  end })
  check(seen.mid ~= nil, "progress: rate and ETA measured mid-transfer")
  if seen.mid then
    local done, rate, eta = table.unpack(seen.mid)
    check(math.abs(eta - (100000 - done) // rate) <= 1, "progress: eta = remaining / rate")
  end
  count("transfer: progress")
end

-- ---------------------------------------------------------------------------------------------
-- 6. losses, damage, duplicates, delays: the transfer recovers, byte-identical

local MID = make_image({ size = 60000, seed = 11 })

local function ok_with(o, what)
  local r = run_transfer(o, MID)
  common_checks(r, what)
  eq(r.t.result and r.t.result.kind, "updated", what .. ": updated")
  check(r.E.received == MID, what .. ": byte-identical")
  eq(r.E.overflows, 0, what .. ": sector rule kept")
  return r
end

do -- a lost UDATA line -> ER GAP -> restart from next
  local lost = false
  local r = ok_with({ lose_req = function(cmd, f)
    if cmd == "UDATA" and f[1] == "30" and not lost then lost = true return true end
  end }, "lost line")
  check(r.t.stats.restarts >= 1, "lost line: restarted")
  local gaps = 0
  for _, l in ipairs(r.E.log) do if l == "UDATA 30" then gaps = gaps + 1 end end
  eq(gaps, 2, "lost line: chunk 30 sent again once")
  count("transfer: losses")
end

do -- lost replies (every 7th UDATA reply): timeouts and repeats
  local r = ok_with({ lose_rep = function(cmd, f, n) return cmd == "UDATA" and n % 7 == 0 end }, "lost replies")
  check(r.t.stats.restarts >= 1, "lost replies: restarts")
  count("transfer: losses")
end

do -- the reply to a sector chunk lost: 1 s, then from the oldest not done
  local lost = false
  local r = ok_with({ lose_rep = function(cmd, f)
    if cmd == "UDATA" and f[1] == "26" and not lost then lost = true return true end
  end }, "lost sector reply")
  check(r.t.stats.restarts >= 1, "lost sector reply: restarted")
  count("transfer: losses")
end

do -- damaged lines (ER CRC)
  local r = ok_with({ damage_req = function(cmd, f, n) return cmd == "UDATA" and n % 50 == 10 end }, "damaged")
  check(r.E.damaged >= 1 and r.t.stats.restarts >= 1, "damaged: seen and recovered")
  count("transfer: losses")
end

do -- duplicate replies are harmless
  ok_with({ dup_rep = function(cmd) return cmd == "UDATA" or cmd == "UBEGIN" end }, "duplicates")
  count("transfer: losses")
end

do -- delayed replies (up to 400 ms): no timeout needed
  local r = ok_with({ delay_rep = function(cmd, f, n) return (cmd == "UDATA" and n % 9 == 0) and 400 or 0 end }, "delays")
  eq(r.t.stats.restarts, 0, "delays: under 1 s, no restart")
  count("transfer: losses")
end

do -- delays over 1 s: late replies ignored, transfer completes
  ok_with({ delay_rep = function(cmd, f, n) return (cmd == "UDATA" and n == 20) and 1300 or 0 end }, "late replies")
  count("transfer: losses")
end

do -- a lost UBEGIN reply: the client re-sends it, the ESP32 restarts the session at chunk 0
  local r = ok_with({ lose_rep = function(cmd, f, n) return cmd == "UBEGIN" and n == 1 end }, "lost UBEGIN reply")
  eq(r.E.ubegins, 2, "lost UBEGIN reply: UBEGIN twice")
  count("transfer: losses")
end

do -- a lost UEND reply; the re-sent UEND finds READY: OK
  local r = ok_with({ lose_rep = function(cmd, f, n) return cmd == "UEND" and n == 1 end }, "lost UEND reply")
  eq(r.E.counts.UEND, 2, "lost UEND reply: UEND twice")
  count("transfer: losses")
end

do -- UEND takes long (hashing): 1.8 s is within the client's tries
  ok_with({ uend_ms = 1800 }, "slow UEND")
  count("transfer: losses")
end

do -- a lost UAPPLY reply: the re-send reaches the restarted ESP32, ER NOSESS = success
  local r = ok_with({ lose_rep = function(cmd, f, n) return cmd == "UAPPLY" and n == 1 end, boot_ms = 300 }, "lost UAPPLY reply")
  check(r.E.counts.UAPPLY >= 2, "lost UAPPLY reply: re-sent")
  eq(r.E.activated, "2.0.0+abc1234", "lost UAPPLY reply: activated once")
  count("transfer: apply")
end

do -- UAPPLY's reply never comes (the ESP32 restarted slowly): the outcome comes from UINFO
  local r = ok_with({ lose_rep = function(cmd) return cmd == "UAPPLY" end, boot_ms = 4000 }, "UAPPLY silent")
  count("transfer: apply")
end

do -- a ~0.5 s boot (bench round 3: the first reply 0.59 s after UAPPLY's OK): the HELLO at 0.2 s finds the
  -- ESP32 still booting, the next goes 1 s later (its timeout), well inside the 2 s that a trial boot holds its
  -- first sync attempt for the confirmation (spec §7.4, src trial_hold.h)
  local r = ok_with({ boot_ms = 500 }, "fast boot")
  local t_apply, at = nil, {}
  for i, l in ipairs(r.S.written) do
    if has(l, " UAPPLY*") then t_apply = r.S.written_at[i] end
    if t_apply and has(l, " HELLO*") then at[#at + 1] = r.S.written_at[i] - t_apply end
  end
  check(at[1] and at[1] >= 200 and at[1] < 500, "fast boot: first HELLO at ~0.2 s (" .. tostring(at[1]) .. ")")
  check(at[2] and at[2] >= 1100 and at[2] < 1800, "fast boot: the second at ~1.2 s, inside the 2 s hold (" ..
    tostring(at[2]) .. ")")
  count("transfer: apply")
end

do -- the first HELLOs after the restart get no answer (slow boot): HELLO every second
  local r = ok_with({ boot_ms = 12000 }, "slow boot")
  local hellos = 0
  for _, l in ipairs(r.S.written) do if has(l, " HELLO*") then hellos = hellos + 1 end end
  check(hellos >= 10 and hellos <= 13, "slow boot: HELLO about every second (" .. hellos .. ")")
  count("transfer: apply")
end

-- ---------------------------------------------------------------------------------------------
-- 7. failures

local function fails(o, what, want_text, img)
  local r = run_transfer(o, img or MID)
  common_checks(r, what)
  eq(r.t.result and r.t.result.kind, "failed", what .. ": failed")
  check(has(r.t.result and r.t.result.text, want_text), what .. ": says '" .. want_text .. "' (" ..
    tostring(r.t.result and r.t.result.text) .. ")")
  eq(r.E.activated, nil, what .. ": nothing activated")
  eq(r.E.fw, "1.0.0", what .. ": old firmware runs")
  return r
end

do -- every UDATA reply lost: give up after 5 restarts without progress, UABORT
  local r = fails({ lose_rep = function(cmd, f) return cmd == "UDATA" and L.dec_int(f[1]) >= 100 end },
    "give up", "No progress")
  eq(r.t.stats.restarts, U.MAX_RESTARTS, "give up: 5 restarts, then the 6th trigger gives up")
  eq(r.E.aborts, 1, "give up: UABORT sent")
  eq(r.E.sess, nil, "give up: no session left")
  count("transfer: failures")
end

do -- progress between restarts resets the count
  local r = ok_with({ lose_req = function(cmd, f, n) return cmd == "UDATA" and n % 40 == 0 end }, "restarts with progress")
  check(r.t.stats.restarts > U.MAX_RESTARTS, "restarts with progress: more than 5 in all (" .. r.t.stats.restarts .. ")")
  count("transfer: failures")
end

do
  local r = fails({ image_err = "BOARD" }, "ER IMAGE", "refused the image: built for another board")
  eq(r.E.aborts, 1, "ER IMAGE: UABORT (harmless) after the error")
  fails({ image_err = "WHATEVER" }, "ER IMAGE unknown", "refused the image: WHATEVER")
  fails({ flash_err_at = 26 }, "ER FLASH", "Writing the ESP32's flash failed")
  fails({ hash_bad = true }, "ER HASH", "damaged")
  fails({ verify_bad = true }, "ER VERIFY", "check of the written image failed")
  local rs = fails({ store_bad = true }, "ER STORE", "couldn't switch")
  eq(rs.E.aborts, 0, "ER STORE: no UABORT after UAPPLY")
  local rn = fails({ nosess_apply = true }, "UAPPLY NOSESS on the first try", "didn't activate")
  eq(rn.E.aborts, 0, "UAPPLY NOSESS: no UABORT after UAPPLY")
  local rw = ok_with({ rewind_uend = true }, "UEND GAP")
  eq(rw.E.counts.UEND, 2, "UEND GAP: data again, then UEND again")
  fails({ noota = true }, "ER NOOTA", "no update slot")
  fails({ max = 50000 }, "ER SIZE", "Too big for the ESP32's update slot (max 50000 bytes)")
  fails({ lose_req = function(cmd) return cmd == "UBEGIN" end }, "UBEGIN unanswered", "No answer")
  fails({ lose_req = function(cmd) return cmd == "UEND" end }, "UEND unanswered", "No answer from the ESP32 to UEND")
  count("transfer: failures")
end

do -- a stall of 16 s (the radio's GUI froze): the ESP32 ended the session; NOSESS ends the transfer
  local S_paused = false
  local r = run_transfer({}, MID, { each = function(t, S)
    if t.phase == "data" and t.base > 50 and not S_paused then
      S_paused = true
      for _ = 1, 16000 // 50 do S.advance() end
    end
  end })
  common_checks(r, "stall")
  eq(r.t.result and r.t.result.kind, "failed", "stall: failed")
  check(has(r.t.result.text, "ended the update session"), "stall: explained")
  eq(r.E.activated, nil, "stall: nothing activated")
  count("transfer: failures")
end

do -- ER BUSY to UBEGIN: retried every 2 s, then it starts
  local polls = {}
  local r = run_transfer({ busy_n = 3 }, MID, { each = function(t)
    if t.note then polls.note = t.note end
  end })
  common_checks(r, "busy")
  eq(r.t.result and r.t.result.kind, "updated", "busy: updated after the retries")
  eq(r.E.counts.UBEGIN, 4, "busy: UBEGIN 4 times")
  check(has(polls.note, "Wi-Fi is busy (a sync is running); retrying..."), "busy: note shown")
  check(r.phases.data >= 3 * 2000 and r.phases.data < 3 * 2000 + 600, "busy: every 2 s (" .. r.phases.data .. " ms)")
  count("transfer: busy")
end

do -- BUSY for more than 3 minutes: give up
  local r = run_transfer({ busy_n = 1000 }, MID)
  common_checks(r, "busy forever")
  eq(r.t.result and r.t.result.kind, "failed", "busy forever: failed")
  check(has(r.t.result.text, "Wi-Fi stayed busy for 3 minutes"), "busy forever: explained")
  check(r.E.counts.UBEGIN >= 89 and r.E.counts.UBEGIN <= 92, "busy forever: ~90 tries in 3 minutes (" .. r.E.counts.UBEGIN .. ")")
  count("transfer: busy")
end

-- ---------------------------------------------------------------------------------------------
-- 8. cancel at several points: UABORT sent, nothing activated

local function cancel_at(o, when, what)
  local cancelled
  local r = run_transfer(o, MID, { each = function(t, S)
    if cancelled == nil and when(t, S) then cancelled = t.cancel() end
  end })
  common_checks(r, what)
  eq(cancelled, true, what .. ": cancel accepted")
  eq(r.t.result and r.t.result.kind, "cancelled", what .. ": cancelled")
  check(r.E.aborts >= 1, what .. ": UABORT sent")
  eq(r.E.sess, nil, what .. ": no session left")
  eq(r.E.activated, nil, what .. ": nothing activated")
  eq(r.E.counts.UAPPLY, nil, what .. ": no UAPPLY")
  return r
end

do
  cancel_at({}, function(t) return t.phase == "begin" end, "cancel before UBEGIN")
  cancel_at({ busy_n = 5 }, function(t) return t.note ~= nil end, "cancel while BUSY")
  local r = cancel_at({}, function(t) return t.phase == "data" and t.base > 100 end, "cancel mid-transfer")
  check(r.E.counts.UDATA < (60000 + 155) // 156, "cancel mid-transfer: stopped sending")
  cancel_at({}, function(t) return t.phase == "data" and t.next > 0 and #r.S.written > 0 end, "cancel right after the first UDATA")
  cancel_at({ uend_ms = 1500 }, function(t) return t.phase == "end" end, "cancel during UEND")
  -- after UAPPLY it is too late
  local late
  local r2 = run_transfer({}, MID, { each = function(t)
    if t.phase == "apply" and late == nil then late = t.cancel() end
  end })
  eq(late, false, "cancel after UAPPLY refused")
  eq(r2.t.result and r2.t.result.kind, "updated", "cancel after UAPPLY: the update goes on")
  count("transfer: cancel")
end

-- ---------------------------------------------------------------------------------------------
-- 9. after the restart: rollback, stale, no answer, reinstall

do
  local r = run_transfer({ rollback = true }, MID)
  common_checks(r, "rollback")
  eq(r.t.result and r.t.result.kind, "rolledback", "rollback: detected")
  eq(r.t.result.text, "The new firmware didn't start: the ESP32 runs its old firmware 1.0.0 again (rolled back).",
    "rollback: text")
  -- a stale RB from an earlier failed update, and every UAPPLY lost: the old firmware runs, and says RB
  local rs = run_transfer({ boot = "RB", lose_req = function(cmd) return cmd == "UAPPLY" end }, MID)
  common_checks(rs, "stale RB")
  eq(rs.E.activated, nil, "stale RB: never activated")
  eq(rs.t.result and rs.t.result.kind, "rolledback", "stale RB + old firmware: reported as rolled back")
  check(has(rs.t.result.text, "runs its old firmware 1.0.0"), "stale RB: says the old firmware runs")

  local r2 = run_transfer({ no_boot = true }, MID)
  common_checks(r2, "no boot")
  eq(r2.t.result and r2.t.result.kind, "noanswer", "no boot: no answer")
  check(has(r2.t.result.text, "No answer after the restart") and has(r2.t.result.text, "5 minutes"), "no boot: hint")
  local waited = r2.ms - r2.phases.reboot - 40 * 50
  check(waited >= 30000 and waited < 34000, "no boot: gives up after ~30 s (" .. waited .. " ms)")

  -- reinstall of the running version: boot NEW tells it took
  local same = make_image({ size = 30000, version = "1.0.0" })
  local r3 = run_transfer({}, same)
  eq(r3.t.result and r3.t.result.kind, "updated", "reinstall: updated (boot NEW)")
  eq(r3.t.result.text, "Updated: 1.0.0 -> 1.0.0", "reinstall: text")
  count("transfer: after restart")
end

do -- engine-level: UINFO answers that tell "not activated"
  local function finish_with(uinfo, old, new)
    -- a minimal port: HELLO and UINFO answered at once
    local now, rx = 0, ""
    local port = { time = function() return now end, read = function()
      local s = rx rx = "" return s end, write = function(s)
      local fr = L.parse(s, "request")
      if fr.word == "UBEGIN" then rx = rx .. L.encode_frame(fr.id, { "OK", "156", "1" })
      elseif fr.word == "UDATA" then rx = rx .. L.encode_frame(fr.id, { "OK", "1" })
      elseif fr.word == "UEND" or fr.word == "UAPPLY" then rx = rx .. L.encode_frame(fr.id, { "OK" })
      elseif fr.word == "HELLO" then rx = rx .. L.encode_frame(fr.id, { "OK", "1", "x", "XIAO", "5" })
      elseif fr.word == "UINFO" then rx = rx .. L.encode_frame(fr.id, uinfo) end
    end }
    local img = string.rep("\1", 150)
    local fs = new_fs({ ["/f"] = img }).fs
    local t = U.new_transfer({ link = L, port = port, fs = fs, id = 1, old = old,
      file = { path = "/f", size = 150, hash = string.rep("\1", 32), version = new } })
    for _ = 1, 2000 do if not t.busy() then break end t.step() now = now + 5 end
    return t.result
  end
  local r = finish_with({ "OK", "1.0.0", "XIAO", "NMEA", "1310720", "-", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "stale", "stale: old version, boot -")
  eq(r.text, "The ESP32 still runs 1.0.0: the update didn't take.", "stale: text")
  r = finish_with({ "OK", "1.0.0", "XIAO", "NMEA", "1310720", "-", "IDLE" }, "1.0.0", "1.0.0")
  eq(r.kind, "stale", "stale: same version, boot - (no fresh install)")
  r = finish_with({ "OK", "2.0.0", "XIAO", "NMEA", "1310720", "-", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "stale", "new version with boot -: not judged updated (one rule: NEW needed)")
  r = finish_with({ "OK", "2.0.0", "XIAO", "NMEA", "1310720", "NEW", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "updated", "new version with boot NEW: updated")
  r = finish_with({ "OK", "1.0.0", "XIAO", "NMEA", "1310720", "NEW", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "stale", "old version with boot NEW: stale")
  r = finish_with({ "OK", "1.0.0", "XIAO", "NMEA", "1310720", "RB", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "rolledback", "RB with the old version: rolled back")
  r = finish_with({ "ER", "UNKNOWN" }, "1.0.0", "2.0.0")
  eq(r.kind, "noanswer", "UINFO refused after the restart")
  check(has(r.text, "UNKNOWN"), "UINFO refused: code shown")
  r = finish_with({ "OK", "2.0.0", "XIAO", "NMEA", "1310720", "RB", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "stale", "RB with the new version: neither rule, stale")
  r = finish_with({ "OK", "0.9.0", "XIAO", "NMEA", "1310720", "RB", "IDLE" }, "1.0.0", "2.0.0")
  eq(r.kind, "stale", "RB with a third version: stale")
  eq(r.text, "The ESP32 still runs 0.9.0: the update didn't take.", "RB with a third version: text")
  count("transfer: after restart")
end

do -- the udatalost vectors (spec §7.3 rule 3): a reply to UDATA that counts as lost (ER CRC/FORMAT, or
  -- CRC-valid but malformed) doesn't stop the transfer; the same records tools/lua_link.py checks
  local n = 0
  for _, rec in ipairs(C.vectors()) do
    if rec.kind == "udatalost" then
      local reply = rec.f[1]
      local size = 768                                  -- 5 chunks
      local parts = {}
      for i = 0, size - 1 do parts[#parts + 1] = string.char(i % 256) end
      local img = table.concat(parts)
      local now, rx, nxt, odd, taken, aborted = 0, "", 0, true, {}, false
      local port = { time = function() return now end, read = function()
        local s = rx rx = "" return s end, write = function(s)
        local fr = L.parse(s, "request")
        local w, rep = fr.word, nil
        if w == "UBEGIN" then rep = { "OK", "156", "5" }
        elseif w == "UDATA" then
          local k = tonumber(fr.fields[1])
          if k == nxt then nxt = nxt + 1 taken[#taken + 1] = unb64(fr.fields[2]) end
          if k == 1 and odd then
            odd = false
            local body = "TS1 " .. L.hex4(fr.id) .. " " .. reply
            rx = rx .. body .. "*" .. L.hex4(L.crc16(body)) .. "\n"
          elseif k > nxt then rep = { "ER", "GAP", tostring(nxt) }
          else rep = { "OK", tostring(nxt) } end
        elseif w == "UEND" or w == "UAPPLY" then rep = { "OK" }
        elseif w == "UABORT" then rep, aborted = { "OK" }, true
        elseif w == "HELLO" then rep = { "OK", "1", "2.0.0", "XIAO", "5" }
        elseif w == "UINFO" then rep = { "OK", "2.0.0", "XIAO", "NMEA", "1310720", "NEW", "IDLE" } end
        if rep then rx = rx .. L.encode_frame(fr.id, rep) end
      end }
      local fs = new_fs({ ["/f"] = img }).fs
      local t = U.new_transfer({ link = L, port = port, fs = fs, id = 1, old = "1.0.0",
        file = { path = "/f", size = size, hash = string.sub(img, -32), version = "2.0.0" } })
      for _ = 1, 20000 do if not t.busy() then break end t.step() now = now + 5 end
      local where = "udatalost (vectors line " .. rec.line .. ") " .. reply
      eq(t.result and t.result.kind, "updated", where .. ": the transfer goes on")
      check(not odd, where .. ": the reply was given")
      check(not aborted, where .. ": no UABORT")
      eq(table.concat(taken), img, where .. ": the whole image arrived")
      n = n + 1
    end
  end
  check(n >= 5, "vectors contain udatalost")
  count("transfer: udatalost vectors")
end

do -- engine-level: ER replies after the restart (spec §7.3 rule 5): no reply that confirmed
  -- nothing ends the wait before its 30 s
  local function run(answer)
    -- answer(word, n) -> reply tokens for the n-th HELLO/UINFO line after UAPPLY, "silent" (no
    -- reply at all), or nil (normal)
    local now, rx, applied, n, confirmed = 0, "", false, { HELLO = 0, UINFO = 0 }, false
    local port = { time = function() return now end, read = function()
      local s = rx rx = "" return s end, write = function(s)
      local fr = L.parse(s, "request")
      local w, rep = fr.word, nil
      if applied and (w == "HELLO" or w == "UINFO") then
        n[w] = n[w] + 1
        rep = answer(w, n[w])
        if rep == "silent" then return end
      end
      if rep then
        if rep[2] ~= "CRC" and rep[2] ~= "FORMAT" then confirmed = true end
      elseif w == "UBEGIN" then rep = { "OK", "156", "1" }
      elseif w == "UDATA" then rep = { "OK", "1" }
      elseif w == "UEND" then rep = { "OK" }
      elseif w == "UAPPLY" then rep, applied = { "OK" }, true
      elseif w == "HELLO" then rep, confirmed = { "OK", "1", "x", "XIAO", "5" }, applied
      elseif w == "UINFO" then
        confirmed = confirmed or applied
        rep = { "OK", confirmed and "2.0.0" or "1.0.0", "XIAO", "NMEA", "1310720", confirmed and "NEW" or "-", "IDLE" }
      end
      rx = rx .. L.encode_frame(fr.id, rep)
    end }
    local fs = new_fs({ ["/f"] = string.rep("\1", 150) }).fs
    local t = U.new_transfer({ link = L, port = port, fs = fs, id = 1, old = "1.0.0",
      file = { path = "/f", size = 150, hash = string.rep("\1", 32), version = "2.0.0" } })
    local applied_at
    for _ = 1, 20000 do
      if not t.busy() then break end
      if applied and not applied_at then applied_at = now end
      t.step() now = now + 5
    end
    return t.result, confirmed, now - (applied_at or now), n
  end
  local crc = { "ER", "CRC" }
  -- every try of the first UINFO arrives damaged (3 tries): HELLO again, then UINFO again
  local r, conf, took, n = run(function(w, k) if w == "UINFO" and k <= 3 then return crc end end)
  eq(r.kind, "updated", "UINFO: ER CRC x3 after the restart, then fine: updated")
  check(conf, "UINFO: ER CRC x3: confirmed in the end")
  eq(n.HELLO, 2, "UINFO: ER CRC x3: a second HELLO")
  -- ER CRC to HELLO and UINFO, many times over
  r, conf = run(function(w, k) if k <= 7 then return crc end end)
  eq(r.kind, "updated", "HELLO and UINFO: ER CRC x7 each: updated")
  -- ER FORMAT to UINFO for ever: 30 s of HELLO/UINFO, then the code shown
  r, conf, took, n = run(function(w) if w == "UINFO" then return { "ER", "FORMAT" } end end)
  eq(r.kind, "noanswer", "UINFO: ER FORMAT for ever: no answer")
  check(has(r.text, "FORMAT"), "UINFO: ER FORMAT for ever: code shown")
  check(took >= U.REBOOT_WAIT, "UINFO: ER FORMAT for ever: waited the whole 30 s (" .. took .. ")")
  check(n.HELLO >= 8 and n.HELLO <= 31, "UINFO: ER FORMAT for ever: about a HELLO a second, " .. n.HELLO)
  -- ER CRC to the first UINFO, then silence: a HELLO timeout forgets that ER, so the end says
  -- "no answer", not "didn't answer UINFO (CRC)"
  r, _, took = run(function(w, k)
    if w == "UINFO" then return crc end
    if k >= 2 then return "silent" end
  end)
  eq(r.kind, "noanswer", "UINFO: ER CRC, then silence: no answer")
  check(has(r.text, "No answer after the restart"), "UINFO: ER CRC, then silence: the no-answer text")
  check(not has(r.text, "CRC"), "UINFO: ER CRC, then silence: the stale ER isn't named")
  check(took >= U.REBOOT_WAIT, "UINFO: ER CRC, then silence: waited the whole 30 s (" .. took .. ")")
  -- the confirming HELLO at ~28 s, then the confirmed firmware's sync attempt silences it for ~6 s: past
  -- the 30 s, but a reply came less than 15 s ago, so it keeps asking (round-lua observation 1)
  r, conf, took, n = run(function(w, k)
    if w == "HELLO" and k <= 27 then return "silent" end
    if w == "UINFO" and k <= 6 then return "silent" end
  end)
  eq(r.kind, "updated", "UINFO silent after a late HELLO: updated")
  check(took > U.REBOOT_WAIT, "UINFO silent after a late HELLO: past the 30 s (" .. took .. ")")
  -- HELLO answers, UINFO never: 15 s more at most
  r, conf, took = run(function(w) if w == "UINFO" then return "silent" end end)
  eq(r.kind, "noanswer", "UINFO never answers: no answer")
  check(has(r.text, "TIMEOUT"), "UINFO never answers: said")
  -- (+400: the end is checked when the next HELLO is due, so it lands up to one HELLO/UINFO cycle's phase
  -- late; the first HELLO at 0.2 s instead of 1 s moved it to +2.8 s here, from +2 s at most before)
  check(took >= U.REBOOT_WAIT + U.SILENCE - 400 and took <= U.REBOOT_WAIT + U.SILENCE + 400,
    "UINFO never answers: gives up by 45 s (" .. took .. ")")
  count("transfer: after restart")
end

do -- UBEGIN unanswered: busy (a sync attempt's start), not gone, for 15 s (spec §5)
  local notes = {}
  local r = run_transfer({ lose_req = function(cmd, _, k) return cmd == "UBEGIN" and k <= 5 end }, MID,
    { each = function(t) if t.note then notes[t.note] = true end end })
  common_checks(r, "ubegin silent")
  eq(r.t.result and r.t.result.kind, "updated", "ubegin silent 5 s: updated")
  eq(r.E.counts.UBEGIN, 6, "ubegin silent 5 s: UBEGIN asked again (6 lines)")
  check(notes["No reply yet: the ESP32 may be busy (a sync attempt starting); retrying..."], "ubegin silent: note shown")
  local r2 = run_transfer({ lose_req = function(cmd) return cmd == "UBEGIN" end }, MID)
  eq(r2.t.result and r2.t.result.kind, "failed", "ubegin never answered: failed")
  eq(r2.t.result.text, "No answer from the ESP32.", "ubegin never answered: said")
  local at = r2.S.written_at[#r2.S.written] - r2.S.written_at[1]
  check(at >= 14000 and at < 15100, "ubegin never answered: asked for 15 s (" .. at .. " ms)")
  eq(r2.E.counts.UABORT or 0, 1, "ubegin never answered: UABORT at the end")
  count("transfer: busy")
end

-- ---------------------------------------------------------------------------------------------
-- 10. engine details with a scripted port

do -- UBEGIN line, ids continue from the caller's, next_id handed back; an odd UBEGIN reply
  local now, written, replies = 100, {}, {}
  local port = { time = function() return now end,
    read = function() return table.remove(replies, 1) or "" end,
    write = function(s) written[#written + 1] = s end }
  local img = make_image({ size = 1000 })
  local fs = new_fs({ ["/f"] = img }).fs
  local t = U.new_transfer({ link = L, port = port, fs = fs, id = 0xFFFE, old = "1",
    file = { path = "/f", size = 1000, hash = string.sub(img, -32), version = "2" } })
  t.step()
  eq(written[1], L.encode_request(0xFFFE, "UBEGIN", { "1000", L.enc_text(string.sub(img, -32)) }), "UBEGIN line")
  replies[1] = L.encode_frame(0xFFFE, { "OK", "156", "7" })
  now = now + 5 t.step()
  eq(t.phase, "data", "UBEGIN OK -> data, the first lines in the same step")
  local fr = L.parse(written[2], "request")
  eq(fr and fr.id, 0xFFFF, "first UDATA id follows")
  eq(fr and fr.fields[1], "0", "first UDATA seq 0")
  eq(fr and unb64(fr.fields[2]), string.sub(img, 1, 156), "first UDATA payload")
  local fr2 = L.parse(written[3], "request")
  eq(fr2 and fr2.id, 1, "ids wrap FFFF -> 0001")
  eq(#written, 3, "two UDATA lines per step at most (FIFO budget)")
  eq(t.next_id(), 2, "next_id after two UDATA (no id taken for a line not sent)")
  -- answer chunk 0 and 1: more go out
  replies[1] = L.encode_frame(0xFFFF, { "OK", "1" })
  replies[2] = L.encode_frame(1, { "OK", "2" })
  now = now + 5 t.step()
  eq(t.base, 2, "OK 2: two done")
  -- an OK beyond what was sent is nonsense: ignored
  local before = t.base
  replies[1] = L.encode_frame(2, { "OK", "7" })
  now = now + 5 t.step()
  eq(t.base, before, "OK beyond the sent chunks ignored")
  replies[1] = L.encode_frame(3, { "OK", tostring(t.next + 1) })
  now = now + 5 t.step()
  eq(t.base, before, "OK next+1 ignored")
  -- the last chunk is 64 bytes
  for _ = 1, 400 do
    local f = written[#written]
    local p = L.parse(f, "request")
    if p and p.word == "UDATA" then replies[#replies + 1] = L.encode_frame(p.id, { "OK", tostring(L.dec_int(p.fields[1]) + 1) }) end
    now = now + 5 t.step()
    if t.phase ~= "data" then break end
  end
  eq(t.phase, "end", "all 7 chunks done -> UEND")
  local last
  for _, l in ipairs(written) do
    local p = L.parse(l, "request")
    if p and p.word == "UDATA" and p.fields[1] == "6" then last = p end
  end
  eq(last and #unb64(last.fields[2]), 1000 - 6 * 156, "the last chunk is short")
  count("engine")
end

do -- an UBEGIN reply with the wrong chunk size or count fails
  for _, rep in ipairs({ { "OK", "155", "7" }, { "OK", "156", "8" } }) do
    local now, replies, written = 0, {}, {}
    local port = { time = function() return now end, read = function() return table.remove(replies, 1) or "" end,
      write = function(s) written[#written + 1] = s end }
    local fs = new_fs({ ["/f"] = string.rep("x", 1000) }).fs
    local t = U.new_transfer({ link = L, port = port, fs = fs, id = 5, old = "1",
      file = { path = "/f", size = 1000, hash = string.rep("x", 32), version = "2" } })
    t.step()
    replies[1] = L.encode_frame(5, rep)
    for _ = 1, 10 do now = now + 5 t.step() end
    eq(t.result and t.result.kind, "failed", "UBEGIN " .. table.concat(rep, " ") .. ": failed")
    check(has(t.result and t.result.text, "unexpected chunk size or count"), "UBEGIN odd reply: explained")
  end
  count("engine")
end

do -- the file can't be read during the transfer (card pulled): fail, UABORT
  local now, replies, written = 0, {}, {}
  local port = { time = function() return now end, read = function() return table.remove(replies, 1) or "" end,
    write = function(s) written[#written + 1] = s end }
  local G = new_fs({ ["/f"] = string.rep("x", 1000) })
  local fs = {}
  for k, f in pairs(G.fs) do fs[k] = f end
  fs.read = function(h, n) if h.pos >= 156 then return "" end return G.fs.read(h, n) end
  local t = U.new_transfer({ link = L, port = port, fs = fs, id = 5, old = "1",
    file = { path = "/f", name = "f.bin", size = 1000, hash = string.rep("x", 32), version = "2" } })
  t.step()
  replies[1] = L.encode_frame(5, { "OK", "156", "7" })
  for _ = 1, 10 do now = now + 5 t.step() end
  eq(t.result and t.result.kind, "failed", "read error: failed")
  check(has(t.result.text, "Can't read f.bin at chunk 1"), "read error: explained (" .. t.result.text .. ")")
  eq(G.open_handles, 0, "read error: file closed")
  local aborted = false
  for _, l in ipairs(written) do if has(l, " UABORT*") then aborted = true end end
  check(aborted, "read error: UABORT")
  -- a failing seek on a restart
  local H = new_fs({ ["/f"] = string.rep("y", 1000) })
  local fs2 = {}
  for k, f in pairs(H.fs) do fs2[k] = f end
  fs2.seek = function() return 1 end
  now, replies, written = 0, {}, {}
  local t2 = U.new_transfer({ link = L, port = port, fs = fs2, id = 5, old = "1",
    file = { path = "/f", size = 1000, hash = string.rep("y", 32), version = "2" } })
  t2.step()
  replies[1] = L.encode_frame(5, { "OK", "156", "7" })
  now = now + 5 t2.step()
  now = now + 5 t2.step() -- chunks 0, 1 out
  replies[1] = L.encode_frame(6, { "ER", "GAP", "0" }) -- restart from 0: needs a seek
  now = now + 5 t2.step()
  now = now + 5 t2.step()
  eq(t2.result and t2.result.kind, "failed", "seek error: failed")
  eq(H.open_handles, 0, "seek error: closed")
  count("engine")
end

do -- the FIFO estimate: two 234-byte lines in an empty FIFO, then it waits for the UART
  local now, written, replies = 1000, {}, {}
  local port = { time = function() return now end, read = function() return table.remove(replies, 1) or "" end,
    write = function(s) written[#written + 1] = { now, #s } end }
  local img = make_image({ size = 156 * 25 })
  local fs = new_fs({ ["/f"] = img }).fs
  local t = U.new_transfer({ link = L, port = port, fs = fs, id = 5, old = "1",
    file = { path = "/f", size = #img, hash = string.sub(img, -32), version = "2" } })
  t.step()
  replies[1] = L.encode_frame(5, { "OK", "156", "25" })
  now = now + 5 t.step()
  local n = #written
  eq(n, 3, "budget: UBEGIN + two UDATA at once")
  -- 4 ticks later only 3 ticks surely drained (330 of 468 bytes): room for one more line
  now = now + 4 t.step()
  eq(#written, n + 1, "budget: one more after 40 ms (3 ticks surely drained)")
  now = now + 1 t.step()
  eq(#written, n + 1, "budget: 10 ms later no tick surely passed since that write")
  now = now + 5 t.step()
  eq(#written, n + 2, "budget: then the 4th (window of 4 unanswered)")
  now = now + 50 t.step()
  eq(#written, n + 2, "budget: nothing more while 4 are unanswered")
  count("engine")
end

-- a scripted port: every line written is kept, replies are handed in by the test
local function scripted(size)
  local P = { now = 1000, written = {}, replies = {} }
  P.port = { time = function() return P.now end, read = function() return table.remove(P.replies, 1) or "" end,
    write = function(s) P.written[#P.written + 1] = s end }
  P.img = make_image({ size = size })
  P.F = new_fs({ ["/f"] = P.img })
  P.t = U.new_transfer({ link = L, port = P.port, fs = P.F.fs, id = 0x100, old = "1",
    file = { path = "/f", size = size, hash = string.sub(P.img, -32), version = "2" } })
  function P.step(dt) C.mem_guard() P.now = P.now + (dt or 5) P.t.step() end
  function P.reply(id, ...) P.replies[#P.replies + 1] = L.encode_frame(id, { ... }) end
  function P.last() return L.parse(P.written[#P.written], "request") end
  P.t.step()
  P.reply(0x100, "OK", "156", tostring((size + 155) // 156))
  P.step() -- UDATA 0 (0x101) and 1 (0x102)
  return P
end

do -- replies out of order: base never goes back
  local P = scripted(5000)
  eq(#P.written, 3, "scripted: UBEGIN + 2 UDATA")
  P.reply(0x102, "OK", "2")
  P.reply(0x101, "OK", "1")
  P.step()
  eq(P.t.base, 2, "out of order: base stays 2")
  local Q = scripted(5000)
  Q.reply(0x101, "OK", "1")
  Q.reply(0x102, "OK", "0") -- an ESP32 contradicting itself
  Q.step()
  eq(Q.t.base, 1, "base never goes back")
  -- the window frees up: no restart once the next replies come in time
  for _ = 1, 40 do
    local p = P.last()
    if p.word == "UDATA" then P.reply(p.id, "OK", tostring(L.dec_int(p.fields[1]) + 1)) end
    P.step()
  end
  eq(P.t.stats.restarts, 0, "out of order: no restart (answered lines are retired)")
  count("engine")
end

do -- GAP beyond what was sent: ignored
  local P = scripted(5000)
  P.reply(0x101, "ER", "GAP", "3")
  P.step()
  eq(P.t.stats.restarts, 0, "GAP n > next: ignored")
  P.reply(0x102, "ER", "GAP", "2")
  P.step()
  eq(P.t.stats.restarts, 1, "GAP n = next: a (harmless) restart from n")
  eq(P.t.base, 2, "GAP n: everything below n is done")
  count("engine")
end

do -- ER GAP with a negative or malformed number (spec §2: >= 0): a bad reply, never chunk -1
  for _, bad in ipairs({ "-1", "-2147483648", "01", "x" }) do
    local P = scripted(5000)
    local n = #P.written
    P.replies[#P.replies + 1] = "TS1 0101 ER GAP " .. bad .. "*" .. L.hex4(L.crc16("TS1 0101 ER GAP " .. bad)) .. "\n"
    P.step()
    eq(P.t.stats.restarts, 0, "GAP " .. bad .. ": no restart")
    eq(P.t.phase, "data", "GAP " .. bad .. ": still sending")
    eq(P.t.base, 0, "GAP " .. bad .. ": nothing done")
    for i = n + 1, #P.written do
      local fr = L.parse(P.written[i], "request")
      check(fr and L.dec_int(fr.fields[1], 0) ~= nil, "GAP " .. bad .. ": no negative chunk sent")
    end
  end
  -- ER GAP without its number
  local P = scripted(5000)
  P.reply(0x101, "ER", "GAP")
  P.step()
  eq(P.t.stats.restarts, 0, "GAP without a number: no restart")
  count("engine")
end

do -- UEND answered ER GAP -1: a bad reply ends the transfer (no restart from chunk -1)
  local P = scripted(300) -- 2 chunks
  P.reply(0x101, "OK", "1")
  P.reply(0x102, "OK", "2")
  P.step()
  local uend = P.last()
  eq(uend and uend.word, "UEND", "UEND GAP -1: UEND sent")
  P.reply(uend.id, "ER", "GAP", "-1")
  P.step()
  eq(P.t.stats.restarts, 0, "UEND GAP -1: no restart")
  eq(P.t.result and P.t.result.kind, "failed", "UEND GAP -1: failed")
  for _, l in ipairs(P.written) do
    check(not string.find(l, "UDATA -", 1, true), "UEND GAP -1: no UDATA -1")
  end
  count("engine")
end

do -- ER CRC: like a lost reply (no restart at once); the oldest's timeout restarts
  local P = scripted(5000)
  local n = #P.written
  P.reply(0x101, "ER", "CRC")
  P.reply(0x102, "ER", "FORMAT")
  P.step()
  eq(P.t.stats.restarts, 0, "ER CRC: no restart at once")
  eq(P.t.phase, "data", "ER CRC / FORMAT: no failure either")
  eq(#P.written, n + 1, "ER CRC: the window goes on (chunk 2; the FIFO budget allows one)")
  P.step(5)
  eq(#P.written, n + 2, "ER CRC: chunk 3")
  P.step(5)
  eq(#P.written, n + 2, "ER CRC: nothing more (4 unanswered)")
  P.step(85) -- 1 s after chunk 0 was sent
  eq(P.t.stats.restarts, 1, "ER CRC: the timeout of the oldest restarts")
  P.step(5)
  local p = L.parse(P.written[n + 3], "request")
  eq(p and p.fields[1], "0", "ER CRC: then chunk 0 again")
  check(p and p.id > 0x104, "ER CRC: with a new id")
  -- late OKs to the forgotten lines (or a foreign id) are ignored
  P.reply(0x102, "OK", "1")
  P.reply(0x7777, "OK", "1")
  P.step()
  eq(P.t.base, 0, "a reply to a forgotten line (or a foreign id) is ignored")
  count("engine")
end

do -- ER CRC to a repeat while a sector chunk is in flight: nothing written until its reply
  local P = scripted(8000)
  local answered = {}
  local function answer_below(limit)
    for _, l in ipairs(P.written) do
      local p = L.parse(l, "request")
      if p and p.word == "UDATA" and not answered[p.id] then
        local k = L.dec_int(p.fields[1])
        if k < limit then answered[p.id] = true P.reply(p.id, "OK", tostring(k + 1)) end
      end
    end
  end
  local ids = {}
  for _ = 1, 200 do
    answer_below(24)
    P.step()
    for _, l in ipairs(P.written) do
      local p = L.parse(l, "request")
      if p and p.word == "UDATA" then ids[L.dec_int(p.fields[1])] = p.id end
    end
    if ids[26] then break end
  end
  check(ids[24] and ids[25] and ids[26], "sector case: 24, 25 and the sector chunk 26 in flight")
  check(U.is_sector(26, (8000 + 155) // 156), "sector case: 26 is a sector chunk")
  local n = #P.written
  -- 24 was a repeat (the ESP32's next is already 27) and arrived damaged; 26 is being written
  P.reply(ids[24], "ER", "CRC")
  for _ = 1, 10 do P.step() end -- 500 ms
  eq(#P.written, n, "sector case: no line while the sector chunk is unanswered")
  eq(P.t.stats.restarts, 0, "sector case: no restart")
  P.reply(ids[26], "OK", "27")
  P.step()
  eq(P.t.base, 27, "sector case: its reply moves on")
  check(#P.written > n, "sector case: sending goes on after the sector chunk's reply")
  eq(L.parse(P.written[n + 1], "request").fields[1], "27", "sector case: from chunk 27")
  -- the same without the reply: nothing until the oldest's 1 s timeout
  local Q = scripted(8000)
  answered, ids = {}, {}
  P = Q
  for _ = 1, 200 do
    answer_below(24)
    Q.step()
    for _, l in ipairs(Q.written) do
      local p = L.parse(l, "request")
      if p and p.word == "UDATA" then ids[L.dec_int(p.fields[1])] = ids[L.dec_int(p.fields[1])] or { p.id, Q.now } end
    end
    if ids[26] then break end
  end
  local m = #Q.written
  Q.reply(ids[24][1], "ER", "CRC")
  while Q.now - ids[24][2] < 99 do Q.step(1) end
  eq(#Q.written, m, "sector case, no reply: nothing before 1 s")
  Q.step(1)
  Q.step(5)
  eq(Q.t.stats.restarts, 1, "sector case, no reply: the timeout restarts")
  eq(L.parse(Q.written[m + 1], "request").fields[1], "24", "sector case, no reply: from the oldest not done")
  count("engine")
end

do -- after UEND's ER GAP the data reader starts clean (no stale fragment before the next reply)
  local P = scripted(300) -- 2 chunks
  P.replies[#P.replies + 1] = L.encode_frame(0x101, { "OK", "1" })
  P.replies[#P.replies + 1] = L.encode_frame(0x102, { "OK", "2" })
  P.replies[#P.replies + 1] = "TS1 01" -- a fragment, no LF
  P.step()
  eq(P.t.phase, "end", "fragment: all chunks done -> UEND")
  local uend = P.last()
  eq(uend and uend.word, "UEND", "fragment: UEND sent")
  P.reply(uend.id, "ER", "GAP", "1")
  P.step()
  eq(P.t.phase, "data", "fragment: back to data")
  eq(P.t.stats.restarts, 1, "fragment: one restart (the GAP)")
  local again = P.last()
  eq(again and again.fields[1], "1", "fragment: chunk 1 again")
  P.reply(again.id, "OK", "2")
  P.step()
  eq(P.t.phase, "end", "fragment: the reply was read (the fragment was dropped)")
  eq(P.t.stats.restarts, 1, "fragment: no timeout restart")
  count("engine")
end

do -- the 1 s timeout of the oldest
  local P = scripted(5000)
  local n = #P.written
  P.step(99)
  eq(P.t.stats.restarts, 0, "timeout: not at 990 ms")
  eq(#P.written, n + 2, "timeout: chunks 2 and 3 went out meanwhile (window 4)")
  P.step(1)
  eq(P.t.stats.restarts, 1, "timeout: at 1 s")
  P.step(5)
  eq(L.parse(P.written[n + 3], "request").fields[1], "0", "timeout: chunk 0 again")
  count("engine")
end

do -- UABORT waits for room in the TX FIFO
  local P = scripted(5000)
  local n = #P.written
  check(P.t.cancel(), "cancel accepted")
  P.step(0)
  eq(#P.written, n, "UABORT: not while the FIFO is full (468 + 40 > 480)")
  P.step(2)
  eq(#P.written, n + 1, "UABORT: 20 ms later")
  check(has(P.written[n + 1], " UABORT*"), "UABORT: the line")
  count("engine")
end

do -- no rate before 1 s of data
  local P = scripted(5000)
  P.reply(0x101, "OK", "1")
  P.step(5)
  local done, _, rate, eta = P.t.progress()
  eq(done, 156, "progress: one chunk")
  eq(rate, nil, "progress: no rate before 1 s")
  eq(eta, nil, "progress: no eta before 1 s")
  local _, _, rate2 = P.t.progress(P.now + 100)
  check(rate2 ~= nil, "progress: a rate after 1 s")
  count("engine")
end

do -- check_file: sizes and short reads
  local P = U.FOLDER
  local img = make_image({ size = 5000 })
  local F = new_fs({ [P .. "a.bin"] = string.rep("x", 383), [P .. "b.bin"] = img })
  eq(U.check_file(F.fs, P .. "a.bin", INFO).why, "too small (383 bytes)", "check_file: 383 bytes, not opened")
  eq(F.opens, 0, "check_file: a too small file is not opened")
  local fs = {}
  for k, f in pairs(F.fs) do fs[k] = f end
  fs.read = function(h, n) if n == 352 then return string.sub(F.fs.read(h, n), 1, 351) end return F.fs.read(h, n) end
  eq(U.check_file(fs, P .. "b.bin", INFO).why, "can't read the file", "check_file: a short head read")
  eq(U.udata_len(5993, 156 * 5994), 234, "udata_len: the longest line")
  eq(U.udata_len(0, 100), 15 + 1 + 1 + 136 + 6, "udata_len: a short single chunk")
  count("engine")
end

C.report("test_update")
