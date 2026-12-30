#!/usr/bin/env python3
"""Bench test of the radio tool's firmware update: the REAL Lua (radio/SCRIPTS/TOOLS/TimeSync/link.lua and
update.lua, driven as color.lua drives them by test/hw/lbench.lua) on a host Lua 5.3 built like EdgeTX's
(LUA_32BITS), against a REAL ESP32 on a serial port (docs/bench-test.md (f)).

The host Lua runs test/hw/edgetx_shim.lua (the EdgeTX API a standalone script uses) in lockstep with this
script, which plays the radio's hardware in real time: getTime() is the wall clock in 10 ms ticks, run() is
called every --period-ms (50, like the colour GUI), received bytes go into the shim's 512-byte receive ring
(DMA semantics: overruns wrap silently), and what the script writes goes through a model of EdgeTX's LUA-port
transmit FIFO (511 usable bytes, overflow DROPPED and counted) drained at 115200 baud (11.52 bytes/ms).

    tools/lua_bench.py run /dev/cu.usbserial-XXXX --image firmware-xiao_esp32c3.bin [--old-image older.bin]
    tools/lua_bench.py run --emu                      # against test/hw/esp32_emu.cpp on a pseudo-terminal
    tools/lua_bench.py screens /dev/cu.usbserial-XXXX [--screen sync]   # the REAL tool's screens, headless
    tools/lua_bench.py screens --emu [--scan-ms 7800 --join-hold-ms 380]
    tools/lua_bench.py emu [--trial-s 20] [--busy-s 8]  # just the emulator: prints its PTY, Ctrl-C ends it
    tools/lua_bench.py image OUT.bin --version 0.3.0+emu [--board XIAO] [--size 935000]
    tools/lua_bench.py sd DIR --image F.bin [--cancel-at N] [--mode info]   # an SD tree for test/edgetx/bridge.sh

Scenarios (--scenario, repeatable; default: all, in this order; each one is a fresh run of the tool):
  normal           install --image; expect "updated", then UINFO: the new version, boot NEW, no session
  cancel           press Cancel at --cancel-at % (30); expect "cancelled", the old version, no session
  cut-short        stop relaying bytes (both ways) at --cut-at % (40) for --cut-short-s (3); expect "updated"
                   after at least one restart of the data pipeline
  cut-long         the same for --cut-long-s (20, longer than the 5 restarts allow); expect "failed", and once
                   the link is back: the old version, no session
  flip             one byte of the image flipped on the "SD"; expect "failed" (damaged: ER HASH at UEND)
  trunc            the image cut short by 1000 bytes; expect "failed" (damaged)
  wrong-board      the image's descriptor says SUPERMINI; expect the tool to refuse it before sending anything
  wrong-board-esp  the same file sent anyway (a driver override the tool doesn't have); expect the ESP32's
                   ER IMAGE BOARD after the head, "failed", no session
  downgrade        install --old-image (default: --image again); expect "updated" to its version
  upgrade          install --image again; expect "updated"
  no-confirm       install --old-image (or --image), leave the tool the moment UAPPLY is answered, send
                   nothing for --trial-s (300) + 10 s, then HELLO/UINFO: expect the version from before and
                   boot RB (the ESP32 rolled back by itself)
Every scenario prints its log, a PASS/FAIL verdict from the tool's own result and a follow-up HELLO/UINFO, and
the data phase's throughput (from UBEGIN's answer; the wait before it is printed apart).

`screens` runs radio/SCRIPTS/TOOLS/TimeSync/main.lua itself (color.lua with an lvgl mock, or mono.lua and its
pages with an lcd mock and a 32-byte ring: test/hw/screen_mock.lua), presses buttons or keys from a script and
prints what each screen shows over time (scenarios: SCREENS below; docs/bench-test.md (f)).
"""
import argparse
import errno
import fcntl
import hashlib
import os
import pathlib
import select
import shutil
import subprocess
import sys
import termios
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOL_DIR = os.path.join(ROOT, "radio", "SCRIPTS", "TOOLS", "TimeSync")
HW = os.path.join(ROOT, "test", "hw")
SD_TOOL = "/SCRIPTS/TOOLS/TimeSync/"
SD_UPDATE = SD_TOOL + "update/"
SCENARIOS = ["normal", "cancel", "cut-short", "cut-long", "flip", "trunc", "wrong-board", "wrong-board-esp",
             "downgrade", "upgrade", "no-confirm"]
BAUD_BYTES_PER_S = 11520.0
TX_FIFO = 511
STEP_LIMIT_S = 10.0  # one init()/run() of the Lua taking longer than this is a hang: the run is killed


# ------------------------------------------------------------------------------------------ images
def make_image(version, board="XIAO", variant="NMEA", size=200000, seed=1):
    """A synthetic app image that passes every check of docs/lua-link.md section 7.1 and the ESP32's
    SHA-256 check: the head, pseudo-random filler, its SHA-256 appended."""
    import random
    rnd = random.Random(seed)
    body = bytearray(rnd.randbytes(size - 32))
    body[0], body[1] = 0xE9, 3
    body[12:14] = (0x0005).to_bytes(2, "little")
    body[23] = 1
    body[24:28] = (0x3C000020).to_bytes(4, "little")
    body[28:32] = (0x2000).to_bytes(4, "little")
    body[32:36] = (0xABCD5432).to_bytes(4, "little")
    body[288:352] = ("TSYNC-IMAGE 1 %s %s %s" % (board, variant, version)).encode().ljust(64, b"\0")
    return bytes(body) + hashlib.sha256(bytes(body)).digest()


def image_desc(img):
    d = img[288:352].split(b"\0", 1)[0].decode("ascii", "replace").split(" ")
    if len(d) != 5 or d[0] != "TSYNC-IMAGE":
        return None
    return {"board": d[2], "variant": d[3], "version": d[4]}


def with_board(img, board):
    """The same image built for another board: its descriptor rewritten, its SHA-256 made right again."""
    d = image_desc(img)
    body = bytearray(img[:-32])
    body[288:352] = ("TSYNC-IMAGE 1 %s %s %s" % (board, d["variant"], d["version"])).encode().ljust(64, b"\0")
    return bytes(body) + hashlib.sha256(bytes(body)).digest()


def flipped(img, at=None):
    b = bytearray(img)
    at = len(b) // 2 if at is None else at
    b[at] ^= 0x01
    return bytes(b)


# --------------------------------------------------------------------------------------- SD card
def make_sd(sd, files, cfg):
    """An SD tree: the tool's link.lua and update.lua, the driver, its config, and files in update/."""
    tool = os.path.join(sd, SD_TOOL.strip("/"))
    upd = os.path.join(sd, SD_UPDATE.strip("/"))
    if os.path.isdir(upd):
        shutil.rmtree(upd)
    os.makedirs(upd, exist_ok=True)
    for f in ("link.lua", "update.lua"):
        shutil.copyfile(os.path.join(TOOL_DIR, f), os.path.join(tool, f))
    shutil.copyfile(os.path.join(HW, "lbench.lua"), os.path.join(tool, "lbench.lua"))
    for name in os.listdir(tool):  # EdgeTX may load an older compiled copy
        if name.endswith(".luac"):
            os.remove(os.path.join(tool, name))
    for name, data in files.items():
        with open(os.path.join(upd, name), "wb") as fh:
            fh.write(data)
    with open(os.path.join(tool, "lbench_cfg.lua"), "w") as fh:
        fh.write("return {\n")
        for k, v in cfg.items():
            if isinstance(v, bool):
                fh.write("  %s = %s,\n" % (k, "true" if v else "false"))
            elif isinstance(v, (int, float)):
                fh.write("  %s = %d,\n" % (k, v))
            else:
                fh.write("  %s = %r,\n" % (k, v))
        fh.write("}\n")


# ------------------------------------------------------------------------------------ the serial line
def open_tty(path):
    """Raw 115200 8N1, no flow control, non-blocking (a USB-UART adapter, a Flipper bridge or a pty)."""
    try:
        fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        if e.errno == errno.EBUSY:  # Linux refuses the open itself while another holder has TIOCEXCL set
            raise SystemExit("%s is in use by another program (%s)" % (path, e))
        raise
    try:
        # nobody else on the line meanwhile (lua_link.py, a terminal, another bench run): an advisory lock, as
        # pyserial's exclusive=True takes, and TIOCEXCL so that a later open() of the device fails
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if hasattr(termios, "TIOCEXCL"):
            fcntl.ioctl(fd, termios.TIOCEXCL)
    except OSError as e:
        os.close(fd)
        raise SystemExit("%s is in use by another program (%s)" % (path, e))
    a = termios.tcgetattr(fd)
    a[0] = 0                                                  # iflag: no translation, no XON/XOFF
    a[1] = 0                                                  # oflag: raw
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL       # cflag: 8N1, no RTS/CTS
    a[3] = 0                                                  # lflag: no echo, no canonical mode
    a[4] = a[5] = termios.B115200
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def close_tty(fd):
    """Gives the device back: TIOCEXCL cleared explicitly (some drivers keep it while another holder, such as the
    emulator's own end of the pty, has the device open), then closed."""
    try:
        if hasattr(termios, "TIOCNXCL"):
            fcntl.ioctl(fd, termios.TIOCNXCL)
    except OSError:
        pass
    os.close(fd)


class Radio:
    """One run of the tool: the host Lua in lockstep, the radio's serial hardware in real time."""

    def __init__(self, fd, sd, lua, period_ms=50, ring=512, out=sys.stdout, wire=None, gps_mode=False):
        self.fd, self.sd, self.lua, self.period = fd, sd, lua, period_ms / 1000.0
        self.gps_mode = gps_mode  # the shim's getTxGPS (a radio with GPS mode) for the screens
        self.ring, self.out = ring, out
        self.wire = wire  # a text file: every byte read ("<") and written (">"), with the wall-clock time

    def _wire(self, way, data):
        if self.wire is not None and data:
            self.wire.write("%.4f %s %r\n" % (time.time(), way, bytes(data)))

    def run(self, limit_s, cut_at=None, cut_s=0.0, log_prefix="    ", script=None, screen=None, events=None,
            on_screen=None):
        """script: the tool on the SD card (lbench.lua); screen: "color" or "mono" runs it with the screen mock
        (test/hw/screen_mock.lua); events(elapsed_s) -> the step's event token or None, once per run() step;
        on_screen(elapsed_s, text) each time the screen's text changes. Ends when run() returns non-zero, the
        limit passes, or events() returns "END"."""
        cmd = [self.lua, os.path.join(HW, "edgetx_shim.lua"), self.sd, script or SD_TOOL + "lbench.lua",
               str(self.ring)] + ([screen] if screen else [])
        env = dict(os.environ, TSYNC_GPS_MODE="1" if self.gps_mode else "0")
        p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1, env=env)
        kv, logs = {}, []
        st = {"tx_drops": 0, "rx_overruns": 0, "rx_overruns_before": 0, "runs": 0, "late_runs": 0, "max_fifo": 0,
              "cut": None, "rx_bytes": 0, "tx_bytes": 0}
        fifo = bytearray()
        rx = bytearray()
        t0 = time.monotonic()
        base = 50000  # the radio has been on for 500 s
        last = t0
        credit = 0.0
        nxt = t0
        first = True
        progress = 0
        try:
            while True:
                now = time.monotonic()
                if now - t0 > limit_s:
                    logs.append("bench: time limit (%d s)" % limit_s)
                    kv.setdefault("end_reason", "bench time limit")
                    break
                cutting = st["cut"] is not None and st["cut"][0] <= now < st["cut"][1]
                try:
                    data = os.read(self.fd, 4096)
                except (BlockingIOError, InterruptedError):
                    data = b""
                if data:
                    self._wire("<" if not cutting else "< (cut)", data)
                if data and not cutting:
                    rx += data
                    st["rx_bytes"] += len(data)
                # the UART drains the TX FIFO at 115200 baud
                credit = credit + (now - last) * BAUD_BYTES_PER_S if fifo else 0.0
                last = now
                n = min(int(credit), len(fifo))
                if n > 0:
                    chunk = bytes(fifo[:n])
                    del fifo[:n]
                    credit -= n
                    if not cutting:
                        try:
                            w = os.write(self.fd, chunk)
                        except BlockingIOError:
                            w = 0
                        self._wire(">", chunk[:w])
                        if w < len(chunk):  # the OS buffer is full: it goes out later (never on a real UART)
                            fifo[0:0] = chunk[w:]
                if now >= nxt:
                    ticks = base + int((now - t0) * 100)
                    ev = events(now - t0) if (events and not first) else None
                    if ev == "END":
                        kv.setdefault("end_reason", "script done")
                        break
                    p.stdin.write("%s %d %s%s\n" % ("I" if first else "R", ticks, rx.hex().upper() or "-",
                                                     " " + ev if ev else ""))
                    p.stdin.flush()
                    first = False
                    rx = bytearray()
                    # a hang in the Lua (an endless loop in update.lua) would block readline() forever
                    hang = threading.Timer(STEP_LIMIT_S, p.kill)
                    hang.start()
                    while True:
                        line = p.stdout.readline()
                        if not line:
                            hang.cancel()
                            raise RuntimeError("the Lua process ended (or hung for %.0f s in one step)"
                                               % STEP_LIMIT_S)
                        line = line.rstrip("\n")
                        if line.startswith("L "):
                            logs.append(line[2:])
                            print(log_prefix + line[2:], file=self.out, flush=True)
                        elif line.startswith("S "):
                            text = "" if line[2:] == "-" else bytes.fromhex(line[2:]).decode("latin-1")
                            if on_screen:
                                on_screen(now - t0, text)
                        elif line.startswith("K "):
                            k, _, v = line[2:].partition(" ")
                            kv[k] = v
                        elif line.startswith("E "):
                            _, ret, txh, prog, ovr = line.split(" ")
                            break
                    hang.cancel()
                    st["runs"] += 1
                    if st["runs"] == 1:
                        # what came while nothing read the ring (auto mode's NMEA junk before the tool opened):
                        # laps then are expected, as on a radio; from init()'s drain on none may happen
                        st["rx_overruns_before"] = int(ovr)
                    st["rx_overruns"] = int(ovr) - st["rx_overruns_before"]
                    progress = int(prog)
                    if txh != "-":
                        tx = bytes.fromhex(txh)
                        st["tx_bytes"] += len(tx)
                        room = TX_FIFO - len(fifo)
                        if len(tx) > room:
                            st["tx_drops"] += len(tx) - room
                            tx = tx[:room]
                        fifo += tx
                        st["max_fifo"] = max(st["max_fifo"], len(fifo))
                    if cut_at is not None and st["cut"] is None and progress >= cut_at:
                        st["cut"] = (now, now + cut_s)
                        msg = "bench: link cut at %d%% for %.0f s (no byte relayed either way)" % (progress, cut_s)
                        logs.append(msg)
                        print(log_prefix + msg, file=self.out, flush=True)
                    if int(ret) != 0:
                        break
                    nxt += self.period
                    if nxt < now:
                        st["late_runs"] += 1
                        nxt = now + self.period
                time.sleep(0.0005)
        finally:
            try:
                p.stdin.close()
            except OSError:
                pass
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        st["elapsed_s"] = time.monotonic() - t0
        return kv, logs, st


# ------------------------------------------------------------------------------------- scenarios
def verdict(name, kv, image_version, before_fw):
    """(ok, reasons) from the tool's reported result and the follow-up UINFO."""
    bad = []
    kind, text = kv.get("result_kind"), kv.get("result_text", "")

    def want(cond, what):
        if not cond:
            bad.append(what)

    after_fw, after_boot, after_sess = kv.get("after_fw"), kv.get("after_boot"), kv.get("after_sess")
    if name in ("normal", "upgrade", "downgrade", "cut-short"):
        want(kind == "updated", "result %s, want updated" % kind)
        if name != "cut-short":
            # an untouched line needs no restart: one means the sender's pacing (sector chunks, the TX FIFO)
            # lost lines in the ESP32's RX FIFO, which the restarts hide at a lower rate
            want(kv.get("restarts") == "0", "%s restart(s) of the data pipeline on an untouched line"
                 % kv.get("restarts"))
        want(after_fw == image_version, "UINFO fw %s, want %s" % (after_fw, image_version))
        want(after_boot == "NEW", "UINFO boot %s, want NEW" % after_boot)
        want(after_sess == "IDLE", "UINFO sess %s, want IDLE" % after_sess)
        if name == "cut-short":
            want(int(kv.get("restarts", "0")) >= 1, "no restart of the data pipeline after the cut")
    elif name in ("cancel", "cut-long", "flip", "trunc", "wrong-board-esp"):
        want_kind = "cancelled" if name == "cancel" else "failed"
        want(kind == want_kind, "result %s, want %s" % (kind, want_kind))
        want(after_fw == before_fw, "UINFO fw %s, want the old %s" % (after_fw, before_fw))
        want(after_sess == "IDLE", "UINFO sess %s, want IDLE" % after_sess)
        if name in ("flip", "trunc"):
            want("damaged" in text, "result text %r, want the damaged-file message" % text)
        if name == "wrong-board-esp":
            want("another board" in text, "result text %r, want the ESP32's ER IMAGE BOARD" % text)
        if name == "cut-long":
            want("No progress" in text, "result text %r, want the no-progress give-up" % text)
    elif name == "wrong-board":
        want(kind == "refused", "result %s, want refused by the tool" % kind)
        want("SUPERMINI" in (kv.get("tool_refused") or ""), "refusal %r" % kv.get("tool_refused"))
        want(after_fw == before_fw, "UINFO fw %s, want %s" % (after_fw, before_fw))
    return not bad, bad


def print_kv(kv, out):
    keys = ["result_kind", "result_text", "before_fw", "before_boot", "after_hello_fw", "after_fw", "after_boot",
            "after_sess", "lines", "restarts", "max_fifo", "line_bytes", "notes", "ubegins", "t_start_ms",
            "t_data_start_ms", "t_data_end_ms", "t_end_ms", "elapsed_ms", "end_reason", "tool_refused"]
    for k in keys:
        if k in kv:
            print("    %-16s %s" % (k, kv[k]), file=out)


def throughput(kv, size):
    """(bytes/s, data-phase seconds, begin-phase wait in seconds) of a run's kv, from UBEGIN's answer
    (t_data_start_ms) to the end of the data phase: the wait before it (ER BUSY while a sync runs, a
    silence) is not transfer time. A kv without t_data_start_ms (an older lbench.lua) counts from
    t_start_ms, and the wait is None. (None, None, None) without a data phase."""
    try:
        t_end = int(kv["t_data_end_ms"])
        start = int(kv["t_start_ms"])
    except (KeyError, ValueError):
        return None, None, None
    wait = None
    if kv.get("t_data_start_ms"):
        try:
            data = int(kv["t_data_start_ms"])
            wait, start = (data - start) / 1000.0, data
        except ValueError:
            pass
    ms = t_end - start
    if ms <= 0:
        return None, None, wait
    return size / (ms / 1000.0), ms / 1000.0, wait


def run_scenarios(a, port, new_img, old_img, out=sys.stdout):
    fd = open_tty(port)
    sd = a.sd
    radio = Radio(fd, sd, a.lua, a.period_ms, out=out)
    results = []
    new_v = image_desc(new_img)["version"]
    old_v = image_desc(old_img)["version"]
    try:
        for name in a.scenario or SCENARIOS:
            cfg = {"mode": "update", "file": "fw.bin", "followup_s": 40}
            img, version = new_img, new_v
            cut_at, cut_s = None, 0.0
            if name == "cancel":
                cfg["cancel_at"] = a.cancel_at
            elif name == "cut-short":
                cut_at, cut_s = a.cut_at, a.cut_short_s
            elif name == "cut-long":
                cut_at, cut_s = a.cut_at, a.cut_long_s
            elif name == "flip":
                img = flipped(new_img)
            elif name == "trunc":
                img = new_img[:-1000]
            elif name in ("wrong-board", "wrong-board-esp"):
                img = with_board(new_img, "SUPERMINI" if image_desc(new_img)["board"] != "SUPERMINI" else "XIAO")
                cfg["force"] = name == "wrong-board-esp"
            elif name in ("downgrade", "no-confirm"):
                img, version = old_img, old_v
                cfg["exit_at_apply"] = name == "no-confirm"
            elif name not in ("normal", "upgrade"):
                raise SystemExit("unknown scenario " + name)
            make_sd(sd, {"fw.bin": img}, cfg)
            print("\n=== %s: %s (%d bytes, version %s)" % (name, "fw.bin", len(img), version),
                  file=out, flush=True)
            limit = len(img) / 2500.0 + 120 + (cut_s or 0)
            kv, logs, st = radio.run(limit, cut_at, cut_s)
            before_fw = kv.get("before_fw")
            if name == "no-confirm":
                ok1 = kv.get("result_kind") == "exited"
                wait = a.trial_s + 10
                print("    bench: nothing sent for %d s (the trial is %d s)..." % (wait, a.trial_s),
                      file=out, flush=True)
                t_end = time.monotonic() + wait
                while time.monotonic() < t_end:  # keep reading so nothing piles up in the OS buffer
                    try:
                        os.read(fd, 4096)
                    except (BlockingIOError, InterruptedError):
                        pass
                    time.sleep(0.05)
                make_sd(sd, {"fw.bin": img}, {"mode": "info", "followup_s": 40})
                kv2, logs2, st2 = radio.run(120)
                kv.update({k: v for k, v in kv2.items() if k.startswith("after_")})
                bad = [] if ok1 else ["result %s, want exited right after UAPPLY" % kv.get("result_kind")]
                if kv.get("after_fw") != before_fw:
                    bad.append("UINFO fw %s, want the old %s (rolled back)" % (kv.get("after_fw"), before_fw))
                if kv.get("after_boot") != "RB":
                    bad.append("UINFO boot %s, want RB" % kv.get("after_boot"))
                ok = not bad
            else:
                ok, bad = verdict(name, kv, version, before_fw)
            print_kv(kv, out)
            if st["tx_drops"] or st["rx_overruns"]:
                bad.append("radio model: %d TX bytes dropped, %d RX ring overruns"
                           % (st["tx_drops"], st["rx_overruns"]))
                ok = False
            rate, secs, wait = throughput(kv, len(img))
            extra = ""
            if rate and kv.get("result_kind") == "updated":
                extra = "  data phase %.1f s, %.0f B/s" % (secs, rate)
                if wait is not None:
                    extra += " (after %.1f s waiting for UBEGIN%s)" % (
                        wait, ", sent %s times" % kv["ubegins"] if kv.get("ubegins", "1") != "1" else "")
            print("    radio: %d run() calls, %d late, max TX FIFO %d bytes, %d TX drops, %d RX overruns%s"
                  % (st["runs"], st["late_runs"], st["max_fifo"], st["tx_drops"], st["rx_overruns"], extra), file=out)
            print("%s %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else ": " + "; ".join(bad)), file=out, flush=True)
            results.append((name, ok, rate if kv.get("result_kind") == "updated" else None))
    finally:
        close_tty(fd)
    print("\n=== summary", file=out)
    for name, ok, rate in results:
        print("%s %-16s%s" % ("PASS" if ok else "FAIL", name, "  %.0f B/s" % rate if rate else ""), file=out)
    return all(ok for _, ok, _ in results)


# ----------------------------------------------------------------------------------- the tool's screens
# Each scenario is a fresh run of the REAL tool (main.lua -> color.lua or mono.lua and its pages) on the screen
# mock (test/hw/screen_mock.lua), driven by a script of steps:
#   ("wait", text, s)   until the screen shows text (a substring), at most s seconds (else the scenario fails)
#   ("press", text)     a colour button with that text      ("key", "ENTER"|"EXIT"|"NEXT"|"PREV")  a mono key
#   ("menu", n) / ("confirm",)  answer the open lvgl.menu / lvgl.confirm      ("sleep", s)  let it run
# and checks over the whole run: "want" texts that must have shown at some point, "never" texts that must not.
# Steps and "want" texts hold on any ESP32; "emu_want" texts (the emulator's own networks and scan) are checked
# only with --emu (bench, 2026-12-13: nets and scan wanted the fixture's SSIDs, so they could pass only there).
#
# How long a sync may take to show "done", from the firmware's limits (src/config.h): once the screen says
# "joining Wi-Fi", the join takes up to TSYNC_WIFI_JOIN_TIMEOUT_S (10 s; 1-2 s normally), NTP up to
# TSYNC_NTP_TIMEOUT_S (30 s; a few seconds normally), and the next STATUS poll up to ~2 s (STATUS_EVERY): 42 s, 45
# with margin. So a sync wait fails only on an attempt that failed (it is then retried 30 s later, which is not
# waited for). Before the join shows, the boot's sync attempt also runs its scan (up to ~8 s): 53 s from its start.
# (Before 0.2.0 the colour sync waited 15 s and failed on any NTP that needed lwIP's 15 s failover.)
SYNC_DONE_AFTER_JOIN_S = 10 + 30 + 2 + 3
SYNC_DONE_AFTER_START_S = 8 + SYNC_DONE_AFTER_JOIN_S
SILENCE_TEXT = {"color": "Sync attempt starting", "mono": "doesn't answer while it scans"}
NO_ANSWER = {"color": "No answer from the ESP32", "mono": "stopped answering"}
SCREENS = {
    "status": dict(kind="color", desc="Status, idle: the rows fill in and stay",
                   steps=[("wait", "Clock: synced", 10), ("sleep", 6)],
                   want=["ESP32 firmware", "Sync schedule:", "NTP server:"], never=[NO_ANSWER["color"]]),
    "sync": dict(kind="color", desc="Sync now: the silence while the attempt starts reads as one, never as no answer",
                 steps=[("wait", "Clock: synced", 15), ("press", "Sync now"), ("wait", "Sync started", 5),
                        ("wait", SILENCE_TEXT["color"], 6), ("wait", "Sync schedule: joining Wi-Fi", 15),
                        ("wait", "Sync schedule: done", SYNC_DONE_AFTER_JOIN_S), ("sleep", 3)],
                 want=[SILENCE_TEXT["color"], "Sync schedule: joining Wi-Fi"], never=[NO_ANSWER["color"]]),
    "nets": dict(kind="color", desc="Networks: the saved list",
                 steps=[("wait", "Clock: synced", 15), ("press", "Networks"), ("wait", "Add from scan", 5),
                        ("wait", "1. ", 10), ("sleep", 4)],
                 want=["Networks (tried top first)", "1. "], emu_want=["1. home", "cafe"],
                 never=[NO_ANSWER["color"]]),
    "scan": dict(kind="color", desc="Add from scan: SCAN runs, the list comes, one is picked",
                 steps=[("wait", "Clock: synced", 15), ("press", "Networks"), ("wait", "Add from scan", 5),
                        ("press", "Add from scan"), ("wait", "Choose a network", 20), ("press", "Choose a network"),
                        ("wait", "## menu", 3), ("menu", 2), ("wait", "Add a network", 3),
                        ("wait", "Network: ", 1), ("sleep", 1)],
                 want=["Add from scan", "Choose a network", "Add a network"],
                 emu_want=["neighbour-5G", "Network: cafe"],
                 # the pick fills the name in (a fixed "Network: <ssid>" line); the typed-name field would mean
                 # the pick was lost, which "Add a network" alone can't tell on a device
                 never=[NO_ANSWER["color"], "Network name (SSID):"]),
    "test": dict(kind="color", desc="Test: the radio-side checks and the clock test",
                 steps=[("wait", "Clock: synced", 15), ("press", "Test"), ("wait", "Synced: NTP set", 40),
                        ("sleep", 2)],
                 want=["ESP32 clock (UTC)", "Difference", "doesn't answer while it scans"],
                 never=[NO_ANSWER["color"], "The ESP32 doesn't answer: see What to check", "stopped answering"]),
    # A TX16S MK3 on its recommended install: one connector, AUX1 normally GPS, switched to LUA for the tool, and
    # nothing set up for tsync (no Global Function, no Date sensor). The radio has GPS mode (the shim's getTxGPS,
    # gps_mode): the page leads with the one-connector route; what only the LUA-only route needs is grey, never
    # red (the screen mock tags label colours: "[red] ", "[grey] "). Owner, real radio, 2026-12-14: it was red.
    "test-one": dict(kind="color", desc="Test, one connector on the GPS port route (LUA for the tool), GPS mode",
                     yml=("semver: 2.12.6\r\nboard: tx16smk3\r\ntimezoneMinutes: 0\r\ntimezone: -5\r\nadjustRTC: 1\r\n"
                          "serialPort: \r\n   AUX1:\r\n      mode: LUA\r\n      power: 1\r\n"
                          "   AUX2:\r\n      mode: NONE\r\n      power: 0\r\n"),
                     gps_mode=True,
                     steps=[("wait", "Clock: synced", 15), ("press", "Test"), ("wait", "Synced: NTP set", 40),
                            ("wait", "Difference", 10), ("sleep", 2)],
                     want=["ESP32 clock (UTC)", "One connector, normally on GPS (the usual install)? Set AUX1 back",
                           "[grey] Only needed for the LUA-only route", "No Global Function runs tsync"],
                     never=[NO_ANSWER["color"], "[red] No Global Function", "[red] This model has no Date sensor",
                            "[red] Only needed"]),
    # Opened right after a port-open boot, the page reads STATUS through the boot's sync attempt (its silence, the
    # scan, the join, NTP), which is what this scenario is for; on 2026-12-13 it waited 10 s for "Sync: " and 5 s
    # more, and failed twice on a boot whose NTP took longer. "Sync: " shows before the scan, so the wait is
    # SYNC_DONE_AFTER_START_S (above); a FAIL here is a failed attempt, and the USB log's [ntp] line says why.
    "mono-status": dict(kind="mono", desc="mono Status (31-byte ring, RXWIN 24 pieces), through a boot's sync",
                        steps=[("wait", "TimeSync", 3), ("key", "ENTER"), ("wait", "Sync: ", 10),
                               ("wait", "Sync: done", SYNC_DONE_AFTER_START_S), ("sleep", 3)],
                        want=["Firmware ", "Sync: done"], never=["No answer", "Garbled", NO_ANSWER["mono"]]),
    "mono-sync": dict(kind="mono", desc="mono Sync now (31-byte ring): waits through the silence",
                      steps=[("wait", "TimeSync", 3), ("key", "NEXT"), ("key", "NEXT"), ("key", "ENTER"),
                             ("wait", SILENCE_TEXT["mono"], 8), ("wait", "Synced.", 30), ("sleep", 2)],
                      want=[SILENCE_TEXT["mono"], "Synced."], never=["No answer", "Garbled", NO_ANSWER["mono"]]),
    "mono-clock": dict(kind="mono", desc="mono Test clock",
                       steps=[("wait", "TimeSync", 3), ("key", "NEXT"), ("key", "ENTER"), ("sleep", 10)],
                       want=["TimeSync Test clock", "Difference"], never=["No answer", "Garbled", NO_ANSWER["mono"]]),
    # Both save what they read: RETRYSET runs, and a real ESP32 keeps its settings.
    "late": dict(kind="color", desc="Late retry: the settings are read, and saved unchanged",
                 steps=[("wait", "Clock: synced", 15), ("press", "Late retry"), ("wait", "Try again every ", 10),
                        ("press", "Save"), ("wait", "Saved: late retry o", 10), ("sleep", 1)],
                 want=["Hard cap: Wi-Fi off after"], never=[NO_ANSWER["color"], "has no late retry"]),
    "mono-late": dict(kind="mono", desc="mono Late retry: the settings are read, and saved unchanged",
                      steps=[("wait", "TimeSync", 3)] + [("key", "NEXT")] * 6 +
                            [("key", "ENTER"), ("wait", "Hard cap: ", 10)] + [("key", "NEXT")] * 3 +
                            [("key", "ENTER"), ("wait", "Saved.", 10), ("sleep", 1)],
                      want=["Late retry: O", "Every: "],
                      never=["No answer", "Garbled", "has no late retry", NO_ANSWER["mono"]]),
}
SCREEN_ORDER = ["status", "sync", "nets", "scan", "test", "test-one", "late", "mono-status", "mono-sync", "mono-clock",
                "mono-late"]


def flat(text):
    """The screen's lines as one line of words (the mono tool wraps at 21 columns): what a step matches."""
    words = []
    for line in text.split("\n"):
        line = line.strip()
        if line.startswith("> "):
            line = line[2:]
        words.append(line)
    return " ".join(words)


def shows(text, want):
    return want in text or want in flat(text)


class StepScript:
    """events() for Radio.run: walks the steps against the screen's text; records the timeline."""

    def __init__(self, steps, out, prefix="    "):
        self.steps, self.i, self.out, self.prefix = list(steps), 0, out, prefix
        self.text, self.timeline, self.since, self.failed = "", [], 0.0, None

    def on_screen(self, t, text):
        """Prints the whole screen when its title changes, else only the lines that changed (+ new, - gone)."""
        old = self.text.split("\n") if self.text else []
        new = text.split("\n")
        self.text = text
        self.timeline.append((t, text))
        if not old or old[0] != new[0]:
            print("%s--- %6.2f s" % (self.prefix, t), file=self.out)
            for line in new:
                print(self.prefix + "  | " + line, file=self.out)
        else:
            gone = [l for l in old if l not in new]
            came = [l for l in new if l not in old]
            print("%s--- %6.2f s%s" % (self.prefix, t, "" if gone or came else "  (order changed)"), file=self.out)
            for line in gone:
                print(self.prefix + "  - " + line, file=self.out)
            for line in came:
                print(self.prefix + "  + " + line, file=self.out)
        self.out.flush()

    def events(self, t):
        if self.i >= len(self.steps):
            return "END"
        step = self.steps[self.i]
        what = step[0]
        if what == "wait":
            if shows(self.text, step[1]):
                self._next(t)
            elif t - self.since > step[2]:
                self.failed = "%r did not show within %d s" % (step[1], step[2])
                return "END"
            return None
        if what == "sleep":
            if t - self.since >= step[1]:
                self._next(t)
            return None
        self._next(t)
        print("%s>>> %6.2f s  %s" % (self.prefix, t, " ".join(str(x) for x in step)), file=self.out, flush=True)
        if what == "press":
            return "P" + step[1].encode("latin-1").hex().upper()
        if what == "key":
            return "K" + step[1]
        if what == "menu":
            return "M%d" % step[1]
        if what == "confirm":
            return "C"
        raise ValueError(step)

    def _next(self, t):
        self.i += 1
        self.since = t


SCREEN_YML = ("semver: 2.12.6\r\nboard: tx16smk3\r\ntimezoneMinutes: 0\r\ntimezone: -5\r\nadjustRTC: 1\r\n"
              "serialPort: \r\n   AUX1:\r\n      mode: GPS\r\n      power: 1\r\n"
              "   AUX2:\r\n      mode: LUA\r\n      power: 0\r\n")


def write_screen_yml(sd, text=None):
    """The SD tree's /RADIO/radio.yml: a scenario's own (its "yml"), else LUA on AUX2, GPS on AUX1."""
    os.makedirs(os.path.join(sd, "RADIO"), exist_ok=True)
    with open(os.path.join(sd, "RADIO", "radio.yml"), "w") as fh:
        fh.write(text or SCREEN_YML)


def make_screen_sd(sd):
    """An SD tree with the whole tool (main.lua and every page) and a radio.yml (LUA on AUX2, GPS on AUX1)."""
    tool = os.path.join(sd, SD_TOOL.strip("/"))
    os.makedirs(tool, exist_ok=True)
    for f in os.listdir(TOOL_DIR):
        if f.endswith(".lua"):
            shutil.copyfile(os.path.join(TOOL_DIR, f), os.path.join(tool, f))
    for name in os.listdir(tool):
        if name.endswith(".luac"):
            os.remove(os.path.join(tool, name))
    write_screen_yml(sd)


def screen_verdict(sc, script, kind, emu=False):
    """(ok, reasons): every step done, every "want" text seen (and "emu_want" with emu), no "never" text ever
    shown."""
    bad = []
    if script.failed:
        bad.append(script.failed)
    elif script.i < len(sc["steps"]):
        bad.append("stopped at step %d of %d" % (script.i + 1, len(sc["steps"])))
    for w in sc.get("want", []) + (sc.get("emu_want", []) if emu else []):
        if not any(shows(text, w) for _, text in script.timeline):
            bad.append("never showed %r" % w)
    for n in sc.get("never", []):
        hits = [t for t, text in script.timeline if shows(text, n)]
        if hits:
            bad.append("showed %r at %.2f s" % (n, hits[0]))
    return not bad, bad


def run_screens(a, port, out=sys.stdout):
    make_screen_sd(a.sd)
    names = a.screen or SCREEN_ORDER
    fd = open_tty(port)
    results = []
    wire = open(a.wire, "a", buffering=1) if getattr(a, "wire", None) else None
    try:
        for name in names:
            sc = SCREENS[name]
            print("\n=== %s: %s" % (name, sc["desc"]), file=out, flush=True)
            ring = a.mono_ring if sc["kind"] == "mono" else 512
            write_screen_yml(a.sd, sc.get("yml"))
            radio = Radio(fd, a.sd, a.lua, period_ms=a.period_ms if sc["kind"] == "color" else 100, ring=ring, out=out,
                          wire=wire, gps_mode=sc.get("gps_mode", False))
            if wire:
                wire.write("%.4f # scenario %s\n" % (time.time(), name))
            script = StepScript(sc["steps"], out)
            kv, logs, st = radio.run(a.screen_limit_s, script=SD_TOOL + "main.lua", screen=sc["kind"],
                                     events=script.events, on_screen=script.on_screen)
            ok, bad = screen_verdict(sc, script, sc["kind"], emu=bool(getattr(a, "emu", False)))
            errs = [l for l in logs if l.startswith("script error")]
            if errs:
                ok, bad = False, bad + errs
            if st["tx_drops"] or st["rx_overruns"]:
                ok = False
                bad.append("%d TX bytes dropped, %d RX ring overruns" % (st["tx_drops"], st["rx_overruns"]))
            print("    radio: %d run() calls, ring %d, max TX FIFO %d bytes, %d RX overruns, %d bytes in, %d out"
                  % (st["runs"], ring, st["max_fifo"], st["rx_overruns"], st["rx_bytes"], st["tx_bytes"]), file=out)
            print("%s %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else ": " + "; ".join(bad)), file=out,
                  flush=True)
            results.append((name, ok))
            time.sleep(a.gap_s)
    finally:
        close_tty(fd)
        if wire:
            wire.close()
    print("\n=== summary", file=out)
    for name, ok in results:
        print("%s %s" % ("PASS" if ok else "FAIL", name), file=out)
    return all(ok for _, ok in results)


# ------------------------------------------------------------------------------------- the emulator
EMU_SRC = ["link_handler", "lua_link", "update_session", "image_check", "sha256", "network_manager",
           "network_priority", "sync_diag", "civil_time", "sync_policy", "wifi_sync", "portal_networks",
           "late_retry"]


def build_emu(out_dir):
    exe = os.path.join(out_dir, "esp32_emu")
    srcs = [os.path.join(HW, "esp32_emu.cpp")] + [os.path.join(ROOT, "lib", "tsync_core", "src", s + ".cpp")
                                                  for s in EMU_SRC]
    if os.path.exists(exe) and all(os.path.getmtime(s) < os.path.getmtime(exe) for s in srcs):
        return exe
    os.makedirs(out_dir, exist_ok=True)
    cmd = [os.environ.get("CXX", "c++"), "-std=gnu++17", "-O1", "-g", "-Wall", "-Wextra",
           "-I" + os.path.join(ROOT, "lib", "tsync_core", "src")] + srcs + ["-o", exe]
    subprocess.run(cmd, check=True)
    return exe


def emu_sync_args(a):
    """The emulator's sync model options (screens, emu), when given."""
    cmd = []
    for opt in ("nets", "boot_sync", "scan_ms", "join_hold_ms", "join_ms", "ntp_ms", "link_scan_ms", "hold"):
        v = getattr(a, opt, None)
        if v is not None:
            cmd += ["--" + opt.replace("_", "-"), str(v)]
    return cmd


def add_emu_sync_opts(p):
    p.add_argument("--nets", help="emulator: SSIDs on its portal list (comma-separated)")
    p.add_argument("--boot-sync", type=int, choices=[0, 1], help="emulator: a sync attempt at every boot")
    p.add_argument("--scan-ms", type=int, help="emulator: an attempt's blocking scan (7000; bench, 2026-12-13: 6800-7800)")
    p.add_argument("--join-hold-ms", type=int, help="emulator: the join's start, loop blocked (350)")
    p.add_argument("--join-ms", type=int, help="emulator: CONNECT after the scan (1500)")
    p.add_argument("--ntp-ms", type=int, help="emulator: NTP (500)")
    p.add_argument("--link-scan-ms", type=int, help="emulator: the link's SCAN (7000)")
    p.add_argument("--hold", type=int, choices=[0, 1], help="emulator: the trial boot's 2 s sync hold (1)")


def start_emu(a, log_path):
    exe = build_emu(a.work)
    cmd = [exe, "--fw", a.emu_fw, "--trial-s", str(a.trial_s), "--boot-ms", str(a.boot_ms)]
    if getattr(a, "busy_s", 0):
        cmd += ["--busy-s", str(a.busy_s)]  # Wi-Fi in use for that long from start: UBEGIN gets ER BUSY
    cmd += emu_sync_args(a)
    log = open(log_path, "w")
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True)
    log.close()  # the emulator has its own copy
    line = p.stdout.readline()
    if not line.startswith("PTY "):
        p.kill()
        raise SystemExit("the emulator didn't start: %r" % line)
    return p, line.split()[1]


# ----------------------------------------------------------------------------------------------- main
def default_lua():
    return os.environ.get("LUA") or shutil.which("lua5.3") or shutil.which("lua") or "lua"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="run the scenarios")
    r.add_argument("port", nargs="?", help="the serial device the ESP32's link is on")
    r.add_argument("--emu", action="store_true", help="against test/hw/esp32_emu.cpp on a pseudo-terminal")
    r.add_argument("--image", help="the firmware-<env>.bin to install (default with --emu: a synthetic one)")
    r.add_argument("--old-image", help="a second image for downgrade/no-confirm (default: --image)")
    r.add_argument("--scenario", action="append", choices=SCENARIOS)
    r.add_argument("--size", type=int, default=150000, help="--emu: synthetic image size (bytes)")
    r.add_argument("--cancel-at", type=int, default=30)
    r.add_argument("--cut-at", type=int, default=40)
    r.add_argument("--cut-short-s", type=float, default=3)
    r.add_argument("--cut-long-s", type=float, default=20)
    r.add_argument("--trial-s", type=int, help="the firmware's TSYNC_UPDATE_TRIAL_S (300; --emu: 20)")
    r.add_argument("--period-ms", type=int, default=50, help="ms between run() calls (the colour GUI: ~50)")
    r.add_argument("--lua", default=default_lua(), help="Lua 5.3 built with -DLUA_32BITS (or $LUA)")
    r.add_argument("--work", default=os.environ.get("WORK", "/tmp/lua-bench"), help="scratch folder")
    r.add_argument("--boot-ms", type=int, default=1500, help="--emu: restart time")
    r.add_argument("--emu-fw", default="0.2.0+emu", help="--emu: the version it runs at power-up")
    r.add_argument("--busy-s", type=int, default=0,
                   help="--emu: Wi-Fi busy for the first N s (a sync running): UBEGIN meets ER BUSY")
    add_emu_sync_opts(r)
    c = sub.add_parser("screens", help="run the REAL tool's screens headless (main.lua: color.lua, mono.lua)")
    c.add_argument("port", nargs="?", help="the serial device the ESP32's link is on")
    c.add_argument("--emu", action="store_true", help="against test/hw/esp32_emu.cpp on a pseudo-terminal")
    c.add_argument("--screen", action="append", choices=SCREEN_ORDER, help="(repeatable; default: all)")
    c.add_argument("--mono-ring", type=int, default=32, help="the monochrome radio's receive ring (32: 31 usable)")
    c.add_argument("--period-ms", type=int, default=50, help="ms between the colour tool's run() calls")
    c.add_argument("--screen-limit-s", type=float, default=90, help="a scenario's time limit")
    c.add_argument("--wire", metavar="LOG", help="append every byte read and written, timestamped, to LOG")
    c.add_argument("--gap-s", type=float, default=1.0, help="pause between scenarios")
    c.add_argument("--lua", default=default_lua())
    c.add_argument("--work", default=os.environ.get("WORK", "/tmp/lua-bench"))
    c.add_argument("--trial-s", type=int, default=20)
    c.add_argument("--boot-ms", type=int, default=1500)
    c.add_argument("--emu-fw", default="0.3.0+emu")
    add_emu_sync_opts(c)
    e = sub.add_parser("emu", help="run the emulator alone (prints its PTY)")
    e.add_argument("--trial-s", type=int, default=20)
    e.add_argument("--boot-ms", type=int, default=1500)
    e.add_argument("--emu-fw", default="0.2.0+emu")
    e.add_argument("--busy-s", type=int, default=0, help="Wi-Fi busy for the first N s: UBEGIN meets ER BUSY")
    e.add_argument("--work", default=os.environ.get("WORK", "/tmp/lua-bench"))
    add_emu_sync_opts(e)
    i = sub.add_parser("image", help="write a synthetic app image")
    i.add_argument("out")
    i.add_argument("--version", required=True)
    i.add_argument("--board", default="XIAO")
    i.add_argument("--size", type=int, default=935000)
    s = sub.add_parser("sd", help="make an SD tree for test/edgetx/bridge.sh")
    s.add_argument("dir")
    s.add_argument("--image")
    s.add_argument("--mode", default="update", choices=["update", "info"])
    s.add_argument("--cancel-at", type=int)
    a = ap.parse_args(argv)

    if a.cmd == "image":
        with open(a.out, "wb") as fh:
            fh.write(make_image(a.version, a.board, size=a.size))
        print("%s: %d bytes, %s" % (a.out, a.size, a.version))
        return 0
    if a.cmd == "sd":
        files = {}
        cfg = {"mode": a.mode, "followup_s": 40}
        if a.image:
            with open(a.image, "rb") as fh:
                files["fw.bin"] = fh.read()
            cfg["file"] = "fw.bin"
        if a.cancel_at is not None:
            cfg["cancel_at"] = a.cancel_at
        make_sd(a.dir, files, cfg)
        return 0
    if a.cmd == "emu":
        os.makedirs(a.work, exist_ok=True)
        exe = build_emu(a.work)
        os.execv(exe, [exe, "--fw", a.emu_fw, "--trial-s", str(a.trial_s), "--boot-ms", str(a.boot_ms)] +
                 (["--busy-s", str(a.busy_s)] if a.busy_s else []) + emu_sync_args(a))
    if a.cmd == "screens":
        os.makedirs(a.work, exist_ok=True)
        a.sd = os.path.join(a.work, "sd-screens")
        chk = subprocess.run([a.lua, "-e", "if math.maxinteger ~= 2147483647 then os.exit(1) end"])
        if chk.returncode != 0:
            raise SystemExit("%s is not a Lua 5.3 built with -DLUA_32BITS (EdgeTX's): set --lua or $LUA" % a.lua)
        emu = None
        if a.emu:
            if a.nets is None:
                a.nets = "home,cafe"
            emu, port = start_emu(a, os.path.join(a.work, "emu-screens.log"))
            print("emulator on %s (log: %s)" % (port, os.path.join(a.work, "emu-screens.log")))
        elif not a.port:
            raise SystemExit("screens needs a serial port (or --emu)")
        else:
            port = a.port
        try:
            ok = run_screens(a, port)
        finally:
            if emu:
                emu.terminate()
                emu.wait(timeout=5)
        return 0 if ok else 1

    # run
    if a.trial_s is None:
        a.trial_s = 20 if a.emu else 300
    os.makedirs(a.work, exist_ok=True)
    a.sd = os.path.join(a.work, "sd")
    chk = subprocess.run([a.lua, "-e", "if math.maxinteger ~= 2147483647 or _VERSION ~= 'Lua 5.3' then os.exit(1) end"])
    if chk.returncode != 0:
        raise SystemExit("%s is not a Lua 5.3 built with -DLUA_32BITS (EdgeTX's): set --lua or $LUA" % a.lua)
    emu = None
    if a.emu:
        new_img = make_image("0.3.0+emu", size=a.size, seed=3)
        old_img = make_image("0.1.9+emu", size=a.size, seed=2)
        if a.image:
            new_img = pathlib.Path(a.image).read_bytes()
        emu, port = start_emu(a, os.path.join(a.work, "emu.log"))
        print("emulator on %s (log: %s)" % (port, os.path.join(a.work, "emu.log")))
    else:
        if not a.port or not a.image:
            raise SystemExit("run needs a serial port and --image (or --emu)")
        port = a.port
        new_img = pathlib.Path(a.image).read_bytes()
        old_img = pathlib.Path(a.old_image).read_bytes() if a.old_image else new_img
    for img in (new_img, old_img):
        if image_desc(img) is None:
            raise SystemExit("not a TimeSync app image (no descriptor at offset 288)")
    try:
        ok = run_scenarios(a, port, new_img, old_img)
    finally:
        if emu:
            emu.terminate()
            emu.wait(timeout=5)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
