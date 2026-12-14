#!/usr/bin/env python3
"""Plays the ESP32's part from a computer: NMEA for the radio's GPS port.

For the install-day check of the radio side alone, before the ESP32 goes in:
a USB-UART adapter (or a Flipper Zero's USB-UART Bridge at a fixed 9600) feeds
the RX pin of the radio's AUX port with the same sentences the firmware sends, GGA with
fix quality 0 and RMC, 10 pairs a second at 9600 8N1, but with a time that is
--offset seconds away from this computer's UTC clock (default +30 s), so a
correction is easy to see on the radio:

    python3 tools/send_nmea.py /dev/cu.usbmodemflip_XXXX1         # needs: pip install pyserial
    python3 tools/send_nmea.py /dev/ttyUSB0 --offset -45 --seconds 300
    python3 tools/send_nmea.py --self-test

Wiring: adapter TX -> 1 kOhm -> the port's RX, adapter GND -> the port's
GND; nothing else (never the port's 5V, never the adapter's power pins).
3.3 V levels only. The radio: that port = GPS, Adjust RTC ON. The radio corrects
its clock at its next once-a-minute check, 60-120 s after boot, if it is more
than 20 s off: so keep |offset| above 20 (it is refused otherwise).

The first --void seconds (default 5) are sent with RMC status V, as the
firmware does before NTP has synced. The 00:00 and 23:59 UTC minutes are sent
as V too (EdgeTX skips them anyway). Stop with Ctrl-C; afterwards set the
radio's clock back (or let the ESP32 do it).
"""
import argparse
import datetime as dt
import sys
import time

PERIOD_S = 0.1


def _cs(body):
    x = 0
    for c in body.encode("ascii"):
        x ^= c
    return "$%s*%02X\r\n" % (body, x)


def sentences(t, valid):
    """The GGA + RMC pair for UTC datetime `t`, as the firmware formats them."""
    hhmmss = "%02d%02d%02d.%02d" % (t.hour, t.minute, t.second, t.microsecond // 10000)
    if valid and ((t.hour == 0 and t.minute == 0) or (t.hour == 23 and t.minute == 59)):
        valid = False
    if not 2024 <= t.year <= 2099:
        valid = False
    ddmmyy = "%02d%02d%02d" % (t.day, t.month, t.year % 100)
    gga = _cs("GPGGA,%s,,,,,0,00,,,M,,M,," % hhmmss)
    rmc = _cs("GPRMC,%s,%s,,,,,,,%s,,,%s" % (hhmmss, "A" if valid else "V", ddmmyy, "A" if valid else "N"))
    return gga + rmc


def run(port, offset, seconds, void_s, now=lambda: dt.datetime.now(dt.timezone.utc),
        clock=time.monotonic, sleep=time.sleep, out=print):
    start = clock()
    nxt = start
    sent = 0
    last_shown = None
    while seconds <= 0 or clock() - start < seconds:
        t = now() + dt.timedelta(seconds=offset)
        valid = clock() - start >= void_s
        port.write(sentences(t, valid).encode("ascii"))
        sent += 1
        shown = (t.replace(microsecond=0), valid)
        if shown[0].second % 10 == 0 and shown != last_shown:
            out("%s  sending %s (status %s)" % (dt.datetime.now().strftime("%H:%M:%S"),
                                                 shown[0].strftime("%Y-%m-%d %H:%M:%S UTC"), "A" if valid else "V"))
            last_shown = shown
        nxt += PERIOD_S
        delay = nxt - clock()
        if delay > 0:
            sleep(delay)
        else:
            nxt = clock()   # fell behind: don't burst to catch up
    return sent


def self_test():
    sys.path.insert(0, __import__("os").path.dirname(__file__))
    import check_nmea  # the bench checker must accept what we send

    base = dt.datetime(2026, 6, 15, 12, 0, 0, tzinfo=dt.timezone.utc)

    class FakeClock:
        def __init__(self):
            self.t = 0.0

        def __call__(self):
            return self.t

        def sleep(self, s):
            self.t += s

    class Port:
        def __init__(self):
            self.data = b""

        def write(self, b):
            self.data += b

    ck, port = FakeClock(), Port()
    n = run(port, 30, 12, 5, now=lambda: base + dt.timedelta(seconds=ck.t), clock=ck, sleep=ck.sleep,
            out=lambda *_: None)
    assert 119 <= n <= 121, n
    lines = port.data.decode("ascii").split("\r\n")[:-1]
    assert len(lines) == 2 * n
    target = base + dt.timedelta(seconds=30)
    checker = check_nmea.Checker(now=lambda: target, live=False, quiet=True)
    for i, line in enumerate(lines):
        checker.feed(line, i * 0.05)
    checker.finish()
    assert not checker.errors, checker.errors
    v = checker.counts["RMC_V"]
    assert v in (50, 51) and checker.counts["RMC_A"] == n - v, checker.counts  # 5 s of V (float clock)
    assert lines[0].startswith("$GPGGA,120030.00,") and ",V," in lines[1], lines[:2]
    assert lines[-1].startswith("$GPRMC,12004") and ",A,,,,,,,150626,,,A*" in lines[-1], lines[-1]
    # The firmware's exact formatting (lib/tsync_core/src/nmea.cpp, test/test_nmea).
    assert sentences(dt.datetime(2026, 6, 15, 12, 0, 1, 230000), True) == (
        _cs("GPGGA,120001.23,,,,,0,00,,,M,,M,,") + _cs("GPRMC,120001.23,A,,,,,,,150626,,,A"))
    for hm in ((0, 0), (23, 59)):
        assert ",V," in sentences(dt.datetime(2026, 6, 15, hm[0], hm[1], 30), True)
    assert ",A," in sentences(dt.datetime(2026, 6, 15, 0, 1, 0), True)
    assert ",V," in sentences(dt.datetime(2100, 1, 1, 12, 0, 0), True)
    assert ",V," in sentences(dt.datetime(2023, 12, 31, 12, 0, 0), True)
    assert ",A," in sentences(dt.datetime(2024, 1, 1, 12, 0, 0), True)
    print("self-test OK")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", help="serial port of the adapter wired to the RX of the radio's GPS port")
    ap.add_argument("--offset", type=float, default=30, help="seconds added to this computer's UTC (default 30)")
    ap.add_argument("--seconds", type=float, default=300, help="how long to send (default 300; 0 = until Ctrl-C)")
    ap.add_argument("--void", type=float, default=5, help="seconds of status V first (default 5)")
    ap.add_argument("--baud", type=int, default=9600, help="default 9600 (what EdgeTX's GPS port starts at)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not a.port:
        ap.error("give the serial port")
    if abs(a.offset) <= 20:
        ap.error("--offset must be more than 20 s either way: EdgeTX ignores smaller errors")
    try:
        import serial  # pyserial
    except ImportError:
        sys.exit("pyserial is missing: pip install pyserial")
    with serial.Serial(a.port, a.baud) as port:
        try:
            n = run(port, a.offset, a.seconds, a.void)
        except KeyboardInterrupt:
            n = None
    print("stopped%s; set the radio's clock right again (or let the ESP32 do it)" %
          ("" if n is None else " after %d sentence pairs" % n))
    return 0


if __name__ == "__main__":
    sys.exit(main())
