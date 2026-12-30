#!/usr/bin/env python3
"""Host-side client for the ESP32's Lua link (protocol v1, docs/lua-link.md).

Does from a computer what the radio's TimeSync tool does: show the sync status,
list/add/forget/reorder the saved Wi-Fi networks, set or clear the portal
password, set the late retry, wipe, install a new firmware. Useful on the bench,
before the ESP32 goes into the radio.

Wiring (3.3 V logic levels only, 115200 baud 8N1, no flow control):
  - an ESP32 running this firmware, powered from its own USB;
  - ESP32 link TX = GPIO6 (XIAO D4) -> 1 kOhm series resistor -> adapter RX;
  - adapter TX -> 1 kOhm (-> the small-signal Schottky, BAT43/BAT85/1N5711 or a plain BAT54,
    band towards the adapter, if your install has one) -> ESP32 link RX = GPIO20 (XIAO D7): the
    same parts as in the radio's cable (docs/install.md section 3, docs/bench-test.md (c));
  - GND <-> GND. Never connect the adapter's (or a Flipper's) 3.3 V / 5 V pins.
  - A Flipper Zero works as the adapter: GPIO -> USB-UART Bridge, pins 13 (TX) / 14 (RX),
    baud rate fixed at 115200 (not "Host").

    python3 tools/lua_link.py /dev/ttyUSB0 status        # needs: pip install pyserial
    python3 tools/lua_link.py /dev/cu.usbmodemflip_XXXX1 list
    python3 tools/lua_link.py /dev/ttyUSB0 add "My Wi-Fi"   # asks for the password twice
    python3 tools/lua_link.py /dev/ttyUSB0 test          # sync now, narrated (like the radio's Test)
    python3 tools/lua_link.py /dev/ttyUSB0 diag          # why did the last attempt fail?
    python3 tools/lua_link.py /dev/ttyUSB0 retry-set on --every 30 --cap 90   # keep trying after a failed sync
    python3 tools/lua_link.py /dev/ttyUSB0 update firmware-xiao_esp32c3.bin
    python3 tools/lua_link.py /dev/ttyUSB0 time          # the ESP32's UTC, minus this computer's clock
    python3 tools/lua_link.py --rxwin 24 /dev/ttyUSB0 status   # paced, like a monochrome radio
    python3 tools/lua_link.py --self-test                # runs test/vectors/lua_link.txt

`time` sends TIME (what the radio's background script asks every ~65 s) and prints
the ESP32's UTC, how long ago it synced, and this computer's clock minus the ESP32's
(good to about +-0.5 s: the ESP32 rounds to the second). An ESP32 that has no time
yet answers utc 0: a radio must then leave its clock alone (exit code 1). With utc 0
it also says whether the ESP32 is still trying (a late retry that is due later counts)
or gave up.

`retry` shows the late retry, `retry-set on|off [--every MIN] [--cap S]` changes it (what
isn't given stays as it is). When the sync window after power-up gave up, the ESP32
then tries again every MIN minutes (5..240), one attempt of at most S seconds
(30..150) each time, until the first successful sync. Off by default: a retry can
switch Wi-Fi on in flight, and a small telemetry loss is possible. A firmware without
it answers ER UNKNOWN: it needs an update.

--rxwin W (16..200) emulates a monochrome radio, whose LUA port buffers only 31
bytes: the tool first sends RXWIN W, then reads every reply longer than W bytes
piece by piece, asking for each next piece once with a "+<offset>" line
(docs/lua-link.md, section 3.1). It warns if more than W bytes (plus the LFs of a
pin switch) arrive after one request or "+" line (30 for replies of at most 30
bytes, which are never paced): a real monochrome radio would have lost them. Its
timeouts follow the monochrome tool (mono.lua, section 6.2): when nothing at all
came (the ESP32 is busy, e.g. a sync attempt's scan), it re-sends the same line
(same id) once, sends no RXWIN and no second "+", and waits until 15 s without any
reply; RXWIN goes again only after bytes that made no whole reply, a "+" piece
still missing 12 s later, or 80 s without a request. `update` keeps up to four
UDATA lines in flight even then (a monochrome radio must keep one).
Without --rxwin it sends RXWIN 0 first (whole replies; again after a timeout that
ended in a cut reply), so a window that an earlier --rxwin session (or a monochrome
radio) left on the ESP32 can't cut the replies; a firmware without RXWIN answers
ER UNKNOWN, which is fine then.

The link's TX pin carries NMEA (9600 baud) until the first valid request and again
after 90 s without one (auto mode, docs/lua-link.md section 1.1): the first request
of a session waits up to ~0.3 s for the pin to switch, and the bytes before it are
read as noise. tools/check_nmea.py reads that pin too (at 9600): it shows the NMEA
stream while no link client talks.

`test` is the bench twin of the radio tool's Test screen: it starts a sync window
(SYNC) and follows it with DIAG and STATUS about once a second, printing each phase
once: scanning, joining "<ssid>" (its place in the try order, signal, candidate c of
n heard), waiting for NTP, a failed attempt and why, then "synced via <ssid>" with
the ESP32's UTC time, or "failed: <reason>" with advice. The ESP32 can't answer
while a sync attempt starts (Wi-Fi on plus its blocking scan: ~7-8 s measured, up
to ~11 s): a few timeouts are normal; 15 s without any reply ends the test. It gives up after 190 s. --compare-clock adds this computer's clock minus
the ESP32's (good to +-1-2 s). `diag` prints one DIAG: the newest window, its
attempt, the network being joined, the last failure and the Wi-Fi driver's reason.
A firmware older than DIAG answers ER UNKNOWN: `diag` says so, `test` falls back to
STATUS only.

`update FILE` installs a new firmware over the link (docs/lua-link.md, section 7).
FILE is the app image firmware-<env>.bin that CI and tools/merge_bin.sh publish,
never merged-*.bin (that one starts with the bootloader: flash it over USB) nor
update-*.bin (otadata + app: flash it over USB at 0xe000). The file is checked
first (ESP32-C3 app image, TimeSync descriptor, board and variant equal to the
running firmware's, size, its appended SHA-256): nothing is sent if it doesn't fit. It asks before installing (add --yes to skip that). The transfer
takes about 3 minutes at 115200 baud over a USB-UART adapter, about the same over the
Flipper's bridge; progress goes to stderr. Ctrl-C before the end cancels (the
running firmware is untouched). Afterwards the ESP32 restarts and the new firmware
is on trial until a request reaches it over the link: this tool sends that request
and reports "updated: old -> new", or a rollback.

SSIDs are printed with non-printable bytes as \\xHH (and a backslash as \\\\); the
SSID arguments accept the same escapes. Passwords are read with getpass (or one
line from stdin with --password-stdin), never from the command line (`raw` refuses
ADD/PPWSET with a password), and never printed: -v and monitor show the password
fields of ADD/PPWSET lines as <hidden> (also lines received back, e.g. from an echoing
adapter), and in a line that doesn't parse they mask every run of hex digits.

When the ESP32 can't answer (docs/lua-link.md section 5): while a sync attempt
starts (~7-8 s, up to ~11 s: right after power-up, after SYNC, after the first ADD
to an empty list, 30 s later for a second attempt, and at every late retry), and while
it boots.
`sync`, `scan`, `test` and `update` wait such a silence out (up to 15 s without any
reply, sending the request again meanwhile); a one-shot command (`hello`, `status`,
`list`, `time`, ...) gives up after 3 tries (~3 s): run it again.

Exit codes: 0 = OK, 1 = an ER reply, no reply, a malformed reply, or an update that
was refused, cancelled, failed or rolled back, 2 = usage error, or the serial port
can't be opened or fails mid-command (e.g. the adapter was unplugged). `test`
differs: 0 = synced, 1 = the sync failed (or SYNC was refused, or no result within
190 s), 2 = no reply (also 15 s of silence in a row), a usage error or a serial port
error, 130 = Ctrl-C (the sync window goes on on the ESP32). Any command: 141 = our
standard output was closed by its reader (`status | head -1`, `monitor | true`), the
shell's code for a process stopped by SIGPIPE; nothing is printed about it.
"""
import argparse
import base64
import datetime as dt
import getpass
import hashlib
import os
import random
import re
import sys
import time

try:
    import termios                 # pyserial's reset_input_buffer can raise termios.error (POSIX)
    PORT_ERRORS = (OSError, termios.error)
except ImportError:                # Windows
    PORT_ERRORS = (OSError,)

# --------------------------------------------------------------------------
# Protocol (pure functions, no I/O)
# --------------------------------------------------------------------------

MAX_REQUEST_LEN = 240     # bytes, counting the LF
MAX_REPLY_LEN = 200
MAX_REQUEST_FIELDS = 4
MAX_REPLY_FIELDS = 12
MAX_FIELD_LEN = 128
MAX_UDATA_FIELD_LEN = 208  # UDATA's data field (section 7): 156 bytes as base64

ER_TEXT = {
    "CRC": "the line was damaged on the way (CRC mismatch)",
    "FORMAT": "the line was malformed",
    "VERSION": "protocol version not spoken (detail: the version the ESP32 speaks)",
    "UNKNOWN": "unknown command",
    "ARGS": "wrong number or form of fields",
    "RATE": "too many requests (more than 10 in a second)",
    "WAIT": "too soon after a flash write: retry after 0.5 s",
    "BUSY": "Wi-Fi is busy (a sync attempt or a scan runs), or a firmware update runs: try later",
    "PORTAL": "the setup portal is open: try again after the ESP32 restarts",
    "RANGE": "index past the end of the list, or a value outside its limits",
    "NOSCAN": "no scan made yet: run scan first",
    "SCAN": "the scan failed: scan again",
    "NONETS": "no network known: nothing to sync with",
    "SSID": "SSID not 1-31 bytes",
    "PASS": "password not empty, 8-63 bytes or 64 hex digits",
    "FULL": "the portal list holds 5 networks: forget one first",
    "NOSUCH": "no such entry (slot and SSID must both match): re-read the list",
    "EDGE": "can't move further up/down",
    "PPWLEN": "portal password not 8-63 characters",
    "PPWCHARS": "portal password not printable ASCII",
    "FIXED": "the portal password is compiled in (TSYNC_PORTAL_PASSWORD): can't be changed here",
    "STORE": "flash write failed: nothing changed",
    "UNAVAIL": "saved settings unreadable at boot: nothing can be changed (recovery: wipe)",
    "NOPORTAL": "the setup portal can't run (stored password unusable, or a firmware self-check failed): "
                "wipe, or hold BOOT at power-up",
    "INTERNAL": "a reply didn't fit (a firmware bug)",
    "NOOTA": "the ESP32 has no inactive OTA slot: no update possible over the link",
    "SIZE": "the image doesn't fit the ESP32's inactive slot (detail: the most it takes)",
    "NOSESS": "no update session (it timed out after 15 s, or the ESP32 restarted)",
    "GAP": "a chunk was lost on the way (detail: the next chunk the ESP32 wants)",
    "IMAGE": "the ESP32 refused the image's head (detail: why)",
    "FLASH": "flash write failed: the running firmware is untouched",
    "HASH": "the received image doesn't match its SHA-256: nothing installed",
    "VERIFY": "the ESP32's own check of the written image failed: nothing installed",
    "STATE": "not ready for that step of the update",
}

# Requests whose fields carry a password: (command, index of the field in the tokens). That
# field and any after it are never printed.
SECRET_FIELD = {"ADD": 2, "PPWSET": 1}

_HEX4 = re.compile(rb"[0-9A-F]{4}")
_WORD = re.compile(rb"[A-Z]{1,8}")
_HEXFIELD = re.compile(r"(?:[0-9A-F]{2})+")
_INT = re.compile(r"-?(?:0|[1-9][0-9]*)")
_LETTERS = re.compile(r"[A-Z]+")
_HEXRUN = re.compile(r"[0-9A-Fa-f]{2,}")


class ProtocolError(ValueError):
    """A line, field or reply that the protocol refuses."""


def crc16(data):
    """CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, not reflected, no final XOR."""
    if isinstance(data, str):
        data = data.encode("latin-1")
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def encode_text(text):
    """bytes (or a str, one char per byte) -> a text field: uppercase hex, "" -> "-"."""
    if isinstance(text, str):
        text = text.encode("latin-1")
    return text.hex().upper() if text else "-"


def decode_text(field):
    """A text field -> str with one char per byte (latin-1). Strict: uppercase, even length; "-" = ""."""
    if field == "-":
        return ""
    if not isinstance(field, str) or not _HEXFIELD.fullmatch(field):
        raise ProtocolError("not a text field")
    return bytes.fromhex(field).decode("latin-1")


def decode_int(field):
    """An integer field -> int. Decimal, 32-bit signed, no leading zeros, no "+", no "-0"."""
    if not isinstance(field, str) or not _INT.fullmatch(field) or field == "-0":
        raise ProtocolError("not an integer field")
    v = int(field)
    if not -0x80000000 <= v <= 0x7FFFFFFF:
        raise ProtocolError("integer out of range")
    return v


def _valid_field(f, limit=MAX_FIELD_LEN):
    return 1 <= len(f) <= limit and all(0x21 <= b <= 0x7E and b != 0x2A for b in f)


def parse_line(line, request=False):
    """Parse one line (bytes, LF optional) -> (id, tokens): id = 4 hex digits, tokens = [word, field...].

    Strict: raises ProtocolError on anything docs/lua-link.md section 2 refuses. Limits: replies
    (request=False) at most 200 bytes and 12 fields, requests at most 240 bytes and 4 fields.
    The word may be any command word (A-Z, 1-8 letters); OK / ER are checked by decode_reply.
    """
    if isinstance(line, str):
        line = line.encode("latin-1")
    if line.endswith(b"\n"):
        line = line[:-1]
    limit = MAX_REQUEST_LEN if request else MAX_REPLY_LEN
    if len(line) + 1 > limit:
        raise ProtocolError("line too long")
    if not line or any(b < 0x20 or b > 0x7E for b in line):
        raise ProtocolError("empty line or a byte outside 0x20-0x7E")
    if not line.startswith(b"TS1 "):
        raise ProtocolError("not a TS1 line")
    star = line.rfind(b"*")
    if star < 0:
        raise ProtocolError("no CRC")
    body, crc = line[:star], line[star + 1:]
    if not _HEX4.fullmatch(crc):
        raise ProtocolError("CRC not 4 uppercase hex digits")
    parts = body.split(b" ")
    if len(parts) < 3 or any(not p for p in parts):
        raise ProtocolError("wrong separators or too few parts")
    _, pid, word, fields = parts[0], parts[1], parts[2], parts[3:]
    if not _HEX4.fullmatch(pid):
        raise ProtocolError("bad id")
    if not _WORD.fullmatch(word):
        raise ProtocolError("bad word")
    if len(fields) > (MAX_REQUEST_FIELDS if request else MAX_REPLY_FIELDS):
        raise ProtocolError("too many fields")
    # Every field holds at most 128 bytes, except UDATA's data field (its second): 208.
    if not all(_valid_field(f, MAX_UDATA_FIELD_LEN if word == b"UDATA" and i == 1 else MAX_FIELD_LEN)
               for i, f in enumerate(fields)):
        raise ProtocolError("bad field")
    if crc16(body) != int(crc, 16):
        raise ProtocolError("CRC mismatch")
    return pid.decode("ascii"), [p.decode("ascii") for p in parts[2:]]


def format_id(rid):
    if isinstance(rid, int):
        if not 0 <= rid <= 0xFFFF:
            raise ProtocolError("id out of range")
        return "%04X" % rid
    if not _HEX4.fullmatch(rid.encode("ascii")):
        raise ProtocolError("bad id")
    return rid


def encode_line(rid, tokens, request=None):
    """id (int or 4 hex digits) + tokens [word, field...] -> the line, bytes with its LF.

    request: the length/field limits to apply (default: a request unless the word is OK/ER).
    Raises ProtocolError (without quoting the fields: one may be a password) if the result
    would not parse.
    """
    if request is None:
        request = tokens[0] not in ("OK", "ER")
    try:
        body = ("TS1 %s %s" % (format_id(rid), " ".join(tokens))).encode("ascii")
    except UnicodeEncodeError:
        raise ProtocolError("non-ASCII token") from None
    line = b"%s*%04X\n" % (body, crc16(body))
    try:
        parse_line(line, request=request)
    except ProtocolError as e:
        raise ProtocolError("can't encode the request: %s" % e) from None
    return line


def _flag(f):
    if f not in ("0", "1"):
        raise ProtocolError("not a flag")
    return f


def _int(f):
    decode_int(f)
    return f


def _text(f):
    return decode_text(f)


def _uint(f):
    if decode_int(f) < 0:
        raise ProtocolError("negative")
    return f


def _any(f):
    return f


def _range(lo, hi):
    def check(f):
        if not lo <= decode_int(f) <= hi:
            raise ProtocolError("not in %d..%d" % (lo, hi))
        return f
    return check


def _rxwin(f):
    v = decode_int(f)
    if v != 0 and not 16 <= v <= 200:
        raise ProtocolError("not 0 or 16..200")
    return f


def _oneof(*words):
    def check(f):
        if f not in words:
            raise ProtocolError("not one of " + "/".join(words))
        return f
    return check


# The late retry's limits (section 4): minutes between two retries, seconds one may take.
RETRY_MIN = (5, 240)
RETRY_CAP_S = (30, 150)

BOARDS = ("XIAO", "SUPERMINI", "OTHER")
VARIANTS = ("NMEA", "CRSF", "NOLINK")   # NOLINK: built without the Lua link


# Reply shapes per command (docs/lua-link.md section 4): a list of alternatives, each a
# list of (key, converter) for the fields after OK; a "const" key is a literal word.
_RUN = [("run", "RUN")]
_RETRY = [("on", _flag), ("min", _range(*RETRY_MIN)), ("cap", _range(*RETRY_CAP_S))]
REPLY_SHAPES = {
    "HELLO": [[("proto", _uint), ("fw", _any), ("board", _oneof(*BOARDS)), ("maxnets", _uint)]],
    "STATUS": [[("synced", _flag), ("utc", _int), ("last", _int),
                ("state", _oneof("IDLE", "CONNECT", "NTP", "DONE", "GAVEUP", "NONETS")),
                ("wifi", _oneof("OFF", "SYNC", "SCAN")),
                ("ppw", _oneof("COMPILED", "SET", "OPEN", "LOCKED")),
                ("src", _oneof("S", "P", "-")), ("rssi", _int), ("ssid", _text), ("ntp", _any),
                ("flash", _uint), ("pend", _flag)]],
    "NET": [[("i", _uint), ("n", _uint), ("src", _oneof("S", "P")), ("slot", _uint), ("open", _flag),
             ("used", _flag), ("ssid", _text)]],
    "SCAN": [_RUN],
    "SCANR": [_RUN, [("n", _uint)],
              [("n", _uint), ("i", _uint), ("rssi", _int), ("open", _flag), ("ssid", _text)]],
    "ADD": [[("result", _oneof("ADDED", "UPDATED", "SAME")), ("slot", _uint)]],
    "FORGET": [[]],
    "UP": [[("slot", _uint)]],
    "DOWN": [[("slot", _uint)]],
    "SYNC": [[("result", _oneof("STARTED", "RUNNING"))]],
    "PPWSET": [[]],
    "PPWCLR": [[]],
    "RETRY": [_RETRY],
    "RETRYSET": [_RETRY],
    "WIPE": [[]],
    "PORTAL": [[]],
    "DIAG": [[("win", _uint), ("res", _oneof("-", "RUN", "OK", "FAIL")), ("att", _uint), ("max", _uint),
              ("cand", _uint), ("ncand", _uint), ("prio", _uint), ("rssi", _int), ("ssid", _text),
              ("fail", _oneof("-", "RADIO", "NONE", "JOIN", "NTP", "WINDOW")),
              ("why", _oneof("-", "PASS", "NOAP", "TIMEOUT", "OTHER")), ("code", _uint)]],
    # variant: only an NMEA build has the link (a CRSF or NOLINK image is refused, see VARIANTS)
    "UINFO": [[("fw", _any), ("board", _oneof(*BOARDS)), ("variant", _oneof("NMEA")),
               ("max", _uint), ("boot", _oneof("NEW", "RB", "-")), ("sess", _oneof("IDLE", "RECV", "READY"))]],
    "UBEGIN": [[("chunk", _uint), ("count", _uint)]],
    "UDATA": [[("next", _uint)]],
    "UEND": [[]],
    "UAPPLY": [[]],
    "UABORT": [[]],
    # TIME (section 4): a usable utc and the hours since the sync (0..9), or utc 0 (no time the radio may
    # use) and 0 (the ESP32 still tries, or a late retry is scheduled) or 1 (it gave up, nothing is due)
    "TIME": [[("utc", _range(1, 2147483647)), ("age", _range(0, 9))], [("utc", _range(0, 0)), ("age", _range(0, 1))]],
    "RXWIN": [[("w", _rxwin)]],
}

# ER codes whose detail is a number >= 0, always present (section 2, integer ranges).
ER_NUMBER = ("GAP", "SIZE", "VERSION")


def decode_tokens(command, tokens):
    """Reply tokens [OK|ER, field...] to `command` -> dict of str (see decode_reply)."""
    word, fields = tokens[0], tokens[1:]
    if word == "ER":
        if not 1 <= len(fields) <= 2 or not _LETTERS.fullmatch(fields[0]):
            raise ProtocolError("malformed ER reply")
        d = {"ok": "0", "err": fields[0]}
        if len(fields) == 2:
            d["detail"] = fields[1]
        if d["err"] in ER_NUMBER:
            if len(fields) != 2:
                raise ProtocolError("ER %s without its number" % d["err"])
            _uint(fields[1])
        return d
    if word != "OK":
        raise ProtocolError("reply word is neither OK nor ER")
    if command not in REPLY_SHAPES:
        raise ProtocolError("unknown command %r" % command)
    for shape in REPLY_SHAPES[command]:
        if len(shape) != len(fields):
            continue
        d = {"ok": "1"}
        try:
            for (key, conv), f in zip(shape, fields):
                if isinstance(conv, str):
                    if f != conv:
                        raise ProtocolError("expected " + conv)
                    d[key] = "1"
                else:
                    d[key] = conv(f)
        except ProtocolError:
            continue
        return d
    raise ProtocolError("reply doesn't fit %s" % command)


def decode_reply(command, line):
    """A reply line (bytes) to `command` -> dict of str values, as the vectors' decode records.

    OK -> ok=1 + the command's fields (text fields decoded: one char per byte); ER -> ok=0,
    err=CODE, optional detail. Raises ProtocolError for a line or shape the protocol refuses.
    """
    _, tokens = parse_line(line)
    return decode_tokens(command, tokens)


def explain(err):
    return ER_TEXT.get(err, "unknown error code")


def printable(s):
    """A byte string (or latin-1 str) for printing: non-printable bytes as \\xHH, "\\" as "\\\\"."""
    if isinstance(s, (bytes, bytearray)):
        s = bytes(s).decode("latin-1")
    out = []
    for c in s:
        o = ord(c)
        if c == "\\":
            out.append("\\\\")
        elif 0x20 <= o <= 0x7E:
            out.append(c)
        else:
            out.append("\\x%02X" % o)
    return "".join(out)


def redact(line):
    """A line sent or received (bytes, terminator optional) -> printable text that shows no password.

    A line that parses (as a reply, or as a request) is shown with the password field of ADD /
    PPWSET, and any field after it, as <hidden>. A line that doesn't parse may still be a damaged
    ADD/PPWSET (an echo, a garbled byte), so every run of 2 or more hex digits in it is shown as
    that many "?": no byte of a hex-encoded password survives, only lone digits between other
    characters. (Noise like a boot log loses its numbers and words such as "cafe" too.)
    """
    line = bytes(line).rstrip(b"\r\n")
    for request in (False, True):
        try:
            pid, tokens = parse_line(line, request=request)
        except ProtocolError:
            continue
        idx = SECRET_FIELD.get(tokens[0])
        if idx is not None and idx < len(tokens):
            tokens = tokens[:idx] + ["<hidden>"]
        if tokens[0] == "UDATA" and len(tokens) == 3:
            tokens = tokens[:2] + ["<%d bytes>" % _b64_len(tokens[2])]
        return "TS1 %s %s*%s" % (pid, " ".join(tokens), line[-4:].decode("ascii"))
    m = _UDATA_HEAD.match(line)
    if m:       # a damaged UDATA line (an echo): no secret in it, but no need for 200 bytes of base64
        return "%s<damaged, %d bytes>" % (m.group(0).decode("ascii"), len(line) - len(m.group(0)))
    return _HEXRUN.sub(lambda m: "?" * len(m.group(0)), printable(line))


_UDATA_HEAD = re.compile(rb"TS1 [0-9A-F]{4} UDATA ")


def _b64_len(field):
    """The number of bytes a base64 field decodes to (from its length and padding)."""
    return len(field) // 4 * 3 - len(field) + len(field.rstrip("="))


def parse_escaped(arg):
    """An SSID argument -> bytes: \\xHH and \\\\ escapes (as printable() writes them), else UTF-8."""
    out = bytearray()
    i = 0
    while i < len(arg):
        c = arg[i]
        if c == "\\" and arg[i + 1:i + 2] == "\\":
            out += b"\\"
            i += 2
        elif c == "\\" and re.fullmatch(r"x[0-9A-Fa-f]{2}", arg[i + 1:i + 4]):
            out.append(int(arg[i + 2:i + 4], 16))
            i += 4
        else:
            out += os.fsencode(c)
            i += 1
    return bytes(out)


# --------------------------------------------------------------------------
# Firmware images (docs/lua-link.md section 7.1)
# --------------------------------------------------------------------------

CHUNK = 156               # bytes per UDATA
SECTOR = 4096
HEAD_LEN = 352            # what the ESP32 checks before it writes anything
MIN_IMAGE = 384
DESC_OFFSET = 288
DESC_LEN = 64
APP_DESC_MAGIC = 0xABCD5432
CHIP_ESP32C3 = 0x0005
MERGED_APP_OFFSET = 0x10000   # where merged-*.bin carries the app (after the bootloader)
UPDATE_APP_OFFSET = 0x2000    # where update-*.bin carries the app (after boot_app0, the otadata)

IMAGE_TEXT = {
    "SMALL": "too small for a firmware image (%d bytes at least)" % MIN_IMAGE,
    "MAGIC": "not an ESP app image (no 0xE9 magic byte)",
    "SEGMENT": "bad segment table (count not 1-16, or the first segment is not flash data of 320+ bytes)",
    "CHIP": "not an ESP32-C3 image",
    "NOHASH": "the image carries no appended SHA-256",
    "APPDESC": "no IDF app descriptor at offset 32",
    "DESC": "no TimeSync descriptor at offset 288 (not this project's firmware, or one too old for "
            "link updates)",
    "MERGED": "this is a merged-*.bin (bootloader + partitions + app, for flashing over USB): use "
              "firmware-<env>.bin",
    "UPDATEBIN": "this is an update-*.bin (otadata + app, for flashing over USB at 0xe000): use "
                 "firmware-<env>.bin",
    "HASH": "damaged: its SHA-256 doesn't match the digest at its end",
}


class ImageError(ValueError):
    def __init__(self, code):
        ValueError.__init__(self, code)
        self.code = code

    def __str__(self):
        return IMAGE_TEXT.get(self.code, self.code)


def _u32(b, off):
    return int.from_bytes(b[off:off + 4], "little")


def check_head(head):
    """The first 352 bytes of an image -> {board, variant, version}; raises ImageError with the
    ESP32's own reason codes (MAGIC, SEGMENT, CHIP, NOHASH, APPDESC, DESC)."""
    if len(head) < HEAD_LEN:
        raise ImageError("SMALL")
    if head[0] != 0xE9:
        raise ImageError("MAGIC")
    if not 1 <= head[1] <= 16:
        raise ImageError("SEGMENT")
    if int.from_bytes(head[12:14], "little") != CHIP_ESP32C3:
        raise ImageError("CHIP")
    if head[23] != 1:
        raise ImageError("NOHASH")
    if not 0x3C000000 <= _u32(head, 24) <= 0x3C7FFFFF or _u32(head, 28) < 320:
        raise ImageError("SEGMENT")
    if _u32(head, 32) != APP_DESC_MAGIC:
        raise ImageError("APPDESC")
    return parse_descriptor(head[DESC_OFFSET:DESC_OFFSET + DESC_LEN])


def parse_descriptor(d):
    """The 64-byte TimeSync descriptor -> {board, variant, version}, or ImageError("DESC").

    "TSYNC-IMAGE 1 <board> <variant> <version>", single spaces, then NULs to the end (at least one).
    """
    nul = d.find(b"\0")
    if len(d) != DESC_LEN or nul < 0 or any(d[nul:]) or any(not 0x20 <= b <= 0x7E for b in d[:nul]):
        raise ImageError("DESC")
    parts = d[:nul].decode("ascii").split(" ")
    if (len(parts) != 5 or parts[:2] != ["TSYNC-IMAGE", "1"] or parts[2] not in BOARDS
            or parts[3] not in VARIANTS or not _valid_field(parts[4].encode("ascii"), 32)):
        raise ImageError("DESC")
    return {"board": parts[2], "variant": parts[3], "version": parts[4]}


def check_image(data):
    """A whole image file (bytes) -> {board, variant, version, size, sha256 (64 uppercase hex)}.

    Checks the head as the ESP32 will, recognises a merged-*.bin or update-*.bin, and recomputes the appended
    SHA-256 (of every byte but the last 32), so a damaged file is refused before anything is sent.
    """
    if len(data) < MIN_IMAGE:
        raise ImageError("SMALL")
    try:
        info = check_head(data[:HEAD_LEN])
    except ImageError:
        for offset, code in ((MERGED_APP_OFFSET, "MERGED"), (UPDATE_APP_OFFSET, "UPDATEBIN")):
            app = data[offset:offset + HEAD_LEN]
            if len(app) == HEAD_LEN and app[0] == 0xE9 and _u32(app, 32) == APP_DESC_MAGIC:
                raise ImageError(code)
        raise
    digest = data[-32:]
    if hashlib.sha256(data[:-32]).digest() != digest:
        raise ImageError("HASH")
    info["size"] = len(data)
    info["sha256"] = digest.hex().upper()
    return info


def chunk_count(size):
    return (size + CHUNK - 1) // CHUNK


def is_sector_chunk(k, count):
    """Section 7.3 rule 2: the ESP32 writes flash while handling chunk k (it fills a 4 KB sector,
    or it is the last one), so nothing may follow it before its reply."""
    return k == count - 1 or CHUNK * (k + 1) // SECTOR > CHUNK * k // SECTOR


def udata_field(image, k):
    return base64.b64encode(image[CHUNK * k:CHUNK * (k + 1)]).decode("ascii")


# --------------------------------------------------------------------------
# Client
# --------------------------------------------------------------------------

class LinkError(Exception):
    """No reply, or a reply that doesn't decode."""


class NoReply(LinkError):
    """No reply to any try of a request: the ESP32 is busy (docs/lua-link.md section 5: it can't answer for up
    to ~11 s while a sync attempt starts), restarting, or gone."""


class Garbled(LinkError):
    """With --rxwin: a reply's start ("TS1 ") came but never a whole reply, after every try (an overrun, a cut
    or damaged line). The ESP32 answers; its replies arrive damaged. mono.lua's GARBLED (section 6.2), not its
    "No answer" (noise alone, e.g. NMEA, is still NoReply)."""


# The longest the ESP32 goes without answering while it works normally (docs/lua-link.md section 5, "When the
# ESP32 can't answer"): a sync attempt's start (Wi-Fi on, then its blocking scan) takes up to ~11 s (measured:
# 7.1-7.6 s on the bench, 2026-12-13). No reply for this long in a row: it stopped answering.
SILENCE_S = 15.0
QUIET_TEXT = "no answer: the ESP32 can't answer while a sync attempt starts (up to ~11 s); waiting"


def call_patient(link, tokens, silence=SILENCE_S, on_quiet=None):
    """link.call(tokens), but no reply means "busy" until `silence` s have passed without one: the request goes
    out again meanwhile, with a new id. Only for commands that are safe to run twice (reads, SYNC, SCAN, UBEGIN):
    the ESP32 keeps requests sent while it was busy and answers them afterwards (late replies to the old ids are
    ignored). on_quiet(): called at the first no-reply. NoReply after `silence` s without any reply.

    With --rxwin (a monochrome radio's client, section 6.2) Link.request() itself waits out a silence of up to
    `silence` s with the SAME id (one re-send of the identical line, nothing else), so this takes no new id
    during a silence: a second id would be a second line queued behind the first, and its reply a second
    burst into a 31-byte ring (bench, 2026-12-13)."""
    start = link.clock()
    told = [False]

    def quiet():
        if on_quiet is not None and not told[0]:
            told[0] = True
            on_quiet()
    paced = bool(getattr(link, "rxwin", None))
    if paced:
        link.on_quiet, link.silence = quiet, silence
    try:
        while True:
            try:
                return link.call(tokens)
            except NoReply:
                if link.clock() - start >= silence:
                    raise NoReply("no reply to %s for %d s: the ESP32 stopped answering (check its power and "
                                  "the wiring)" % (tokens[0], silence))
                quiet()
    finally:
        if paced:
            link.on_quiet, link.silence = None, SILENCE_S


class ErReply(Exception):
    def __init__(self, err, detail=None):
        Exception.__init__(self, err)
        self.err = err
        self.detail = detail

    def __str__(self):
        s = "ER " + self.err + (" " + self.detail if self.detail else "")
        return "%s: %s" % (s, explain(self.err))


class Link:
    """One request in flight at a time over a pyserial-like port (read/write/in_waiting/
    reset_input_buffer; read() returns within a short port timeout).

    rxwin (16..200): reply pacing like a monochrome radio (section 3.1): RXWIN first, then
    each reply longer than rxwin bytes is read piece by piece ("+<offset>" lines), each piece
    asked for once. Timeouts as mono.lua handles them (section 6.2): bytes came but no whole
    reply (noise, a cut line, a restart that forgot the window), or a "+" piece still missing
    LOST_S after its last bytes: RXWIN again, then the same line (3 tries; Garbled after the
    last); NOTHING came (the ESP32 is busy: a sync attempt's scan): the same line (same id) once
    more, which is not one of the 3 tries, no RXWIN, no second "+", and wait until `silence` s
    without any reply (NoReply then); IDLE_S without a request:
    RXWIN again first (auto mode resets the window after 90 s). So a silence leaves at most
    the request and one identical copy queued, which the firmware answers once.
    rxwin 0: whole replies, and RXWIN 0 before the first request, so a window an earlier client
    left behind can't cut the replies (bench, 2026-12-13); again before a re-send whose timeout ended in
    a reply's first piece without its LF (a window still set). Sent once otherwise: a restart sets
    0 by itself. Its ER UNKNOWN (a firmware without pacing), ER PORTAL or no reply are fine.
    None: never send RXWIN (library use)."""

    PIECE_GAP = 0.05      # s without a byte in a partial line: ask for the next piece
    WHOLE_MAX = 30        # bytes: a reply this short (TIME's, RXWIN's, OK STARTED...) is never paced
    LOST_S = 12.0         # rxwin: a piece still missing this long after the reply's last bytes won't come
    IDLE_S = 80.0         # rxwin: no request for this long: RXWIN again first (section 3.1 step 1)
    SETTLE_S = 0.2        # a lone LF (the pin switch's, section 1.1: the reply 100 ms behind it) holds a timeout off

    # Re-sends of the same line (docs/lua-link.md section 3).
    TRIES = 3                        # sends that got no reply, ER CRC or ER FORMAT
    AT_ONCE = ("CRC", "FORMAT")      # the line was damaged: re-send at once (a try)
    BACKOFF = {"RATE": 1.0, "WAIT": 0.5}  # nothing executed: re-send after this (not a try)
    MAX_BACKOFFS = 5
    # The ER code that, to a re-send of this command, means the first send worked (sections 4, 7.2).
    RESENT_OK = {"PORTAL": "PORTAL", "UAPPLY": "NOSESS"}

    def __init__(self, port, timeout=1.0, verbose=False, log=None, clock=time.monotonic,
                 sleep=time.sleep, start_id=None, rxwin=None):
        self.port = port
        self.rxwin = rxwin
        self.window_set = False       # RXWIN answered since the last timeout
        self.in_window = False        # sending RXWIN itself
        self.rx_since_send = 0        # bytes received since the last line written
        self.text_since_send = 0      # of those, bytes other than CR and LF ("bytes came" at a timeout)
        self.lf_at = None             # when a lone LF came since the last line written (the pin switch)
        self.settled = False          # a timeout since the last line written already waited for that LF
        self.rx_cr = False            # the last bytes read ended with CR (its LF is a line end, no switch)
        self.pacing_errors = 0
        self.resent = False           # see request()
        self.timeout = timeout
        self.verbose = verbose
        self.log = log or (lambda s: print(s, file=sys.stderr))
        self.clock = clock
        self.sleep = sleep
        self.next_id = start_id if start_id is not None else random.randint(1, 0xFFFF)
        self.buf = b""
        self.drained = False
        self.silence = SILENCE_S      # rxwin: no reply at all for this long: NoReply
        self.on_quiet = None          # rxwin: called at a request's first timeout without any byte
        self.asked_off = None         # rxwin: the offset the last "+" asked for (each piece once)
        self.reply_rx_at = None       # rxwin: when bytes of a reply ("TS...") last arrived
        self.ts_seen = False          # rxwin: a reply's start came during this request (Garbled, not NoReply)
        self.last_request_at = None   # rxwin: when the last request was made (IDLE_S)

    def _take_id(self):
        rid = self.next_id
        self.next_id = 1 if rid >= 0xFFFF else rid + 1
        return rid

    def drain(self):
        reset = getattr(self.port, "reset_input_buffer", None)
        if reset:
            reset()
        while getattr(self.port, "in_waiting", 0):
            self.port.read(self.port.in_waiting)
        self.buf = b""
        self.rx_cr = False
        self.drained = True

    def _write(self, data):
        self.port.write(data)
        self.rx_since_send = self.text_since_send = 0
        self.lf_at, self.settled = None, False

    def _send_line(self, line, shown):
        if self.verbose:
            self.log("> " + shown)
        self._write(line)
        self.asked_off = None

    def read_line(self, deadline, pace=False):
        """The next non-empty line (bytes, no terminator) before `deadline`, or None.

        pace: with rxwin set, a partial line that stops growing is a paced reply: ask for the
        rest with "+<bytes so far>" (once per piece: a second "+" would be answered too), and
        give each piece the full timeout again."""
        last_rx = self.clock()
        while True:
            m = re.search(rb"[\r\n]", self.buf)
            while m:
                raw, self.buf = self.buf[:m.start()], self.buf[m.end():]
                if raw and not raw.startswith(b"TS"):
                    # Noise, e.g. auto mode's NMEA read at 115200 before the pin switched
                    # (section 1.1): not a reply, so not a pacing error.
                    self.rx_since_send = max(0, self.rx_since_send - len(raw) - 1)
                if raw:
                    if pace and raw.startswith(b"TS"):
                        self._check_window()
                    return raw
                m = re.search(rb"[\r\n]", self.buf)
            if len(self.buf) > 1024:      # endless noise without a terminator
                self.buf = self.buf[-256:]
            now = self.clock()
            if now >= deadline:
                return None
            data = self.port.read(max(1, getattr(self.port, "in_waiting", 0) or 0))
            if data:
                self.buf += data
                self.rx_since_send += len(data)
                text = len(data) - data.count(b"\r") - data.count(b"\n")
                self.text_since_send += text
                if text == 0 and b"\r" not in data and not self.rx_cr:
                    self.lf_at = self.clock()   # a lone LF: the pin switch, its reply 100 ms behind it
                self.rx_cr = data.endswith(b"\r")
                if b"TS1 " in self.buf:
                    self.ts_seen = True     # a reply's start (whole or not): the ESP32 answers
                last_rx = self.clock()
                if pace and self.rxwin and re.split(rb"[\r\n]", self.buf)[-1].startswith(b"TS"):
                    # A piece of a reply: the next one gets the full timeout again. Noise (a
                    # wrong pin, NMEA read at 115200) doesn't keep the timeout from firing.
                    deadline = max(deadline, last_rx + self.timeout)
                    self.reply_rx_at = last_rx
            elif (pace and self.rxwin and self.buf.startswith(b"TS") and now - last_rx >= self.PIECE_GAP
                  and self.asked_off != len(self.buf)):
                # Only a reply's start is asked for more, never noise without an LF.
                self._check_window()
                ask = b"+%d\n" % len(self.buf)
                if self.verbose:
                    self.log("> " + ask.decode().rstrip("\n"))
                self._write(ask)
                self.asked_off = len(self.buf)

    def _check_window(self):
        """With rxwin: warn if more bytes came after the last line sent than a monochrome
        radio's ring holds (any reply of <= 30 bytes comes whole; a switch of the
        ESP32's pin to the link puts up to two LFs before a reply)."""
        if self.rxwin and self.rx_since_send > max(self.rxwin, self.WHOLE_MAX) + 2:
            self.pacing_errors += 1
            self.log("pacing: %d bytes arrived after one line sent (window %d): a monochrome "
                     "radio would have lost some" % (self.rx_since_send, self.rxwin))
            self.rx_since_send = 0

    def request(self, tokens, tries_max=None):
        """Send [CMD, field...]; return the reply tokens [OK|ER, field...].

        Sets self.resent: an earlier send of the line got no reply, ER CRC or ER FORMAT (a
        re-send in the sense of section 3). Re-sends that only follow ER RATE/WAIT don't count:
        those weren't executed. tries_max: tries (sends that got no reply, ER CRC or ER FORMAT)
        before giving up (default 3): LinkError after no reply, else the last ER reply.
        """
        if not self.drained:
            self.drain()
        if self.rxwin:
            return self._request_paced(tokens, tries_max)
        self._ensure_window()
        rid = "%04X" % self._take_id()
        line = encode_line(rid, tokens, request=True)
        shown = redact(line)
        tries = backoffs = 0
        self.resent = False
        while True:
            if self.verbose:
                self.log("> " + shown)
            self._write(line)
            tries += 1
            reply = self._await(rid)
            more = tries < (tries_max or self.TRIES)
            if reply is None:
                # Window 0 is a restart's own state, so it goes again only when the timeout looks like a
                # window someone else left: a reply's start without its LF (a paced first piece).
                if self.rxwin == 0 and self.buf.startswith(b"TS"):
                    self.window_set = False
                self.buf = b""              # a partial line (a paced reply's pieces) is stale now
                if more:
                    self.resent = True
                    self._ensure_window()
                    continue
                raise NoReply("no reply to %s after %d tries (the ESP32 can't answer for up to ~11 s while a "
                              "sync attempt starts, e.g. after power-up or SYNC: try again)" % (tokens[0], tries))
            code = reply[1] if reply[0] == "ER" and len(reply) > 1 else None
            if code in self.AT_ONCE and more:
                self.resent = True
                continue
            if code in self.BACKOFF and backoffs < self.MAX_BACKOFFS:
                backoffs += 1
                tries -= 1                  # answered, not executed: not a try
                self.sleep(self.BACKOFF[code])
                continue
            return reply

    def _request_paced(self, tokens, tries_max=None):
        """request() with --rxwin: the timeouts of a monochrome radio's tool (mono.lua, section 6.2; see the
        class docstring). NoReply after `self.silence` s without any reply; Garbled after the tries when bytes
        kept coming without a reply. The one copy sent into a silence is not a try (section 6.2, bench, 2026-12-13:
        when it was, since d292c78, one damaged reception after it left a single try, and a second one ended
        in "no answer")."""
        now = self.clock()
        if self.last_request_at is not None and now - self.last_request_at >= self.IDLE_S:
            self.window_set = False     # the pin may have gone back to NMEA, the window with it
        self.last_request_at = now
        if not self.in_window:
            # A reply's start counts from the request's own RXWIN on (mono.lua's cur.ts, set by any "TS1 " the
            # request hears, RXWIN's replies included); the RXWIN request() made by _ensure_window() inside this
            # one keeps it, as mono.lua's RXWIN steps share the request's state.
            self.ts_seen = False
        self._ensure_window()
        rid = "%04X" % self._take_id()
        line = encode_line(rid, tokens, request=True)
        shown = redact(line)
        tries_max = tries_max or self.TRIES
        backoffs = 0
        once = False                    # the one re-send during a silence
        told = False
        self.resent = False
        heard = self.clock()            # a silence counts from the request, or the last reply bytes
        self.reply_rx_at = None
        self._send_line(line, shown)
        tries = 1
        while True:
            r = self.next_reply(self.clock() + self.timeout, (rid,))
            until = r is None and self._settle()
            if until:
                r = self.next_reply(until, (rid,))
            if r is not None:
                reply = r[1]
                code = reply[1] if reply[0] == "ER" and len(reply) > 1 else None
                if code in self.AT_ONCE and tries < tries_max:
                    tries += 1
                    self.resent = True
                    self._send_line(line, shown)
                    continue
                if code in self.BACKOFF and backoffs < self.MAX_BACKOFFS:
                    backoffs += 1
                    self.sleep(self.BACKOFF[code])
                    self._send_line(line, shown)
                    continue
                return reply
            now = self.clock()
            if self.reply_rx_at is not None:
                heard = max(heard, self.reply_rx_at)
            partial = self.buf.startswith(b"TS")
            got = self.text_since_send > 0     # a lone LF is no reply's bytes (the pin switch, section 1.1)
            lost = partial and now - heard >= self.LOST_S
            if (got or lost) and tries < tries_max:
                # Noise, a damaged or cut reply (a restart forgets the window), or a piece that won't
                # come: RXWIN again, then the same line.
                tries += 1
                self.resent = True
                self.window_set = False
                self.buf = b""
                self._ensure_window()
                self._send_line(line, shown)
                continue
            if not got and now - heard < self.silence:
                # Silent: the ESP32 is busy (a sync attempt's scan, section 5). It keeps a half-sent reply
                # and answers what queued afterwards: one identical copy (never SYNC, nor while a piece
                # is pending), no RXWIN, no second "+". The copy isn't one of the tries, as in mono.lua.
                if self.on_quiet is not None and not told:
                    told = True
                    self.on_quiet()
                if not (once or partial or tokens[0] == "SYNC"):
                    once = True
                    self.resent = True
                    self._send_line(line, shown)
                continue
            self.buf = b""
            if self.ts_seen and (got or partial):
                raise Garbled("garbled replies to %s (%d tries): bytes came, never a whole reply (an overrun, noise "
                              "or a cut line); try again, and if it stays, check the wiring" % (tokens[0], tries))
            raise NoReply("no reply to %s (%d tries, %.0f s without any reply; the ESP32 can't answer for up "
                          "to ~11 s while a sync attempt starts)" % (tokens[0], tries, now - heard))

    def _ensure_window(self):
        """RXWIN <rxwin> before the first request (section 3.1), unless rxwin is None; again when
        window_set was cleared: with rxwin W after bytes without a reply, a lost piece, or IDLE_S
        without a request; with rxwin 0 after a cut reply."""
        if self.rxwin is None or self.window_set or self.in_window:
            return
        self.in_window = True
        resent = self.resent            # RXWIN's own request() resets it: the caller's re-send
        d = None                        # state must survive (PORTAL/UAPPLY take a re-sent ER as OK)
        try:
            # With a window W, RXWIN is the request until it is answered (mono.lua): 3 tries against noise.
            d = self.call(["RXWIN", str(self.rxwin)], tries_max=None if self.rxwin else 1)
        except ErReply as e:
            if e.err == "UNKNOWN":
                if self.rxwin:
                    raise LinkError("this firmware predates RXWIN (no pacing): update it, or drop --rxwin")
                self.window_set = True  # no pacing at all there: whole replies anyway
            # Any other ER (PORTAL, CRC, RATE...): no window yet. The request itself goes out and
            # gets its own answer (during the portal: ER PORTAL, which a re-sent PORTAL takes as OK).
        except LinkError:
            # With a window W nothing else goes out until RXWIN is answered (mono.lua does the same: a
            # request queued behind an unanswered RXWIN would be a second reply in one burst).
            if self.rxwin:
                raise
            # No reply. RXWIN 0 counts as sent: an
            # ESP32 that was busy (a scan) still reads it from its RX buffer, and one that restarted
            # is at 0 anyway; so a silent ESP32 costs one extra second, not one per request.
            if self.rxwin == 0:
                self.window_set = True
        finally:
            self.in_window = False
            self.resent = resent
        if d is not None:
            if d.get("w") != str(self.rxwin):
                raise LinkError("RXWIN %d answered with window %s" % (self.rxwin, d.get("w")))
            self.window_set = True

    def _settle(self):
        """At a timeout: if a lone LF (the ESP32's pin switch, section 1.1) came less than SETTLE_S ago,
        the time to wait for its reply (once per line sent); else None. A re-send during the switch's
        100 ms wait would get a reply of its own (bench, 2026-12-14: mono.lua, two in one burst)."""
        if self.settled or self.lf_at is None or self.clock() - self.lf_at >= self.SETTLE_S:
            return None
        self.settled = True
        return self.lf_at + self.SETTLE_S

    def _await(self, rid):
        r = self.next_reply(self.clock() + self.timeout, (rid,))
        until = r is None and self._settle()
        if until:
            r = self.next_reply(until, (rid,))
        return r and r[1]

    def next_reply(self, deadline, ids):
        """The next reply (id, tokens) whose id is in `ids`, before `deadline`; else None."""
        while True:
            raw = self.read_line(deadline, pace=True)
            if raw is None:
                return None
            if self.verbose:
                self.log("< " + redact(raw))
            try:
                pid, tokens = parse_line(raw)
            except ProtocolError:
                continue                    # noise
            if pid in ids and tokens[0] in ("OK", "ER"):
                return pid, tokens
            # a stale reply, or our own request echoed back: ignore

    def send(self, tokens):
        """Write one request without waiting for its reply (the UDATA pipeline, after HELLO);
        -> its id."""
        rid = "%04X" % self._take_id()
        line = encode_line(rid, tokens, request=True)
        if self.verbose:
            self.log("> " + redact(line))
        self._write(line)
        return rid

    def call(self, tokens, tries_max=None):
        """request() + decode; raises ErReply for ER, LinkError for a malformed reply."""
        reply = self.request(tokens, tries_max)
        try:
            d = decode_tokens(tokens[0], reply)
        except ProtocolError as e:
            raise LinkError("malformed reply to %s: %s (%s)" % (tokens[0], " ".join(reply), e))
        if d["ok"] == "0":
            if self.resent and self.RESENT_OK.get(tokens[0]) == d["err"]:
                # The first send worked and its OK got lost: PORTAL OPEN opened the portal (every
                # request now gets ER PORTAL), UAPPLY restarted the ESP32 (no session now).
                return {"ok": "1", "already": "1"}
            raise ErReply(d["err"], d.get("detail"))
        return d


# --------------------------------------------------------------------------
# Subcommands
# --------------------------------------------------------------------------

def iso(ts):
    return dt.datetime.fromtimestamp(ts, dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def read_list(link):
    entries = []
    try:
        first = link.call(["NET", "0"])
    except ErReply as e:
        if e.err == "RANGE":
            return entries
        raise
    entries.append(first)
    for i in range(1, int(first["n"])):
        entries.append(link.call(["NET", str(i)]))
    return entries


def find_portal_slot(link, ssid):
    """The portal slot of SSID (bytes), or raise UsageError-like LinkError."""
    want = ssid.decode("latin-1")
    secrets = False
    for e in read_list(link):
        if e["ssid"] == want:
            if e["src"] == "P":
                return e["slot"]
            secrets = True
    if secrets:
        raise LinkError("%s is a secrets.h network: read-only here" % printable(ssid))
    raise LinkError("%s is not in the portal list" % printable(ssid))


def cmd_hello(link, a, out):
    d = link.call(["HELLO"])
    out("protocol %s, firmware %s, board %s, %s portal slots" % (d["proto"], d["fw"], d["board"],
                                                                d["maxnets"]))


STATE_TEXT = {"IDLE": "a sync attempt is due", "CONNECT": "scanning/joining Wi-Fi",
              "NTP": "waiting for NTP", "DONE": "synced, done", "GAVEUP": "gave up",
              "NONETS": "no network known"}
PPW_TEXT = {"COMPILED": "compiled in", "SET": "set",
            "OPEN": "none: the next portal is an OPEN first setup",
            "LOCKED": "unreadable: the portal refuses to open"}


WRAPPED = "invalid (negative: the ESP32's 32-bit clock wrapped after 2038-01-19)"


def cmd_status(link, a, out):
    d = link.call(["STATUS"])
    utc, last = int(d["utc"]), int(d["last"])
    out("synced:      %s" % ("yes" if d["synced"] == "1" else "no"))
    out("UTC time:    %s" % _utc_text(utc))
    if last < 0:
        out("last sync:   " + WRAPPED)
    elif last:
        ago = " (%d s ago)" % (utc - last) if utc >= last else ""
        out("last sync:   %s%s" % (iso(last), ago))
    else:
        out("last sync:   never")
    out("state:       %s (%s)" % (d["state"], STATE_TEXT[d["state"]]))
    out("Wi-Fi:       %s" % d["wifi"])
    out("portal pw:   %s (%s)" % (d["ppw"], PPW_TEXT[d["ppw"]]))
    if d["src"] == "-":
        out("network:     none")
    else:
        out("network:     %s %s at %s dBm" % ("secrets.h" if d["src"] == "S" else "portal",
                                              printable(d["ssid"]), d["rssi"]))
    out("NTP server:  %s" % ("none" if d["ntp"] == "-" else d["ntp"]))
    out("flash write: %s ms (longest since power-up)" % d["flash"])
    out("pending:     %s" % ("yes (changes wait for the running sync attempt)" if d["pend"] == "1"
                             else "no"))


def cmd_time(link, a, out):
    d = link.call(["TIME"])
    now = a.wallclock()              # right after the reply: the ESP32 read its clock just before
    utc, age = int(d["utc"]), int(d["age"])
    if utc == 0:
        # age with utc 0 (section 4): 0 = a sync window is open or a late retry is scheduled, 1 = the ESP32
        # gave up and nothing is due
        if age == 1:
            out("ESP32 UTC:   none: no NTP sync since power-up, and the ESP32 gave up trying (until a power-up, "
                "SYNC, or a change to the network list; `diag` says why, `retry-set on` makes it try again by "
                "itself). A radio must leave its clock alone")
        else:
            out("ESP32 UTC:   none yet: not synced since power-up; the ESP32 is still trying (a sync attempt "
                "runs or is due, or a late retry comes later: `retry`; firmware before 0.2.0 always says this). "
                "A radio must leave its clock alone")
        return 1
    out("ESP32 UTC:   %s (%d)" % (iso(utc), utc))
    out("last sync:   %s" % ("less than 1 h ago" if age == 0 else
                             "9 h or more ago" if age == 9 else "%d h ago" % age))
    out("this computer minus ESP32: %+.1f s (the ESP32 rounds to the second: +-0.5 s)" % (now - utc))
    return 0


SCAN_WAIT_S = 15.0        # SCANR says RUN: the firmware ends a scan after 12 s (kLinkScanMaxMs), plus margin


def cmd_list(link, a, out):
    entries = read_list(link)
    if not entries:
        out("no networks")
        return
    out(" #  src slot open used  SSID")
    for e in entries:
        out("%2s  %-3s %4s %4s %4s  %s" % (e["i"], e["src"], e["slot"], "yes" if e["open"] == "1" else "no",
                                         "yes" if e["used"] == "1" else "no", printable(e["ssid"])))
    out("src: S = secrets.h (read-only), P = portal list; used no = a duplicate above it")


def cmd_scan(link, a, out):
    # SCAN's own reply waits for Wi-Fi to start (up to ~1 s), and a sync attempt that is starting keeps the ESP32
    # silent (then SCAN gets ER BUSY): both are no answer for a while, not an error. A repeated SCAN answers OK RUN.
    quiet = lambda: out(QUIET_TEXT)
    call_patient(link, ["SCAN"], on_quiet=quiet)
    end = link.clock() + SCAN_WAIT_S
    while True:
        d = call_patient(link, ["SCANR", "0"], on_quiet=quiet)
        if d.get("run") != "1":
            break
        if link.clock() >= end:
            raise LinkError("the scan still runs after %d s" % SCAN_WAIT_S)
        link.sleep(0.3)
    n = int(d["n"])
    if n == 0:
        out("no networks heard")
        return
    out(" #  rssi open  SSID")
    for i in range(n):
        e = d if i == 0 else link.call(["SCANR", str(i)])
        if "ssid" not in e:
            raise LinkError("the scan result changed while reading it")
        out("%2d  %4s %4s  %s" % (i, e["rssi"], "yes" if e["open"] == "1" else "no", printable(e["ssid"])))


class UsageError(Exception):
    pass


def _read_password(a, prompt):
    if getattr(a, "password_stdin", False):
        pw = sys.stdin.readline()
        if pw.endswith("\n"):
            pw = pw[:-1]
        if pw.endswith("\r"):
            pw = pw[:-1]
        return pw.encode("utf-8")
    p1 = getpass.getpass(prompt + ": ")
    p2 = getpass.getpass(prompt + " (again): ")
    if p1 != p2:
        raise UsageError("the two passwords differ")
    return p1.encode("utf-8")


def _check_ssid(ssid):
    if not 1 <= len(ssid) <= 31:
        raise UsageError("an SSID is 1-31 bytes")


def cmd_add(link, a, out):
    ssid = parse_escaped(a.ssid)
    _check_ssid(ssid)
    if a.open:
        pw = b""
    else:
        pw = _read_password(a, "Wi-Fi password for %s" % printable(ssid))
        if not pw:
            raise UsageError("empty password: use --open for an open network")
        if not (8 <= len(pw) <= 63 or (len(pw) == 64 and re.fullmatch(rb"[0-9A-Fa-f]{64}", pw))):
            raise UsageError("a Wi-Fi password is 8-63 characters or 64 hex digits")
    d = link.call(["ADD", encode_text(ssid), encode_text(pw)])
    out("%s slot %s" % (d["result"], d["slot"]))


def _slot_cmd(word):
    def run(link, a, out):
        ssid = parse_escaped(a.ssid)
        _check_ssid(ssid)
        slot = find_portal_slot(link, ssid)
        d = link.call([word, slot, encode_text(ssid)])
        if word == "FORGET":
            out("forgot %s (was slot %s)" % (printable(ssid), slot))
        else:
            out("%s: slot %s -> %s" % (printable(ssid), slot, d["slot"]))
    return run


def cmd_sync(link, a, out):
    quiet = lambda: out(QUIET_TEXT)
    d = call_patient(link, ["SYNC"], on_quiet=quiet)   # a sync attempt may be starting already
    out(d["result"])
    if not a.wait:
        return 0
    start = link.clock()
    seen_running = d["result"] == "RUNNING"
    last_state = None
    while True:
        # Right after SYNC the attempt starts (Wi-Fi on + its blocking scan): the ESP32 is silent for ~7-8 s
        # (measured), up to ~11 s; a second attempt 30 s later does the same.
        s = call_patient(link, ["STATUS"], on_quiet=quiet)
        if s["state"] != last_state:
            out("%5.1f s  %s (%s)" % (link.clock() - start, s["state"], STATE_TEXT[s["state"]]))
            last_state = s["state"]
        final = s["state"] in ("DONE", "GAVEUP", "NONETS")
        if final and (seen_running or link.clock() - start > 3.0):
            if s["state"] == "DONE" and s["utc"] != "0":
                out("UTC time: %s" % _utc_text(int(s["utc"])))
            return 0 if s["state"] == "DONE" else 1
        if not final:
            seen_running = True
        if link.clock() - start > 200.0:
            out("still not finished after 200 s")
            return 1
        link.sleep(1.0)


# ---- DIAG: what the sync schedule is doing, and `test`, the bench twin of the radio's Test screen

RES_TEXT = {"-": "none yet", "RUN": "running", "OK": "synced", "FAIL": "failed"}
RETRY_S = 30              # TSYNC_RETRY_INTERVAL_S: the pause between two attempts of a window (a late retry
                          # is a window of its own, with one attempt)
TEST_LIMIT_S = 190.0      # the whole test: a window lasts at most 150 s (TSYNC_WIFI_WINDOW_S), plus margin
TEST_SILENCE_S = SILENCE_S  # no reply for this long in a row: the ESP32 stopped answering
TEST_POLL_S = 1.0
NO_DIAG = "this firmware predates DIAG: update it"

SYNC_REFUSED = {
    "NONETS": "no network is saved: add one first (add, or the Wi-Fi setup portal)",
    "BUSY": "a Wi-Fi scan is running: try again in a few seconds",
    "PORTAL": "the Wi-Fi setup portal is open: finish it (the ESP32 restarts afterwards), then test again",
}


def _quoted(ssid):
    return '"%s"' % printable(ssid)


def fail_reason(d):
    """A decoded DIAG -> (reason, advice) for its newest window's latest failed attempt, or None."""
    fail, why, code = d["fail"], d["why"], int(d["code"])
    ap = _quoted(d["ssid"]) if d["ssid"] else "the access point"
    if fail == "-":
        return None
    if fail == "RADIO":
        r = ("Wi-Fi couldn't start, or its transmit-power cap couldn't be confirmed (nothing was sent)",
             "power-cycle the ESP32; if it repeats, report it")
    elif fail == "NONE":
        r = ("none of the saved networks was heard",
             "check the range; a hidden SSID is never joined; the ESP32 hears 2.4 GHz networks only")
    elif fail == "NTP":
        r = ("joined %s, but no NTP server answered" % ap,
             "that network may have no internet, or it blocks NTP (UDP port 123)")
    elif fail == "WINDOW":
        r = ("the sync window's time ran out", "try again; if it repeats, the network is too slow or too weak")
    elif why == "PASS" and code in (15, 204):
        # the handshake timed out: a weak signal does that too (DIAG's why is PASS for old clients)
        r = ("%s didn't finish the login in time (weak signal, or a wrong password)" % ap,
             "move closer to the access point; if it repeats, add it again with the right password")
    elif why == "PASS":
        r = ("%s refused the login: wrong password?" % ap, "add it again with the right password")
    elif why == "NOAP":
        r = ("the access point %s disappeared during the join" % ap, "out of range, or switched off?")
    elif why == "TIMEOUT":
        r = ("%s gave no answer in time (weak signal?)" % ap, "move closer, or check the access point")
    else:
        return ("joining %s failed (driver reason %d)" % (ap, code),
                "check the access point's settings (WPA2 or WPA2/WPA3 mixed mode, no MAC filter)")
    if code:
        r = (r[0] + " (driver reason %d)" % code, r[1])
    return r


def diag_lines(d):
    """A decoded DIAG -> the lines `diag` prints."""
    win, res = int(d["win"]), d["res"]
    if win == 0:
        lines = ["no sync window since power-up yet"]
    else:
        lines = ["window %d: %s, attempt %s of %s" % (win, RES_TEXT[res], d["att"], d["max"])]
    if d["cand"] != "0":
        verb = {"RUN": "joining", "OK": "synced via"}.get(res, "last tried")
        lines.append("%s %s (#%s in the try order, %s dBm, candidate %s of %s heard)"
                     % (verb, _quoted(d["ssid"]), d["prio"], d["rssi"], d["cand"], d["ncand"]))
    elif res == "RUN":
        lines.append("no network picked yet (the attempt is due, or its scan runs)")
    r = fail_reason(d)
    lines.append("last failure: none" if r is None else "last failure: %s; %s" % r)
    return lines


def cmd_diag(link, a, out):
    try:
        d = link.call(["DIAG"])
    except ErReply as e:
        if e.err != "UNKNOWN":
            raise
        out(NO_DIAG)
        return 1
    for line in diag_lines(d):
        out(line)
    return 0


class _Tester:
    """`test`: SYNC, then follow the new window with DIAG + STATUS until it ends (see cmd_test)."""

    def __init__(self, link, a, out):
        self.link, self.a, self.out = link, a, out
        self.shown = set()        # phases printed
        self.failed = set()       # attempts whose failure was printed
        self.win = None           # the window followed
        self.quiet = False        # in a stretch without replies
        self.last_state = None    # STATUS-only mode

    def say(self, text):
        self.out("%5.1f s  %s" % (self.link.clock() - self.start, text))

    def once(self, key, text):
        if key not in self.shown:
            self.shown.add(key)
            self.say(text)

    def run(self):
        link, out = self.link, self.out
        # Right after power-up (or a SYNC from elsewhere) a sync attempt may be starting: wait it out.
        quiet = lambda: out(QUIET_TEXT)
        hello = call_patient(link, ["HELLO"], on_quiet=quiet)
        out("ESP32: firmware %s, board %s" % (hello["fw"], hello["board"]))
        try:
            base = call_patient(link, ["DIAG"], on_quiet=quiet)
        except ErReply as e:
            if e.err != "UNKNOWN":
                raise
            base = None
            out("%s; until then this test follows STATUS only (no attempt details, no failure reasons)"
                % NO_DIAG)
            self.last0 = int(call_patient(link, ["STATUS"], on_quiet=quiet)["last"])
        try:
            r = call_patient(link, ["SYNC"], on_quiet=quiet)
        except ErReply as e:
            if e.err not in SYNC_REFUSED:
                raise
            out("can't start a sync: " + SYNC_REFUSED[e.err])
            return 1
        running = r["result"] == "RUNNING"
        self.start = self.heard = link.clock()
        if base is not None:
            # SYNC opened a new window: follow the first one above the baseline. RUNNING: an attempt
            # already ran, in the newest window (the baseline's, unless one opened since).
            self.w_min = int(base["win"]) + (0 if running else 1)
        self.seen_running = running
        self.say("a sync attempt was already running: following it" if running else "sync started")
        while True:
            if link.clock() - self.start > TEST_LIMIT_S:
                self.say("no result after %d s (a sync window lasts at most 150 s): run diag or status"
                         % TEST_LIMIT_S)
                return 1
            snap = self.poll(base is not None)
            if snap is None:
                if link.clock() - self.heard >= TEST_SILENCE_S:
                    self.say("the ESP32 stopped answering (no reply for %d s): check its power and the "
                             "wiring" % TEST_SILENCE_S)
                    return 2
                continue
            rc = self.step_diag(*snap) if base is not None else self.step_status(snap[1])
            if rc is not None:
                return rc
            link.sleep(TEST_POLL_S)

    def poll(self, diag):
        """DIAG, STATUS, DIAG -> (diag, status), or None: no reply, or DIAG changed meanwhile (so STATUS
        may belong to either side of the change: read again). Without DIAG: (None, status)."""
        try:
            d1 = self.call(["DIAG"]) if diag else None
            s = self.call(["STATUS"])
            d2 = self.call(["DIAG"]) if diag else None
        except LinkError:
            if not self.quiet:
                self.quiet = True
                self.say("no answer: the ESP32 can't answer while a sync attempt starts (up to ~11 s); "
                         "retrying")
            return None
        self.quiet = False
        return (d1, s) if d1 == d2 else None

    def call(self, tokens):
        d = self.link.call(tokens)
        self.heard = self.link.clock()
        return d

    def step_diag(self, d, s):
        win = int(d["win"])
        if win < self.w_min:
            return None                     # an older window: not ours
        if self.win is not None and win != self.win:
            self.say("window %d ended while the ESP32 didn't answer; window %d opened since: following it"
                     % (self.win, win))
            self.failed.clear()
            self.shown.clear()
        self.win = win
        res, att, mx = d["res"], int(d["att"]), int(d["max"])
        if res == "OK":
            return self.synced(d["ssid"] or s["ssid"], s)
        if res == "FAIL":
            r = fail_reason(d)
            self.say("failed: the window ended without a sync" if r is None
                     else "failed: %s. %s" % (r[0], r[1][:1].upper() + r[1][1:]))
            return 1
        if res != "RUN":
            return None
        state = s["state"]
        busy = state in ("CONNECT", "NTP")
        if d["fail"] != "-":
            k = att - 1 if busy else att    # the attempt that failed: the running one's predecessor
            if 1 <= k < mx and k not in self.failed:
                self.failed.add(k)
                self.say("attempt %d failed: %s (next attempt in ~%d s)" % (k, fail_reason(d)[0], RETRY_S))
        if state == "CONNECT" and d["cand"] != "0":
            self.once(("join", att, d["cand"]),
                      "attempt %d of %d: joining %s (#%s in the try order, %s dBm, candidate %s of %s heard)"
                      % (att, mx, _quoted(d["ssid"]), d["prio"], d["rssi"], d["cand"], d["ncand"]))
        elif state == "CONNECT":
            self.once(("scan", att), "attempt %d of %d: scanning" % (att, mx))
        elif state == "NTP":
            self.once(("ntp", att), "attempt %d of %d: joined %s, waiting for NTP" % (att, mx, _quoted(d["ssid"])))
        elif att == 0:
            self.once(("due",), "window %d open: the first attempt is due" % win)
        return None

    def step_status(self, s):
        """STATUS-only progress (a firmware without DIAG): no window counter, so the result counts once
        an attempt was seen running, or once the last-sync time moved."""
        state = s["state"]
        if state != self.last_state:
            self.last_state = state
            self.say("%s (%s)" % (state, STATE_TEXT[state]))
        if state in ("IDLE", "CONNECT", "NTP"):
            self.seen_running = True
            return None
        if state == "DONE" and (self.seen_running or int(s["last"]) > self.last0):
            return self.synced(s["ssid"], s)
        if state in ("GAVEUP", "NONETS") and self.seen_running:
            self.say("failed: %s (this firmware can't say why: update it for the reason)" % STATE_TEXT[state])
            return 1
        return None

    def synced(self, ssid, s):
        ntp = s["ntp"] if s["ntp"] not in ("-", "?") else "unknown"
        self.say("synced via %s (NTP server %s)" % (_quoted(ssid), ntp))
        if not getattr(self.a, "compare_clock", False):
            self.out("ESP32 UTC: %s" % _utc_text(int(s["utc"])))
            return 0
        wall = self.a.wallclock
        try:
            t0 = wall()
            s = self.link.call(["STATUS"])
            t1 = wall()
        except (LinkError, ErReply) as e:
            self.out("can't compare the clocks: %s" % e)
            return 0
        utc = int(s["utc"])
        self.out("ESP32 UTC: %s" % _utc_text(utc))
        if utc <= 0:
            return 0
        # The ESP32 sends whole seconds (truncated): its time was utc + 0.5 s on average, read halfway
        # through the exchange.
        diff = (t0 + t1) / 2.0 - (utc + 0.5)
        self.out("this computer minus the ESP32: %+.1f s (only good to +-1-2 s: the ESP32 reports whole seconds, "
                 "the reply took %.2f s, and this computer's clock is only as right as its own time sync)"
                 % (diff, t1 - t0))
        return 0


def _utc_text(utc):
    return WRAPPED if utc < 0 else iso(utc) if utc else "unknown (not synced)"


def cmd_test(link, a, out):
    """The bench twin of the radio tool's Test screen: start a sync window and narrate it.

    HELLO, DIAG (the baseline window), SYNC, then DIAG + STATUS about once a second, printing each
    phase once. Exit 0 synced, 1 failed (or refused, or no result in 190 s), 2 no reply (also 15 s of
    silence in a row), 130 Ctrl-C (the window goes on on the ESP32)."""
    try:
        return _Tester(link, a, out).run()
    except KeyboardInterrupt:
        out("interrupted: the sync window goes on on the ESP32 (diag or status show how it ends)")
        return 130
    except LinkError as e:
        out("error: %s" % e)
        return 2


def cmd_ppw_set(link, a, out):
    pw = _read_password(a, "New portal password")
    if not 8 <= len(pw) <= 63:
        raise UsageError("a portal password is 8-63 characters")
    if not all(0x20 <= b <= 0x7E for b in pw):
        raise UsageError("a portal password is printable ASCII only")
    link.call(["PPWSET", encode_text(pw)])
    out("portal password set")


def cmd_ppw_clear(link, a, out):
    out("warning: after a clear the next portal session is an OPEN first setup: anyone in range who "
        "saves a network first also chooses the new password. Set a new one instead when you can.")
    link.call(["PPWCLR"])
    out("portal password cleared")


NO_RETRY = "this firmware has no late retry: the ESP32 firmware needs an update"


def _retry_line(d):
    how = "every %s min, %s s at most each" % (d["min"], d["cap"])
    return "late retry: on (%s)" % how if d["on"] == "1" else "late retry: off (when on: %s)" % how


def _retry_call(link, tokens, out):
    """RETRY or RETRYSET -> the decoded reply; None (and it says so) from a firmware without them."""
    try:
        return link.call(tokens)
    except ErReply as e:
        if e.err != "UNKNOWN":
            raise
        out(NO_RETRY)
        return None


def cmd_retry(link, a, out):
    d = _retry_call(link, ["RETRY"], out)
    if d is None:
        return 1
    out(_retry_line(d))
    return 0


def cmd_retry_set(link, a, out):
    for name, v, (lo, hi) in (("--every", a.every, RETRY_MIN), ("--cap", a.cap, RETRY_CAP_S)):
        if v is not None and not lo <= v <= hi:
            raise UsageError("%s: %d..%d" % (name, lo, hi))
    every, cap = a.every, a.cap
    if every is None or cap is None:        # what isn't given stays as it is
        d = _retry_call(link, ["RETRY"], out)
        if d is None:
            return 1
        every = d["min"] if every is None else every
        cap = d["cap"] if cap is None else cap
    d = _retry_call(link, ["RETRYSET", "1" if a.state == "on" else "0", str(every), str(cap)], out)
    if d is None:
        return 1
    out(_retry_line(d))
    if d["on"] == "1":
        out("note: a retry can switch Wi-Fi on in flight; a small telemetry loss is possible")
    return 0


def cmd_wipe(link, a, out):
    link.call(["WIPE", "ERASE"])
    out("portal list and portal password erased, late retry back to the firmware's default "
        "(secrets.h networks stay)")


def cmd_portal(link, a, out):
    # ER PORTAL to a re-send is the success asked for (Link.call); to the first send it means
    # the portal was open already: an error, like any other request then.
    link.call(["PORTAL", "OPEN"])
    out("setup portal opening: join the ESP32's access point (TimeSync-Setup; TX16S-TimeSync on firmware v0.1.0) "
        "and browse to 192.168.4.1; "
        "the ESP32 restarts when the portal closes, and answers ER PORTAL until then")


# ---- firmware update over the link (docs/lua-link.md section 7)

WINDOW = 4                # UDATA lines without a reply at most (section 7.3 rule 2)
MAX_RESTARTS = 5          # restarts in a row without progress before giving up (rule 3)
BUSY_RETRY_S = 2.0
BUSY_MAX_S = 180.0
UEND_TIMEOUT = 5.0        # UEND reads the whole slot back: allow more than the usual 1 s
REBOOT_WAIT_S = 30.0
TRIAL_TEXT = "5 minutes"  # the firmware's TSYNC_UPDATE_TRIAL_S, default 300


class UpdateFailed(Exception):
    """The update stopped; the message says why (exit 1)."""


class StdoutClosed(Exception):
    """Our own output went away (`monitor | head`): not a serial port error, nothing more to say."""


EXIT_STDOUT_CLOSED = 141  # 128 + SIGPIPE, what a shell reports for `yes | true`


def stdout_to_devnull():
    """Point fd 1 at /dev/null, so the interpreter's final flush of what is still buffered
    has somewhere to go instead of printing "Exception ignored ... BrokenPipeError"."""
    try:
        fd = os.open(os.devnull, os.O_WRONLY)
        os.dup2(fd, sys.stdout.fileno())
        os.close(fd)
    except (OSError, ValueError):
        pass


def ask_stdin(prompt):
    """Ask on stderr, read one line from stdin -> the answer, or None without a terminal."""
    if not sys.stdin.isatty():
        return None
    sys.stderr.write(prompt)
    sys.stderr.flush()
    return sys.stdin.readline().strip()


class Progress:
    """Transfer progress: on a terminal one line redrawn at most 4 times a second, else a plain
    line every 5 s (and the last)."""

    def __init__(self, link, total, tty):
        self.link, self.total, self.tty = link, total, tty
        self.start = link.clock()
        self.shown_at = None

    def show(self, done_bytes, last=False):
        now = self.link.clock()
        if not last and self.shown_at is not None and now - self.shown_at < (0.25 if self.tty else 5.0):
            return
        self.shown_at = now
        el = now - self.start
        rate = done_bytes / el if el > 0 else 0.0
        eta = "%d:%02d" % divmod(int((self.total - done_bytes) / rate), 60) if rate > 0 else "?:??"
        text = "%3d%%  %d/%d KB  %.1f KB/s  ETA %s" % (100 * done_bytes // self.total, done_bytes // 1024,
                                                     self.total // 1024, rate / 1024, eta)
        if self.tty:
            sys.stderr.write("\r" + text + ("\n" if last else ""))
            sys.stderr.flush()
        else:
            self.link.log(text)


def send_chunks(link, image, count, progress=None):
    """Section 7.3 rules 2-3: UDATA 0 .. count-1, at most WINDOW unanswered, nothing after a sector
    chunk before its reply; ER GAP or 1 s without the oldest's reply -> send again from the oldest
    not done, forgetting the rest. Raises ErReply or UpdateFailed."""
    done = nxt = fails = 0
    done_at_fail = 0
    sent = []                  # (id, seq, time sent), oldest first
    while done < count:
        while nxt < count and len(sent) < WINDOW and not (sent and is_sector_chunk(sent[-1][1], count)):
            sent.append((link.send(["UDATA", str(nxt), udata_field(image, nxt)]), nxt, link.clock()))
            nxt += 1
        r = link.next_reply(sent[0][2] + link.timeout, {s[0] for s in sent})
        restart = r is None
        if r is not None:
            tokens = r[1]
            d = n = None
            try:
                d = decode_tokens("UDATA", tokens)
                if d["ok"] == "1" or d["err"] == "GAP":
                    n = int(_uint(d.get("next", d.get("detail"))))
            except (ProtocolError, TypeError):
                d = None
            if d is None or (n is None and d["err"] in ("CRC", "FORMAT")):
                # A lost reply (rule 3): wait for the next line's ER GAP or the 1 s timeout. Not a
                # restart by itself: a later line in flight may be a sector chunk the ESP32 is
                # writing now (when the damaged one was a repeat), and must get its reply first.
                # ER CRC/FORMAT: the line was damaged on the way. d None: a CRC-valid but malformed
                # reply; a chunk's data depend only on its seq, so the re-send this may lead to
                # can't write anything wrong.
                pass
            elif n is not None:
                if n > nxt:
                    continue            # acks a chunk not sent yet: not a reply to us, ignore it
                done = max(done, n)
                sent = [s for s in sent if s[1] >= done]
                restart = d["ok"] == "0"
                if progress:
                    progress.show(min(done * CHUNK, len(image)))
            else:
                raise ErReply(d["err"], d.get("detail"))
        if restart:
            if done > done_at_fail:
                fails = 0
            done_at_fail = done
            fails += 1
            if fails > MAX_RESTARTS:
                raise UpdateFailed("no progress at chunk %d of %d after %d restarts: check the wiring"
                                   % (done, count, MAX_RESTARTS))
            sent, nxt = [], done


def _abort(link):
    """UABORT, best effort (the ESP32 also drops a session 15 s after its last request)."""
    try:
        link.call(["UABORT"])
    except (ErReply, LinkError, ProtocolError, OSError):
        pass


def _ubegin(link, size, sha, out):
    end = link.clock() + BUSY_MAX_S
    told = False
    while True:
        try:
            # Safe to send again (section 7.2): a sync attempt starting meanwhile is no answer for a while.
            return call_patient(link, ["UBEGIN", str(size), sha], on_quiet=lambda: out(QUIET_TEXT))
        except ErReply as e:
            if e.err != "BUSY":
                raise
        if link.clock() >= end:
            raise UpdateFailed("the ESP32's Wi-Fi was still busy after %d s: try again later" % BUSY_MAX_S)
        if not told:
            out("the ESP32's Wi-Fi is busy (a sync or a scan runs): retrying every %d s for up to %d min"
                % (BUSY_RETRY_S, BUSY_MAX_S // 60))
            told = True
        link.sleep(BUSY_RETRY_S)


def _after_restart(link, old, new):
    """Section 7.3 rule 5: HELLO every second until the ESP32 answers, then UINFO. -> (message, exit code).

    Updated: the new version and boot NEW. Rolled back: the old version and boot RB. Any other
    UINFO is polled again until 30 s, then reported as "still runs <fw>: the update didn't take"
    (the radio tool ends at the first one; the same verdict, see section 7.3 rule 5). An ER reply
    to HELLO or UINFO (ER CRC: the line arrived damaged, so it confirmed nothing) is no answer
    either: HELLO again a second later, as long as the 30 s last."""
    end = link.clock() + REBOOT_WAIT_S
    last = er = None
    link.sleep(1.0)               # let the old firmware restart first
    while True:
        start = link.clock()
        try:
            link.call(["HELLO"], tries_max=1)
            last, er = link.call(["UINFO"]), None
        except LinkError:
            er = None             # silence since: the last word is no answer, not that ER
        except ErReply as e:
            er = e
        if last is not None and er is None:
            if last["boot"] == "NEW" and last["fw"] == new:
                return "updated: %s -> %s" % (old, new), 0
            if last["boot"] == "RB" and last["fw"] == old:
                return ("rolled back to %s: the new firmware didn't start (the ESP32 marked it invalid)"
                        % last["fw"]), 1
        if link.clock() >= end:
            break
        link.sleep(max(0.0, start + 1.0 - link.clock()))
    if er is not None:
        return ("no usable answer after the restart (%d s; the last: ER %s%s): run `hello` now to confirm the "
                "new firmware, else the ESP32 rolls back by itself within %s"
                % (REBOOT_WAIT_S, er.err, " " + er.detail if er.detail else "", TRIAL_TEXT)), 1
    if last is None:
        return ("no answer after the restart (%d s): if the new firmware's link doesn't work, the ESP32 "
                "rolls back by itself within %s or at its next power cycle" % (REBOOT_WAIT_S, TRIAL_TEXT)), 1
    return ("still runs %s: the update didn't take (boot %s, session %s)"
            % (last["fw"], last["boot"], last["sess"])), 1


def cmd_update(link, a, out):
    try:
        with open(a.file, "rb") as fh:
            image = fh.read()
    except OSError as e:
        raise UpdateFailed("can't read %s: %s" % (a.file, e.strerror or e))
    try:
        img = check_image(image)
    except ImageError as e:
        raise UpdateFailed("%s: %s; nothing sent" % (a.file, e))
    hello = call_patient(link, ["HELLO"], on_quiet=lambda: out(QUIET_TEXT))   # e.g. right after power-up
    try:
        info = link.call(["UINFO"])
    except ErReply as e:
        if e.err == "UNKNOWN":
            raise UpdateFailed("firmware %s too old for link updates: flash it over USB once" % hello["fw"])
        raise
    old, new = info["fw"], img["version"]
    if img["board"] != info["board"]:
        raise UpdateFailed("the image is for %s, the ESP32 is a %s: nothing sent" % (img["board"], info["board"]))
    if img["variant"] == "NOLINK":
        raise UpdateFailed("the image was built without the Lua link: the radio would lose its link to the "
                           "ESP32 (and the update could never be confirmed); nothing sent")
    if img["variant"] != info["variant"]:
        raise UpdateFailed("the image is the %s variant, the ESP32 runs %s: nothing sent"
                           % (img["variant"], info["variant"]))
    if int(info["max"]) == 0:
        raise UpdateFailed("the ESP32 has no inactive OTA slot: no update possible over the link")
    if img["size"] > int(info["max"]):
        raise UpdateFailed("the image (%d bytes) is larger than the ESP32's slot (%s bytes): nothing sent"
                           % (img["size"], info["max"]))
    out("firmware: %s -> %s (%s %s, %d bytes)" % (old, new, img["board"], img["variant"], img["size"]))
    if info["sess"] != "IDLE":
        out("note: an update session is open on the ESP32 (%s): starting over discards it" % info["sess"])
    if not a.yes:
        q = "reinstall %s? [y/N] " % new if new == old else "install %s? [y/N] " % new
        answer = a.ask(q)
        if answer is None:
            raise UsageError("no terminal to ask on: add --yes")
        if answer.lower() not in ("y", "yes"):
            out("cancelled: nothing sent")
            return 1
    count = chunk_count(img["size"])
    try:
        # From the first UBEGIN on, every way out sends UABORT: a session may have started even if
        # UBEGIN's reply got lost, and UABORT is harmless without one.
        r = _ubegin(link, img["size"], img["sha256"], out)
        if r["chunk"] != str(CHUNK) or r["count"] != str(count):
            raise UpdateFailed("UBEGIN answered chunk %s count %s, expected %d %d"
                               % (r["chunk"], r["count"], CHUNK, count))
        progress = Progress(link, img["size"], getattr(a, "tty", False))
        progress.show(0)
        send_chunks(link, image, count, progress)
        progress.show(img["size"], last=True)
        saved = link.timeout
        link.timeout = max(saved, UEND_TIMEOUT)
        try:
            link.call(["UEND"])
        finally:
            link.timeout = saved
    except KeyboardInterrupt:
        _abort(link)
        out("cancelled: the running firmware is untouched")
        return 1
    except (ErReply, LinkError, ProtocolError, UpdateFailed):
        _abort(link)
        raise
    out("image received and verified: installing")
    try:
        try:
            # ER NOSESS to a re-send means the first UAPPLY worked (Link.call returns success)
            link.call(["UAPPLY"])
        except ErReply:
            # Refused: nothing is on trial. A Ctrl-C during the abort must not reach the trial
            # advice below; the ESP32 drops the session by itself 15 s later anyway.
            try:
                _abort(link)
            except KeyboardInterrupt:
                pass
            raise
        except LinkError:
            out("no reply to UAPPLY: checking whether the ESP32 restarted")
        out("restarting into the new firmware")
        msg, rc = _after_restart(link, old, new)
    except KeyboardInterrupt:
        out("interrupted")
        out(_trial_advice(old))
        return 1
    except PORT_ERRORS as e:
        out("error: serial port: %s" % e)
        out(_trial_advice(old))
        return 2
    out(msg)
    return rc


def _trial_advice(old):
    """Stopped waiting after UAPPLY: what keeps the new firmware (section 7.4)."""
    return ("the new firmware, if the ESP32 restarted into it, is on trial: run `hello` (or open the radio's "
            "TimeSync tool) within %s to keep it, else the ESP32 rolls back to %s by itself" % (TRIAL_TEXT, old))


def cmd_raw(link, a, out):
    tokens = [a.cmd] + a.fields
    idx = SECRET_FIELD.get(a.cmd.upper())
    if idx is not None and any(f != "-" for f in tokens[idx:]):
        raise UsageError("raw %s would take a password on the command line (shell history, ps): use "
                         "%s instead, or '-' for no password" % (a.cmd.upper(),
                                                                "add" if a.cmd.upper() == "ADD" else "ppw-set"))
    reply = link.request(tokens)
    out(" ".join(reply))
    try:
        d = decode_tokens(a.cmd, reply)
    except ProtocolError as e:
        out("(no decode: %s)" % e)
        return 0 if reply[0] == "OK" else 1
    out(";".join("%s=%s" % (k, printable(v)) for k, v in d.items()))
    if d["ok"] == "0":
        out("error: %s" % ErReply(d["err"], d.get("detail")))
        return 1
    return 0


def cmd_monitor(link, a, out):
    try:
        link.drain()
        start = link.clock()
        while True:
            raw = link.read_line(link.clock() + 3600)
            if raw is None:
                continue
            tag = "noise"
            for request in (False, True):   # a reply, or a request echoed back
                try:
                    parse_line(raw, request=request)
                    tag = "frame"
                    break
                except ProtocolError:
                    pass
            out("%10.3f  %-5s %s" % (link.clock() - start, tag, redact(raw)))
    except KeyboardInterrupt:
        return 0


COMMANDS = {
    "hello": cmd_hello, "status": cmd_status, "list": cmd_list, "scan": cmd_scan, "add": cmd_add,
    "forget": _slot_cmd("FORGET"), "up": _slot_cmd("UP"), "down": _slot_cmd("DOWN"),
    "sync": cmd_sync, "diag": cmd_diag, "test": cmd_test, "ppw-set": cmd_ppw_set, "ppw-clear": cmd_ppw_clear,
    "retry": cmd_retry, "retry-set": cmd_retry_set, "wipe": cmd_wipe,
    "portal": cmd_portal, "update": cmd_update, "time": cmd_time,
    "raw": cmd_raw, "monitor": cmd_monitor,
}


class _Parser(argparse.ArgumentParser):
    """argparse swallows OSError when it prints (--help, usage errors). With unbuffered output
    (python3 -u, PYTHONUNBUFFERED) a closed reader then went unnoticed and --help | true exited 0;
    let a closed pipe through, so run_cli() turns it into 141 like every other command."""

    def _print_message(self, message, file=None):
        if message:
            (file or sys.stderr).write(message)


def build_parser():
    ap = _Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--self-test", action="store_true", help="run the shared test vectors and exit")
    ap.add_argument("port", help="serial port, e.g. /dev/ttyUSB0 or /dev/cu.usbmodemflip_XXXX1")
    ap.add_argument("--baud", type=int, default=115200, help="default 115200")
    ap.add_argument("--timeout", type=float, default=1.0, help="seconds to wait for a reply (default 1.0)")
    ap.add_argument("--rxwin", type=int, default=0, metavar="W",
                    help="pace replies like a monochrome radio: RXWIN W (16..200) first, then read each "
                         "reply in pieces of at most W bytes; during a silence re-send the same line once "
                         "and wait up to 15 s (no RXWIN), as the monochrome tool does")
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="print every line sent/received (passwords hidden, also in lines echoed back)")
    sub = ap.add_subparsers(dest="command", metavar="COMMAND")
    sub.add_parser("hello", help="protocol, firmware version, board")
    sub.add_parser("status", help="sync status, time, network, portal password state")
    sub.add_parser("list", help="the priority list (secrets.h, then portal)")
    sub.add_parser("time", help="the ESP32's UTC (TIME, as the radio's background script reads it) and this "
                                "computer's clock minus it; exit 1 if it has no time yet")
    sub.add_parser("scan", help="scan for Wi-Fi networks (switches Wi-Fi on for a few s)")
    p = sub.add_parser("add", help="add or update a portal-list network (password asked twice)")
    p.add_argument("ssid")
    g = p.add_mutually_exclusive_group()
    g.add_argument("--open", action="store_true", help="an open network (no password)")
    g.add_argument("--password-stdin", action="store_true", help="read the password as one line from stdin")
    for name, what in (("forget", "forget"), ("up", "move up"), ("down", "move down")):
        p = sub.add_parser(name, help="%s a portal-list network" % what)
        p.add_argument("ssid")
    p = sub.add_parser("sync", help="sync now")
    p.add_argument("--wait", action="store_true", help="poll STATUS until DONE/GAVEUP/NONETS (200 s max)")
    sub.add_parser("diag", help="what the sync schedule is doing: window, attempt, network, why the last "
                                "attempt failed")
    p = sub.add_parser("test", help="sync now and narrate it (scan, join, NTP, result and why), like the "
                                    "radio's Test screen; exit 0 synced, 1 failed, 2 no reply")
    p.add_argument("--compare-clock", action="store_true",
                   help="after a sync, print this computer's clock minus the ESP32's")
    p = sub.add_parser("ppw-set", help="set the portal password (asked twice)")
    p.add_argument("--password-stdin", action="store_true", help="read the password as one line from stdin")
    p = sub.add_parser("ppw-clear", help="clear the portal password (next portal: OPEN first setup)")
    p.add_argument("--yes", action="store_true", help="required")
    sub.add_parser("retry", help="show the late retry (tries again after the power-up sync gave up)")
    p = sub.add_parser("retry-set", help="switch the late retry on or off; it can switch Wi-Fi on in flight (a small "
                                         "telemetry loss is possible), so it is off by default")
    p.add_argument("state", choices=("on", "off"))
    p.add_argument("--every", type=int, metavar="MIN", help="minutes between retries, %d..%d (default: unchanged)"
                                                            % RETRY_MIN)
    p.add_argument("--cap", type=int, metavar="S", help="seconds one retry may take, %d..%d (default: unchanged)"
                                                        % RETRY_CAP_S)
    p = sub.add_parser("wipe", help="erase the portal list and the portal password, reset the late retry")
    p.add_argument("--yes", action="store_true", help="required")
    p = sub.add_parser("portal", help="open the Wi-Fi setup portal now (the ESP32 restarts when it closes)")
    p.add_argument("--yes", action="store_true", help="required")
    p = sub.add_parser("update", help="install a new firmware over the link (firmware-<env>.bin, never "
                                      "merged-*.bin or update-*.bin; about 3 min at 115200)")
    p.add_argument("file", help="the app image: firmware-<env>.bin from CI or tools/merge_bin.sh")
    p.add_argument("--yes", action="store_true", help="don't ask before installing")
    p = sub.add_parser("raw", help="send one request, print the reply and its decode (not ADD/PPWSET with a "
                                   "password: use add / ppw-set)")
    p.add_argument("cmd")
    p.add_argument("fields", nargs="*")
    sub.add_parser("monitor", help="print every line received, with a timestamp, until Ctrl-C "
                                   "(passwords hidden; hex runs masked in lines that don't parse)")
    return ap


def open_serial(a):
    try:
        import serial  # pyserial
    except ImportError:
        sys.exit("pyserial is missing: pip install pyserial")
    return serial.Serial(a.port, a.baud, timeout=0.05)


def main(argv=None, open_port=open_serial, clock=time.monotonic, sleep=time.sleep, start_id=None,
         out=print, log=None, ask=ask_stdin, wallclock=time.time):
    def guarded(*args, **kwargs):
        try:
            r = out(*args, **kwargs)
            if out is print:   # one line at a time, also into a pipe (`monitor | tee log`)
                sys.stdout.flush()
            return r
        except BrokenPipeError:
            raise StdoutClosed()
    try:
        return _main(argv, open_port, clock, sleep, start_id, guarded, log, ask, wallclock)
    except StdoutClosed:
        if out is print:       # keep the interpreter's final flush from failing too
            stdout_to_devnull()
        return EXIT_STDOUT_CLOSED


def run_cli():
    """The command line: main(), then a flush of standard output that a closed reader can't
    turn into a traceback (`--self-test | true`, `--help | true`). -> exit code"""
    try:
        try:
            rc = main()
        finally:
            sys.stdout.flush()
    except BrokenPipeError:
        stdout_to_devnull()
        return EXIT_STDOUT_CLOSED
    return rc


def _main(argv, open_port, clock, sleep, start_id, out, log, ask, wallclock):
    ap = build_parser()
    if "--self-test" in (sys.argv[1:] if argv is None else argv):
        return self_test()
    a = ap.parse_args(argv)
    if not a.command:
        ap.error("give a command after the port")
    if a.command in ("ppw-clear", "wipe", "portal") and not a.yes:
        ap.error("%s changes the ESP32's settings: add --yes" % a.command)
    if a.rxwin and not 16 <= a.rxwin <= 200:
        ap.error("--rxwin: 16..200 bytes (0: no pacing)")
    a.ask = ask
    a.wallclock = wallclock
    a.tty = log is None and sys.stderr.isatty()     # progress: redraw one line, or plain lines
    try:
        port = open_port(a)
    except PORT_ERRORS as e:  # serial.SerialException is an OSError
        out("error: serial port: %s" % e)
        return 2
    try:
        link = Link(port, timeout=a.timeout, verbose=a.verbose, log=log, clock=clock, sleep=sleep,
                    start_id=start_id, rxwin=a.rxwin)
        try:
            rc = COMMANDS[a.command](link, a, out)
        except UsageError as e:
            out("error: %s" % e)
            return 2
        except ErReply as e:
            out("error: %s" % e)
            return 1
        except (LinkError, ProtocolError, UpdateFailed) as e:
            out("error: %s" % e)
            return 1
        except KeyboardInterrupt:
            out("interrupted")
            return 1
        except PORT_ERRORS as e:  # the adapter went away mid-command (unplugged): SerialException
            out("error: serial port: %s" % e)
            return 2
        return rc or 0
    finally:
        close = getattr(port, "close", None)
        if close:
            try:
                close()
            except PORT_ERRORS:
                pass          # already gone: the command's outcome stands


# --------------------------------------------------------------------------
# Test support: the shared vectors and a fake port (no pyserial needed)
# --------------------------------------------------------------------------

VECTORS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test", "vectors", "lua_link.txt")


def unescape(field):
    """A vector-file field (bytes) -> bytes: \\\\ \\t \\n \\r \\xHH."""
    out = bytearray()
    i = 0
    while i < len(field):
        c = field[i:i + 1]
        if c != b"\\":
            out += c
            i += 1
            continue
        n = field[i + 1:i + 2]
        if n == b"x":
            out.append(int(field[i + 2:i + 4], 16))
            i += 4
            continue
        esc = {b"\\": b"\\", b"t": b"\t", b"n": b"\n", b"r": b"\r"}.get(n)
        if esc is None:
            raise ValueError("bad escape in the vectors: %r" % field[i:i + 2])
        out += esc
        i += 2
    return bytes(out)


def load_vectors(path=VECTORS):
    """-> list of (line number, kind, [fields as raw bytes, still escaped])."""
    records = []
    with open(path, "rb") as fh:
        for no, line in enumerate(fh.read().split(b"\n"), 1):
            if not line or line.startswith(b"#"):
                continue
            parts = line.split(b"\t")
            records.append((no, parts[0].decode("ascii"), parts[1:]))
    return records


def _kv(s):
    d = {}
    for item in s.split(b";"):
        k, _, v = item.partition(b"=")
        d[k.decode("ascii")] = unescape(v).decode("latin-1")
    return d


def _refuses(fn, *args):
    try:
        fn(*args)
    except ProtocolError:
        return True
    return False


def check_record(kind, f):
    """Check one vector record (fields still escaped); returns an error message or None."""
    u = [unescape(x) for x in f]
    if kind == "crc":
        got = "%04X" % crc16(u[0])
        return None if got == u[1].decode() else "crc %r: got %s" % (u[0], got)
    if kind == "hex":
        enc = encode_text(u[0])
        if enc != u[1].decode():
            return "hex %r: encoded %s" % (u[0], enc)
        dec = decode_text(enc).encode("latin-1")
        return None if dec == u[0] else "hex %s: decoded %r" % (enc, dec)
    if kind == "badhex":
        return None if _refuses(decode_text, u[0].decode("latin-1")) else "badhex %r accepted" % u[0]
    if kind == "int":
        try:
            v = decode_int(u[0].decode())
        except ProtocolError as e:
            return "int %r refused: %s" % (u[0], e)
        return None if v == int(u[1]) else "int %r: got %d" % (u[0], v)
    if kind == "badint":
        return None if _refuses(decode_int, u[0].decode("latin-1")) else "badint %r accepted" % u[0]
    if kind == "frame":
        line, rid, tokens = u[0], u[1].decode(), u[2].decode().split(" ")
        try:
            enc = encode_line(rid, tokens)
        except ProtocolError as e:
            return "frame %r: encode refused: %s" % (line, e)
        if enc != line:
            return "frame %r: encoded %r" % (line, enc)
        try:
            got = parse_line(line, request=tokens[0] not in ("OK", "ER"))
        except ProtocolError as e:
            return "frame %r: parse refused: %s" % (line, e)
        return None if got == (rid, tokens) else "frame %r: parsed %r" % (line, got)
    if kind == "reject":
        # Refused as a reply and as a request (the longer request limits must not let it through).
        for request in (False, True):
            if not _refuses(parse_line, u[0], request):
                return "reject %r accepted (request=%s)" % (u[0], request)
        return None
    if kind == "decode":
        want = _kv(f[2])
        try:
            got = decode_reply(u[1].decode(), u[0])
        except ProtocolError as e:
            return "decode %r: refused: %s" % (u[0], e)
        return None if got == want else "decode %r: got %r, want %r" % (u[0], got, want)
    if kind == "baddecode":
        return None if _refuses(decode_reply, u[1].decode(), u[0]) else "baddecode %r accepted" % u[0]
    if kind == "x":
        req, rep = u[0], u[1]
        try:
            rid, tokens = parse_line(req, request=True)
        except ProtocolError:
            # Only the deliberately broken requests: no reply, or ER CRC/VERSION/FORMAT.
            if rep == b"-":
                return None
            try:
                _, rt = parse_line(rep)
            except ProtocolError as e:
                return "x %r: reply %r refused: %s" % (req, rep, e)
            return None if rt[:2] in (["ER", "CRC"], ["ER", "VERSION"], ["ER", "FORMAT"]) else \
                "x %r: a broken request got %r" % (req, rep)
        if encode_line(rid, tokens, request=True) != req:
            return "x %r: not the encoder's output" % req
        if rep == b"-":
            return "x %r: a well-formed request without a reply" % req
        try:
            pid, _ = parse_line(rep)
            decode_reply(tokens[0], rep)
        except ProtocolError as e:
            return "x %r -> %r: refused: %s" % (req, rep, e)
        return None if pid == rid else "x %r: reply id %s" % (req, pid)
    if kind == "resend":
        return check_resend(*[x.decode("latin-1") for x in u])
    if kind == "udatalost":
        return check_udatalost(u[0])
    if kind == "pace":
        return check_pace(int(u[0]), u[1], u[2:])
    raise ValueError("unknown record kind %r" % kind)


class FakePacer:
    """Reply pacing (section 3.1) in front of a responder for FakePort: RXWIN W sets the window
    (answered here, OK W), replies longer than W go out W bytes at a time, "+<offset>" lines
    return the piece at that offset of the last paced reply (nothing if there is none)."""

    def __init__(self, responder):
        self.responder = responder
        self.w = 0
        self.pending = b""
        self.pluses = []

    def __call__(self, line):
        if line.startswith(b"+"):
            self.pluses.append(line)
            try:
                off = decode_int(line[1:-1].decode("latin-1"))
            except (ProtocolError, UnicodeDecodeError):
                return None
            return self.pending[off:off + self.w] if 0 <= off < len(self.pending) else None
        try:
            rid, tokens = parse_line(line, request=True)
        except ProtocolError:
            rid = tokens = None
        if tokens and tokens[0] == "RXWIN" and len(tokens) == 2:
            v = decode_int(tokens[1])
            if v == 0 or 16 <= v <= 200:
                self.w = v
                return encode_line(rid, ["OK", tokens[1]], request=False)
            return encode_line(rid, ["ER", "ARGS"], request=False)
        r = self.responder(line)
        if (not r or not self.w or len(r) <= self.w or len(r) <= Link.WHOLE_MAX
                or (tokens and tokens[0] in ("TIME", "RXWIN"))):
            return r
        self.pending = r
        return r[:self.w]


def check_pace(w, request, pieces):
    """One pace record: the pieces are the reply cut at multiples of w (TIME and RXWIN replies, and
    any reply of at most 30 bytes: whole), and the client reads them back with --rxwin w as that one
    reply."""
    full = b"".join(pieces)
    rid, tokens = parse_line(request, request=True)
    exempt = tokens[0] in ("TIME", "RXWIN") or len(full) <= Link.WHOLE_MAX
    want = [full] if exempt else [full[i:i + w] for i in range(0, len(full), w)]
    if list(pieces) != want:
        return "pace %d %r: pieces %r, want %r" % (w, request, pieces, want)
    try:
        if parse_line(full)[0] != rid:
            return "pace %r: reply id" % request
        want_d = decode_reply(tokens[0], full)
    except ProtocolError as e:
        return "pace %r: reply %r refused: %s" % (request, full, e)
    port = None

    def respond(line):
        return full if line == request else None
    pacer = FakePacer(respond)
    port = FakePort(pacer)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=(int(rid, 16) - 1) & 0xFFFF,
                rxwin=w)
    try:
        got = link.call(tokens)
    except ErReply as e:
        got = {"ok": "0", "err": e.err}
        if e.detail is not None:
            got["detail"] = e.detail
    except LinkError as e:
        return "pace %d %r: client: %s" % (w, request, e)
    if got != want_d:
        return "pace %d %r: client decoded %r, want %r" % (w, request, got, want_d)
    if len(pacer.pluses) != len(want) - 1 or link.pacing_errors:
        return "pace %d %r: %d '+' lines, %d pacing errors" % (w, request, len(pacer.pluses),
                                                                 link.pacing_errors)
    return None


def check_udatalost(reply):
    """One udatalost record: the first send of UDATA 1 is taken, but its reply is REPLY (with the
    request's id and a valid CRC). The transfer must go on as after a lost reply and finish."""
    image = bytes(range(256)) * 3               # 768 bytes: 5 chunks
    count = chunk_count(len(image))
    esp = {"next": 0, "odd": True, "taken": b""}

    def respond(line):
        rid, tokens = parse_line(line, request=True)
        seq = int(tokens[1])
        if seq == esp["next"]:
            esp["next"] += 1
            esp["taken"] += base64.b64decode(tokens[2])
        if seq == 1 and esp["odd"]:
            esp["odd"] = False
            body = b"TS1 " + rid.encode() + b" " + reply
            return body + b"*%04X\n" % crc16(body)
        if seq > esp["next"]:
            return reply_to(line, ["ER", "GAP", str(esp["next"])])
        return reply_to(line, ["OK", str(esp["next"])])
    port = FakePort(respond)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100)
    try:
        send_chunks(link, image, count)
    except (ErReply, LinkError, UpdateFailed) as e:
        return "udatalost %r: the transfer stopped: %s" % (reply, e)
    if esp["odd"] or esp["taken"] != image:
        return "udatalost %r: the image didn't arrive whole" % reply
    return None


def check_resend(request, answers, delays, result):
    """One resend record: Link.call against a port that answers each send as listed."""
    script = [None if a == "-" else a.split(" ") for a in answers.split("|")]
    want_delays = [] if delays == "-" else [float(x) for x in delays.split(" ")]
    sends = []
    port = None

    def respond(req):
        sends.append(port.clock())
        tokens = script[len(sends) - 1] if len(sends) <= len(script) else None
        return reply_to(req, tokens) if tokens else None
    port = FakePort(respond)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100)
    try:
        got = link.call(request.split(" "))
    except ErReply as e:
        got = {"ok": "0", "err": e.err}
        if e.detail is not None:
            got["detail"] = e.detail
    except LinkError:
        got = {"ok": "0", "err": "TIMEOUT"}
    what = "resend %s / %s" % (request, answers)
    if got != _kv(result.encode("latin-1")):
        return "%s: got %r, want %s" % (what, got, result)
    if len(set(port.written)) != 1:
        return "%s: not the same line every time" % what
    gaps = [b - a for a, b in zip(sends, sends[1:])]
    # the fake port's idle read moves the clock in 50 ms steps
    off = [not w - 1e-9 <= g < w + 0.06 for g, w in zip(gaps, want_delays)]
    if len(gaps) != len(want_delays) or any(off):
        return "%s: sends %s s apart, want %s" % (what, ["%.2f" % g for g in gaps], delays)
    return None


KINDS = ("crc", "hex", "badhex", "int", "badint", "frame", "reject", "decode", "baddecode", "x", "resend",
         "udatalost", "pace")


def check_vectors(path=VECTORS):
    """-> ({kind: records checked}, [failure messages])."""
    counts, failures = {}, []
    for no, kind, f in load_vectors(path):
        if kind not in KINDS:
            failures.append("line %d: unknown record kind %r" % (no, kind))
            continue
        try:
            err = check_record(kind, f)
        except Exception as e:  # a crash is a failure too
            err = "%s: %s: %r" % (kind, type(e).__name__, e)
        counts[kind] = counts.get(kind, 0) + 1
        if err:
            failures.append("line %d: %s" % (no, err))
    return counts, failures


class FakeClock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class FakePort:
    """A pyserial-like port. `responder(line bytes) -> bytes or None` is called for every
    complete line written; what it returns is what the port then delivers. An idle read()
    advances the fake clock by 50 ms, as pyserial's timeout would."""

    def __init__(self, responder, clock=None):
        self.responder = responder
        self.clock = clock or FakeClock()
        self.rx = b""
        self.written = []
        self.pending = b""
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.rx)

    def reset_input_buffer(self):
        self.rx = b""

    def read(self, n=1):
        if not self.rx:
            self.clock.sleep(0.05)
            return b""
        data, self.rx = self.rx[:n], self.rx[n:]
        return data

    def write(self, data):
        self.pending += data
        while b"\n" in self.pending:
            line, self.pending = self.pending.split(b"\n", 1)
            self.written.append(line + b"\n")
            r = self.responder(line + b"\n")
            if r:
                self.rx += r
        return len(data)

    def close(self):
        self.closed = True


def reply_to(req, tokens):
    """Encode a reply with the id of request line `req`."""
    rid, _ = parse_line(req, request=True)
    return encode_line(rid, tokens, request=False)


def client_checks():
    """In-process client tests with a fake port. -> list of failure messages."""
    failures = []

    def check(cond, msg):
        if not cond:
            failures.append("client: " + msg)

    def make(responder, start_id=0x1234, **kw):
        port = FakePort(responder)
        logs = []
        link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=start_id,
                    log=logs.append, **kw)
        return port, link, logs

    # 1. A lost reply: the same line (same id) is sent again.
    n = [0]

    def lose_first(req):
        n[0] += 1
        return None if n[0] == 1 else reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"])
    port, link, _ = make(lose_first)
    t0 = port.clock()
    d = link.call(["HELLO"])
    check(d["fw"] == "1.0.0", "retry: wrong decode %r" % d)
    check(len(port.written) == 2 and port.written[0] == port.written[1], "retry: not the same line twice")
    check(port.written[0].startswith(b"TS1 1234 HELLO*"), "retry: id %r" % port.written[0])
    check(port.clock() - t0 >= 1.0, "retry: re-sent before the 1 s timeout")

    # 2. Never a reply: 3 tries, then LinkError.
    port, link, _ = make(lambda req: None)
    try:
        link.call(["HELLO"])
        check(False, "no reply: no error")
    except LinkError:
        pass
    check(len(port.written) == 3, "no reply: %d sends, want 3" % len(port.written))

    # 3. Stale bytes before the first request are drained; noise, a foreign id, an echo of
    #    the request and CR line ends are ignored.
    def noisy(req):
        rid, _ = parse_line(req, request=True)
        other = encode_line("%04X" % ((int(rid, 16) + 7) & 0xFFFF), ["OK", "1", "9.9.9", "XIAO", "5"])
        return (b"\r\nrst:0x1 boot\r\n\x00\xff" + b"\n" + other + req
                + reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]).replace(b"\n", b"\r"))
    port, link, logs = make(noisy, verbose=True)
    port.rx = encode_line("1234", ["OK", "1", "STALE", "XIAO", "5"])
    d = link.call(["HELLO"])
    check(d["fw"] == "1.0.0", "noise: decoded %r" % d)
    check(len(port.written) == 1, "noise: re-sent")
    check(not any("STALE" in s for s in logs), "drain: stale bytes were read")

    # 4. ER WAIT / ER RATE: wait, then re-send the same line.
    seq = [["ER", "WAIT"], ["ER", "RATE"], ["OK"]]

    def busy(req):
        return reply_to(req, seq.pop(0))
    port, link, _ = make(busy)
    t0 = port.clock()
    link.call(["FORGET", "1", "63616665"])
    check(len(port.written) == 3 and len(set(port.written)) == 1, "WAIT/RATE: not the same line re-sent")
    check(port.clock() - t0 >= 1.5, "WAIT/RATE: waited only %.2f s" % (port.clock() - t0))

    # ...but not forever.
    port, link, _ = make(lambda req: reply_to(req, ["ER", "RATE"]))
    try:
        link.call(["HELLO"])
        check(False, "endless RATE: no error")
    except ErReply as e:
        check(e.err == "RATE", "endless RATE: %s" % e)
    check(len(port.written) == 1 + Link.MAX_BACKOFFS, "endless RATE: %d sends" % len(port.written))

    # 5. Ids count up and wrap FFFF -> 0001.
    port, link, _ = make(lambda req: reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]), start_id=0xFFFE)
    for _ in range(3):
        link.call(["HELLO"])
    ids = [w[4:8] for w in port.written]
    check(ids == [b"FFFE", b"FFFF", b"0001"], "id wrap: %r" % ids)

    # 6. -v never shows a password, but shows the rest of the line.
    pw = b"sup3rsecret!"
    port, link, logs = make(lambda req: reply_to(req, ["OK", "ADDED", "3"]), verbose=True)
    link.call(["ADD", encode_text(b"lab"), encode_text(pw)])
    port2, link2, logs2 = make(lambda req: reply_to(req, ["OK"]), verbose=True)
    link2.call(["PPWSET", encode_text(pw)])
    text = "\n".join(logs + logs2)
    check(encode_text(pw) not in text and pw.decode() not in text, "-v: password shown")
    check("> TS1 1234 ADD 6C6162 <hidden>*" in text, "-v: ADD line not shown hidden: %r" % logs)
    check("> TS1 1234 PPWSET <hidden>*" in text, "-v: PPWSET line not shown hidden: %r" % logs2)
    # 7. --rxwin: RXWIN first, a paced reply read piece by piece (each piece asked for once), a lost
    #    piece (12 s) or bytes without a reply: RXWIN and the request again; a silence: the same line
    #    once more, no RXWIN (mono.lua, section 6.2); and firmware without RXWIN.
    st = ["OK", "1", "1765000000", "1764999000", "DONE", "OFF", "SET", "S", "-61", "686F6D65",
          "pool.ntp.org", "0", "0"]
    drop = [0]

    def status(req):
        if drop[0]:
            drop[0] -= 1
            return None
        return reply_to(req, st)
    pacer = FakePacer(status)
    port = FakePort(pacer)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24,
                log=lambda m: None)
    d = link.call(["STATUS"])
    check(d.get("ntp") == "pool.ntp.org",
          "rxwin: decoded %r" % d)
    check(port.written[0].startswith(b"TS1 0100 RXWIN 24*"), "rxwin: first line %r" % port.written[0])
    check(pacer.pluses == [b"+24\n", b"+48\n", b"+72\n"], "rxwin: asked %r" % pacer.pluses)
    check(link.pacing_errors == 0, "rxwin: pacing errors")
    # A "+" whose answer is lost is not asked again (a second "+" queued behind the first during a
    # silence would be answered too): 12 s later the piece counts as lost, RXWIN and the request again.
    lost = [True]
    inner = FakePacer(status)

    def lossy(line):
        r = inner(line)
        if line == b"+48\n" and lost[0]:
            lost[0] = False
            return None
        return r
    port = FakePort(lossy)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24)
    t0 = port.clock()
    link.call(["STATUS"])
    check(inner.pluses == [b"+24\n", b"+48\n", b"+24\n", b"+48\n", b"+72\n"], "rxwin lost piece: %r" % inner.pluses)
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
    check(sent == [b"RXWIN", b"STATUS", b"RXWIN", b"STATUS"], "rxwin lost piece: sent %r" % sent)
    check(port.clock() - t0 >= Link.LOST_S, "rxwin lost piece: gave up on it after %.1f s" % (port.clock() - t0))
    # A timeout without any byte (busy): the same line (same id) once more, no RXWIN.
    pacer = FakePacer(status)
    port = FakePort(pacer)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24)
    drop[0] = 1
    link.call(["STATUS"])
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
    check(sent == [b"RXWIN", b"STATUS", b"STATUS"], "rxwin after a silent timeout: %r" % sent)
    check(port.written[1] == port.written[2], "rxwin after a silent timeout: not the same line")
    # Bytes without a reply (a damaged line, or a restart that forgot the window): RXWIN again first.
    garble = [1]

    def garbled(req):
        if b" STATUS" in req and garble[0]:
            garble[0] -= 1
            return b"TS1 0101 OK 1 17650\x00\xff\n"
        return status(req)
    pacer = FakePacer(garbled)
    port = FakePort(pacer)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    link.call(["STATUS"])
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
    check(sent == [b"RXWIN", b"STATUS", b"RXWIN", b"STATUS"], "rxwin after a garbled reply: %r" % sent)
    # 80 s without a request: RXWIN again first (auto mode resets the window after 90 s).
    pacer = FakePacer(status)
    port = FakePort(pacer)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24)
    link.call(["STATUS"])
    port.clock.sleep(30)
    link.call(["STATUS"])
    port.clock.sleep(Link.IDLE_S)
    link.call(["STATUS"])
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
    check(sent == [b"RXWIN", b"STATUS", b"STATUS", b"RXWIN", b"STATUS"], "rxwin after 80 s idle: %r" % sent)
    # Old firmware: ER UNKNOWN to RXWIN is a clear error.
    port = FakePort(lambda req: reply_to(req, ["ER", "UNKNOWN"]))
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24)
    try:
        link.call(["HELLO"])
        check(False, "rxwin on old firmware: no error")
    except LinkError as e:
        check("RXWIN" in str(e), "rxwin on old firmware: %s" % e)
    # Too many bytes for the window: a warning.
    port = FakePort(lambda req: reply_to(req, ["OK", "24"]) if b"RXWIN" in req else reply_to(req, st))
    logs = []
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=logs.append)
    link.call(["STATUS"])
    check(link.pacing_errors > 0 and any("pacing" in m for m in logs), "rxwin overflow not reported")
    # 8. --rxwin and auto mode (section 1.1): NMEA read at 115200 comes before the first reply,
    #    then an LF, then (100 ms later) another LF and the first piece. The noise is no
    #    pacing error and gets no "+" line.
    junk = bytes((i * 37 + 11) % 256 for i in range(90)).replace(b"\n", b"").replace(b"\r", b"")
    first = [True]
    pacer = FakePacer(status)

    def auto(line):
        r = pacer(line)
        if r and first[0]:
            first[0] = False
            return junk + b"\n\n" + r
        return r
    port = FakePort(auto)
    logs = []
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=logs.append)
    d = link.call(["STATUS"])
    check(d.get("ntp") == "pool.ntp.org", "rxwin after NMEA noise: decoded %r" % d)
    check(link.pacing_errors == 0, "rxwin after NMEA noise: false pacing warning %r" % logs)
    check(pacer.pluses == [b"+24\n", b"+48\n", b"+72\n"], "rxwin after NMEA noise: asked %r" % pacer.pluses)

    # 9. --rxwin on a pin that only ever sends noise (the NMEA pin, wrong baud): no "+" lines,
    #    and the request times out instead of waiting forever.
    class NoisyPort(FakePort):
        def read(self, n=1):
            self.clock.sleep(0.01)
            return b"\x80\x00\xfe"

    port = NoisyPort(lambda req: None)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    t0 = port.clock()
    try:
        link.call(["HELLO"])
        check(False, "rxwin noise only: a reply?")
    except LinkError:
        pass
    check(port.clock() - t0 < 30, "rxwin noise only: gave up after %.1f s" % (port.clock() - t0))
    check(not any(w.startswith(b"+") for w in port.written), "rxwin noise only: '+' lines sent")

    # 10. --rxwin: a paced reply whose pieces stop coming (the ESP32 dropped it after 1 s) is
    #     re-sent, and its stale first piece is not glued to the new reply.
    stall = [True]
    pacer = FakePacer(status)

    def stalling(line):
        r = pacer(line)
        if line.startswith(b"+") and stall[0]:
            return None
        if line.startswith(b"TS1") and b"STATUS" in line and len(pacer.pluses) > 0:
            stall[0] = False
        return r
    port = FakePort(stalling)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        d = link.call(["STATUS"])
        check(d.get("ntp") == "pool.ntp.org", "rxwin stalled piece: decoded %r" % d)
        sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
        check(sent == [b"RXWIN", b"STATUS", b"RXWIN", b"STATUS"], "rxwin stalled piece: sent %r" % sent)
        # The stale piece would have eaten RXWIN's reply: the window would count as unset.
        check(link.window_set, "rxwin stalled piece: RXWIN's reply lost")
    except LinkError as e:
        check(False, "rxwin stalled piece: %s" % e)

    # 11. --rxwin and a re-send: PORTAL OPEN's OK is lost, the ESP32 is in the portal now, so the
    #     re-sent PORTAL (the same line: a silence sends no RXWIN) gets ER PORTAL.
    #     That is still "opened" (RESENT_OK), as without --rxwin: RXWIN's own request must not
    #     reset the re-send state, nor may its ER PORTAL escape as the command's error.
    portal = [False]

    def portaling(req):
        if portal[0]:
            return reply_to(req, ["ER", "PORTAL"])
        if b"PORTAL" in req:
            portal[0] = True
            return None                 # the OK is lost
        return reply_to(req, ["OK", "24"])
    port = FakePort(portaling)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        d = link.call(["PORTAL", "OPEN"])
        check(d.get("already") == "1", "rxwin re-sent PORTAL: %r" % d)
    except (LinkError, ErReply) as e:
        check(False, "rxwin re-sent PORTAL: %s" % e)
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written if w.startswith(b"TS1")]
    check(sent == [b"RXWIN", b"PORTAL", b"PORTAL"], "rxwin re-sent PORTAL: sent %r" % sent)
    # 12. Without --rxwin (rxwin 0): RXWIN 0 first, so a window an earlier client left (bench, 2026-12-13:
    #     every reply cut at 24 bytes) can't break plain commands; again after a timeout; an old firmware's
    #     ER UNKNOWN and the portal's ER PORTAL are ignored.
    left = [24]

    def stale(req):
        rid, tokens = parse_line(req, request=True)
        if tokens[0] == "RXWIN":
            left[0] = int(tokens[1])
            return reply_to(req, ["OK", tokens[1]])
        r = reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"])
        return r[:left[0]] if left[0] else r
    port = FakePort(stale)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=0, log=lambda m: None)
    try:
        d = link.call(["HELLO"])
        check(d.get("fw") == "1.0.0", "rxwin 0: decoded %r" % d)
    except (LinkError, ErReply) as e:
        check(False, "rxwin 0 after a stale window: %s" % e)
    check(port.written[0].startswith(b"TS1 0100 RXWIN 0*"), "rxwin 0: first line %r" % port.written[0])
    for answer in (["ER", "UNKNOWN"], ["ER", "PORTAL"]):
        port = FakePort(lambda req, answer=answer: reply_to(req, answer) if b" RXWIN " in req
                        else reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]))
        link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=0, log=lambda m: None)
        try:
            d = link.call(["HELLO"])
            check(d.get("board") == "XIAO", "rxwin 0, RXWIN %s: decoded %r" % (answer, d))
        except (LinkError, ErReply) as e:
            check(False, "rxwin 0, RXWIN answered %s: %s" % (answer, e))
    tries = [0]

    def restarted(req):
        if b" RXWIN " in req:
            return reply_to(req, ["OK", "0"])
        tries[0] += 1
        return None if tries[0] == 1 else reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"])
    port = FakePort(restarted)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=0, log=lambda m: None)
    link.call(["HELLO"])
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written]
    check(sent == [b"RXWIN", b"HELLO", b"HELLO"], "rxwin 0, then a plain timeout: %r" % sent)
    # A window set mid-session (another client): the first try's reply is cut, RXWIN 0 goes again.
    win = [0]

    def cut(req):
        rid, tokens = parse_line(req, request=True)
        if tokens[0] == "RXWIN":
            win[0] = int(tokens[1])
            return reply_to(req, ["OK", tokens[1]])
        r = reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"])
        return r[:win[0]] if win[0] else r
    port = FakePort(cut)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=0, log=lambda m: None)
    link.call(["HELLO"])
    win[0] = 24
    d = link.call(["HELLO"])
    check(d.get("maxnets") == "5", "rxwin 0 after a cut reply: %r" % d)
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written]
    check(sent == [b"RXWIN", b"HELLO", b"HELLO", b"RXWIN", b"HELLO"], "rxwin 0 after a cut reply: %r" % sent)
    # A silent ESP32 (busy): RXWIN 0 is tried once, not before every request.
    port = FakePort(lambda req: None)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=0, log=lambda m: None)
    for _ in range(2):
        try:
            link.call(["HELLO"])
        except LinkError:
            pass
    sent = [w.split(b" ")[2].split(b"*")[0] for w in port.written]
    check(sent == [b"RXWIN"] + [b"HELLO"] * 6, "rxwin 0, silent: %r" % sent)
    # rxwin None (library use): no RXWIN at all.
    port = FakePort(lambda req: reply_to(req, ["OK", "1", "1.0.0", "XIAO", "5"]))
    Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100).call(["HELLO"])
    check(len(port.written) == 1, "rxwin None: %r" % port.written)

    # 13. --rxwin through a 7 s stall (bench, 2026-12-13): SYNC, then call_patient STATUS while the
    #     ESP32's loop is held up. What queues meanwhile is answered after the stall, back to back, a copy
    #     of the line just answered skipped (section 5); "+" lines get their piece. The client must leave
    #     at most one line's answer queued: no RXWIN, no new id, no second "+" during the silence, so
    #     nothing arrives in a burst larger than the window (no pacing warning) and the STATUS decodes.
    class StallEsp:
        def __init__(self, clock, stall_s):
            self.clock, self.stall_s = clock, stall_s
            self.until = None
            self.queue = []
            self.pacer = FakePacer(self.answer)
            self.lines = []

        def answer(self, line):
            _, tokens = parse_line(line, request=True)
            if tokens[0] == "SYNC":
                self.until = self.clock() + 0.6 + self.stall_s   # the attempt starts ~0.6 s later
                return reply_to(line, ["OK", "STARTED"])
            return reply_to(line, st)

        def __call__(self, line):
            self.lines.append((self.clock(), line))
            if self.until is not None and self.clock() < self.until:
                self.queue.append(line)
                return None
            return self.pacer(line)

        def release(self):
            out, prev = b"", None
            for line in self.queue:
                if line != prev or line.startswith(b"+"):
                    out += self.pacer(line) or b""
                prev = line
            self.queue, self.until = [], None
            return out

    class StallPort(FakePort):
        def read(self, n=1):
            esp = self.responder
            if esp.until is not None and self.clock() >= esp.until:
                self.rx += esp.release()
            return FakePort.read(self, n)

    for stall_s in (7.0, 7.8):
        clock = FakeClock()
        esp = StallEsp(clock, stall_s)
        port = StallPort(esp, clock)
        logs, quiet = [], []
        link = Link(port, clock=clock, sleep=clock.sleep, start_id=0x0200, rxwin=24, log=logs.append)
        try:
            check(link.call(["SYNC"])["result"] == "STARTED", "stall %.1f s: SYNC" % stall_s)
            clock.sleep(0.7)            # sync --wait asks STATUS a second later: inside the stall
            d = call_patient(link, ["STATUS"], on_quiet=lambda: quiet.append(1))
            check(d.get("ntp") == "pool.ntp.org", "stall %.1f s: STATUS decoded %r" % (stall_s, d))
        except (LinkError, ErReply) as e:
            check(False, "stall %.1f s: %s" % (stall_s, e))
        check(link.pacing_errors == 0, "stall %.1f s: pacing warnings %r" % (stall_s, logs))
        req = [(rid, tokens[0]) for rid, tokens in
               (parse_line(l, request=True) for _, l in esp.lines if l.startswith(b"TS1"))]
        check([c for _, c in req].count("RXWIN") == 1, "stall %.1f s: RXWIN more than once: %r" % (stall_s, req))
        ids = {rid for rid, c in req if c == "STATUS"}
        check(len(ids) == 1, "stall %.1f s: STATUS under %d ids" % (stall_s, len(ids)))
        check([c for _, c in req].count("STATUS") == 2, "stall %.1f s: STATUS sent %r" % (stall_s, req))
        check(sum(1 for _, l in esp.lines if l.startswith(b"+")) == 3,
              "stall %.1f s: '+' lines %r" % (stall_s, [l for _, l in esp.lines if l.startswith(b"+")]))
        check(quiet == [1], "stall %.1f s: on_quiet %r" % (stall_s, quiet))

    # 14. --rxwin, the rest of mono.lua's timeouts (section 6.2).
    def sent_cmds(lines):
        return [parse_line(l, request=True)[1][0] for l in lines if l.startswith(b"TS1")]

    def stall_link(stall_s=7.0, esp_cls=StallEsp):
        clock = FakeClock()
        esp = esp_cls(clock, stall_s)
        port = StallPort(esp, clock)
        link = Link(port, clock=clock, sleep=clock.sleep, start_id=0x0300, rxwin=24, log=lambda m: None)
        link.call(["STATUS"])           # the window is set
        return clock, esp, port, link
    # a. SYNC sent into a stall is never sent again (a copy would be a second start if the first was answered).
    clock, esp, port, link = stall_link()
    esp.until = clock() + 7.0
    try:
        check(link.call(["SYNC"])["result"] == "STARTED", "SYNC into a stall: result")
    except (LinkError, ErReply) as e:
        check(False, "SYNC into a stall: %s" % e)
    check(sent_cmds(l for _, l in esp.lines) == ["RXWIN", "STATUS", "SYNC"],
          "SYNC into a stall: sent %r" % sent_cmds(l for _, l in esp.lines))
    # b. RXWIN never answered (no ESP32, or one that stays silent): NoReply after the silence, and the
    #    request itself never goes out behind the unanswered RXWIN; RXWIN once more at most (the copy).
    port = FakePort(lambda req: None)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    t0 = port.clock()
    try:
        link.call(["STATUS"])
        check(False, "silent ESP32: no NoReply")
    except NoReply:
        pass
    check(sent_cmds(port.written) == ["RXWIN", "RXWIN"], "silent ESP32: sent %r" % sent_cmds(port.written))
    check(port.clock() - t0 >= SILENCE_S, "silent ESP32: gave up after %.1f s" % (port.clock() - t0))
    # c. RXWIN's answer damaged once: RXWIN again (it has the request's 3 tries), then the request.
    garble = [1]
    pacer = FakePacer(lambda req: reply_to(req, st))

    def bad_rxwin(req):
        if b" RXWIN " in req and garble[0]:
            garble[0] -= 1
            return b"TS1 0100 OK 2\x00\xff\n"
        return pacer(req)
    port = FakePort(bad_rxwin)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        check(link.call(["STATUS"]).get("ntp") == "pool.ntp.org", "damaged RXWIN reply: STATUS")
    except (LinkError, ErReply) as e:
        check(False, "damaged RXWIN reply: %s" % e)
    check(sent_cmds(port.written) == ["RXWIN", "RXWIN", "STATUS"],
          "damaged RXWIN reply: sent %r" % sent_cmds(port.written))

    # d. A piece lost after a stall: "lost" counts 12 s from the reply's last bytes, not from the request
    #    (mono.lua's cur.heard), so the stall doesn't eat into it.
    class LosePiece(StallEsp):
        def __call__(self, line):
            if line == b"+48\n" and getattr(self, "armed", False):
                self.armed = False
                self.lines.append((self.clock(), line))
                return None
            return StallEsp.__call__(self, line)
    clock, esp, port, link = stall_link(esp_cls=LosePiece)
    esp.until, esp.armed, esp.lines = clock() + 7.0, True, []
    try:
        check(link.call(["STATUS"]).get("ntp") == "pool.ntp.org", "piece lost after a stall: STATUS")
    except (LinkError, ErReply) as e:
        check(False, "piece lost after a stall: %s" % e)
    t48 = [t for t, l in esp.lines if l == b"+48\n"]
    t_rx = [t for t, l in esp.lines if b" RXWIN " in l]
    check(len(t48) >= 1 and len(t_rx) == 1 and t_rx[0] - t48[0] >= Link.LOST_S - 0.2,
          "piece lost after a stall: RXWIN again %.1f s after the lost piece's '+' (want >= %d)"
          % ((t_rx[0] - t48[0]) if len(t48) and len(t_rx) == 1 else -1, Link.LOST_S))
    # e. The silent copy is not one of the 3 tries, as in mono.lua (since 0.2.0; it counted before): silence,
    #    the copy, then bytes without a reply each time: RXWIN and the request twice more, then Garbled (not
    #    NoReply: the ESP32 answers, damaged).
    def silent_then(garbled):
        n_st = [0]

        def esp(req):
            if b" STATUS" in req:
                n_st[0] += 1
                if n_st[0] == 1:
                    return reply_to(req, st)        # the window is set: a STATUS that works
                if n_st[0] == 2:
                    return None                     # silent: the copy goes 1 s later
                if n_st[0] - 2 <= garbled:
                    return b"TS1 0000 OK \x00\xff\n"  # bytes, no reply (an overrun, noise)
                return reply_to(req, st)
            return reply_to(req, ["OK", "24"]) if b" RXWIN " in req else None
        port = FakePort(esp)
        link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
        link.call(["STATUS"])
        return port, link
    port, link = silent_then(99)
    try:
        link.call(["STATUS"])
        check(False, "silence, then garbled: no Garbled")
    except Garbled as e:
        check("garbled" in str(e) and "3 tries" in str(e), "silence, then garbled: %s" % e)
    except LinkError as e:
        check(False, "silence, then garbled: %r, not Garbled" % e)
    check(sent_cmds(port.written) == ["RXWIN", "STATUS", "STATUS", "STATUS", "RXWIN", "STATUS", "RXWIN", "STATUS"],
          "silence, then garbled: sent %r" % sent_cmds(port.written))
    # f. Bench, 2026-12-13: after the copy, one reception damaged by an overrun and one more unmatched: the
    #    third try gets the reply (with the copy counted, the second damaged one ended in "no answer").
    for garbled in (1, 2):
        port, link = silent_then(garbled)
        try:
            check(link.call(["STATUS"]).get("ok") == "1", "silence, copy, %d garbled: STATUS" % garbled)
        except LinkError as e:
            check(False, "silence, copy, %d garbled: %s" % (garbled, e))
        want = ["RXWIN", "STATUS", "STATUS", "STATUS"] + ["RXWIN", "STATUS"] * garbled
        check(sent_cmds(port.written) == want, "silence, copy, %d garbled: sent %r" % (garbled, sent_cmds(port.written)))
    # g. Noise alone (NMEA on a wrongly wired port), never a reply's start: NoReply, not Garbled.
    nmea = b"$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n"
    port = FakePort(lambda req: nmea)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        link.call(["STATUS"])
        check(False, "noise only: no error")
    except Garbled as e:
        check(False, "noise only: Garbled, want NoReply: %s" % e)
    except NoReply:
        pass
    # h. A damaged reply, then the ESP32 goes quiet (RXWIN still answered, the request never): the last try
    #    heard nothing, so NoReply; a reply's start at an earlier try is not enough (mono.lua: "No answer").
    n_h = [0]

    def damaged_then_quiet(req):
        if b" RXWIN " in req:
            return reply_to(req, ["OK", "24"])
        n_h[0] += 1
        return b"TS1 0000 OK \x00\xff\n" if n_h[0] == 1 else None
    port = FakePort(damaged_then_quiet)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        link.call(["STATUS"])
        check(False, "damaged, then quiet: no error")
    except Garbled as e:
        check(False, "damaged, then quiet: Garbled, want NoReply: %s" % e)
    except NoReply:
        pass
    # i. Damaged replies, then noise alone at the last try, RXWIN's own answer lost in it: Garbled, as
    #    mono.lua says (its cur.ts holds across the request's RXWIN steps); the RXWIN request() made inside
    #    the request kept what the request had heard (before, it started from "nothing heard": NoReply).
    n_i = [0]

    def damaged_then_noise(req):
        n_i[0] += 1
        if n_i[0] == 1:
            return reply_to(req, ["OK", "24"])  # the first RXWIN
        if n_i[0] <= 4:
            return b"TS1 0000 OK \x00\xff\n" if b" STATUS" in req else reply_to(req, ["OK", "24"])
        return nmea
    port = FakePort(damaged_then_noise)
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        link.call(["STATUS"])
        check(False, "damaged, then noise: no error")
    except Garbled:
        pass
    except LinkError as e:
        check(False, "damaged, then noise: %r, want Garbled" % e)

    # An RXWIN answered with another window is an error, not a silent "no reply".
    port = FakePort(lambda req: reply_to(req, ["OK", "32"]) if b"RXWIN" in req else reply_to(req, ["OK"]))
    link = Link(port, clock=port.clock, sleep=port.clock.sleep, start_id=0x0100, rxwin=24, log=lambda m: None)
    try:
        link.call(["UABORT"])
        check(False, "rxwin wrong window: no error")
    except LinkError as e:
        check("window 32" in str(e), "rxwin wrong window: %s" % e)

    return failures


def self_test():
    counts, failures = check_vectors()
    failures += client_checks()
    for f in failures:
        print("FAIL:", f)
    print("vectors: " + ", ".join("%s %d" % kv for kv in sorted(counts.items())))
    if failures:
        print("self-test FAILED (%d)" % len(failures))
        return 1
    print("self-test OK")
    return 0


if __name__ == "__main__":
    sys.exit(run_cli())
