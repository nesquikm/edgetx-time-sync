"""Tests for `tools/lua_link.py update` (docs/lua-link.md section 7): the image checker, the
UDATA pipeline and the whole command, against a fake ESP32 that implements section 7.2 and
checks the sender's rules of section 7.3 as it goes.

    python3 -m unittest discover -s test/python -v
"""
import base64
import hashlib
import importlib.util
import io
import os
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "lua_link.py")
_spec = importlib.util.spec_from_file_location("lua_link", TOOL)
ll = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ll)

SLOT = 0x140000


def make_image(board="XIAO", variant="NMEA", version="1.2.0", size=20000, seed=1, desc=None):
    """A synthetic app image: the section 7.1 head, filler, and its SHA-256 appended."""
    body = bytearray((i * 31 + seed * 7 + (i >> 8)) & 0xFF for i in range(size - 32))
    body[0], body[1] = 0xE9, 3
    body[12:14] = (0x0005).to_bytes(2, "little")
    body[23] = 1
    body[24:28] = (0x3C000020).to_bytes(4, "little")
    body[28:32] = (0x2000).to_bytes(4, "little")
    body[32:36] = (0xABCD5432).to_bytes(4, "little")
    if desc is None:
        desc = ("TSYNC-IMAGE 1 %s %s %s" % (board, variant, version)).encode()
    body[288:352] = desc.ljust(64, b"\0")[:64]
    return bytes(body) + hashlib.sha256(bytes(body)).digest()


def rehash(img):
    return img[:-32] + hashlib.sha256(img[:-32]).digest()


class LinePort(ll.FakePort):
    """FakePort whose read() returns at most one line, so 'read by the host' = 'handled by the
    host' (the window accounting in UpdateESP relies on it). Counts bytes appended and read."""

    def __init__(self, responder, clock=None):
        ll.FakePort.__init__(self, responder, clock)
        self.appended = 0
        self.consumed = 0
        self.interrupt_at = None      # raise KeyboardInterrupt once when consumed reaches this
        self.later = []               # (time, bytes): replies delivered once the clock gets there
        self.times = []               # when each line in self.written was written

    def read(self, n=1):
        while self.later and self.later[0][0] <= self.clock():
            self.rx += self.later.pop(0)[1]
        if self.interrupt_at is not None and self.consumed >= self.interrupt_at:
            self.interrupt_at = None
            raise KeyboardInterrupt
        if not self.rx:
            self.clock.sleep(0.05)
            return b""
        end = self.rx.find(b"\n")
        end = len(self.rx) if end < 0 else end + 1
        data, self.rx = self.rx[:end], self.rx[end:]
        self.consumed += len(data)
        return data

    def write(self, data):
        self.pending += data
        while b"\n" in self.pending:
            line, self.pending = self.pending.split(b"\n", 1)
            self.written.append(line + b"\n")
            self.times.append(self.clock())
            r = self.responder(line + b"\n")
            if isinstance(r, tuple):      # (delay s, reply)
                self.later.append((self.clock() + r[0], r[1]))
                self.appended += len(r[1])
            elif r:
                self.rx += r
                self.appended += len(r)
        return len(data)


class UpdateESP:
    """The ESP32's side of section 7.2 (plus HELLO), with injectable faults.

    fault(cmd, fields) -> None or one of: "drop_req" (line lost on the way), "drop_reply",
    "dup_reply", "damage_reply", "damage_req" (the line arrives with a bad CRC: ER CRC).
    It records rule violations by the sender in self.violations instead of raising.
    """

    def __init__(self, fw="1.0.0", board="XIAO", variant="NMEA", max_size=SLOT):
        self.fw, self.board, self.variant, self.max = fw, board, variant, max_size
        self.boot = "-"
        self.knows_update = True
        self.sess = None
        self.port = None
        self.fault = lambda cmd, fields: None
        self.busy = 0                  # UBEGIN answers ER BUSY this many times (-1: always)
        self.image_reason = None       # force ER IMAGE <reason> at the head check
        self.flash_fail_seq = None
        self.verify_fail = False
        self.store_fail = False
        self.corrupt_seq = None        # store this chunk with a flipped byte (-> ER HASH)
        self.rollback = False          # the new firmware crashes: the bootloader rolls back
        self.dead_after_apply = False  # the new firmware's link never answers
        self.boot_s = 0.5
        self.down_until = None
        self.pending = None            # (fw) after a restart into a new image, until confirmed
        self.flash = bytearray(b"\xff" * max_size)
        self.lines = []
        self.cmds = []
        self.rxwin_lines = []
        self.violations = []
        self.open = []                 # UDATA in flight: [seq, reply end offset or None, wrote flash]
        self.last_seq = None
        self.max_open = 0
        self.sector_writes = 0
        self.gaps = 0
        self.flash_reply_end = None    # the reply to a chunk that wrote flash: no line before it's read
        self.flash_busy_until = None   # ... or, if that reply was lost, for a while

    # -- plumbing ----------------------------------------------------------------------------
    def now(self):
        return self.port.clock() if self.port else 0.0

    def __call__(self, line):
        if b" RXWIN " in line and self.down_until is None:
            # The CLI's RXWIN 0 first (section 3.1): plumbing, kept out of lines and cmds.
            self.rxwin_lines.append(line)
            rid, tokens = ll.parse_line(line, request=True)
            return ll.encode_line(rid, ["OK", tokens[1]], request=False)
        self.lines.append(line)
        if self.flash_reply_end is not None and self.port.consumed < self.flash_reply_end:
            self.violations.append("a line arrived while flash was written (%r)" % line[:20])
        if self.flash_busy_until is not None and self.now() < self.flash_busy_until:
            self.violations.append("a line arrived while flash was written (%r)" % line[:20])
        self.flash_reply_end = self.flash_busy_until = None
        if self.down_until is not None:
            if self.dead_after_apply or self.now() < self.down_until:
                return None
            self.down_until = None
        try:
            rid, tokens = ll.parse_line(line, request=True)
        except ll.ProtocolError:
            return None
        cmd, fields = tokens[0], tokens[1:]
        self.cmds.append(cmd)
        action = self.fault(cmd, fields)
        if action == "drop_req":
            return None
        if action == "damage_req":
            return ll.encode_line(rid, ["ER", "CRC"], request=False)
        if self.sess and self.now() - self.sess["t"] > 15.0:
            self.sess = None           # timed out
        if self.pending is not None:   # the first request after a restart confirms the trial
            self.fw, self.boot, self.pending = self.pending, "NEW", None
        reply_tokens = self.handle(cmd, fields)
        reply = ll.encode_line(rid, reply_tokens, request=False)
        if cmd == "UDATA" and self.open and self.open[-1][1] == "?":
            self.open[-1][1] = None if action == "drop_reply" else self.port.appended + len(reply)
            if self.open[-1][2]:
                if action == "drop_reply":
                    self.flash_busy_until = self.now() + 0.3
                else:
                    self.flash_reply_end = self.port.appended + len(reply)
        if cmd == "UAPPLY" and reply_tokens == ["OK"]:
            self.restart()
        if action == "drop_reply":
            return None
        if action == "dup_reply":
            return reply + reply
        if isinstance(action, float):
            return (action, reply)
        if action == "damage_reply":
            return reply[:12] + (b"#" if reply[12:13] != b"#" else b"$") + reply[13:]
        return reply

    def restart(self):
        new = self.sess["desc"]
        self.sess = None
        self.down_until = self.now() + self.boot_s
        if self.rollback:
            self.boot = "RB"
        else:
            self.pending = new

    def handle(self, cmd, f):
        if cmd == "HELLO" and not f:
            return ["OK", "1", self.fw, self.board, "5"]
        if not self.knows_update or not cmd.startswith("U"):
            return ["ER", "UNKNOWN"]
        try:
            return getattr(self, "c_" + cmd)(*f)
        except AttributeError:
            return ["ER", "UNKNOWN"]
        except (TypeError, ValueError, ll.ProtocolError):
            return ["ER", "ARGS"]

    # -- the commands ------------------------------------------------------------------------
    def c_UINFO(self):
        sess = "IDLE" if not self.sess else ("READY" if self.sess["ready"] else "RECV")
        return ["OK", self.fw, self.board, self.variant, str(self.max), self.boot, sess]

    def c_UBEGIN(self, size, sha):
        size = ll.decode_int(size)
        if len(sha) != 64 or ll.decode_text(sha) is None:
            raise ValueError
        if self.busy:
            self.busy -= 1
            return ["ER", "BUSY"]
        if not 384 <= size <= self.max:
            return ["ER", "SIZE", str(self.max)]
        self.sess = {"size": size, "sha": bytes.fromhex(sha), "count": (size + 155) // 156, "next": 0,
                     "buf": bytearray(), "written": 0, "head": False, "ready": False, "t": self.now(),
                     "desc": None}
        self.open, self.last_seq = [], None
        return ["OK", "156", str(self.sess["count"])]

    def _head(self, h):
        if self.image_reason:
            return self.image_reason
        if h[0] != 0xE9:
            return "MAGIC"
        if h[12:14] != b"\x05\x00":
            return "CHIP"
        if h[23] != 1:
            return "NOHASH"
        if h[32:36] != (0xABCD5432).to_bytes(4, "little"):
            return "APPDESC"
        parts = h[288:352].split(b"\0")[0].decode("ascii", "replace").split(" ")
        if len(parts) != 5 or parts[0] != "TSYNC-IMAGE":
            return "DESC"
        if parts[2] != self.board:
            return "BOARD"
        if parts[3] != self.variant:
            return "VARIANT"
        self.sess["desc"] = parts[4]
        return None

    def c_UDATA(self, seq, b64):
        s = self.sess
        seq = ll.decode_int(seq)
        # The sender's rules, as the ESP32 would feel them breaking.
        # A reply the host has read answers its line and every line before it (OK n covers all
        # below n, even those whose own reply was lost).
        read = [i for i, o in enumerate(self.open) if o[1] not in (None, "?") and o[1] <= self.port.consumed]
        if read:
            del self.open[:read[-1] + 1]
        if self.last_seq is not None and seq <= self.last_seq:
            self.open = []             # a restart: the sender forgot what was in flight
        self.last_seq = seq
        if len(self.open) >= ll.WINDOW:
            self.violations.append("chunk %d sent with %d unanswered" % (seq, len(self.open)))
        if any(o[2] for o in self.open):
            self.violations.append("chunk %d sent before the reply to sector chunk %d"
                                   % (seq, [o[0] for o in self.open if o[2]][0]))
        entry = [seq, "?", False]
        self.open.append(entry)
        self.max_open = max(self.max_open, len(self.open))
        if not s:
            return ["ER", "NOSESS"]
        s["t"] = self.now()
        data = base64.b64decode(b64.encode(), validate=True)
        if base64.b64encode(data).decode() != b64 or not 0 <= seq < s["count"]:
            return ["ER", "ARGS"]
        if len(data) != min(156, s["size"] - 156 * seq):
            return ["ER", "ARGS"]
        if seq < s["next"]:
            return ["OK", str(s["next"])]
        if seq > s["next"]:
            self.gaps += 1
            return ["ER", "GAP", str(s["next"])]
        if seq == self.corrupt_seq:
            data = bytes([data[0] ^ 1]) + data[1:]
        s["buf"] += data
        s["next"] += 1
        if not s["head"] and len(s["buf"]) >= 352:
            why = self._head(bytes(s["buf"][:352]))
            if why:
                self.sess = None
                return ["ER", "IMAGE", why]
            s["head"] = True
        last = s["next"] == s["count"]
        while len(s["buf"]) - s["written"] >= 4096 or (last and len(s["buf"]) > s["written"]):
            if not s["head"]:
                why = self._head(bytes(s["buf"][:352]))
                if why:
                    self.sess = None
                    return ["ER", "IMAGE", why]
            if seq == self.flash_fail_seq:
                self.sess = None
                return ["ER", "FLASH"]
            n = min(4096, len(s["buf"]) - s["written"])
            self.flash[s["written"]:s["written"] + n] = s["buf"][s["written"]:s["written"] + n]
            s["written"] += n
            self.sector_writes += 1
            entry[2] = True
        return ["OK", str(s["next"])]

    def c_UEND(self):
        s = self.sess
        if not s:
            return ["ER", "NOSESS"]
        s["t"] = self.now()
        if s["ready"]:
            return ["OK"]
        if s["next"] < s["count"]:
            return ["ER", "GAP", str(s["next"])]
        buf = bytes(s["buf"])
        if hashlib.sha256(buf[:-32]).digest() != s["sha"] or buf[-32:] != s["sha"]:
            self.sess = None
            return ["ER", "HASH"]
        if self.verify_fail:
            self.sess = None
            return ["ER", "VERIFY"]
        s["ready"] = True
        return ["OK"]

    def c_UAPPLY(self):
        if not self.sess:
            return ["ER", "NOSESS"]
        if not self.sess["ready"]:
            return ["ER", "STATE"]
        if self.store_fail:
            self.sess = None
            return ["ER", "STORE"]
        return ["OK"]

    def c_UABORT(self):
        self.sess = None
        return ["OK"]


def once(cmd, seq, action, times=1):
    """A fault: `action` for the first `times` UDATA <seq> (or other cmd when seq is None)."""
    left = [times]

    def f(c, fields):
        if c == cmd and (seq is None or fields[:1] == [str(seq)]) and left[0] > 0:
            left[0] -= 1
            return action
        return None
    return f


def chain(*faults):
    def f(c, fields):
        for x in faults:
            a = x(c, fields)
            if a:
                return a
        return None
    return f


class Run:
    """One `update` run through main()."""

    def __init__(self, tc, image, *extra, esp=None, answers=("y",), verbose=False, write=True,
                 interrupt_at=None):
        self.esp = esp or UpdateESP()
        self.port = LinePort(self.esp)
        self.esp.port = self.port
        self.port.interrupt_at = interrupt_at
        fd, self.path = tempfile.mkstemp(suffix=".bin")
        with os.fdopen(fd, "wb") as fh:
            if write:
                fh.write(image)
        if not write:
            os.unlink(self.path)
        else:
            tc.addCleanup(os.unlink, self.path)
        self.asked = []
        answers = list(answers)

        def ask(q):
            self.asked.append(q)
            return answers.pop(0) if answers else None
        out, log = [], []
        argv = ["/dev/fake"] + (["-v"] if verbose else []) + ["update", self.path] + list(extra)
        self.t0 = self.port.clock()
        self.rc = ll.main(argv, open_port=lambda a: self.port, clock=self.port.clock,
                          sleep=self.port.clock.sleep, start_id=0x0100, out=out.append, log=log.append,
                          ask=ask)
        self.out, self.log = "\n".join(out), "\n".join(log)
        self.logs = log
        self.elapsed = self.port.clock() - self.t0


class ImageCheck(unittest.TestCase):
    def test_valid(self):
        img = make_image(version="1.1.0+1a2b3c4")
        info = ll.check_image(img)
        self.assertEqual((info["board"], info["variant"], info["version"], info["size"]),
                         ("XIAO", "NMEA", "1.1.0+1a2b3c4", len(img)))
        self.assertEqual(info["sha256"], img[-32:].hex().upper())

    def reason(self, img):
        with self.assertRaises(ll.ImageError) as cm:
            ll.check_image(img)
        return cm.exception.code

    def patched(self, off, val, img=None):
        img = bytearray(img or make_image())
        img[off:off + len(val)] = val
        return rehash(bytes(img))

    def test_head_fields(self):
        le = lambda v, n=4: v.to_bytes(n, "little")
        self.assertEqual(self.reason(self.patched(0, b"\xe8")), "MAGIC")
        self.assertEqual(self.reason(self.patched(1, b"\x00")), "SEGMENT")
        self.assertEqual(self.reason(self.patched(1, b"\x11")), "SEGMENT")
        ll.check_image(self.patched(1, b"\x10"))
        ll.check_image(self.patched(1, b"\x01"))
        self.assertEqual(self.reason(self.patched(12, le(9, 2))), "CHIP")
        self.assertEqual(self.reason(self.patched(13, b"\x01")), "CHIP")
        self.assertEqual(self.reason(self.patched(23, b"\x00")), "NOHASH")
        self.assertEqual(self.reason(self.patched(23, b"\x02")), "NOHASH")
        ll.check_image(self.patched(24, le(0x3C000000)))
        ll.check_image(self.patched(24, le(0x3C7FFFFF)))
        self.assertEqual(self.reason(self.patched(24, le(0x3BFFFFFF))), "SEGMENT")
        self.assertEqual(self.reason(self.patched(24, le(0x3C800000))), "SEGMENT")
        self.assertEqual(self.reason(self.patched(24, le(0x42000020))), "SEGMENT")
        ll.check_image(self.patched(28, le(320)))
        self.assertEqual(self.reason(self.patched(28, le(319))), "SEGMENT")
        self.assertEqual(self.reason(self.patched(32, le(0xABCD5433))), "APPDESC")

    def test_descriptor_grammar(self):
        ok = [b"TSYNC-IMAGE 1 SUPERMINI CRSF 1", b"TSYNC-IMAGE 1 XIAO NOLINK 1.1.0",
              b"TSYNC-IMAGE 1 OTHER NMEA " + b"v" * 32,
              b"TSYNC-IMAGE 1 XIAO NMEA !~"]
        for d in ok:
            ll.check_image(make_image(desc=d))
        bad = [b"", b"TSYNC-IMAGE 1 XIAO NMEA", b"TSYNC-IMAGE 1 XIAO NMEA ", b"TSYNC-IMAGE 1 XIAO  NMEA 1.0",
               b"TSYNC-IMAGE 2 XIAO NMEA 1.0", b"TSYNC-IMAGES 1 XIAO NMEA 1.0", b"TSYNC-IMAGE 1 PICO NMEA 1.0",
               b"TSYNC-IMAGE 1 XIAO SERIAL 1.0", b"TSYNC-IMAGE 1 XIAO NOLINKS 1.0",
               b"TSYNC-IMAGE 1 XIAO nolink 1.0", b"TSYNC-IMAGE 1 XIAO NMEA " + b"v" * 33,
               b"TSYNC-IMAGE 1 XIAO NMEA 1*0", b"TSYNC-IMAGE 1 XIAO NMEA 1.0 x", b" TSYNC-IMAGE 1 XIAO NMEA 1.0",
               b"TSYNC-IMAGE 1 XIAO NMEA 1.\x7f", b"TSYNC-IMAGE 1 XIAO NMEA 1.\x01",
               b"TSYNC-IMAGE 1 XIAO NMEA 1.\xff", b"TSYNC-IMAGE\xa01 XIAO NMEA 1", b"tsync-image 1 XIAO NMEA 1"]
        for d in bad:
            self.assertEqual(self.reason(make_image(desc=d)), "DESC", d)
        # NUL after the version, NULs to the end: no NUL at all, or a byte after the first NUL
        self.assertEqual(self.reason(make_image(desc=b"TSYNC-IMAGE 1 XIAO NMEA " + b"v" * 39)), "DESC")
        self.assertEqual(self.reason(make_image(desc=b"TSYNC-IMAGE 1 XIAO NMEA 1.0\0x")), "DESC")
        self.assertEqual(self.reason(make_image(desc=b"TSYNC-IMAGE 1 XIAO NMEA 1.0".ljust(63, b"\0") + b"x")),
                         "DESC")
        self.assertRaises(ll.ImageError, ll.parse_descriptor, b"TSYNC-IMAGE 1 XIAO NMEA 1\0")

    def test_damaged_small_merged(self):
        img = make_image()
        self.assertEqual(self.reason(img[:-1] + bytes([img[-1] ^ 1])), "HASH")
        self.assertEqual(self.reason(img[:5000] + b"\0" + img[5001:]), "HASH")
        small = make_image(size=384)
        ll.check_image(small)
        self.assertEqual(self.reason(small[:383]), "SMALL")
        self.assertEqual(self.reason(b""), "SMALL")
        # merged-*.bin: a bootloader image at 0 (its first segment is not flash data), the app at 0x10000
        boot = bytearray(make_image(size=0x6000))
        boot[24:28] = (0x3FCD5820).to_bytes(4, "little")
        boot[32:36] = b"\0\0\0\0"
        merged = bytes(boot) + b"\xff" * (0x10000 - len(boot)) + make_image()
        self.assertEqual(self.reason(merged), "MERGED")
        self.assertIn("firmware-<env>.bin", str(ll.ImageError("MERGED")))
        # ... but a plain broken head without an app at 0x10000 says what is wrong
        self.assertEqual(self.reason(bytes(boot)), "SEGMENT")
        tail = bytearray(merged)
        tail[0x10000 + 32] ^= 1
        self.assertEqual(self.reason(bytes(tail)), "SEGMENT")
        tail = bytearray(merged)
        tail[0x10000] = 0xE8
        self.assertEqual(self.reason(bytes(tail)), "SEGMENT")
        self.assertEqual(self.reason(bytes(boot) + b"\xff" * (0x10000 - len(boot)) + make_image()[:351]),
                         "SEGMENT")

    def test_update_bin(self):
        # update-*.bin: boot_app0 (the otadata: one entry selecting app0, then 0xFF) at 0, the app at
        # 0x2000; flashed over USB at 0xe000. Refused with a pointer to firmware-<env>.bin.
        otadata = bytearray(b"\xff" * 0x2000)
        otadata[0:4] = (1).to_bytes(4, "little")
        otadata[28:32] = bytes.fromhex("9a984347")
        otadata[0x1000:0x1004] = b"\0\0\0\0"
        upd = bytes(otadata) + make_image()
        self.assertEqual(self.reason(upd), "UPDATEBIN")
        self.assertIn("firmware-<env>.bin", str(ll.ImageError("UPDATEBIN")))
        self.assertIn("0xe000", str(ll.ImageError("UPDATEBIN")))
        # a broken app at 0x2000: the plain reason
        bad = bytearray(upd)
        bad[0x2000 + 32] ^= 1
        self.assertEqual(self.reason(bytes(bad)), "MAGIC")
        r = Run(self, upd, "--yes")
        self.assertEqual(r.rc, 1)
        self.assertIn("this is an update-*.bin", r.out)
        self.assertEqual(r.port.written, [])                  # refused before a byte was sent

    def test_head_alone(self):
        self.assertEqual(ll.check_head(make_image()[:352])["board"], "XIAO")
        with self.assertRaises(ll.ImageError) as cm:
            ll.check_head(make_image()[:351])
        self.assertEqual(cm.exception.code, "SMALL")


class Chunks(unittest.TestCase):
    def test_sector_chunks_match_the_flash_writes(self):
        """A chunk is a sector chunk exactly when the ESP32's 4 KB buffer fills (or at the end)."""
        for size in (384, 4096, 4097, 20000, 935000, 156 * 105, 4096 * 39):
            count = ll.chunk_count(size)
            self.assertEqual(count, -(-size // 156))
            got = [k for k in range(count) if ll.is_sector_chunk(k, count)]
            want, filled = [], 0
            for k in range(count):
                n = min(156 * (k + 1), size)
                if n // 4096 > filled or k == count - 1:
                    want.append(k)
                    filled = n // 4096
            self.assertEqual(got, want, size)
        self.assertTrue(ll.is_sector_chunk(26, 1000))
        self.assertFalse(ll.is_sector_chunk(25, 1000))
        self.assertFalse(ll.is_sector_chunk(27, 1000))
        self.assertTrue(ll.is_sector_chunk(999, 1000))
        self.assertFalse(ll.is_sector_chunk(998, 1000))

    def test_udata_field(self):
        img = bytes(range(256)) * 2
        self.assertEqual(ll.udata_field(img, 0), base64.b64encode(img[:156]).decode())
        self.assertEqual(len(ll.udata_field(img, 0)), 208)
        self.assertEqual(ll.udata_field(img, 3), base64.b64encode(img[468:]).decode())

    def test_udata_lines(self):
        img = make_image()
        line = ll.encode_line(1, ["UDATA", "5993", ll.udata_field(img, 0)])
        self.assertEqual(len(line), 234)
        frame = lambda body: b"%s*%04X\n" % (body, ll.crc16(body))
        self.assertRaises(ll.ProtocolError, ll.parse_line, frame(b"TS1 0001 UDATA 0 " + b"A" * 209), True)
        ll.parse_line(frame(b"TS1 0001 UDATA 0 " + b"A" * 208), True)
        # only UDATA, only its second field
        self.assertRaises(ll.ProtocolError, ll.parse_line, frame(b"TS1 0001 UDATX 0 " + b"A" * 129), True)
        self.assertRaises(ll.ProtocolError, ll.parse_line, frame(b"TS1 0001 UDATA " + b"A" * 129 + b" 0"), True)
        self.assertRaises(ll.ProtocolError, ll.parse_line, frame(b"TS1 0001 UDATA 0 A " + b"A" * 129), True)
        ll.parse_line(frame(b"TS1 0001 UDATA 0 " + b"A" * 129), True)
        self.assertRaises(ll.ProtocolError, ll.parse_line, frame(b"TS1 0001 UDATA 0 " + b"A*" * 50), True)

    def test_decoders(self):
        r = lambda cmd, *t: ll.decode_tokens(cmd, list(t))
        self.assertEqual(r("UDATA", "OK", "0"), {"ok": "1", "next": "0"})
        self.assertRaises(ll.ProtocolError, r, "UDATA", "OK", "-1")
        self.assertRaises(ll.ProtocolError, r, "UBEGIN", "OK", "156", "-3")
        self.assertRaises(ll.ProtocolError, r, "UINFO", "OK", "1.0", "XIAO", "CRSF", "1", "-", "IDLE")
        self.assertEqual(r("UINFO", "OK", "1.0", "XIAO", "NMEA", "1", "RB", "READY")["boot"], "RB")
        for code in ("NOOTA", "SIZE", "NOSESS", "GAP", "IMAGE", "FLASH", "HASH", "VERIFY", "STATE", "STORE"):
            self.assertNotEqual(ll.explain(code), "unknown error code", code)

    def test_redact_udata(self):
        img = make_image()
        line = ll.encode_line("00AB", ["UDATA", "12", ll.udata_field(img, 12)])
        shown = ll.redact(line)
        self.assertTrue(shown.startswith("TS1 00AB UDATA 12 <156 bytes>*"), shown)
        self.assertLess(len(shown), 40)
        last = ll.encode_line("00AC", ["UDATA", "128", base64.b64encode(b"xy").decode()])
        self.assertIn("UDATA 128 <2 bytes>*", ll.redact(last))
        self.assertIn("<1 bytes>", ll.redact(ll.encode_line(1, ["UDATA", "1", "eA=="])))
        self.assertIn("<3 bytes>", ll.redact(ll.encode_line(1, ["UDATA", "1", "eHl6"])))
        damaged = line[:40] + b"\x00" + line[41:]
        self.assertEqual(ll.redact(damaged), "TS1 00AB UDATA <damaged, %d bytes>" % (len(line) - 1 - 15))
        # a UDATA line with a wrong field count still parses as a frame: shown as it is
        odd = ll.encode_line(1, ["UDATA", "1"])
        self.assertTrue(ll.redact(odd).startswith("TS1 0001 UDATA 1*"))


class Update(unittest.TestCase):
    def assertNoUpdateSent(self, run):
        for c in ("UBEGIN", "UDATA", "UEND", "UAPPLY"):
            self.assertNotIn(c, run.esp.cmds)

    def test_happy_path(self):
        img = make_image(size=50000)
        r = Run(self, img, "--yes")
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(bytes(r.esp.flash[:len(img)]), img)
        self.assertIn("firmware: 1.0.0 -> 1.2.0 (XIAO NMEA, 50000 bytes)", r.out)
        self.assertIn("updated: 1.0.0 -> 1.2.0", r.out)
        self.assertEqual(r.esp.violations, [])
        self.assertEqual(r.esp.max_open, ll.WINDOW)        # it does pipeline
        self.assertEqual(r.esp.sector_writes, -(-len(img) // 4096))
        self.assertEqual(r.esp.cmds.count("UDATA"), ll.chunk_count(len(img)))
        self.assertEqual(r.esp.cmds[:3], ["HELLO", "UINFO", "UBEGIN"])
        self.assertEqual(r.esp.cmds[-4:], ["UEND", "UAPPLY", "HELLO", "UINFO"])
        # it waits a second before the first HELLO: the ESP32 restarts once UAPPLY's OK is out
        self.assertEqual(sum(1 for w in r.port.written if b" HELLO*" in w), 2)
        i = max(k for k, w in enumerate(r.port.written) if b" UAPPLY*" in w)
        self.assertGreaterEqual(r.port.times[i + 1] - r.port.times[i], 1.0)
        self.assertEqual((r.esp.fw, r.esp.boot), ("1.2.0", "NEW"))
        self.assertEqual(r.asked, [])
        self.assertIn("100%", r.log)
        self.assertNotIn("UDATA", r.log)                   # not verbose

    def test_every_line_well_formed(self):
        img = make_image(size=3000)
        r = Run(self, img, "--yes")
        for w in r.port.written:
            ll.parse_line(w, request=True)
            self.assertLessEqual(len(w), 234 if b" UDATA " in w else 200)

    def test_tiny_and_exact_sizes(self):
        for size in (384, 156 * 30, 4096, 4096 * 2 + 1):
            img = make_image(size=size)
            r = Run(self, img, "--yes")
            self.assertEqual(r.rc, 0, (size, r.out))
            self.assertEqual(bytes(r.esp.flash[:size]), img)
            self.assertEqual(r.esp.violations, [])

    def test_lost_requests_gap(self):
        img = make_image(size=30000)
        esp = UpdateESP()
        esp.fault = chain(once("UDATA", 5, "drop_req"), once("UDATA", 40, "drop_req"),
                          once("UDATA", 41, "drop_req"), once("UDATA", 191, "drop_req"))
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(bytes(esp.flash[:len(img)]), img)
        self.assertGreater(esp.gaps, 0)
        self.assertEqual(esp.violations, [])

    def test_lost_and_damaged_replies(self):
        img = make_image(size=30000)
        esp = UpdateESP()
        # chunk 26 is a sector chunk: its reply lost, the sender must wait 1 s and resend from it
        esp.fault = chain(once("UDATA", 7, "drop_reply"), once("UDATA", 26, "drop_reply"),
                          once("UDATA", 60, "damage_reply"), once("UDATA", 61, "dup_reply"),
                          once("UDATA", 80, "damage_req"), once("UDATA", 120, "drop_reply", 3),
                          once("UEND", None, "drop_reply"), once("UBEGIN", None, "drop_reply"))
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(bytes(esp.flash[:len(img)]), img)
        self.assertEqual(esp.violations, [])
        self.assertGreaterEqual(esp.cmds.count("UDATA"), ll.chunk_count(len(img)) + 5)

    def test_lost_reply_of_middle_chunk_is_covered_by_the_next(self):
        img = make_image(size=4000)
        esp = UpdateESP()
        esp.fault = once("UDATA", 1, "drop_reply")
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        # OK 3 (to chunk 2) says chunk 1 is in: no resend, no timeout
        self.assertEqual(esp.cmds.count("UDATA"), ll.chunk_count(len(img)))
        self.assertLess(r.elapsed, 2.5)

    def test_er_crc_waits_for_a_sector_chunk_in_flight(self):
        # After a timeout the sender resends 49 50 (repeats: their replies were lost), 51 (lost the
        # first time) and 52, a sector chunk the ESP32 now takes and writes. The resent 49 arrives
        # damaged: ER CRC. Restarting at once would put lines on the wire during that write.
        img = make_image(size=30000)
        self.assertTrue(ll.is_sector_chunk(52, ll.chunk_count(len(img))))
        esp = UpdateESP()
        esp.fault = chain(once("UDATA", 49, "drop_reply"), once("UDATA", 50, "drop_reply"),
                          once("UDATA", 51, "drop_req"), once("UDATA", 52, "drop_reply"),
                          once("UDATA", 49, "damage_req"))
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(esp.violations, [])
        self.assertEqual(bytes(esp.flash[:len(img)]), img)
        sends = [int(w.split(b" ")[3]) for w in r.port.written if b" UDATA " in w]
        i = sends.index(53)
        self.assertEqual(sends[i - 8:i], [49, 50, 51, 52, 49, 50, 51, 52])   # no third 49

    def test_er_crc_alone_times_out(self):
        img = make_image(size=2000)
        esp = UpdateESP()
        esp.fault = once("UDATA", 12, "damage_req")      # the last chunk: nothing after it
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(sum(1 for w in r.port.written if b" UDATA 12 " in w), 2)
        self.assertEqual(esp.violations, [])

    def test_slow_uend(self):
        # UEND reads the whole slot back: its reply may take more than the usual 1 s
        esp = UpdateESP()
        esp.fault = once("UEND", None, 3.5)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(esp.cmds.count("UEND"), 1)

    def test_reply_past_the_next_unsent_chunk_is_ignored(self):
        # When chunk 3's reply is read, chunks up to 6 are out (the next unsent is 7): OK/GAP with
        # n > 7 can't be a reply to them. Taken at its word it would skip chunks; ignored, the line
        # times out and is sent again.
        count = ll.chunk_count(20000)
        for bogus in (["OK", "8"], ["OK", str(count)], ["OK", str(count + 1)], ["ER", "GAP", "8"],
                      ["ER", "GAP", str(count + 1)]):
            img = make_image()
            esp = UpdateESP()
            orig = esp.c_UDATA
            first = []

            def udata(seq, b64, _o=orig, _b=bogus, _f=first):
                if seq == "3" and not _f:
                    _f.append(1)
                    return _b
                return _o(seq, b64)
            esp.c_UDATA = udata
            r = Run(self, img, "--yes", esp=esp)
            self.assertEqual(r.rc, 0, (bogus, r.out))
            self.assertEqual(bytes(esp.flash[:len(img)]), img, bogus)
            self.assertEqual(sum(1 for w in r.port.written if b" UDATA 3 " in w), 2, bogus)
            self.assertEqual(esp.violations, [])
            # ... and for ever: no progress, give up
            esp = UpdateESP()
            orig2 = esp.c_UDATA
            esp.c_UDATA = lambda seq, b64, _o=orig2, _b=bogus: _b if seq == "3" else _o(seq, b64)
            r = Run(self, img, "--yes", esp=esp)
            self.assertEqual(r.rc, 1, bogus)
            self.assertIn("no progress at chunk 3", r.out)

    def test_timeout_counts_from_the_oldest_line(self):
        # chunk 0's reply comes 0.5 s late, so chunk 4 goes out then; the replies to 1-4 are lost.
        # The restart is due 1 s after chunk 1 was sent, not 1 s after chunk 4.
        img = make_image(size=3000)
        esp = UpdateESP()
        esp.fault = chain(once("UDATA", 0, 0.5), *[once("UDATA", k, "drop_reply") for k in (1, 2, 3, 4)])
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        idx = [k for k, w in enumerate(r.port.written) if b" UDATA 1 " in w]
        self.assertEqual(len(idx), 2)
        gap = r.port.times[idx[1]] - r.port.times[idx[0]]
        self.assertTrue(1.0 <= gap < 1.2, gap)

    def test_progress_during_the_transfer(self):
        esp = UpdateESP()
        esp.fault = lambda c, f: 0.2 if c == "UDATA" else None
        r = Run(self, make_image(size=30000), "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        mid = [l for l in r.logs if "%" in l and not l.lstrip().startswith(("0%", "100%"))]
        self.assertGreaterEqual(len(mid), 2, r.logs)

    def test_a_reply_covers_the_lines_before_it(self):
        # replies to 20 and 21 lost; OK 23 (to 22) covers both, so the sector chunk 26 needs no
        # timeout: the whole transfer runs without a 1 s stall
        img = make_image(size=30000)
        esp = UpdateESP()
        esp.fault = chain(once("UDATA", 20, "drop_reply"), once("UDATA", 21, "drop_reply"))
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        when = lambda word: r.port.times[[k for k, w in enumerate(r.port.written) if word in w][0]]
        self.assertLess(when(b" UEND*") - when(b" UBEGIN "), 0.5)
        self.assertEqual(esp.cmds.count("UDATA"), ll.chunk_count(len(img)))

    def test_gives_up_after_five_restarts(self):
        img = make_image(size=30000)
        esp = UpdateESP()
        esp.fault = lambda c, f: "drop_req" if c == "UDATA" and int(f[0]) >= 10 else None
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("no progress at chunk 10", r.out)
        sends = [w for w in r.port.written if b" UDATA 10 " in w]
        self.assertEqual(len(sends), 1 + ll.MAX_RESTARTS)
        self.assertEqual(esp.cmds[-1], "UABORT")
        self.assertIsNone(esp.sess)
        self.assertEqual(esp.violations, [])
        first = r.port.times[[k for k, w in enumerate(r.port.written) if b" UDATA 10 " in w][0]]
        self.assertTrue(6.0 <= r.port.times[-1] - first < 7.0, r.port.times[-1] - first)

    def test_progress_resets_the_restart_count(self):
        # every 3rd chunk's first send is lost: many restarts, but each one makes progress
        img = make_image(size=30000)
        esp = UpdateESP()
        seen = set()

        def f(c, fields):
            if c == "UDATA" and int(fields[0]) % 3 == 0 and fields[0] not in seen:
                seen.add(fields[0])
                return "drop_req"
            return None
        esp.fault = f
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(bytes(esp.flash[:len(img)]), img)

    def test_gap_reply_alone_counts_as_progress_and_restarts(self):
        img = make_image(size=2000)
        esp = UpdateESP()
        # the reply to chunk 0 is lost, chunk 1 is lost: GAP 1 to chunk 2 tells chunk 0 is in
        esp.fault = chain(once("UDATA", 0, "drop_reply"), once("UDATA", 1, "drop_req"))
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        sends = [w.split(b" ")[3] for w in r.port.written if b" UDATA " in w]
        self.assertEqual(sends[:5], [b"0", b"1", b"2", b"3", b"1"])

    def test_busy_retry(self):
        img = make_image(size=3000)
        esp = UpdateESP()
        esp.busy = 3
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertIn("busy", r.out)
        self.assertEqual(r.out.count("busy"), 1)
        self.assertEqual(esp.cmds.count("UBEGIN"), 4)
        self.assertGreaterEqual(r.elapsed, 6.0)

    def test_busy_for_ever(self):
        img = make_image(size=3000)
        esp = UpdateESP()
        esp.busy = -1
        r = Run(self, img, "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("still busy after 180 s", r.out)
        self.assertGreaterEqual(r.elapsed, 180.0)
        self.assertLess(r.elapsed, 190.0)
        self.assertNotIn("UDATA", esp.cmds)

    def test_refused_locally(self):
        good = make_image()
        merged = bytearray(make_image(size=0x6000))
        merged[24:28] = (0x3FCD5820).to_bytes(4, "little")
        merged = rehash(bytes(merged)) + b"\xff" * (0x10000 - 0x6000) + good
        cases = [
            (make_image(board="SUPERMINI"), "for SUPERMINI, the ESP32 is a XIAO", True),
            (make_image(variant="CRSF"), "the CRSF variant, the ESP32 runs NMEA", True),
            (make_image(variant="NOLINK"), "built without the Lua link: the radio would lose its link", True),
            (merged, "merged-*.bin", False),
            (good[:-1] + b"\0", "damaged", False),
            (good[:300], "too small", False),
            (b"\x7fELF" + good[4:], "not an ESP app image", False),
            (make_image(desc=b"something else"), "no TimeSync descriptor", False),
        ]
        for img, msg, talks in cases:
            r = Run(self, rehash(img) if msg == "the CRSF variant" else img, "--yes")
            self.assertEqual(r.rc, 1, msg)
            self.assertIn(msg, r.out)
            self.assertNoUpdateSent(r)
            if not talks:
                self.assertEqual(r.port.written, [], msg)     # refused before a byte was sent
            else:
                self.assertIn("nothing sent", r.out)

    def test_too_big_and_no_slot(self):
        img = make_image(size=5000)
        r = Run(self, img, "--yes", esp=UpdateESP(max_size=4999))
        self.assertEqual(r.rc, 1)
        self.assertIn("larger than the ESP32's slot", r.out)
        self.assertNoUpdateSent(r)
        r = Run(self, img, "--yes", esp=UpdateESP(max_size=5000))
        self.assertEqual(r.rc, 0, r.out)
        r = Run(self, img, "--yes", esp=UpdateESP(max_size=0))
        self.assertEqual(r.rc, 1)
        self.assertIn("no inactive OTA slot", r.out)
        self.assertNoUpdateSent(r)

    def test_unreadable_file(self):
        r = Run(self, b"", "--yes", write=False)
        self.assertEqual(r.rc, 1)
        self.assertIn("can't read", r.out)
        self.assertEqual(r.port.written, [])

    def test_firmware_too_old(self):
        esp = UpdateESP()
        esp.knows_update = False
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("firmware 1.0.0 too old for link updates: flash it over USB once", r.out)
        self.assertEqual(esp.cmds, ["HELLO", "UINFO"])

    def test_er_image_from_the_esp(self):
        esp = UpdateESP()
        esp.image_reason = "BOARD"
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER IMAGE BOARD", r.out)
        self.assertEqual(esp.cmds[-1], "UABORT")
        self.assertNotIn("UEND", esp.cmds)
        self.assertEqual(esp.sector_writes, 0)

    def test_er_hash_verify_flash_store(self):
        for attr, val, code in (("corrupt_seq", 4, "HASH"), ("verify_fail", True, "VERIFY"),
                                ("flash_fail_seq", 52, "FLASH"), ("store_fail", True, "STORE")):
            esp = UpdateESP()
            setattr(esp, attr, val)
            r = Run(self, make_image(), "--yes", esp=esp)
            self.assertEqual(r.rc, 1, code)
            self.assertIn("ER " + code, r.out)
            self.assertNotIn("updated", r.out)
            self.assertEqual(esp.fw, "1.0.0")
            self.assertEqual(esp.cmds[-1], "UABORT", code)
            self.assertIsNone(esp.sess)

    def test_session_lost_mid_transfer(self):
        esp = UpdateESP()
        esp.fault = once("UDATA", 20, "drop_req")
        orig = esp.c_UDATA

        def expire(seq, b64):
            if seq == "30":
                esp.sess = None
            return orig(seq, b64)
        esp.c_UDATA = expire
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER NOSESS", r.out)

    def test_uend_gap(self):
        esp = UpdateESP()
        esp.c_UEND = lambda: ["ER", "GAP", "3"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER GAP 3", r.out)
        self.assertEqual(esp.cmds[-1], "UABORT")

    def test_ubegin_answer_checked(self):
        esp = UpdateESP()
        orig = esp.c_UBEGIN
        esp.c_UBEGIN = lambda size, sha: orig(size, sha)[:2] + ["7"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("UBEGIN answered chunk 156 count 7", r.out)
        self.assertNotIn("UDATA", esp.cmds)
        self.assertEqual(esp.cmds[-1], "UABORT")
        esp = UpdateESP()
        orig2 = esp.c_UBEGIN
        esp.c_UBEGIN = lambda size, sha: ["OK", "128", orig2(size, sha)[2]]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("UBEGIN answered chunk 128", r.out)

    def test_ubegin_size(self):
        esp = UpdateESP()
        esp.c_UBEGIN = lambda size, sha: ["ER", "SIZE", "1000"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER SIZE 1000", r.out)

    def test_one_malformed_udata_reply_counts_as_lost(self):
        # spec 7.3 rule 3: a CRC-valid reply that doesn't decode (here after the chunk was taken)
        # is a lost reply: the transfer goes on and the update succeeds
        for bad in (["ER", "GAP", "-1"], ["OK", "1", "2"], ["OK"], ["ER", "GAP"]):
            esp = UpdateESP()
            orig = esp.c_UDATA
            left = [1]

            def udata(seq, b64, _o=orig, _bad=bad, _left=left):
                r = _o(seq, b64)
                if seq == "1" and _left[0]:
                    _left[0] -= 1
                    return _bad
                return r
            esp.c_UDATA = udata
            r = Run(self, make_image(version="1.2.0", size=3000), "--yes", esp=esp)
            self.assertEqual(r.rc, 0, (bad, r.out))
            self.assertNotIn("UABORT", esp.cmds)
            self.assertIn("updated: 1.0.0 -> 1.2.0", r.out)
            self.assertEqual(esp.violations, [])

    def test_bad_udata_replies(self):
        # the same reply every time: no progress, so it gives up after five restarts
        for reply in (["OK", "999999"], ["ER", "GAP", "x"], ["ER", "GAP"], ["OK", "1", "2"], ["ER", "ARGS"]):
            esp = UpdateESP()
            orig = esp.c_UDATA
            esp.c_UDATA = lambda seq, b64, _r=reply, _o=orig: _r if seq == "3" else _o(seq, b64)
            r = Run(self, make_image(), "--yes", esp=esp)
            self.assertEqual(r.rc, 1, reply)
            self.assertEqual(esp.cmds[-1], "UABORT", reply)
            if reply != ["ER", "ARGS"]:
                self.assertIn("no progress", r.out, reply)       # lost every time, not an error

    def test_uapply_resend_nosess_is_success(self):
        esp = UpdateESP()
        esp.fault = once("UAPPLY", None, "drop_reply")
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(esp.cmds.count("UAPPLY"), 2)
        self.assertIn("updated: 1.0.0 -> 1.2.0", r.out)

    def test_uapply_first_send_nosess_is_an_error(self):
        esp = UpdateESP()
        esp.c_UAPPLY = lambda: ["ER", "NOSESS"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER NOSESS", r.out)
        esp = UpdateESP()
        esp.c_UAPPLY = lambda: ["ER", "STATE"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER STATE", r.out)
        self.assertEqual(esp.cmds[-1], "UABORT")

    def test_uapply_resend_other_errors_fail(self):
        esp = UpdateESP()
        esp.fault = once("UAPPLY", None, "drop_reply")
        calls = []

        def uapply():
            calls.append(1)
            return ["OK"] if len(calls) == 1 else ["ER", "STORE"]
        esp.c_UAPPLY = uapply
        esp.restart = lambda: None       # the first one is lost before it acts
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER STORE", r.out)

    def test_uapply_no_reply_then_restart(self):
        esp = UpdateESP()
        esp.fault = once("UAPPLY", None, "drop_reply", 3)
        orig = esp.c_UAPPLY
        esp.c_UAPPLY = lambda: orig() if esp.sess else ["ER", "NOSESS"]
        esp.boot_s = 10.0        # restarted, but answers nothing for a while
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        self.assertIn("no reply to UAPPLY", r.out)
        self.assertIn("updated", r.out)

    def test_slow_restart(self):
        esp = UpdateESP()
        esp.boot_s = 12.0
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 0, r.out)
        hellos = esp.cmds.count("HELLO")
        self.assertGreaterEqual(hellos, 2)
        # about one HELLO a second while it restarts (lost lines aren't in cmds: count the writes)
        sent = sum(1 for w in r.port.written if b" HELLO*" in w)
        self.assertTrue(11 <= sent <= 15, sent)

    def test_rb_needs_the_old_version(self):
        # boot RB but a firmware that is neither: not "rolled back to" anything we know
        esp = UpdateESP()
        esp.rollback = True
        esp.restart = lambda: (setattr(esp, "sess", None), setattr(esp, "boot", "RB"),
                               setattr(esp, "fw", "0.9.0"))
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertNotIn("rolled back", r.out)
        self.assertIn("still runs 0.9.0: the update didn't take (boot RB", r.out)
        # the new version with boot RB (an earlier update rolled back, then this one ...): not a success
        esp = UpdateESP()
        esp.restart = lambda: (setattr(esp, "sess", None), setattr(esp, "boot", "RB"),
                               setattr(esp, "fw", "1.2.0"))
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("still runs 1.2.0: the update didn't take (boot RB", r.out)

    def test_rolled_back(self):
        esp = UpdateESP()
        esp.rollback = True
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("rolled back to 1.0.0", r.out)

    def test_no_answer_after_restart(self):
        esp = UpdateESP()
        esp.dead_after_apply = True
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("no answer after the restart", r.out)
        self.assertIn("rolls back by itself", r.out)
        self.assertGreaterEqual(r.elapsed, 30.0)
        hellos = [w for w in r.port.written if b" HELLO*" in w][1:]
        self.assertTrue(28 <= len(hellos) <= 32, len(hellos))
        self.assertEqual(len(set(hellos)), len(hellos))     # a fresh HELLO every second

    @staticmethod
    def after_apply(esp, cmd, answers):
        """A fault: after UAPPLY, the first len(answers) <cmd> requests get answers[i] instead of
        being handled ("damage_req" = ER CRC, the line arrived damaged; or reply tokens)."""
        left = list(answers)

        def fault(c, fields):
            if c == cmd and "UAPPLY" in esp.cmds and left:
                return left.pop(0)
            return None
        return fault

    def hellos_after_apply(self, r):
        i = max(k for k, w in enumerate(r.port.written) if b" UAPPLY*" in w)
        return [(t, w) for t, w in zip(r.port.times[i + 1:], r.port.written[i + 1:]) if b" HELLO*" in w]

    def test_er_crc_to_the_first_hello_after_the_restart(self):
        # The new firmware's first answer is ER CRC (the HELLO was damaged on the way): nothing
        # confirmed it yet. The tool keeps sending HELLO until one gets through.
        for times in (1, 3, 8):
            esp = UpdateESP()
            esp.fault = self.after_apply(esp, "HELLO", ["damage_req"] * times)
            r = Run(self, make_image(), "--yes", esp=esp)
            self.assertEqual(r.rc, 0, (times, r.out))
            self.assertIn("updated: 1.0.0 -> 1.2.0", r.out)
            self.assertEqual((esp.fw, esp.boot, esp.pending), ("1.2.0", "NEW", None))
            self.assertNotIn("error", r.out)
            self.assertEqual(esp.cmds.count("UABORT"), 0)

    def test_any_er_to_hello_or_uinfo_after_the_restart_is_retried(self):
        cases = [("HELLO", ["damage_req"] * 2 + [["ER", "FORMAT"]] * 2),
                 ("HELLO", [["ER", "INTERNAL"]]),
                 ("UINFO", ["damage_req"] * 3),                # all 3 tries of one UINFO: ER CRC
                 ("UINFO", [["ER", "FORMAT"]] * 4),
                 ("UINFO", [["ER", "INTERNAL"], ["ER", "PORTAL"]])]
        for cmd, answers in cases:
            esp = UpdateESP()
            fault = self.after_apply(esp, cmd, [a if isinstance(a, str) else None for a in answers])
            replies = [a for a in answers if not isinstance(a, str)]
            if replies:
                orig = esp.handle

                def handle(c, f, _cmd=cmd, _o=orig, _r=replies):
                    if c == _cmd and "UAPPLY" in esp.cmds and _r:
                        return _r.pop(0)
                    return _o(c, f)
                esp.handle = handle
            esp.fault = fault
            r = Run(self, make_image(), "--yes", esp=esp)
            self.assertEqual(r.rc, 0, (cmd, answers, r.out))
            self.assertIn("updated: 1.0.0 -> 1.2.0", r.out)
            self.assertEqual((esp.fw, esp.boot), ("1.2.0", "NEW"))

    def test_er_then_silence_after_the_restart(self):
        # ER CRC to the first HELLO, then nothing at all: the last word is silence, not that ER
        esp = UpdateESP()
        esp.fault = self.after_apply(esp, "HELLO", ["damage_req"] + ["drop_req"] * 1000)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("no answer after the restart (30 s)", r.out)
        self.assertNotIn("ER CRC", r.out)
        self.assertNotEqual(esp.pending, None)

    def test_er_after_the_restart_for_ever(self):
        # Every HELLO after the restart arrives damaged: one a second for the whole 30 s, then a
        # message that says the trial is not confirmed and how to confirm it.
        esp = UpdateESP()
        esp.fault = self.after_apply(esp, "HELLO", ["damage_req"] * 1000)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER CRC", r.out)
        self.assertIn("hello", r.out)
        self.assertIn("5 minutes", r.out)
        self.assertNotEqual(esp.pending, None)               # still on trial: nothing confirmed it
        hellos = self.hellos_after_apply(r)
        self.assertTrue(28 <= len(hellos) <= 32, len(hellos))
        gaps = [b[0] - a[0] for a, b in zip(hellos, hellos[1:])]
        self.assertTrue(all(0.95 <= g <= 1.1 for g in gaps), gaps)   # about one a second, no flood
        self.assertGreaterEqual(r.elapsed, 30.0)
        # the same when only UINFO fails: HELLO confirmed the new firmware, but which one runs?
        esp = UpdateESP()
        orig = esp.handle
        esp.handle = lambda c, f: ["ER", "INTERNAL"] if c == "UINFO" and "UAPPLY" in esp.cmds else orig(c, f)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("ER INTERNAL", r.out)
        self.assertIn("hello", r.out)

    def test_serial_port_gone_mid_transfer(self):
        # unplugged in the middle of the UDATA stream, or while waiting for the restart: one
        # line, exit 2 (the ESP32 drops the session by itself 15 s later)
        for at in ("UDATA", "HELLO"):
            esp = UpdateESP()
            orig = esp.__call__

            def responder(line, _o=orig, _at=at):
                if (_at == "UDATA" and b" UDATA " in line and esp.cmds.count("UDATA") >= 10
                        or _at == "HELLO" and b" HELLO*" in line and "UAPPLY" in esp.cmds):
                    raise OSError(6, "Device not configured")
                return _o(line)
            port = LinePort(responder)
            esp.port = port
            fd, path = tempfile.mkstemp(suffix=".bin")
            with os.fdopen(fd, "wb") as fh:
                fh.write(make_image())
            self.addCleanup(os.unlink, path)
            out = []
            rc = ll.main(["/dev/fake", "update", path, "--yes"], open_port=lambda a: port, clock=port.clock,
                         sleep=port.clock.sleep, out=out.append, log=lambda s: None)
            self.assertEqual(rc, 2, (at, out))
            if at == "UDATA":
                self.assertEqual(out[-1], "error: serial port: [Errno 6] Device not configured")
                self.assertFalse(any("on trial" in o for o in out), out)
            else:     # after UAPPLY: the new firmware is on trial, and the user is told how to keep it
                self.assertEqual(out[-2], "error: serial port: [Errno 6] Device not configured")
                self.assertTrue(out[-1].startswith("the new firmware, if the ESP32 restarted into it, is on "
                                                   "trial: run `hello`"), out[-1])
                self.assertIn("within 5 minutes", out[-1])
                self.assertIn("rolls back to 1.0.0", out[-1])

    def test_update_did_not_take(self):
        esp = UpdateESP()
        esp.restart = lambda: setattr(esp, "sess", None)    # UAPPLY OK, but nothing changes
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("still runs 1.0.0: the update didn't take (boot -, session IDLE)", r.out)

    def test_success_needs_the_new_version_and_boot_new(self):
        # the running firmware was itself freshly installed (boot NEW), and UAPPLY changes nothing
        esp = UpdateESP()
        esp.boot = "NEW"
        esp.restart = lambda: setattr(esp, "sess", None)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("still runs 1.0.0: the update didn't take (boot NEW", r.out)
        # a reinstall of the same version that didn't restart into the new slot
        esp = UpdateESP(fw="1.2.0")
        esp.restart = lambda: setattr(esp, "sess", None)
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        self.assertIn("still runs 1.2.0: the update didn't take (boot -", r.out)

    def test_reinstall_same_version(self):
        esp = UpdateESP(fw="1.2.0")
        r = Run(self, make_image(), esp=esp, answers=["y"])
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(r.asked, ["reinstall 1.2.0? [y/N] "])
        self.assertIn("updated: 1.2.0 -> 1.2.0", r.out)

    def test_prompt(self):
        r = Run(self, make_image(), answers=["Y"])
        self.assertEqual(r.rc, 0, r.out)
        self.assertEqual(r.asked, ["install 1.2.0? [y/N] "])
        for no in ("", "n", "no", "maybe"):
            r = Run(self, make_image(), answers=[no])
            self.assertEqual(r.rc, 1)
            self.assertIn("cancelled: nothing sent", r.out)
            self.assertNoUpdateSent(r)
        r = Run(self, make_image(), answers=[])           # no terminal
        self.assertEqual(r.rc, 2)
        self.assertIn("--yes", r.out)
        self.assertNoUpdateSent(r)

    def test_ask_stdin(self):
        class TTY(io.StringIO):
            def isatty(self):
                return True
        with mock.patch.object(ll.sys, "stdin", io.StringIO("y\n")):
            self.assertIsNone(ll.ask_stdin("q? "))
        err = io.StringIO()
        with mock.patch.object(ll.sys, "stdin", TTY(" yes \n")), mock.patch.object(ll.sys, "stderr", err):
            self.assertEqual(ll.ask_stdin("q? "), "yes")
        self.assertEqual(err.getvalue(), "q? ")

    def test_session_open_note(self):
        esp = UpdateESP()
        esp.c_UINFO = lambda: ["OK", "1.0.0", "XIAO", "NMEA", str(SLOT), "-", "RECV"]
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertIn("an update session is open on the ESP32 (RECV)", r.out)

    def test_ctrl_c_aborts(self):
        esp = UpdateESP()
        r = Run(self, make_image(size=30000), "--yes", esp=esp, interrupt_at=3000)
        self.assertEqual(r.rc, 1)
        self.assertIn("cancelled", r.out)
        self.assertEqual(esp.cmds[-1], "UABORT")
        self.assertIsNone(esp.sess)
        self.assertNotIn("UEND", esp.cmds)
        self.assertEqual(esp.fw, "1.0.0")

    def test_ctrl_c_while_waiting_for_wifi(self):
        esp = UpdateESP()
        esp.busy = -1
        r = Run(self, make_image(), "--yes", esp=esp, interrupt_at=200)
        self.assertEqual(r.rc, 1)
        self.assertIn("cancelled", r.out)
        self.assertIn("UBEGIN", esp.cmds)
        self.assertEqual(esp.cmds[-1], "UABORT")

    def test_ctrl_c_before_ubegin_and_after_uapply(self):
        esp = UpdateESP()
        r = Run(self, make_image(), "--yes", esp=esp, interrupt_at=1)
        self.assertEqual(r.rc, 1)
        self.assertNotIn("UABORT", esp.cmds)
        self.assertNotIn("UBEGIN", esp.cmds)
        self.assertIn("interrupted", r.out)
        # Ctrl-C after UAPPLY went out: nothing to abort any more, main() reports it
        esp = UpdateESP()
        orig = esp.restart

        def restart():
            orig()
            esp.port.interrupt_at = esp.port.consumed
        esp.restart = restart
        r = Run(self, make_image(), "--yes", esp=esp)
        self.assertEqual(r.rc, 1)
        lines = r.out.split("\n")
        self.assertEqual(lines[-2], "interrupted", r.out)
        self.assertIn("is on trial: run `hello` (or open the radio's TimeSync tool) within 5 minutes", lines[-1])
        self.assertNotIn("UABORT", esp.cmds)
        self.assertEqual(esp.cmds[-1], "UAPPLY")
        self.assertIsNotNone(esp.pending)            # nothing confirmed it: the advice is needed
        # Ctrl-C while waiting for UAPPLY's reply: it may or may not have arrived, the same advice
        esp = UpdateESP()

        class Interrupting(LinePort):
            def write(self, data):
                n = LinePort.write(self, data)
                if b" UAPPLY*" in data:
                    self.interrupt_at = self.consumed
                return n
        port = Interrupting(esp)
        esp.port = port
        fd, path = tempfile.mkstemp(suffix=".bin")
        with os.fdopen(fd, "wb") as fh:
            fh.write(make_image())
        self.addCleanup(os.unlink, path)
        out = []
        rc = ll.main(["/dev/fake", "update", path, "--yes"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append, log=lambda s: None)
        self.assertEqual(rc, 1, out)
        self.assertEqual(out[-2], "interrupted")
        self.assertIn("is on trial", out[-1])

    def test_ctrl_c_while_aborting_a_refused_uapply(self):
        # ER to UAPPLY: the ESP32 refused, nothing restarted, nothing is on trial. A Ctrl-C during
        # the UABORT that follows still reports the ER, never the trial advice.
        esp = UpdateESP()
        esp.c_UAPPLY = lambda: ["ER", "STATE"]

        class Interrupting(LinePort):
            def write(self, data):
                n = LinePort.write(self, data)
                if b" UABORT*" in data:
                    self.interrupt_at = self.consumed
                return n
        port = Interrupting(esp)
        esp.port = port
        fd, path = tempfile.mkstemp(suffix=".bin")
        with os.fdopen(fd, "wb") as fh:
            fh.write(make_image())
        self.addCleanup(os.unlink, path)
        out = []
        rc = ll.main(["/dev/fake", "update", path, "--yes"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append, log=lambda s: None)
        self.assertEqual(rc, 1, out)
        self.assertIn("ER STATE", out[-1])
        self.assertFalse(any("on trial" in o for o in out), out)
        self.assertNotIn("interrupted", out)
        self.assertEqual(esp.cmds[-1], "UABORT")

    def test_verbose_is_short(self):
        img = make_image(size=6000)
        r = Run(self, img, "--yes", verbose=True)
        self.assertEqual(r.rc, 0, r.out)
        udata = [l for l in r.logs if " UDATA " in l]
        self.assertEqual(len(udata), ll.chunk_count(len(img)))
        self.assertTrue(all(len(l) < 45 for l in udata), udata[:5])
        self.assertIn("> TS1 0104 UDATA 0 <156 bytes>*", r.log)     # after RXWIN 0, HELLO, UINFO, UBEGIN
        self.assertNotIn(ll.udata_field(img, 0)[:40], r.log)

    def test_progress(self):
        clock = ll.FakeClock()
        link = ll.Link(ll.FakePort(lambda r: None, clock), clock=clock, sleep=clock.sleep, log=[].append)
        logs = []
        link.log = logs.append
        p = ll.Progress(link, 100 * 1024, tty=False)
        p.show(0)
        clock.sleep(1.0)
        p.show(10 * 1024)                 # too soon after the last line
        clock.sleep(4.0)
        p.show(50 * 1024)
        p.show(100 * 1024, last=True)
        self.assertEqual(len(logs), 3, logs)
        self.assertIn("  0%  0/100 KB  0.0 KB/s  ETA ?:??", logs[0])
        self.assertIn(" 50%  50/100 KB  10.0 KB/s  ETA 0:05", logs[1])
        self.assertIn("100%  100/100 KB", logs[2])
        err = io.StringIO()
        with mock.patch.object(ll.sys, "stderr", err):
            p = ll.Progress(link, 100 * 1024, tty=True)
            p.show(0)
            clock.sleep(0.1)
            p.show(1024)
            clock.sleep(0.3)
            p.show(2048)
            p.show(100 * 1024, last=True)
        self.assertEqual(err.getvalue().count("\r"), 3)
        self.assertTrue(err.getvalue().endswith("\n"))
        self.assertEqual(err.getvalue().count("\n"), 1)

    def test_progress_goes_to_a_terminal_only_without_a_log(self):
        class TTY(io.StringIO):
            def isatty(self):
                return True
        err = TTY()
        with mock.patch.object(ll.sys, "stderr", err):
            r = Run(self, make_image(size=3000), "--yes")
        self.assertEqual(r.rc, 0)
        self.assertEqual(err.getvalue(), "")
        self.assertIn("100%", r.log)

    def test_reject_vectors_checked_as_requests_too(self):
        body = b"TS1 0001 UDATA 0 " + b"A" * 208
        field = b"%s*%04X\\n" % (body, ll.crc16(body))       # escaped, as in the vector file
        self.assertIn("request=True", ll.check_record("reject", [field]))

    def test_raw_udata_allowed(self):
        esp = UpdateESP()
        port = LinePort(esp)
        esp.port = port
        out = []
        rc = ll.main(["/dev/fake", "raw", "UDATA", "0", ll.udata_field(make_image(), 0)], open_port=lambda a: port,
                     clock=port.clock, sleep=port.clock.sleep, out=out.append, log=lambda s: None)
        self.assertEqual(rc, 1)
        self.assertIn("ER NOSESS", "\n".join(out))
        rc = ll.main(["/dev/fake", "raw", "UINFO"], open_port=lambda a: port, clock=port.clock,
                     sleep=port.clock.sleep, out=out.append, log=lambda s: None)
        self.assertEqual(rc, 0)
        self.assertIn("sess=IDLE", "\n".join(out))

    def test_help_mentions_update(self):
        text = ll.build_parser().format_help()
        self.assertIn("update", text)
        self.assertIn("never merged-*.bin or update-*.bin", " ".join(text.split()))
        self.assertIn("update-*.bin (otadata + app: flash it over USB at 0xe000)", " ".join(ll.__doc__.split()))


if __name__ == "__main__":
    unittest.main()
