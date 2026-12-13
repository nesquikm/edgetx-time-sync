#!/usr/bin/env python3
"""Bench checker for the ESP32's NMEA output, before it goes into the radio.

Wire the ESP32's TX (GPIO21) to the RX of any 3.3 V USB-UART adapter, and GND
to GND. Leave the adapter's TX and power pins unconnected; power the ESP32
from its own USB. Start the checker first, then power the ESP32, so the run
sees the whole V -> A sequence:

    python3 tools/check_nmea.py /dev/ttyUSB0          # needs: pip install pyserial
    python3 tools/check_nmea.py --file capture.txt    # a saved capture
    python3 tools/check_nmea.py --self-test

The same works on the Lua link's TX pin (GPIO6) of an NMEA build: in auto mode
(docs/lua-link.md section 1.1) it carries the same stream until a link client
sends its first valid request, and again 90 s after the last one. Nothing on
the link may talk meanwhile (don't run tools/lua_link.py at the same time).

It checks what EdgeTX v2.12 needs: valid uppercase checksums, GGA with fix
quality 0, GGA before RMC, no gap over 200 ms between bursts (EdgeTX changes
its GPS baud rate after ~200 ms with no byte at all; the gap is measured from
the end of one line to the estimated first byte of the next, i.e. the time
between line arrivals minus the next line's transmission time at --baud), RMC status V until NTP has synced,
and, once status is A, a UTC time within a few seconds of this computer's
clock, never in 2070 and never during the 00:00 / 23:59 UTC minutes. A live
run fails if no RMC with status A arrives within --seconds (the ESP32 never
reached NTP); status A before any V is only a warning (the run may have
started late).

With --file there are no timing checks and no comparison with this computer's
clock (the capture may be old); instead successive A times must not go
backwards, nor jump ahead while status stays A. A capture without any A is
only a warning, since it may be a deliberate capture of the V phase.

Junk before a "$" on the same line (the ESP32 ROM boot log is sent at 115200
and reads as garbage at 9600, with no newline before the first sentence) is
dropped, and the first RMC of a run is not checked for a GGA before it, so a
run started mid-stream or at power-up is not failed for that.
"""
import argparse
import datetime as dt
import sys
import time

MAX_GAP_S = 0.2
MAX_DRIFT_S = 5          # live: A time vs this computer's UTC clock
MAX_A_STEP_S = 5         # file: forward jump between A sentences with no V between
MAX_A_BACKSTEP_S = 1     # file: a resync may step the clock back a little
MIN_FIELDS = {"GGA": 15, "RMC": 13}  # what the firmware emits (lib/tsync_core/src/nmea.cpp)


def checksum_ok(line: str) -> bool:
    if not line.startswith("$") or "*" not in line:
        return False
    body, _, cs = line[1:].partition("*")
    if len(cs) != 2 or cs.upper() != cs:
        return False
    x = 0
    for c in body:
        x ^= ord(c)
    return f"{x:02X}" == cs


class Checker:
    """Feed lines with feed(); report() prints a summary and returns the exit code.

    live=True: a serial run (host-clock check, missing A is an error).
    live=False: a saved capture (A times checked against each other only).
    """

    def __init__(self, now=None, live=True, quiet=False, baud=9600):
        self.now = now or (lambda: dt.datetime.now(dt.timezone.utc))
        self.live = live
        self.baud = baud
        self.quiet = quiet
        self.errors = []      # (kind, message)
        self.warnings = []    # (kind, message)
        self.counts = {"GGA": 0, "RMC_V": 0, "RMC_A": 0, "other": 0}
        self.last_type = None
        self.last_t = None
        self.seen_void = False
        self.seen_active = False
        self.last_active_ts = None
        self.void_since_last_active = False

    def _say(self, *args):
        if not self.quiet:
            print(*args)

    def err(self, kind, msg):
        self.errors.append((kind, msg))
        self._say("ERROR:", msg)

    def warn(self, kind, msg):
        self.warnings.append((kind, msg))
        self._say("WARNING:", msg)

    def error_kinds(self):
        return {k for k, _ in self.errors}

    def warning_kinds(self):
        return {k for k, _ in self.warnings}

    def feed(self, line: str, t: float):
        """t: when the line's last byte arrived (time.monotonic(), seconds)."""
        line = line.strip()
        start = line.rfind("$")   # a sentence holds one "$"; anything before it is junk
        if start < 0:
            return
        # Silence before this line = arrival gap minus the time its own bytes
        # (plus CR LF, 10 bits each: 8N1) took on the wire.
        tx = (len(line) + 2) * 10 / self.baud
        line = line[start:]
        if self.last_t is not None and t - tx - self.last_t > MAX_GAP_S:
            self.err("gap", f"{1000 * (t - tx - self.last_t):.0f} ms of silence (> 200 ms) before: {line}")
        self.last_t = t
        if not checksum_ok(line):
            self.err("checksum", f"bad checksum: {line}")
            self.last_type = None   # unknown type: don't order-check the next one against it
            return
        f = line[1:].split("*")[0].split(",")
        kind = f[0][2:]
        if any(len(x) > 14 for x in f):
            self.err("long_field", f"field longer than 14 chars: {line}")
        if kind in MIN_FIELDS and len(f) < MIN_FIELDS[kind]:
            self.err("short", f"{kind} has {len(f)} fields, expected {MIN_FIELDS[kind]}: {line}")
            self.last_type = kind
            return
        if kind == "GGA":
            self.counts["GGA"] += 1
            if f[6] != "0":
                self.err("fix_quality", f"GGA fix quality is {f[6]!r}, expected '0': {line}")
        elif kind == "RMC":
            if self.last_type not in ("GGA", None):   # None: first sentence of the run
                self.err("order", f"RMC not preceded by GGA: {line}")
            status = f[2]
            if status == "V":
                self.counts["RMC_V"] += 1
                self.seen_void = True
                if self.seen_active:
                    self.void_since_last_active = True
                    self._say("note: back to V (skip minute or lost sync):", line)
            elif status == "A":
                self.counts["RMC_A"] += 1
                if not self.seen_active and not self.seen_void:
                    self.warn("a_before_v",
                              "first RMC is already A: the firmware starts with V after power-up; "
                              "start the checker before powering the ESP32 to see V -> A: " + line)
                self.seen_active = True
                self.check_active(f, line)
            else:
                self.err("status", f"RMC status {status!r}: {line}")
        else:
            self.counts["other"] += 1
        self.last_type = kind

    def check_active(self, f, line):
        hhmmss, ddmmyy = f[1], f[9]
        try:
            year = 2000 + int(ddmmyy[4:6])
            ts = dt.datetime(year, int(ddmmyy[2:4]), int(ddmmyy[0:2]), int(hhmmss[0:2]),
                             int(hhmmss[2:4]), int(hhmmss[4:6]), tzinfo=dt.timezone.utc)
            if len(hhmmss) > 6:
                ts += dt.timedelta(seconds=float("0" + hhmmss[6:]))
        except ValueError:
            self.err("unparseable", f"unparseable time/date: {line}")
            return
        if year >= 2070:
            self.err("year_2070", f"year {year}: the unsynced-1970 trap! {line}")
        if (ts.hour, ts.minute) in ((0, 0), (23, 59)):
            self.err("skip_minute", f"status A during a minute EdgeTX skips: {line}")
        if self.live:
            drift = abs((self.now() - ts).total_seconds())
            if drift > MAX_DRIFT_S:
                self.err("drift", f"time is {drift:.0f} s away from this computer's UTC clock: {line}")
        elif self.last_active_ts is not None:
            step = (ts - self.last_active_ts).total_seconds()
            if step < -MAX_A_BACKSTEP_S:
                self.err("backwards", f"A time went back {-step:.1f} s: {line}")
            elif step > MAX_A_STEP_S and not self.void_since_last_active:
                self.err("jump", f"A time jumped {step:.1f} s ahead with no V in between: {line}")
        self.last_active_ts = ts
        self.void_since_last_active = False

    def finish(self):
        """End-of-run checks; called by report()."""
        if self.counts["GGA"] == 0:
            self.err("no_gga", "no GGA seen: check wiring, baud (9600) and that GND is shared.")
        elif self.counts["RMC_V"] + self.counts["RMC_A"] == 0:
            self.err("no_rmc", "no RMC seen.")
        elif self.counts["RMC_A"] == 0:
            msg = "no status A seen: did the ESP32 reach NTP?"
            if self.live:
                self.err("no_active", msg + " (Wi-Fi credentials, router in range; try a longer --seconds)")
            else:
                self.warn("no_active", msg + " (fine if this capture is of the V phase only)")

    def report(self):
        self.finish()
        self._say(f"\nGGA: {self.counts['GGA']}  RMC V: {self.counts['RMC_V']}  "
                  f"RMC A: {self.counts['RMC_A']}  other: {self.counts['other']}  "
                  f"errors: {len(self.errors)}  warnings: {len(self.warnings)}")
        return 1 if self.errors else 0


def self_test():
    def cs(body):
        x = 0
        for c in body:
            x ^= ord(c)
        return f"${body}*{x:02X}"

    def gga(hhmmss):
        return cs(f"GPGGA,{hhmmss},,,,,0,00,,,M,,M,,")

    def rmc(hhmmss, status, ddmmyy="150626"):
        return cs(f"GPRMC,{hhmmss},{status},,,,,,,{ddmmyy},,,{'A' if status == 'A' else 'N'}")

    fixed = dt.datetime(2026, 6, 15, 12, 0, 1, tzinfo=dt.timezone.utc)

    def run(lines, live=True):
        c = Checker(now=lambda: fixed, live=live, quiet=True)
        for i, ln in enumerate(lines):
            c.feed(ln, i * 0.05)
        return c, c.report()

    def expect(c, code, want_code, errors=(), warnings=()):
        assert code == want_code, (code, c.errors, c.warnings)
        assert c.error_kinds() == set(errors), c.errors
        assert c.warning_kinds() == set(warnings), c.warnings

    # A healthy live run: V, then A, close to the host clock.
    c, code = run([gga("120000.00"), rmc("120000.00", "V"), gga("120000.20"), rmc("120000.20", "A")])
    expect(c, code, 0)

    # Every per-sentence error at once.
    bad = Checker(now=lambda: fixed, quiet=True)
    bad.feed(cs("GPGGA,120000.00,,,,,1,00,,,M,,M,,"), 0.0)        # fix quality 1
    bad.feed(rmc("000010.00", "A", "010170"), 0.5)                 # gap + 2070 + skip minute + drift
    bad.feed(cs("GPRMC,120000.00,X,,,,,,,150626,,,A"), 0.55)       # order + status
    bad.feed("$GPRMC,120000.00,A,,,,,,,150626,,,A*00", 0.6)       # bad checksum
    bad.feed(cs("GPGGA,120000.00,,,,,0,00,,,M,,M,,,ABCDEFGHIJKLMNO"), 0.7)  # long field
    expect(bad, bad.report(), 1,
           errors={"fix_quality", "gap", "year_2070", "skip_minute", "drift", "checksum",
                   "order", "status", "long_field"},
           warnings={"a_before_v"})

    # Live run that never leaves V: the device never reached NTP.
    c, code = run([gga("120000.00"), rmc("120000.00", "V"), gga("120000.10"), rmc("120000.10", "V")])
    expect(c, code, 1, errors={"no_active"})

    # GGA only, and nothing at all.
    c, code = run([gga("120000.00"), gga("120000.10")])
    expect(c, code, 1, errors={"no_rmc"})
    c, code = run([])
    expect(c, code, 1, errors={"no_gga"})

    # A before any V is flagged (warning: the checker may have started late).
    c, code = run([gga("120000.00"), rmc("120000.00", "A")])
    expect(c, code, 0, warnings={"a_before_v"})

    # Short sentences with a valid checksum are an error, not a crash.
    c, code = run([cs("GPGGA,120000.00"), gga("120000.00"), cs("GPRMC,120000.00,A"),
                   gga("120000.10"), rmc("120000.10", "V")])
    expect(c, code, 1, errors={"short", "no_active"})

    # An old capture passes in file mode (no host-clock check)...
    old = [gga("101010.00"), rmc("101010.00", "V", "010325"),
           gga("101010.10"), rmc("101010.10", "A", "010325"),
           gga("101010.20"), rmc("101010.20", "A", "010325"),
           gga("101011.20"), rmc("101011.20", "V", "010325"),     # lost sync
           gga("101530.00"), rmc("101530.00", "A", "010325")]     # big step, but after a V
    c, code = run(old, live=False)
    expect(c, code, 0)
    # ...but fails the same capture as a live run.
    c, code = run(old, live=True)
    expect(c, code, 1, errors={"drift"})

    # File mode: A times must not go backwards, nor jump while staying A.
    c, code = run([gga("101010.00"), rmc("101010.00", "V", "010325"),
                   gga("101010.10"), rmc("101010.10", "A", "010325"),
                   gga("101000.00"), rmc("101000.00", "A", "010325"),
                   gga("101100.00"), rmc("101100.00", "A", "010325")], live=False)
    expect(c, code, 1, errors={"backwards", "jump"})

    # Boot-log junk glued to the first sentence (no newline before it) is dropped,
    # including a stray "$" in the junk; a run that starts with RMC is not an order error.
    c, code = run(["\x8f\xfe$\x00rst:0x1 (POWERON)" + gga("120000.00"), rmc("120000.00", "V"),
                   gga("120000.20"), rmc("120000.20", "A")])
    expect(c, code, 0)
    c, code = run([rmc("120000.00", "V"), gga("120000.20"), rmc("120000.20", "A")])
    expect(c, code, 0)
    # ...but a later RMC without its GGA still is.
    c, code = run([gga("120000.00"), rmc("120000.00", "V"), rmc("120000.20", "A")])
    expect(c, code, 1, errors={"order"})

    # A corrupted GGA is a checksum error only: its RMC is not also an order error.
    bad_gga = gga("120000.20")[:-2] + "00"
    c, code = run([gga("120000.00"), rmc("120000.00", "V"), bad_gga, rmc("120000.20", "A")])
    expect(c, code, 1, errors={"checksum"})

    # The gap is silence on the wire: arrival gap minus the line's own transmission
    # time (40 bytes with CR LF at 9600 baud = 42 ms). 235 ms between arrivals is
    # 193 ms of silence (fine); 260 ms is 218 ms (too long).
    def timed(times):
        c = Checker(now=lambda: fixed, quiet=True)
        lines = [gga("120000.00"), rmc("120000.00", "V"), gga("120000.20"), rmc("120000.20", "A")]
        assert len(lines[3]) + 2 == 40, len(lines[3])
        for ln, t in zip(lines, times):
            c.feed(ln, t)
        return c, c.report()
    c, code = timed([0.0, 0.05, 0.10, 0.335])
    expect(c, code, 0)
    c, code = timed([0.0, 0.05, 0.10, 0.36])
    expect(c, code, 1, errors={"gap"})

    # File mode: a capture of the V phase only is a warning, not a failure.
    c, code = run([gga("101010.00"), rmc("101010.00", "V", "010325")], live=False)
    expect(c, code, 0, warnings={"no_active"})

    print("self-test OK")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", help="serial port of a USB-UART adapter listening to GPIO21 (or GPIO6)")
    ap.add_argument("--baud", type=int, default=9600)
    # A worst-case sync (two attempts, the 150 s window opening ~3 s after
    # power-up) ends ~165 s in: listen longer than that.
    ap.add_argument("--seconds", type=float, default=180, help="how long to listen (default 180)")
    ap.add_argument("--file", help="check a saved capture instead (no timing or host-clock checks)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if a.file:
        c = Checker(live=False)
        with open(a.file, encoding="ascii", errors="replace") as fh:
            for line in fh:
                c.feed(line, 0.0)
        return c.report()
    if not a.port:
        ap.error("give a serial port, --file or --self-test")
    try:
        import serial  # pyserial
    except ImportError:
        sys.exit("pyserial is missing: pip install pyserial")
    c = Checker(live=True, baud=a.baud)
    # Read whatever is waiting (at least 1 byte, or time out after 10 ms), so a
    # line's timestamp is not delayed waiting for a full block.
    with serial.Serial(a.port, a.baud, timeout=0.01) as s:
        end = time.monotonic() + a.seconds
        buf = b""
        while time.monotonic() < end:
            buf += s.read(max(1, s.in_waiting))
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                c.feed(raw.decode("ascii", errors="replace"), time.monotonic())
    return c.report()


if __name__ == "__main__":
    sys.exit(main())
