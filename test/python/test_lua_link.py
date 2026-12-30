"""Unit tests for tools/lua_link.py: the shared vectors, the client, and every subcommand
against a fake ESP32 that behaves like the fixture in test/vectors/lua_link.txt.

    python3 -m unittest discover -s test/python -v
"""
import importlib.util
import io
import os
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "lua_link.py")
_spec = importlib.util.spec_from_file_location("lua_link", TOOL)
ll = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ll)


def plain(responder):
    """A scripted responder behind the CLI's RXWIN 0 (section 3.1): RXWIN gets OK 0, the rest the script."""
    return lambda req: ll.reply_to(req, ["OK", "0"]) if b" RXWIN " in req else responder(req)


def h(b):
    return ll.encode_text(b)


def assert_no_secret(tc, text, secrets):
    """No password in text: not plain, not its hex, not any 8 hex digits (4 bytes) of it."""
    for pw in secrets:
        tc.assertNotIn(pw.decode("latin-1"), text)
        hx = h(pw)
        for i in range(len(hx) - 7):
            tc.assertNotIn(hx[i:i + 8], text, "hex of a password in %r" % text)


class FakeESP:
    """The vectors' fixture as a responder for ll.FakePort (frame-level errors aside)."""

    CHANGING = ("ADD", "FORGET", "UP", "DOWN", "PPWSET", "PPWCLR", "RETRYSET", "WIPE")

    def __init__(self):
        self.secrets = [(b"home", b"homepassword"), (b"hotspot", b"")]
        self.portal = [(b"cafe", b""), (b"home", b"homepassword"), (b"work", b"workpassword")]
        self.ppw = b"portalpass1"
        self.retry = (0, 30, 90)  # the late retry: on, minutes, hard cap (never set: the defaults)
        self.state, self.wifi = "DONE", "OFF"
        self.scan = None          # None | "RUN" | list of (ssid, rssi, open)
        self.portal_open = False
        self.last_change = None   # (line, reply)
        self.lines = []           # every request line received
        self.rxwin_lines = []     # RXWIN lines (the CLI sends RXWIN 0 first)

    def __call__(self, line):
        if b" RXWIN " in line:
            # The CLI's RXWIN 0 before its first request (section 3.1): plumbing, not one of the
            # command's lines (rxwin_lines counts them).
            self.rxwin_lines.append(line)
            rid, tokens = ll.parse_line(line, request=True)
            return ll.encode_line(rid, self.handle(tokens[0], tokens[1:]), request=False)
        self.lines.append(line)
        try:
            rid, tokens = ll.parse_line(line, request=True)
        except ll.ProtocolError:
            return None
        if self.portal_open:
            return ll.encode_line(rid, ["ER", "PORTAL"], request=False)
        if tokens[0] in self.CHANGING and self.last_change and self.last_change[0] == line:
            return self.last_change[1]
        reply = ll.encode_line(rid, self.handle(tokens[0], tokens[1:]), request=False)
        if tokens[0] in self.CHANGING:
            self.last_change = (line, reply)
        return reply

    def handle(self, cmd, f):
        try:
            return getattr(self, "c_" + cmd)(*f)
        except AttributeError:
            return ["ER", "UNKNOWN"]
        except (TypeError, ll.ProtocolError):
            return ["ER", "ARGS"]

    def c_HELLO(self):
        return ["OK", "1", "1.0.0", "XIAO", "5"]

    def c_STATUS(self):
        return ["OK", "1", "1765000000", "1764999000", self.state, self.wifi,
                "SET" if self.ppw else "OPEN", "S", "-61", h(b"home"), "pool.ntp.org", "0", "0"]

    def _list(self):
        out, seen = [], []
        for src, lst in (("S", self.secrets), ("P", self.portal)):
            for slot, e in enumerate(lst):
                out.append((src, slot, e[0], e[1], e not in seen))
                seen.append(e)
        return out

    def c_NET(self, i):
        i = ll.decode_int(i)
        if i < 0:
            raise ll.ProtocolError("negative")
        lst = self._list()
        if i >= len(lst):
            return ["ER", "RANGE"]
        src, slot, ssid, pw, used = lst[i]
        return ["OK", str(i), str(len(lst)), src, str(slot), "0" if pw else "1", "1" if used else "0",
                h(ssid)]

    def c_SCAN(self):
        if self.state in ("IDLE", "CONNECT", "NTP"):
            return ["ER", "BUSY"]
        self.scan = "RUN"
        return ["OK", "RUN"]

    def c_SCANR(self, i):
        i = ll.decode_int(i)
        if self.scan is None:
            return ["ER", "NOSCAN"]
        if self.scan == "RUN":
            self.scan = [(b"cafe", -50, 1), (b"home", -61, 0), (b"Caf\xc3\xa9 *", -80, 1)]
            return ["OK", "RUN"]
        if i >= len(self.scan):
            return ["OK", str(len(self.scan))]
        ssid, rssi, op = self.scan[i]
        return ["OK", str(len(self.scan)), str(i), str(rssi), str(op), h(ssid)]

    def c_ADD(self, ssid, pw):
        ssid, pw = [ll.decode_text(x).encode("latin-1") for x in (ssid, pw)]
        if not 1 <= len(ssid) <= 31 or b"\0" in ssid:
            return ["ER", "SSID"]
        if pw and (not 8 <= len(pw) <= 64 or b"\0" in pw):
            return ["ER", "PASS"]
        for slot, (s, p) in enumerate(self.portal):
            if s == ssid:
                if p == pw:
                    return ["OK", "SAME", str(slot)]
                self.portal[slot] = (ssid, pw)
                return ["OK", "UPDATED", str(slot)]
        if len(self.portal) >= 5:
            return ["ER", "FULL"]
        self.portal.append((ssid, pw))
        return ["OK", "ADDED", str(len(self.portal) - 1)]

    def _find(self, slot, ssid):
        slot = ll.decode_int(slot)
        ssid = ll.decode_text(ssid).encode("latin-1")
        if not 0 <= slot < len(self.portal) or self.portal[slot][0] != ssid:
            return None
        return slot

    def c_FORGET(self, slot, ssid):
        s = self._find(slot, ssid)
        if s is None:
            return ["ER", "NOSUCH"]
        del self.portal[s]
        return ["OK"]

    def _move(self, slot, ssid, d):
        s = self._find(slot, ssid)
        if s is None:
            return ["ER", "NOSUCH"]
        if not 0 <= s + d < len(self.portal):
            return ["ER", "EDGE"]
        p = self.portal
        p[s], p[s + d] = p[s + d], p[s]
        return ["OK", str(s + d)]

    def c_UP(self, slot, ssid):
        return self._move(slot, ssid, -1)

    def c_DOWN(self, slot, ssid):
        return self._move(slot, ssid, 1)

    def c_SYNC(self):
        if not self.secrets and not self.portal:
            return ["ER", "NONETS"]
        if self.state == "CONNECT":
            return ["OK", "RUNNING"]
        self.state, self.wifi = "CONNECT", "SYNC"
        return ["OK", "STARTED"]

    def c_PPWSET(self, pw):
        pw = ll.decode_text(pw).encode("latin-1")
        if not 8 <= len(pw) <= 63:
            return ["ER", "PPWLEN"]
        if not all(0x20 <= b <= 0x7E for b in pw):
            return ["ER", "PPWCHARS"]
        self.ppw = pw
        return ["OK"]

    def c_PPWCLR(self):
        self.ppw = b""
        return ["OK"]

    def c_PORTAL(self, word=None):
        if word != "OPEN":
            return ["ER", "ARGS"]
        if self.state != "DONE" or self.scan == "RUN":
            return ["ER", "BUSY"]
        self.portal_open = True
        return ["OK"]

    def c_WIPE(self, word=None):
        if word != "ERASE":
            return ["ER", "ARGS"]
        self.portal, self.ppw, self.retry = [], b"", (0, 30, 90)
        return ["OK"]

    def c_RETRY(self):
        return ["OK"] + [str(v) for v in self.retry]

    def c_RETRYSET(self, on, minutes, cap):
        on, minutes, cap = [ll.decode_int(v) for v in (on, minutes, cap)]
        if on not in (0, 1) or minutes < 0 or cap < 0:
            return ["ER", "ARGS"]
        if not 5 <= minutes <= 240 or not 30 <= cap <= 150:
            return ["ER", "RANGE"]
        self.retry = (on, minutes, cap)
        return self.c_RETRY()

    def c_DIAG(self):
        return ["OK", "2", "RUN", "2", "3", "1", "2", "1", "-61", h(b"home"), "JOIN", "PASS", "15"]

    # Firmware update (section 7) as far as the fixture goes: no session is ever started.
    def c_UINFO(self):
        return ["OK", "1.0.0", "XIAO", "NMEA", "1310720", "-", "IDLE"]

    def c_UBEGIN(self, size, sha):
        if ll.decode_int(size) < 0 or len(sha) != 64:
            raise ll.ProtocolError("bad UBEGIN")
        ll.decode_text(sha)
        if self.state in ("IDLE", "CONNECT", "NTP") or self.scan == "RUN":
            return ["ER", "BUSY"]
        return ["ER", "FLASH"]          # not part of the fixture

    def c_UDATA(self, seq, data):
        return ["ER", "NOSESS"]

    def c_UEND(self):
        return ["ER", "NOSESS"]

    def c_UAPPLY(self):
        return ["ER", "NOSESS"]

    def c_UABORT(self):
        return ["OK"]

    # TIME and RXWIN (section 4): the fixture's clock; pacing itself is ll.FakePacer's.
    utc, age = 1765000000, 0

    def c_TIME(self):
        return ["OK", str(self.utc), str(self.age)]

    def c_RXWIN(self, w):
        v = ll.decode_int(w)
        if v != 0 and not 16 <= v <= 200:
            raise ll.ProtocolError("window")
        return ["OK", w]


class Vectors(unittest.TestCase):
    """One test per record kind of test/vectors/lua_link.txt."""

    @classmethod
    def setUpClass(cls):
        cls.records = ll.load_vectors()

    def run_kind(self, kind):
        n = 0
        for no, k, f in self.records:
            if k == kind:
                n += 1
                with self.subTest(line=no):
                    self.assertIsNone(ll.check_record(kind, f))
        self.assertGreater(n, 0, "no %s records" % kind)

    def test_crc(self):
        self.run_kind("crc")

    def test_hex(self):
        self.run_kind("hex")

    def test_badhex(self):
        self.run_kind("badhex")

    def test_int(self):
        self.run_kind("int")

    def test_badint(self):
        self.run_kind("badint")

    def test_frame(self):
        self.run_kind("frame")

    def test_reject(self):
        self.run_kind("reject")

    def test_decode(self):
        self.run_kind("decode")

    def test_baddecode(self):
        self.run_kind("baddecode")

    def test_x(self):
        self.run_kind("x")

    def test_pace(self):
        self.run_kind("pace")

    def test_no_unknown_kinds(self):
        counts, failures = ll.check_vectors()
        self.assertEqual(failures, [])
        self.assertEqual(set(counts), set(ll.KINDS))

    def test_fake_esp_replays_the_exchanges(self):
        """The FakeESP below answers every well-formed x request exactly as the vectors say."""
        esp = FakeESP()
        for no, k, f in self.records:
            if k != "x":
                continue
            req, rep = ll.unescape(f[0]), ll.unescape(f[1])
            try:
                ll.parse_line(req, request=True)
            except ll.ProtocolError:
                continue
            with self.subTest(line=no):
                self.assertEqual(esp(req), rep)


class Protocol(unittest.TestCase):
    """Edges the vectors don't pin down."""

    def test_crc_check_value_and_str(self):
        self.assertEqual(ll.crc16(b"123456789"), 0x29B1)
        self.assertEqual(ll.crc16("123456789"), 0x29B1)
        self.assertEqual(ll.crc16(b""), 0xFFFF)

    def test_int_limits(self):
        self.assertEqual(ll.decode_int("-1"), -1)
        self.assertEqual(ll.decode_int("10"), 10)
        for bad in ("1 ", " 1", "0x1", "--1", "1-", "٣"):
            self.assertRaises(ll.ProtocolError, ll.decode_int, bad)

    def test_text(self):
        self.assertEqual(ll.decode_text("00FF"), "\x00\xff")
        for bad in ("0", "0g", "-0", "--", "a0", "", "0A0"):
            self.assertRaises(ll.ProtocolError, ll.decode_text, bad)

    def frame(self, body):
        body = body.encode() if isinstance(body, str) else body
        return b"%s*%04X\n" % (body, ll.crc16(body))

    def test_reply_limits(self):
        ok = self.frame("TS1 0001 OK " + " ".join(["1"] * 12))
        self.assertEqual(ll.parse_line(ok)[1][0], "OK")
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK " + " ".join(["1"] * 13)))
        # 200 bytes with the LF is the most a reply may have; 201 is refused.
        body = "TS1 0001 OK "
        f128 = "A" * 128
        line = self.frame(body + f128 + " " + "B" * (200 - 1 - 5 - len(body) - 129))
        self.assertEqual(len(line), 200)
        ll.parse_line(line)
        line = self.frame(body + f128 + " " + "B" * (201 - 1 - 5 - len(body) - 129))
        self.assertRaises(ll.ProtocolError, ll.parse_line, line)
        # ... while a request may have 240 bytes and 4 fields, not 5.
        req = self.frame("TS1 0001 ADD " + "A" * 128 + " " + "B" * (240 - 6 - 13 - 129))
        self.assertEqual(len(req), 240)
        ll.parse_line(req, request=True)
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame(req[:-6] + b"C"), True)
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 X 1 2 3 4 5"), True)
        ll.parse_line(self.frame("TS1 0001 X 1 2 3 4"), True)

    def test_fields(self):
        ll.parse_line(self.frame("TS1 0001 OK " + "A" * 128))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK " + "A" * 129))
        ll.parse_line(self.frame("TS1 0001 OK !~"))
        ll.parse_line(self.frame("TS1 0001 ABCDEFGH"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK a\x7f"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK1"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK 1 "))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame(" TS1 0001 OK"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 OK") + b"x")
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 00001 OK"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, self.frame("TS1 0001 O-K"))
        self.assertRaises(ll.ProtocolError, ll.parse_line, b"TS1 0001 OK*12A\n")
        self.assertRaises(ll.ProtocolError, ll.parse_line, b"TS1 0001 OK 1\n")

    def test_decode_er_and_shapes(self):
        f = self.frame
        self.assertEqual(ll.decode_reply("NET", f("TS1 0001 ER BUSY")), {"ok": "0", "err": "BUSY"})
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "NET", f("TS1 0001 ER BUSY 1 2"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "NET", f("TS1 0001 ER 12"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "FOO", f("TS1 0001 OK"))
        # Only OK and ER are replies, even when the fields fit the command's shape.
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "NET", f("TS1 0001 MAYBE 0 5 S 0 0 1 686F6D65"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "FORGET", f("TS1 0001 FORGET"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "SCAN", f("TS1 0001 OK RAN"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "SCANR", f("TS1 0001 OK 3 0 -50 2 41"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "HELLO", f("TS1 0001 OK 1 x ESP 5"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "STATUS",
                          f("TS1 0001 OK 1 1 1 DONE OFF SET S -61 686F6D65 pool 0 2"))
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "STATUS",
                          f("TS1 0001 OK 1 1 1 DONE OFF SET Q -61 686F6D65 pool 0 0"))
        self.assertEqual(ll.decode_reply("UP", f("TS1 0001 OK 0"))["slot"], "0")
        self.assertRaises(ll.ProtocolError, ll.decode_reply, "UP", f("TS1 0001 OK -"))

    def test_encode_refuses_without_quoting(self):
        with self.assertRaises(ll.ProtocolError) as cm:
            ll.encode_line(1, ["PPWSET", "secret*pass"])
        self.assertNotIn("secret", str(cm.exception))
        self.assertRaises(ll.ProtocolError, ll.encode_line, 0x10000, ["HELLO"])
        self.assertEqual(ll.encode_line(0xFFFF, ["NET", "0"]), b"TS1 FFFF NET 0*4F35\n")

    def test_vector_unescape(self):
        self.assertEqual(ll.unescape(b"a\\\\b\\t\\n\\r\\x00\\xFF"), b"a\\b\t\n\r\x00\xff")
        self.assertRaises(ValueError, ll.unescape, b"[\\]")

    def test_printable_roundtrip(self):
        raw = b"Caf\xc3\xa9 \\ \x01"
        self.assertEqual(ll.printable(raw), "Caf\\xC3\\xA9 \\\\ \\x01")
        self.assertEqual(ll.parse_escaped(ll.printable(raw)), raw)
        self.assertEqual(ll.parse_escaped("Café"), "Café".encode())


class Client(unittest.TestCase):
    def test_client_checks(self):
        self.assertEqual(ll.client_checks(), [])

    def test_crc_error_resent(self):
        seq = [["ER", "CRC"], ["OK", "1", "1.0.0", "XIAO", "5"]]
        port = ll.FakePort(lambda req: ll.reply_to(req, seq.pop(0)))
        link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=5)
        self.assertEqual(link.call(["HELLO"])["board"], "XIAO")
        self.assertEqual(len(port.written), 2)

    def test_timeout_then_wait_keeps_tries(self):
        # lost, WAIT, lost, lost: the send WAIT answered is not a try, the 3 lost ones are
        # (spec section 3): no 5th send.
        seq = [None, ["ER", "WAIT"], None, None, ["OK"]]

        def r(req):
            t = seq.pop(0)
            return ll.reply_to(req, t) if t else None
        port = ll.FakePort(r)
        link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=5)
        self.assertRaises(ll.LinkError, link.call, ["PPWCLR"])
        self.assertEqual(len(port.written), 4)

    def test_random_start_id(self):
        port = ll.FakePort(lambda req: None)
        ids = {ll.Link(port).next_id for _ in range(50)}
        self.assertTrue(all(1 <= i <= 0xFFFF for i in ids))
        self.assertGreater(len(ids), 1)


class SettlePort(ll.FakePort):
    """The ESP32's pin switch as main.cpp's linkSendReady() makes it (section 1.1), timed: what was written
    before `at` waits in the boot's backlog (identical copies in a row get one reply). At `at` the lone LF;
    then the firmware sits in its 100 ms settle wait, reading nothing, and sends LF and the backlog's
    replies; a line written during the wait is no backlog copy and gets its own reply right behind them
    (bench, 2026-12-14). After that, lines are answered at once."""

    def __init__(self, responder, at):
        ll.FakePort.__init__(self, responder)
        self.at, self.queue, self.stage, self.bursts, self.during = at, [], 0, [], []

    def write(self, data):
        if self.stage == 1:
            self.during.append(data)
        if self.stage == 2:
            return ll.FakePort.write(self, data)
        self.pending += data
        while b"\n" in self.pending:
            line, self.pending = self.pending.split(b"\n", 1)
            self.written.append(line + b"\n")
            self.queue.append((self.stage, line + b"\n"))
        return len(data)

    def read(self, n=1):
        now = self.clock() + 1e-9
        if self.stage == 0 and now >= self.at:
            self.stage, self.rx = 1, self.rx + b"\n"
        elif self.stage == 1 and now >= self.at + 0.1:
            out, prev = b"\n", None
            for stage, line in self.queue:
                if stage == 1 or line != prev:
                    out += self.responder(line) or b""
                prev = line
            self.stage, self.queue, self.rx = 2, [], self.rx + out
            self.bursts.append(len(out))
        return ll.FakePort.read(self, n)


class SettleLF(unittest.TestCase):
    """A lone LF less than 0.2 s before a timeout is the pin switch: no try, no copy (section 6.2)."""

    def run_one(self, rxwin, off):
        pacer = ll.FakePacer(lambda req: ll.reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]))
        port = SettlePort(pacer, at=1000.0 + 1.0 - off)     # the clock starts at 1000.0, the request with it
        link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=rxwin,
                       log=lambda m: None)
        link.drained = True
        d = link.call(["HELLO"])
        return port, link, d

    def test_paced_lf_before_timeout(self):
        for off in (0.0, 0.05, 0.1):
            with self.subTest(off=off):
                port, link, d = self.run_one(24, off)
                self.assertEqual(d["fw"], "1.0.0")
                sent = [ll.parse_line(l, request=True)[1][0] for l in port.written if l.startswith(b"TS1")]
                self.assertEqual(sent, ["RXWIN", "HELLO"])      # no try, no copy
                self.assertEqual(port.bursts, [21])             # LF + RXWIN's OK: within a 31-byte ring
                self.assertEqual(link.pacing_errors, 0)
                self.assertEqual(port.during, [])

    def test_paced_lf_before_second_check(self):
        # the LF after the silence's copy: still one copy and no try (the backlog's copy gets no reply)
        for off in (0.0, 0.05):
            with self.subTest(off=off):
                pacer = ll.FakePacer(lambda req: ll.reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]))
                port = SettlePort(pacer, at=1002.0 - off)
                link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24,
                               log=lambda m: None)
                link.drained = True
                self.assertEqual(link.call(["HELLO"])["fw"], "1.0.0")
                sent = [ll.parse_line(l, request=True)[1][0] for l in port.written if l.startswith(b"TS1")]
                self.assertEqual(sent, ["RXWIN", "RXWIN", "HELLO"])
                self.assertEqual(port.bursts, [21])
                self.assertEqual(link.pacing_errors, 0)
                self.assertEqual(port.during, [])

    def test_whole_lf_before_timeout(self):
        # without --rxwin (link.lua's rules): RXWIN 0 and the request both wait in the backlog
        for off in (0.0, 0.05):
            with self.subTest(off=off):
                port, link, d = self.run_one(0, off)
                self.assertEqual(d["fw"], "1.0.0")
                sent = [ll.parse_line(l, request=True)[1][0] for l in port.written if l.startswith(b"TS1")]
                self.assertEqual(sent, ["RXWIN", "HELLO"])
                self.assertEqual(port.during, [])               # nothing sent during the switch's wait

    def test_crlf_noise_is_no_switch(self):
        # NMEA lines (CR LF) on a wrongly wired pin: the LF ends a line, no hold-off; the tries go at 1 s
        port = ll.FakePort(lambda req: b"$GPGGA,1*00\r\n")
        link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24,
                       log=lambda m: None)
        sends = []
        w = port.write
        port.write = lambda data: (sends.append(port.clock()), w(data))[1]
        self.assertRaises(ll.LinkError, link.call, ["HELLO"])
        gaps = [round(b - a, 2) for a, b in zip(sends, sends[1:])]
        self.assertTrue(all(g <= 1.06 for g in gaps), gaps)


class Commands(unittest.TestCase):
    """Every subcommand through main(), against FakeESP."""

    def run_cli(self, *argv, esp=None, stdin=None, passwords=None, start_id=0x0100, paced=False,
                wallclock=None):
        self.esp = esp or FakeESP()
        self.pacer = ll.FakePacer(self.esp) if paced else None
        self.port = ll.FakePort(self.pacer or self.esp)
        out, log = [], []
        patches = []
        if stdin is not None:
            patches.append(mock.patch.object(ll.sys, "stdin", io.StringIO(stdin)))
        if passwords is not None:
            patches.append(mock.patch.object(ll.getpass, "getpass", side_effect=list(passwords)))
        for p in patches:
            p.start()
        try:
            rc = ll.main(["/dev/fake"] + list(argv), open_port=lambda a: self.port, clock=self.port.clock,
                         sleep=self.port.clock.sleep, start_id=start_id, out=out.append, log=log.append,
                         **({"wallclock": wallclock} if wallclock else {}))
        finally:
            for p in patches:
                p.stop()
        self.out, self.log = "\n".join(out), "\n".join(log)
        return rc

    def test_hello(self):
        self.assertEqual(self.run_cli("hello"), 0)
        self.assertIn("firmware 1.0.0, board XIAO", self.out)

    def test_status(self):
        self.assertEqual(self.run_cli("status"), 0)
        for s in ("synced:      yes", "2025-12-06T05:46:40Z", "last sync:   2025-12-06T05:30:00Z (1000 s ago)",
                  "DONE", "Wi-Fi:       OFF", "portal pw:   SET", "secrets.h home at -61 dBm",
                  "pool.ntp.org", "0 ms", "pending:     no"):
            self.assertIn(s, self.out)

    def test_status_after_2038(self):
        # utc/last are int32 (32-bit time_t): past 2038-01-19T03:14:07Z they come out negative
        esp = FakeESP()
        esp.c_STATUS = lambda: ["OK", "1", "-2147483600", "-2147483648", "DONE", "OFF", "SET", "-", "0", "-",
                                "-", "0", "0"]
        self.assertEqual(self.run_cli("status", esp=esp), 0)
        self.assertEqual(self.out.count("invalid (negative"), 2, self.out)
        self.assertNotIn("1901", self.out)
        esp.c_STATUS = lambda: ["OK", "0", "0", "0", "IDLE", "OFF", "SET", "-", "0", "-", "-", "0", "0"]
        self.assertEqual(self.run_cli("status", esp=esp), 0)
        self.assertIn("UTC time:    unknown (not synced)", self.out)
        self.assertIn("last sync:   never", self.out)

    def test_list(self):
        self.assertEqual(self.run_cli("list"), 0)
        lines = self.out.splitlines()
        self.assertEqual(len(lines), 7)
        self.assertRegex(lines[4], r"^ 3  P +1 +no +no  home$")
        self.assertRegex(lines[2], r"^ 1  S +1 +yes +yes  hotspot$")

    def test_list_empty_and_odd_ssid(self):
        esp = FakeESP()
        esp.secrets, esp.portal = [], []
        self.assertEqual(self.run_cli("list", esp=esp), 0)
        self.assertIn("no networks", self.out)
        esp = FakeESP()
        esp.portal = [(b"a\x01b\\", b"")]
        self.run_cli("list", esp=esp)
        self.assertIn("a\\x01b\\\\", self.out)

    def test_scan(self):
        self.assertEqual(self.run_cli("scan"), 0)
        self.assertIn("-80  yes  Caf\\xC3\\xA9 *", self.out)
        self.assertIn("-61   no  home", self.out)
        cmds = [ll.parse_line(x, True)[1] for x in self.esp.lines]
        self.assertEqual(cmds, [["SCAN"], ["SCANR", "0"], ["SCANR", "0"], ["SCANR", "1"], ["SCANR", "2"]])

    def test_scan_busy(self):
        esp = FakeESP()
        esp.state = "CONNECT"
        self.assertEqual(self.run_cli("scan", esp=esp), 1)
        self.assertIn("ER BUSY", self.out)

    def test_add_getpass(self):
        self.assertEqual(self.run_cli("-v", "add", "lab", passwords=["labpassword", "labpassword"]), 0)
        self.assertIn("ADDED slot 3", self.out)
        self.assertEqual(self.esp.portal[3], (b"lab", b"labpassword"))
        self.assertNotIn("labpassword", self.out + self.log)
        self.assertNotIn(h(b"labpassword"), self.out + self.log)
        self.assertIn("<hidden>", self.log)

    def test_add_mismatch_and_bad(self):
        self.assertEqual(self.run_cli("add", "lab", passwords=["labpassword", "labpassw0rd"]), 2)
        self.assertEqual(self.esp.lines, [])
        self.assertEqual(self.run_cli("add", "lab", passwords=["short", "short"]), 2)
        self.assertEqual(self.run_cli("add", "lab", passwords=["", ""]), 2)
        self.assertEqual(self.run_cli("add", "x" * 32, "--open"), 2)

    def test_add_stdin_and_open(self):
        self.assertEqual(self.run_cli("add", "work", "--password-stdin", stdin="newpassword\n"), 0)
        self.assertIn("UPDATED slot 2", self.out)
        self.assertEqual(self.run_cli("add", "cafe", "--open"), 0)
        self.assertIn("SAME slot 0", self.out)

    def test_add_full(self):
        esp = FakeESP()
        esp.portal += [(b"x", b""), (b"y", b"")]
        self.assertEqual(self.run_cli("add", "z", "--open", esp=esp), 1)
        self.assertIn("ER FULL: the portal list holds 5 networks", self.out)

    def test_forget(self):
        self.assertEqual(self.run_cli("forget", "work"), 0)
        self.assertEqual([s for s, _ in self.esp.portal], [b"cafe", b"home"])
        self.assertEqual(ll.parse_line(self.esp.lines[-1], True)[1], ["FORGET", "2", "776F726B"])

    def test_forget_refuses_secrets_and_unknown(self):
        self.assertEqual(self.run_cli("forget", "hotspot"), 1)
        self.assertIn("secrets.h", self.out)
        self.assertEqual(self.run_cli("forget", "nowhere"), 1)
        self.assertIn("not in the portal list", self.out)
        self.assertTrue(all(b" NET " in x for x in self.esp.lines))

    def test_up(self):
        self.assertEqual(self.run_cli("up", "work"), 0)
        self.assertIn("work: slot 2 -> 1", self.out)

    def test_down(self):
        self.assertEqual(self.run_cli("down", "cafe"), 0)
        self.assertEqual(self.esp.portal[1][0], b"cafe")
        self.assertEqual(self.run_cli("down", "work"), 1)
        self.assertIn("ER EDGE", self.out)

    def test_sync(self):
        self.assertEqual(self.run_cli("sync"), 0)
        self.assertIn("STARTED", self.out)

    def test_sync_wait(self):
        esp = FakeESP()
        n = [0]
        orig = esp.c_STATUS

        def status():
            n[0] += 1
            if n[0] == 3:
                esp.state, esp.wifi = "DONE", "OFF"
            return orig()
        esp.c_STATUS = status
        self.assertEqual(self.run_cli("sync", "--wait", esp=esp), 0)
        self.assertIn("CONNECT", self.out)
        self.assertIn("DONE", self.out)

    def test_sync_wait_after_2038(self):
        # a negative utc (past 2038 on a 32-bit time_t) is "invalid", as in status and test
        esp = FakeESP()
        esp.state, esp.wifi = "DONE", "OFF"
        esp.c_STATUS = lambda: ["OK", "1", "-2147483000", "-2147483100", "DONE", "OFF", "SET", "S", "-61",
                                h(b"home"), "pool.ntp.org", "0", "0"]
        self.assertEqual(self.run_cli("sync", "--wait", esp=esp), 0)
        self.assertIn("UTC time: invalid (negative", self.out)
        self.assertNotIn("1901", self.out)

    def test_sync_wait_gives_up_after_200s(self):
        self.assertEqual(self.run_cli("sync", "--wait"), 1)
        self.assertIn("200 s", self.out)

    def test_ppw_set(self):
        self.assertEqual(self.run_cli("-v", "ppw-set", passwords=["newportalpw", "newportalpw"]), 0)
        self.assertEqual(self.esp.ppw, b"newportalpw")
        self.assertNotIn(h(b"newportalpw"), self.log)
        self.assertEqual(self.run_cli("ppw-set", passwords=["short", "short"]), 2)
        self.assertEqual(self.run_cli("ppw-set", passwords=["tab\tpassword"] * 2), 2)
        self.assertEqual(self.run_cli("ppw-set", passwords=["newportalpw", "other"]), 2)
        self.assertEqual(self.esp.lines, [])

    def test_ppw_clear(self):
        with mock.patch.object(ll.sys, "stderr", io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                self.run_cli("ppw-clear")
        self.assertEqual(cm.exception.code, 2)
        self.assertEqual(self.run_cli("ppw-clear", "--yes"), 0)
        self.assertIn("OPEN first setup", self.out)
        self.assertEqual(self.esp.ppw, b"")

    def test_wipe(self):
        with mock.patch.object(ll.sys, "stderr", io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                self.run_cli("wipe")
        self.assertEqual(cm.exception.code, 2)
        self.assertEqual(self.run_cli("wipe", "--yes"), 0)
        self.assertEqual(self.esp.portal, [])
        self.assertEqual(ll.parse_line(self.esp.lines[-1], True)[1], ["WIPE", "ERASE"])
        self.assertIn("late retry back to the firmware's default", self.out)

    def sent(self):
        return [ll.parse_line(x, True)[1] for x in self.esp.lines]

    def test_retry(self):
        self.assertEqual(self.run_cli("retry"), 0)
        self.assertEqual(self.out, "late retry: off (when on: every 30 min, 90 s at most each)")
        self.assertEqual(self.sent(), [["RETRY"]])
        esp = FakeESP()
        esp.retry = (1, 5, 150)
        self.assertEqual(self.run_cli("retry", esp=esp), 0)
        self.assertEqual(self.out, "late retry: on (every 5 min, 150 s at most each)")

    def test_retry_set(self):
        # Both values given: no RETRY first.
        self.assertEqual(self.run_cli("retry-set", "on", "--every", "240", "--cap", "30"), 0)
        self.assertEqual(self.esp.retry, (1, 240, 30))
        self.assertEqual(self.sent(), [["RETRYSET", "1", "240", "30"]])
        self.assertIn("late retry: on (every 240 min, 30 s at most each)", self.out)
        self.assertIn("switch Wi-Fi on in flight; a small telemetry loss is possible", self.out)
        # What isn't given stays as it is.
        esp = self.esp
        esp.lines = []
        self.assertEqual(self.run_cli("retry-set", "off", esp=esp), 0)
        self.assertEqual(esp.retry, (0, 240, 30))
        self.assertEqual(self.sent(), [["RETRY"], ["RETRYSET", "0", "240", "30"]])
        self.assertNotIn("in flight", self.out)
        self.assertEqual(self.run_cli("retry-set", "on", "--every", "5", esp=esp), 0)
        self.assertEqual(esp.retry, (1, 5, 30))
        self.assertEqual(self.run_cli("retry-set", "on", "--cap", "150", esp=esp), 0)
        self.assertEqual(esp.retry, (1, 5, 150))

    def test_retry_set_paced(self):
        self.assertEqual(self.run_cli("--rxwin", "24", "retry-set", "on", paced=True), 0)
        self.assertEqual(self.esp.retry, (1, 30, 90))
        self.assertEqual(self.pacer.pluses, [])         # at most 30 bytes: never in pieces
        self.assertNotIn("pacing", self.log)

    def test_retry_set_out_of_range(self):
        for argv in (("--every", "4"), ("--every", "241"), ("--cap", "29"), ("--cap", "151"), ("--every", "-1"),
                     ("--every", "0"), ("--cap", "0")):
            self.assertEqual(self.run_cli("retry-set", "on", *argv), 2, argv)
            self.assertIn("%s: %s" % (argv[0], "5..240" if argv[0] == "--every" else "30..150"), self.out)
            self.assertEqual(self.esp.lines, [], argv)
        for argv in ((), ("1",), ("on", "--every", "x")):
            with mock.patch.object(ll.sys, "stderr", io.StringIO()):
                with self.assertRaises(SystemExit) as cm:
                    self.run_cli("retry-set", *argv)
            self.assertEqual(cm.exception.code, 2)

    def test_retry_old_firmware(self):
        for argv in (("retry",), ("retry-set", "on"), ("retry-set", "on", "--every", "30", "--cap", "90")):
            esp = FakeESP()
            esp.c_RETRY = lambda: ["ER", "UNKNOWN"]
            esp.c_RETRYSET = lambda *f: ["ER", "UNKNOWN"]
            self.assertEqual(self.run_cli(*argv, esp=esp), 1, argv)
            self.assertEqual(self.out, "this firmware has no late retry: the ESP32 firmware needs an update")
            self.assertEqual(len(esp.lines), 1)

    def test_retry_set_refused(self):
        for err, text in (("STORE", "nothing changed"), ("UNAVAIL", "wipe"), ("BUSY", "firmware update runs"),
                          ("RANGE", "outside its limits")):
            esp = FakeESP()
            esp.c_RETRYSET = lambda *f, _err=err: ["ER", _err]
            self.assertEqual(self.run_cli("retry-set", "on", esp=esp), 1)
            self.assertIn("ER " + err, self.out)
            self.assertIn(text, self.out)
            self.assertNotIn("late retry: on", self.out)

    def test_retry_set_lost_reply_replayed(self):
        # The OK is lost: the same line again, answered from the replay cache, not executed twice.
        esp = FakeESP()
        ran, sent = [], []
        orig = esp.c_RETRYSET
        esp.c_RETRYSET = lambda *f: ran.append(f) or orig(*f)

        def lossy(line):
            r = esp(line)
            if b" RETRYSET " in line:
                sent.append(line)
                if len(sent) == 1:
                    return None
            return r
        port = ll.FakePort(lossy)
        out = []
        rc = ll.main(["/dev/fake", "retry-set", "on"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 0, out)
        self.assertEqual((len(sent), len(set(sent)), len(ran)), (2, 1, 1))

    def test_raw_retry(self):
        self.assertEqual(self.run_cli("raw", "RETRYSET", "1", "5", "30"), 0)
        self.assertIn("on=1;min=5;cap=30", self.out)
        self.assertEqual(self.run_cli("raw", "RETRYSET", "1", "4", "30"), 1)
        self.assertIn("ER RANGE", self.out)
        self.assertEqual(self.run_cli("raw", "RETRYSET", "2", "5", "30"), 1)
        self.assertIn("ER ARGS", self.out)

    def test_wipe_resets_the_late_retry(self):
        esp = FakeESP()
        esp.retry = (1, 5, 30)
        self.assertEqual(self.run_cli("wipe", "--yes", esp=esp), 0)
        self.assertEqual(self.run_cli("retry", esp=esp), 0)
        self.assertIn("late retry: off", self.out)

    def test_portal(self):
        with mock.patch.object(ll.sys, "stderr", io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                self.run_cli("portal")
        self.assertEqual(cm.exception.code, 2)
        self.assertEqual(self.run_cli("portal", "--yes"), 0)
        self.assertTrue(self.esp.portal_open)
        self.assertIn("192.168.4.1", self.out)
        self.assertEqual(ll.parse_line(self.esp.lines[-1], True)[1], ["PORTAL", "OPEN"])
        # A new request meets the open portal: ER PORTAL to a first send is an error (as in the
        # radio tool: the portal was open already, this request didn't open it).
        esp = self.esp
        self.assertEqual(self.run_cli("portal", "--yes", esp=esp), 1)
        self.assertIn("ER PORTAL", self.out)
        self.assertEqual(self.run_cli("status", esp=esp), 1)
        self.assertIn("ER PORTAL", self.out)

    def test_portal_lost_ok(self):
        # The OK is lost; the re-send (same line) meets the portal it opened: success.
        esp = FakeESP()
        sent = []

        def lossy(line):
            sent.append(line)
            r = esp(line)
            return None if len(sent) == 1 else r
        self.esp = esp
        port = ll.FakePort(plain(lossy))
        out = []
        rc = ll.main(["/dev/fake", "portal", "--yes"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 0, out)
        self.assertEqual(len(sent), 2)
        self.assertEqual(sent[0], sent[1])
        self.assertIn("192.168.4.1", "\n".join(out))

    def test_portal_er_portal_after_rate_is_an_error(self):
        # ER RATE: the first send wasn't executed, so ER PORTAL to the re-send isn't ours.
        seq = [["ER", "RATE"], ["ER", "PORTAL"]]
        port = ll.FakePort(plain(lambda req: ll.reply_to(req, seq.pop(0))))
        out = []
        rc = ll.main(["/dev/fake", "portal", "--yes"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 1)
        self.assertIn("ER PORTAL", "\n".join(out))

    def test_portal_er_portal_after_crc_is_success(self):
        # ER CRC re-sends count as re-sends (as in the radio tool).
        seq = [None, ["ER", "CRC"], ["ER", "PORTAL"]]

        def r(req):
            t = seq.pop(0)
            return ll.reply_to(req, t) if t else None
        seq.pop(0)
        port = ll.FakePort(plain(r))
        out = []
        rc = ll.main(["/dev/fake", "portal", "--yes"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 0, out)
        self.assertEqual(len(port.written), 3)          # RXWIN 0, then PORTAL twice

    def test_portal_busy(self):
        esp = FakeESP()
        esp.state = "CONNECT"
        self.assertEqual(self.run_cli("portal", "--yes", esp=esp), 1)
        self.assertIn("ER BUSY", self.out)
        self.assertFalse(self.esp.portal_open)

    def test_raw(self):
        self.assertEqual(self.run_cli("raw", "NET", "2"), 0)
        self.assertIn("OK 2 5 P 0 1 1 63616665", self.out)
        self.assertIn("ssid=cafe", self.out)
        self.assertEqual(self.run_cli("raw", "NET", "9"), 1)
        self.assertIn("ER RANGE", self.out)
        self.assertEqual(self.run_cli("raw", "FOO"), 1)
        self.assertEqual(self.run_cli("raw", "NET", "a*b"), 1)   # refused locally
        self.assertEqual(self.esp.lines, [])

    def test_raw_refuses_passwords(self):
        for argv in (("raw", "ADD", h(b"lab"), h(b"password1")), ("raw", "add", h(b"lab"), h(b"password1")),
                     ("raw", "PPWSET", h(b"password1")), ("raw", "ADD", h(b"lab"), "-", "x")):
            self.assertEqual(self.run_cli(*argv), 2, argv)
            self.assertIn("password on the command line", self.out)
            self.assertNotIn(h(b"password1"), self.out)
            self.assertEqual(self.esp.lines, [], argv)
        # no password: allowed
        self.assertEqual(self.run_cli("raw", "ADD", h(b"lab"), "-"), 0)
        self.assertIn("OK ADDED 3", self.out)
        self.assertEqual(self.run_cli("raw", "PPWSET", "-"), 1)
        self.assertEqual(len(self.esp.lines), 1)

    def test_monitor(self):
        port = ll.FakePort(lambda req: None)
        port.rx = b"stale\n"
        out = []

        def read(n=1, _orig=port.read, _feed=[b"boot noise\r\n", b"TS1 001E OK*C756\n"]):
            if not port.rx:
                if not _feed:
                    raise KeyboardInterrupt
                port.rx = _feed.pop(0)
            return _orig(n)
        port.read = read
        rc = ll.main(["/dev/fake", "monitor"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 0)
        self.assertEqual(len(out), 2)
        self.assertIn("noise boot noise", out[0])
        self.assertIn("frame TS1 001E OK*C756", out[1])
        self.assertTrue(port.closed)

    def test_monitor_hides_passwords(self):
        pw = b"sup3rsecret!"
        long_pw = b"Q" * 63
        psk = b"0123456789ABCDEF" * 4
        add = ll.encode_line("0042", ["ADD", h(b"lab"), h(pw)])
        add_long = ll.encode_line("0043", ["ADD", h(b"S" * 31), h(long_pw)])  # > 200 bytes: a request only
        self.assertGreater(len(add_long), ll.MAX_REPLY_LEN)
        add_psk = ll.encode_line("0044", ["ADD", h(b"lab"), h(psk)])
        ppw = ll.encode_line("0045", ["PPWSET", h(pw)])
        bad_crc = add[:-5] + (b"0000" if add[-5:-1] != b"0000" else b"1111") + b"\n"
        cut = add[:40] + b"\n"                       # truncated mid-password
        garbled = add[:30] + b"\xff" + add[31:]       # a damaged byte inside the password
        feed = [add, add_long, add_psk, ppw, bad_crc, cut, garbled]
        port = ll.FakePort(lambda req: None)
        out = []

        def read(n=1, _orig=port.read):
            if not port.rx:
                if not feed:
                    raise KeyboardInterrupt
                port.rx = feed.pop(0)
            return _orig(n)
        port.read = read
        rc = ll.main(["/dev/fake", "monitor"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 0)
        self.assertEqual(len(out), 7)
        text = "\n".join(out)
        assert_no_secret(self, text, (pw, long_pw, psk))
        self.assertIn("frame TS1 0042 ADD 6C6162 <hidden>*", out[0])
        self.assertIn("frame TS1 0043 ADD %s <hidden>*" % h(b"S" * 31), out[1])
        self.assertIn("frame TS1 0044 ADD 6C6162 <hidden>*", out[2])
        self.assertIn("frame TS1 0045 PPWSET <hidden>*", out[3])
        for o in out[4:]:
            self.assertIn("noise", o)

    def test_verbose_echo_hides_passwords(self):
        # A half-duplex adapter or a loopback echoes every request before the reply comes.
        pw = b"sup3rsecret!"
        long_pw = b"Q" * 63
        for word, fields, ok in (("ADD", [h(b"lab"), h(pw)], ["OK", "ADDED", "3"]),
                                 ("ADD", [h(b"lab"), h(long_pw)], ["OK", "ADDED", "3"]),
                                 ("PPWSET", [h(pw)], ["OK"])):
            def echo(req, _ok=ok):
                damaged = req[:25] + b"#" + req[26:]
                return req + damaged + ll.reply_to(req, _ok)
            port = ll.FakePort(echo)
            logs = []
            link = ll.Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=7, verbose=True,
                           log=logs.append)
            link.call([word] + fields)
            text = "\n".join(logs)
            assert_no_secret(self, text, (pw, long_pw))
            self.assertIn("< TS1 0007 %s %s<hidden>*" % (word, "6C6162 " if word == "ADD" else ""), text)
            self.assertEqual(sum(1 for l in logs if l.startswith("< ")), 3, logs)

    def test_redact(self):
        # lines that don't parse: every run of 2+ hex digits masked, words like FAST included
        self.assertEqual(ll.redact(b"rst:0x1 (POWERON),boot:0x8 (SPI_FAST_FLASH_BOOT)"),
                         "rst:0x1 (POWERON),boot:0x8 (SPI_??ST_FLASH_BOOT)")
        self.assertEqual(ll.redact(b"ets Jun  8 2016 00:22:57\r\n"), "ets Jun  8 ???? ??:??:??")
        self.assertEqual(ll.redact(b"x\x00y\\"), r"x\x??y\\")
        self.assertEqual(ll.redact(b"deadbeef 1"), "???????? 1")
        self.assertEqual(ll.redact(b"TS1 001E OK*C756\n"), "TS1 001E OK*C756")
        line = ll.encode_line("0001", ["STATUS"])
        self.assertEqual(ll.redact(line), line.decode().rstrip("\n"))
        # every field from the password on is hidden, also an extra one
        extra = ll.encode_line("0002", ["ADD", h(b"lab"), h(b"password1"), h(b"more")])
        self.assertEqual(ll.redact(extra)[:29], "TS1 0002 ADD 6C6162 <hidden>*")
        self.assertNotIn(h(b"more"), ll.redact(extra))
        # an ADD/PPWSET without its password field shows what it has
        self.assertTrue(ll.redact(ll.encode_line("0003", ["ADD", h(b"lab")])).startswith("TS1 0003 ADD 6C6162*"))
        self.assertTrue(ll.redact(ll.encode_line("0004", ["PPWSET"])).startswith("TS1 0004 PPWSET*"))

    def test_no_reply(self):
        self.esp = None
        port = ll.FakePort(lambda req: None)
        out = []
        rc = ll.main(["/dev/fake", "hello"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 1)
        self.assertEqual(len(port.written), 4)          # RXWIN 0 once (no reply: not again), HELLO 3 times
        self.assertIn(b" RXWIN 0*", port.written[0])
        self.assertIn("no reply", out[0])

    def test_serial_port_gone(self):
        # The USB-UART adapter is unplugged mid-command: pyserial raises SerialException (an
        # OSError) from read(), write() or close(). One clean line and exit 2, no traceback.
        class Gone(ll.FakePort):
            def __init__(self, responder, where, after=0):
                ll.FakePort.__init__(self, responder)
                self.where, self.after, self.raised = where, after, False

            def gone(self, where):
                if self.where == where:
                    self.raised = True
                    raise OSError(6, "Device not configured")

            def read(self, n=1):
                if len(self.written) > self.after:
                    self.gone("read")
                return ll.FakePort.read(self, n)

            def write(self, data):
                if len(self.written) >= self.after:
                    self.gone("write")
                return ll.FakePort.write(self, data)

            def close(self):
                self.gone("close")

        def run(argv, port):
            out = []
            rc = ll.main(["/dev/fake"] + argv, open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, out=out.append, log=lambda s: None)
            return rc, out
        n = 0
        for argv in (["status"], ["hello"], ["list"], ["sync", "--wait"], ["test"], ["diag"], ["scan"],
                     ["update", os.devnull], ["forget", "cafe"]):
            normal_rc, _ = run(argv, ll.FakePort(FakeESP()))
            for where, after in (("read", 0), ("write", 0), ("read", 1), ("write", 1), ("read", 2),
                                 ("close", 0)):
                port = Gone(FakeESP(), where, after)
                rc, out = run(argv, port)
                what = (argv, where, after, out)
                if where == "close" or not port.raised:
                    self.assertEqual(rc, normal_rc, what)    # the command's result stands
                    continue
                n += 1
                self.assertEqual(rc, 2, what)
                self.assertEqual(out[-1], "error: serial port: [Errno 6] Device not configured", what)
                self.assertEqual(sum(1 for o in out if o.startswith("error")), 1, what)
        self.assertGreater(n, 30)
        # monitor: reads until Ctrl-C, or until the port goes away
        port = Gone(FakeESP(), "read", -1)
        rc, out = run(["monitor"], port)
        self.assertEqual((rc, out[-1]), (2, "error: serial port: [Errno 6] Device not configured"))

    def test_monitor_ctrl_c_at_the_first_read(self):
        # Ctrl-C while monitor clears the port's input: a normal end (0), like any later Ctrl-C
        for where in ("reset", "read"):
            port = ll.FakePort(lambda req: None)
            port.rx = b"stale\n"

            def stop(*a, **k):
                raise KeyboardInterrupt
            if where == "reset":
                port.reset_input_buffer = stop
            else:
                port.read = stop
            out = []
            rc = ll.main(["/dev/fake", "monitor"], open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, out=out.append)
            self.assertEqual((rc, out), (0, []), where)
            self.assertTrue(port.closed)

    @unittest.skipIf(not hasattr(ll, "termios"), "no termios here")
    def test_termios_error_is_a_serial_port_error(self):
        # pyserial's reset_input_buffer (tcflush) raises termios.error, not an OSError, when the
        # adapter is unplugged right after the port opened: still one clean line and exit 2
        for argv in (["hello"], ["monitor"]):
            port = ll.FakePort(FakeESP())

            def gone():
                raise ll.termios.error(6, "Device not configured")
            port.reset_input_buffer = gone
            port.close = gone
            out = []
            rc = ll.main(["/dev/fake"] + argv, open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, out=out.append, log=lambda s: None)
            self.assertEqual(rc, 2, (argv, out))
            self.assertEqual(out, ["error: serial port: (6, 'Device not configured')"], argv)

    def test_stdout_closed(self):
        # `monitor | head`: our stdout goes away. Not a serial port error, no traceback, no more
        # output attempts; the port is still closed
        for argv in (["monitor"], ["status"]):
            port = ll.FakePort(FakeESP())
            feed = [b"TS1 001E OK*C756\n"] * 5

            def read(n=1, _orig=port.read, _feed=feed, _argv=argv):
                if _argv == ["monitor"] and not port.rx:
                    if not _feed:
                        raise KeyboardInterrupt
                    port.rx = _feed.pop(0)
                return _orig(n)
            port.read = read
            calls = []

            def out(line):
                calls.append(line)
                raise BrokenPipeError(32, "Broken pipe")
            rc = ll.main(["/dev/fake"] + argv, open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, out=out, log=lambda s: None)
            self.assertEqual(rc, ll.EXIT_STDOUT_CLOSED, argv)
            self.assertEqual(len(calls), 1, (argv, calls))
            self.assertFalse(any("serial port" in c for c in calls), calls)
            self.assertTrue(port.closed)

    def test_stdout_closed_on_print(self):
        # The real print(), into a reader that is gone: exit 141, nothing raised
        for argv in (["monitor"], ["status"]):
            port = ll.FakePort(FakeESP())
            feed = [b"TS1 001E OK*C756\n"] * 3

            def read(n=1, _orig=port.read, _feed=feed, _argv=argv):
                if _argv == ["monitor"] and not port.rx:
                    if not _feed:
                        raise KeyboardInterrupt
                    port.rx = _feed.pop(0)
                return _orig(n)
            port.read = read

            class Gone(io.StringIO):
                def write(self, t):
                    raise BrokenPipeError(32, "Broken pipe")

                def fileno(self):
                    raise io.UnsupportedOperation("no fd")   # stdout_to_devnull() copes
            with mock.patch.object(ll.sys, "stdout", Gone()):
                rc = ll.main(["/dev/fake"] + argv, open_port=lambda a: port, clock=port.clock,
                             sleep=port.clock.sleep, log=lambda s: None)
            self.assertEqual(rc, 141, argv)

    def test_monitor_flushes_every_line(self):
        # `monitor | tee log`: a pipe is block-buffered, so each line is flushed as it is printed
        port = ll.FakePort(FakeESP())
        feed = [b"TS1 001E OK*C756\n", b"noise\n", b"TS1 001E OK*C756\n"]
        events = []

        def read(n=1, _orig=port.read):
            if not port.rx:
                if not feed:
                    raise KeyboardInterrupt
                events.append("read")
                port.rx = feed.pop(0)
            return _orig(n)
        port.read = read

        class Recorder(io.StringIO):
            def write(self, t):
                if t.strip():
                    events.append("line")
                return len(t)

            def flush(self):
                events.append("flush")
        with mock.patch.object(ll.sys, "stdout", Recorder()):
            rc = ll.main(["/dev/fake", "monitor"], open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, log=lambda s: None)
        self.assertEqual(rc, 0)
        self.assertEqual(events.count("line"), 3, events)
        for i, e in enumerate(events):
            if e == "line":
                self.assertEqual(events[i + 1], "flush", events)

    def test_serial_port_wont_open(self):
        out = []

        def refuse(a):
            raise OSError(2, "No such file or directory")
        rc = ll.main(["/dev/nope", "hello"], open_port=refuse, out=out.append)
        self.assertEqual(rc, 2)
        self.assertEqual(out, ["error: serial port: [Errno 2] No such file or directory"])

    def test_time(self):
        self.assertEqual(self.run_cli("time", wallclock=lambda: 1765000001.25), 0)
        self.assertIn("ESP32 UTC:   2025-12-06T05:46:40Z (1765000000)", self.out)
        self.assertIn("less than 1 h ago", self.out)
        self.assertIn("this computer minus ESP32: +1.2 s", self.out)

    def test_time_old_sync_and_behind(self):
        esp = FakeESP()
        esp.age = 9
        self.assertEqual(self.run_cli("time", esp=esp, wallclock=lambda: 1764999990.0), 0)
        self.assertIn("9 h or more ago", self.out)
        self.assertIn("-10.0 s", self.out)
        esp.age = 4
        self.run_cli("time", esp=esp, wallclock=lambda: 1765000000.0)
        self.assertIn("last sync:   4 h ago", self.out)

    def test_time_not_synced(self):
        esp = FakeESP()
        esp.utc = 0
        self.assertEqual(self.run_cli("time", esp=esp), 1)
        self.assertIn("none yet: not synced since power-up; the ESP32 is still trying", self.out)
        self.assertNotIn("minus", self.out)

    def test_time_not_synced_gave_up(self):
        # utc 0, age 1 (section 4): the ESP32 gave up for this power-up.
        esp = FakeESP()
        esp.utc, esp.age = 0, 1
        self.assertEqual(self.run_cli("time", esp=esp), 1)
        self.assertIn("gave up trying (until a power-up, SYNC, or a change to the network list", self.out)
        self.assertNotIn("still trying", self.out)
        self.assertNotIn("minus", self.out)
        # utc 0 with 2..9 is malformed
        esp.age = 2
        self.assertEqual(self.run_cli("time", esp=esp), 1)
        self.assertIn("error", self.out)

    def test_rxwin_0_first(self):
        # Without --rxwin: RXWIN 0 before the first request (a window an earlier client left can't
        # cut the replies), once.
        self.assertEqual(self.run_cli("status"), 0)
        self.assertEqual(len(self.esp.rxwin_lines), 1)
        self.assertEqual(ll.parse_line(self.esp.rxwin_lines[0], True)[1], ["RXWIN", "0"])

    def test_rxwin_status_and_list(self):
        """--rxwin 24: RXWIN first, long replies come in pieces, the output is as without it."""
        self.assertEqual(self.run_cli("status"), 0)
        plain = self.out
        self.assertEqual(self.run_cli("--rxwin", "24", "status", paced=True), 0)
        self.assertEqual(self.out, plain)
        self.assertTrue(self.port.written[0].startswith(b"TS1 0100 RXWIN 24*"))
        self.assertGreaterEqual(len(self.pacer.pluses), 3)
        self.assertEqual(self.run_cli("--rxwin", "16", "list", paced=True), 0)
        self.assertIn("home", self.out)
        self.assertEqual(self.run_cli("--rxwin", "31", "time", paced=True), 0)
        self.assertEqual(self.pacer.pluses, [])

    def test_rxwin_range(self):
        for bad in ("15", "201", "-1"):
            with mock.patch.object(ll.sys, "stderr", io.StringIO()):
                with self.assertRaises(SystemExit):
                    self.run_cli("--rxwin", bad, "hello")

    def test_usage(self):
        with mock.patch.object(ll.sys, "stderr", io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                ll.main(["/dev/fake"])
        self.assertEqual(cm.exception.code, 2)

    def test_self_test(self):
        with mock.patch.object(ll.sys, "stdout", io.StringIO()) as so:
            self.assertEqual(ll.main(["--self-test"]), 0)
        self.assertIn("self-test OK", so.getvalue())


class ClosedReader(unittest.TestCase):
    """`lua_link.py ... | true`: the reader is gone before we write. The interpreter's final flush
    must not print "Exception ignored ... BrokenPipeError" (and exit 120); we exit 141."""

    def run_closed(self, *args):
        import subprocess
        import sys
        r, w = os.pipe()
        os.close(r)                       # the reader is gone before the first byte
        try:
            p = subprocess.run([sys.executable, TOOL] + list(args), stdout=w, stderr=subprocess.PIPE,
                               stdin=subprocess.DEVNULL, timeout=120)
        finally:
            os.close(w)
        return p.returncode, p.stderr.decode("utf-8", "replace")

    def test_self_test_into_a_closed_pipe(self):
        rc, err = self.run_closed("--self-test")
        self.assertEqual(rc, 141, err)
        self.assertNotIn("BrokenPipeError", err)
        self.assertNotIn("Exception ignored", err)

    def test_help_into_a_closed_pipe(self):
        rc, err = self.run_closed("--help")
        self.assertEqual(rc, 141, err)
        self.assertEqual(err, "")


if __name__ == "__main__":
    unittest.main()
