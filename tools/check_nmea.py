#!/usr/bin/env python3
"""Bench checker for the ESP32's NMEA output, before it goes into the radio.

Wire the ESP32's TX (GPIO21) to the RX of any 3.3 V USB-UART adapter, and GND
to GND. Leave the adapter's TX and power pins unconnected; power the ESP32
from its own USB. Then run:

    python3 tools/check_nmea.py /dev/ttyUSB0          # needs: pip install pyserial
    python3 tools/check_nmea.py --file capture.txt    # a saved capture
    python3 tools/check_nmea.py --self-test

It checks what EdgeTX v2.12 needs: valid uppercase checksums, GGA with fix
quality 0, GGA before RMC, no gap over 200 ms between bursts (EdgeTX changes
its GPS baud rate after ~200 ms of silence), RMC status V until NTP has synced,
and, once status is A, a UTC time within a few seconds of this computer's
clock, never in 2070 and never during the 00:00 / 23:59 UTC minutes.
"""
import argparse
import datetime as dt
import sys
import time

MAX_GAP_S = 0.2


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
    def __init__(self, now=None):
        self.now = now or (lambda: dt.datetime.now(dt.timezone.utc))
        self.errors = []
        self.counts = {"GGA": 0, "RMC_V": 0, "RMC_A": 0, "other": 0}
        self.last_type = None
        self.last_t = None
        self.seen_active = False

    def err(self, msg):
        self.errors.append(msg)
        print("ERROR:", msg)

    def feed(self, line: str, t: float):
        line = line.strip()
        if not line.startswith("$"):
            return
        if self.last_t is not None and t - self.last_t > MAX_GAP_S:
            self.err(f"gap of {1000 * (t - self.last_t):.0f} ms (> 200 ms) before: {line}")
        self.last_t = t
        if not checksum_ok(line):
            self.err(f"bad checksum: {line}")
            return
        f = line[1:].split("*")[0].split(",")
        kind = f[0][2:]
        if any(len(x) > 14 for x in f):
            self.err(f"field longer than 14 chars: {line}")
        if kind == "GGA":
            self.counts["GGA"] += 1
            if f[6] != "0":
                self.err(f"GGA fix quality is {f[6]!r}, expected '0': {line}")
        elif kind == "RMC":
            if self.last_type != "GGA":
                self.err(f"RMC not preceded by GGA: {line}")
            status = f[2]
            if status == "V":
                self.counts["RMC_V"] += 1
                if self.seen_active:
                    print("note: back to V (skip minute or lost sync):", line)
            elif status == "A":
                self.counts["RMC_A"] += 1
                self.seen_active = True
                self.check_active(f, line)
            else:
                self.err(f"RMC status {status!r}: {line}")
        else:
            self.counts["other"] += 1
        self.last_type = kind

    def check_active(self, f, line):
        hhmmss, ddmmyy = f[1], f[9]
        try:
            year = 2000 + int(ddmmyy[4:6])
            ts = dt.datetime(year, int(ddmmyy[2:4]), int(ddmmyy[0:2]), int(hhmmss[0:2]),
                             int(hhmmss[2:4]), int(hhmmss[4:6]), tzinfo=dt.timezone.utc)
        except ValueError:
            self.err(f"unparseable time/date: {line}")
            return
        if year >= 2070:
            self.err(f"year {year}: the unsynced-1970 trap! {line}")
        if (ts.hour, ts.minute) in ((0, 0), (23, 59)):
            self.err(f"status A during a minute EdgeTX skips: {line}")
        drift = abs((self.now() - ts).total_seconds())
        if drift > 5:
            self.err(f"time is {drift:.0f} s away from this computer's UTC clock: {line}")

    def report(self):
        print(f"\nGGA: {self.counts['GGA']}  RMC V: {self.counts['RMC_V']}  "
              f"RMC A: {self.counts['RMC_A']}  other: {self.counts['other']}  errors: {len(self.errors)}")
        if self.counts["GGA"] == 0:
            print("No GGA seen: check wiring, baud (9600) and that GND is shared.")
        return 0 if not self.errors and self.counts["GGA"] else 1


def self_test():
    def cs(body):
        x = 0
        for c in body:
            x ^= ord(c)
        return f"${body}*{x:02X}"

    fixed = dt.datetime(2026, 6, 15, 12, 0, 1, tzinfo=dt.timezone.utc)
    good = Checker(now=lambda: fixed)
    good.feed(cs("GPGGA,120000.00,,,,,0,00,,,M,,M,,"), 0.0)
    good.feed(cs("GPRMC,120000.00,V,,,,,,,150626,,,N"), 0.05)
    good.feed(cs("GPGGA,120000.20,,,,,0,00,,,M,,M,,"), 0.2)
    good.feed(cs("GPRMC,120000.20,A,,,,,,,150626,,,A"), 0.25)
    assert not good.errors, good.errors
    bad = Checker(now=lambda: fixed)
    bad.feed(cs("GPGGA,120000.00,,,,,1,00,,,M,,M,,"), 0.0)        # fix quality 1
    bad.feed(cs("GPRMC,000010.00,A,,,,,,,010170,,,A"), 0.5)       # gap + 2070 + skip minute
    bad.feed("$GPRMC,120000.00,A,,,,,,,150626,,,A*00", 0.6)       # bad checksum
    assert len(bad.errors) >= 5, bad.errors
    print("self-test OK")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", help="serial port of a USB-UART adapter listening to GPIO21")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--seconds", type=float, default=90, help="how long to listen (default 90)")
    ap.add_argument("--file", help="check a saved capture instead (no timing checks)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    c = Checker()
    if a.file:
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
    with serial.Serial(a.port, a.baud, timeout=0.05) as s:
        end = time.monotonic() + a.seconds
        buf = b""
        while time.monotonic() < end:
            buf += s.read(256)
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                c.feed(raw.decode("ascii", errors="replace"), time.monotonic())
    return c.report()


if __name__ == "__main__":
    sys.exit(main())
