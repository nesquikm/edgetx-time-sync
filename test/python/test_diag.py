"""Tests for DIAG in tools/lua_link.py: the decoder (the shared vectors), `diag`, and `test`, the bench
twin of the radio tool's Test screen, against a simulated ESP32 that runs a scripted sync window on the
fake clock (so every test runs instantly).

    python3 -m unittest discover -s test/python -v
"""
import io
import os
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_lua_link import FakeESP, h, ll, assert_no_secret  # noqa: E402


def diag(win=0, res="-", att=0, mx=2, cand=0, ncand=0, prio=0, rssi=0, ssid=b"", fail="-", why="-", code=0):
    return ["OK", str(win), res, str(att), str(mx), str(cand), str(ncand), str(prio), str(rssi), h(ssid),
            fail, why, str(code)]


def seg(dur, state="CONNECT", silent=False, **kw):
    """One stretch of the scripted window: `dur` seconds of this DIAG (win set by the ESP) and STATUS state."""
    return {"dur": dur, "state": state, "silent": silent, "diag": kw}


HOME = dict(cand=1, ncand=2, prio=1, rssi=-61, ssid=b"home")
PASS202 = dict(fail="JOIN", why="PASS", code=202)  # AUTH_FAIL: "wrong password?"


class SyncESP(FakeESP):
    """The fixture plus a sync window that follows `script` (a list of seg()) from the SYNC on, on the
    port's fake clock. Before SYNC: DIAG = `before` (window w0). After the script: its last segment stays."""

    def __init__(self, script, w0=3, before=None, sync_reply="STARTED", diag_unknown=False):
        FakeESP.__init__(self)
        self.script, self.w0 = script, w0
        self.before = before if before is not None else dict(res="OK", att=1, **HOME)
        self.sync_reply = sync_reply
        self.diag_unknown = diag_unknown
        self.t_sync = None
        self.clock = None
        self.counts = {}

    def seg(self):
        if self.t_sync is None:
            return None
        t = self.clock() - self.t_sync
        for s in self.script:
            if t < s["dur"]:
                return s
            t -= s["dur"]
        return self.script[-1]

    def __call__(self, line):
        s = self.seg()
        if s is not None and s["silent"]:
            self.lines.append(line)
            return None
        return FakeESP.__call__(self, line)

    def handle(self, cmd, f):
        self.counts[cmd] = self.counts.get(cmd, 0) + 1
        return FakeESP.handle(self, cmd, f)

    def c_SYNC(self):
        if isinstance(self.sync_reply, list):
            return self.sync_reply
        if self.t_sync is None:
            self.t_sync = self.clock()
        return ["OK", self.sync_reply]

    def c_DIAG(self):
        if self.diag_unknown:
            return ["ER", "UNKNOWN"]
        s = self.seg()
        if s is None:
            return diag(self.w0, **self.before)
        kw = dict(s["diag"])
        win = kw.pop("win", self.w0 + (0 if self.sync_reply == "RUNNING" else 1))
        return diag(win, **kw)

    def c_STATUS(self):
        s = self.seg()
        state = "DONE" if s is None else s["state"]
        synced = state == "DONE"
        elapsed = 0 if s is None else int(self.clock() - self.t_sync)
        utc = 1765000000 + elapsed
        last = 1764999000 if s is None or not synced else utc
        wifi = "SYNC" if state in ("IDLE", "CONNECT", "NTP") else "OFF"
        return ["OK", "1", str(utc), str(last), state, wifi, "SET", "S", "-61", h(b"home"),
                "pool.ntp.org", "0", "0"]


SUCCESS = [seg(1, "IDLE", res="RUN", att=0), seg(2, res="RUN", att=1), seg(3, res="RUN", att=1, **HOME),
           seg(2, "NTP", res="RUN", att=1, **HOME), seg(1, "DONE", res="OK", att=1, **HOME)]


class Base(unittest.TestCase):
    def run_cli(self, esp, *argv, wall=None, sleep=None):
        self.esp = esp
        self.port = ll.FakePort(esp)
        esp.clock = self.port.clock
        out = []
        kw = {} if wall is None else {"wallclock": wall}
        rc = ll.main(["/dev/fake"] + list(argv), open_port=lambda a: self.port, clock=self.port.clock,
                     sleep=sleep or self.port.clock.sleep, start_id=0x0100, out=out.append, log=[].append, **kw)
        self.out = "\n".join(out)
        self.lines = out
        return rc

    def assertInOrder(self, parts):
        pos = 0
        for p in parts:
            i = self.out.find(p, pos)
            self.assertGreaterEqual(i, 0, "%r not after position %d in:\n%s" % (p, pos, self.out))
            pos = i + len(p)


class Decode(unittest.TestCase):
    def test_every_diag_vector(self):
        n = {"decode": 0, "baddecode": 0, "x": 0}
        for no, kind, f in ll.load_vectors():
            is_diag = b" DIAG" in ll.unescape(f[0]) if kind == "x" else f[1:2] == [b"DIAG"]
            if kind in n and is_diag:
                with self.subTest(line=no):
                    self.assertIsNone(ll.check_record(kind, f))
                n[kind] += 1
        self.assertGreaterEqual(n["decode"], 7)
        self.assertGreaterEqual(n["baddecode"], 8)
        self.assertEqual(n["x"], 2)

    def test_decode_fields(self):
        d = ll.decode_reply("DIAG", ll.encode_line("0001", diag(2, "RUN", 2, 3, 1, 2, 1, -61, b"home", "JOIN",
                                                                "PASS", 15)))
        self.assertEqual(d, {"ok": "1", "win": "2", "res": "RUN", "att": "2", "max": "3", "cand": "1",
                             "ncand": "2", "prio": "1", "rssi": "-61", "ssid": "home", "fail": "JOIN",
                             "why": "PASS", "code": "15"})
        for i, bad in ((1, "OK2"), (3, "-1"), (4, "-3"), (5, "x"), (6, "-1"), (7, "01"), (8, "-0"),
                       (9, "686f6d65"), (10, "TIME"), (11, "BUSY"), (12, "-2")):
            t = diag(2, "RUN", 2, 3, 1, 2, 1, -61, b"home", "JOIN", "PASS", 15)
            t[i] = bad
            with self.subTest(field=i):
                self.assertRaises(ll.ProtocolError, ll.decode_tokens, "DIAG", t)


class Diag(Base):
    def lines_for(self, **kw):
        return ll.diag_lines(ll.decode_tokens("DIAG", diag(**kw)))

    def test_running_with_failure(self):
        self.assertEqual(self.lines_for(win=2, res="RUN", att=2, mx=3, cand=1, ncand=2, prio=1, rssi=-61,
                                        ssid=b"home", fail="JOIN", why="PASS", code=15), [
            "window 2: running, attempt 2 of 3",
            'joining "home" (#1 in the try order, -61 dBm, candidate 1 of 2 heard)',
            'last failure: "home" didn\'t finish the login in time (weak signal, or a wrong password) (driver '
            'reason 15); move closer to the access point; if it repeats, add it again with the right password'])

    def test_none_yet_synced_failed(self):
        self.assertEqual(self.lines_for(mx=3), ["no sync window since power-up yet", "last failure: none"])
        got = self.lines_for(win=7, res="OK", att=1, cand=2, ncand=2, prio=4, rssi=-70, ssid=b"Caf\xc3\xa9")
        self.assertEqual(got[0], "window 7: synced, attempt 1 of 2")
        self.assertEqual(got[1], 'synced via "Caf\\xC3\\xA9" (#4 in the try order, -70 dBm, candidate 2 of 2 heard)')
        got = self.lines_for(win=9, res="FAIL", att=2, cand=1, ncand=1, prio=2, rssi=-88, ssid=b"work",
                             fail="WINDOW")
        self.assertEqual(got[0], "window 9: failed, attempt 2 of 2")
        self.assertTrue(got[1].startswith('last tried "work"'), got)
        self.assertIn("the sync window's time ran out", got[2])
        # a late retry: a window of one attempt, whatever TSYNC_MAX_ATTEMPTS is
        got = self.lines_for(win=4, res="FAIL", att=1, mx=1, fail="NONE")
        self.assertEqual(got[0], "window 4: failed, attempt 1 of 1")
        got = self.lines_for(win=1, res="RUN", att=1)
        self.assertEqual(got[1], "no network picked yet (the attempt is due, or its scan runs)")
        got = self.lines_for(win=5, res="FAIL", att=2, fail="NONE")
        self.assertEqual(len(got), 2)
        # cand decides whether a network is named (prio without cand is off-spec: ignored)
        self.assertEqual(len(self.lines_for(win=5, res="FAIL", att=2, prio=3, fail="NONE")), 2)

    def test_reasons(self):
        cases = [
            (dict(fail="RADIO"), "Wi-Fi couldn't start, or its transmit-power cap couldn't be confirmed "
                                 "(nothing was sent)", "power-cycle"),
            (dict(fail="NONE"), "none of the saved networks was heard", "2.4 GHz"),
            (dict(fail="NTP", ssid=b"home"), 'joined "home", but no NTP server answered', "UDP port 123"),
            (dict(fail="WINDOW"), "the sync window's time ran out", "try again"),
            (dict(fail="JOIN", why="PASS", code=15, ssid=b"home"),
             '"home" didn\'t finish the login in time (weak signal, or a wrong password) (driver reason 15)',
             "move closer"),
            (dict(fail="JOIN", why="PASS", code=204, ssid=b"home"),
             '"home" didn\'t finish the login in time (weak signal, or a wrong password) (driver reason 204)',
             "right password"),
            (dict(fail="JOIN", why="PASS", code=202, ssid=b"home"),
             '"home" refused the login: wrong password? (driver reason 202)', "right password"),
            (dict(fail="JOIN", why="PASS", code=14, ssid=b"home"),
             '"home" refused the login: wrong password? (driver reason 14)', "right password"),
            (dict(fail="JOIN", why="NOAP", code=201, ssid=b"home"),
             'the access point "home" disappeared during the join (driver reason 201)', "out of range"),
            (dict(fail="JOIN", why="TIMEOUT", ssid=b"home"), '"home" gave no answer in time (weak signal?)',
             "move closer"),
            (dict(fail="JOIN", why="OTHER", code=203, ssid=b"home"), 'joining "home" failed (driver reason 203)',
             "MAC filter"),
            (dict(fail="JOIN", why="PASS"), "the access point refused the login: wrong password?", "password"),
        ]
        for kw, reason, advice in cases:
            with self.subTest(**{k: v for k, v in kw.items() if k != "ssid"}):
                r = ll.fail_reason(ll.decode_tokens("DIAG", diag(win=1, res="FAIL", att=1, **kw)))
                self.assertEqual(r[0], reason)
                self.assertIn(advice, r[1])
        self.assertIsNone(ll.fail_reason(ll.decode_tokens("DIAG", diag())))

    def test_cli(self):
        self.assertEqual(self.run_cli(FakeESP(), "diag"), 0)
        self.assertEqual(self.lines, ll.diag_lines(ll.decode_tokens("DIAG", FakeESP().c_DIAG())))
        self.assertIn("driver reason 15", self.out)

    def test_cli_old_firmware(self):
        esp = FakeESP()
        esp.c_DIAG = lambda: ["ER", "UNKNOWN"]
        self.assertEqual(self.run_cli(esp, "diag"), 1)
        self.assertEqual(self.out, "this firmware predates DIAG: update it")
        esp.c_DIAG = lambda: ["ER", "PORTAL"]
        self.assertEqual(self.run_cli(esp, "diag"), 1)
        self.assertIn("ER PORTAL", self.out)

    def test_help(self):
        help_text = ll.build_parser().format_help()
        for word in ("diag", "test"):
            self.assertIn(word, help_text)
        self.assertIn("`test`", ll.__doc__)
        self.assertIn("`diag`", ll.__doc__)


class Test(Base):
    def test_success_phases_in_order(self):
        rc = self.run_cli(SyncESP(SUCCESS), "test")
        self.assertEqual(rc, 0, self.out)
        self.assertInOrder(["ESP32: firmware 1.0.0, board XIAO", "sync started",
                            "window 4 open: the first attempt is due",
                            "attempt 1 of 2: scanning",
                            'attempt 1 of 2: joining "home" (#1 in the try order, -61 dBm, candidate 1 of 2 heard)',
                            'attempt 1 of 2: joined "home", waiting for NTP',
                            'synced via "home" (NTP server pool.ntp.org)',
                            "ESP32 UTC: 2025-12-06T05:46:"])
        for p in ("scanning", "joining", "waiting for NTP", "first attempt is due"):
            self.assertEqual(self.out.count(p), 1, p)
        self.assertNotIn("failed", self.out)
        self.assertNotIn("computer", self.out)
        self.assertEqual(self.esp.counts["SYNC"], 1)

    def test_failure_kinds(self):
        cases = [
            (dict(fail="RADIO"), "failed: Wi-Fi couldn't start", "Power-cycle"),
            (dict(fail="NONE"), "failed: none of the saved networks was heard", "2.4 GHz"),
            (dict(fail="JOIN", why="PASS", code=202, **HOME),
             'failed: "home" refused the login: wrong password? (driver reason 202). Add it again', "right password"),
            (dict(fail="JOIN", why="PASS", code=15, **HOME),
             'failed: "home" didn\'t finish the login in time (weak signal, or a wrong password) (driver reason 15). '
             'Move closer', "right password"),
            (dict(fail="JOIN", why="NOAP", code=201, **HOME), 'failed: the access point "home" disappeared',
             "out of range"),
            (dict(fail="JOIN", why="TIMEOUT", code=0, **HOME), 'failed: "home" gave no answer in time',
             "move closer"),
            (dict(fail="JOIN", why="OTHER", code=205, **HOME), 'failed: joining "home" failed (driver reason 205)',
             "MAC filter"),
            (dict(fail="NTP", **HOME), 'failed: joined "home", but no NTP server answered', "UDP port 123"),
            (dict(fail="WINDOW", **HOME), "failed: the sync window's time ran out", "try again"),
            (dict(), "failed: the window ended without a sync", ""),
        ]
        for kw, text, advice in cases:
            with self.subTest(fail=kw.get("fail"), why=kw.get("why")):
                script = [seg(2, res="RUN", att=1), seg(1, "GAVEUP", res="FAIL", att=2, **kw)]
                self.assertEqual(self.run_cli(SyncESP(script), "test"), 1, self.out)
                self.assertIn(text, self.out)
                self.assertIn(advice.lower(), self.out.lower())
                self.assertNotIn("synced", self.out)
                self.assertNotIn("UTC", self.out)

    def test_attempt_failure_then_success(self):
        script = [seg(3, res="RUN", att=1, **HOME),
                  seg(30, "IDLE", res="RUN", att=1, **dict(HOME, **PASS202)),
                  seg(3, res="RUN", att=2, mx=2, **dict(HOME, **PASS202)),
                  seg(2, "NTP", res="RUN", att=2, **dict(HOME, **PASS202)),
                  seg(1, "DONE", res="OK", att=2, **dict(HOME, **PASS202))]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 0, self.out)
        self.assertInOrder(['attempt 1 of 2: joining "home"',
                            'attempt 1 failed: "home" refused the login: wrong password? (driver reason 202) '
                            '(next attempt in ~30 s)',
                            'attempt 2 of 2: joining "home"', "attempt 2 of 2: joined", 'synced via "home"'])
        self.assertEqual(self.out.count("attempt 1 failed"), 1)
        self.assertNotIn("attempt 2 failed", self.out)

    def test_failure_seen_only_while_the_next_attempt_runs(self):
        # The IDLE pause after attempt 1 is never seen (the ESP32 didn't answer): the failure shown in
        # attempt 2's CONNECT is attempt 1's.
        script = [seg(3, res="RUN", att=1, **HOME), seg(31, silent=True),
                  seg(3, res="RUN", att=2, **dict(HOME, **PASS202)),
                  seg(1, "GAVEUP", res="FAIL", att=2, **dict(HOME, fail="NTP"))]
        esp = SyncESP(script)
        self.assertEqual(self.run_cli(esp, "test"), 2, self.out)       # 31 s of silence: gives up
        esp = SyncESP([seg(3, res="RUN", att=1, **HOME), seg(12, silent=True)] + script[2:])
        self.assertEqual(self.run_cli(esp, "test"), 1, self.out)
        self.assertInOrder(["attempt 1 failed: \"home\" refused the login", 'attempt 2 of 2: joining "home"',
                            'failed: joined "home", but no NTP server answered'])
        self.assertNotIn("attempt 2 failed", self.out)

    def test_inconsistent_snapshot_is_read_again(self):
        # STATUS says IDLE (after attempt 1 failed), then attempt 2 starts before the second DIAG: that
        # round is dropped, so the failure is never pinned on attempt 2.
        script = [seg(2, res="RUN", att=1, mx=3, **HOME),
                  seg(1000, "IDLE", res="RUN", att=1, mx=3, **dict(HOME, **PASS202))]
        esp = SyncESP(script)
        orig = esp.c_STATUS
        flip = {"n": 0}

        def status():
            r = orig()
            if r[4] == "IDLE":
                flip["n"] += 1
                if flip["n"] == 1:      # attempt 2 starts right after this STATUS
                    esp.script = [seg(2, res="RUN", att=1, mx=3, **HOME),
                                  seg(1000, res="RUN", att=2, mx=3, **dict(HOME, **PASS202))]
            return r
        esp.c_STATUS = status
        self.assertEqual(self.run_cli(esp, "test"), 1, self.out)        # runs into the 190 s limit
        self.assertNotIn("attempt 2 failed", self.out)
        self.assertEqual(self.out.count("attempt 1 failed"), 1, self.out)

    def test_last_attempt_failure_not_reported_as_intermediate(self):
        script = [seg(2, res="RUN", att=2, **HOME), seg(2, "IDLE", res="RUN", att=2, **dict(HOME, **PASS202)),
                  seg(1, "GAVEUP", res="FAIL", att=2, **dict(HOME, **PASS202))]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 1)
        self.assertNotIn("attempt 2 failed", self.out)
        self.assertNotIn("next attempt", self.out)
        self.assertIn("failed: \"home\" refused the login", self.out)

    def test_old_firmware_falls_back_to_status(self):
        esp = SyncESP(SUCCESS, diag_unknown=True)
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertInOrder(["this firmware predates DIAG: update it; until then this test follows STATUS only",
                            "sync started", "IDLE (a sync attempt is due)", "CONNECT (scanning/joining Wi-Fi)",
                            "NTP (waiting for NTP)", "DONE (synced, done)",
                            'synced via "home" (NTP server pool.ntp.org)', "ESP32 UTC:"])
        self.assertEqual(self.out.count("CONNECT"), 1)
        esp = SyncESP([seg(2, res="RUN"), seg(1, "GAVEUP", res="FAIL")], diag_unknown=True)
        self.assertEqual(self.run_cli(esp, "test"), 1, self.out)
        self.assertIn("failed: gave up (this firmware can't say why: update it for the reason)", self.out)

    def test_old_firmware_done_before_sync_is_not_the_result(self):
        # STATUS DONE from an earlier sync while the new window hasn't shown up yet: wait for it.
        esp = SyncESP([seg(3, "DONE", res="RUN"), seg(2, res="RUN"), seg(1, "DONE")], diag_unknown=True)
        orig = esp.c_STATUS

        def status():
            r = orig()
            if esp.seg() is not None and esp.seg() is esp.script[0]:
                r[3] = "1764999000"        # last didn't move: the old sync
            return r
        esp.c_STATUS = status
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertInOrder(["DONE (synced, done)", "CONNECT", "DONE (synced, done)", "synced via"])

    def test_old_firmware_last_moved_while_silent(self):
        esp = SyncESP([seg(5, silent=True), seg(1, "DONE")], diag_unknown=True)
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertIn("synced via", self.out)
        self.assertNotIn("CONNECT", self.out)
        esp = SyncESP([seg(5, silent=True), seg(1, "GAVEUP")], diag_unknown=True)
        self.assertEqual(self.run_cli(esp, "test"), 1, self.out)        # GAVEUP never seen running: 190 s
        self.assertIn("no result after 190 s", self.out)

    def test_scan_timeouts_tolerated(self):
        script = [seg(1, "IDLE", res="RUN", att=0), seg(4, silent=True), seg(2, res="RUN", att=1, **HOME),
                  seg(9, silent=True), seg(2, "NTP", res="RUN", att=1, **HOME), seg(1, "DONE", res="OK", att=1,
                                                                                 **HOME)]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 0, self.out)
        self.assertEqual(self.out.count("no answer: the ESP32 can't answer while a sync attempt starts"), 2,
                         self.out)
        self.assertIn('synced via "home"', self.out)

    def test_silence_gives_up(self):
        esp = SyncESP([seg(1, res="RUN", att=1), seg(1000, silent=True)])
        self.assertEqual(self.run_cli(esp, "test"), 2, self.out)
        self.assertIn("the ESP32 stopped answering (no reply for 15 s)", self.out)
        t = float(self.lines[-1].split(" s ")[0])
        self.assertTrue(16 <= t <= 20, t)

    def test_older_window_ignored(self):
        # The window before ours failed; DIAG still shows it for a while after SYNC.
        script = [seg(3, "IDLE", win=3, res="FAIL", att=2, fail="NONE"), seg(2, res="RUN", att=1, **HOME),
                  seg(1, "DONE", res="OK", att=1, **HOME)]
        esp = SyncESP(script, before=dict(res="FAIL", att=2, fail="NONE"))
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertNotIn("failed", self.out)
        self.assertIn('synced via "home"', self.out)
        # ...and one that synced is not our success either
        script = [seg(3, "DONE", win=3, res="OK", att=1, **HOME), seg(1, "GAVEUP", res="FAIL", att=2, fail="NONE")]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 1, self.out)
        self.assertNotIn("synced", self.out)

    def test_sync_running_follows_the_current_window(self):
        script = [seg(2, "NTP", res="RUN", att=1, **HOME), seg(1, "DONE", res="OK", att=1, **HOME)]
        esp = SyncESP(script, sync_reply="RUNNING", before=dict(res="RUN", att=1, **HOME))
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertInOrder(["a sync attempt was already running: following it", "waiting for NTP", "synced via"])
        self.assertEqual(self.esp.c_DIAG()[1], "3")

    def test_running_late_retry_is_followed(self):
        # SYNC meets a late retry's attempt: one attempt only, so its failure is the result, no next one.
        script = [seg(2, res="RUN", att=1, mx=1, **HOME),
                  seg(1, "GAVEUP", res="FAIL", att=1, mx=1, **dict(HOME, **PASS202))]
        esp = SyncESP(script, sync_reply="RUNNING", before=dict(res="RUN", att=1, mx=1, **HOME))
        self.assertEqual(self.run_cli(esp, "test"), 1, self.out)
        self.assertInOrder(["already running: following it", 'attempt 1 of 1: joining "home"',
                            'failed: "home" refused the login'])
        self.assertNotIn("next attempt", self.out)

    def test_newer_window_followed(self):
        script = [seg(2, res="RUN", att=1, **HOME), seg(2, silent=True), seg(1, "DONE", win=5, res="OK", att=1,
                                                                             **HOME)]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 0, self.out)
        self.assertIn("window 4 ended while the ESP32 didn't answer; window 5 opened since", self.out)

    def test_newer_window_reports_its_own_failures(self):
        # Window 4's attempt 1 failed (shown); window 5 opens while the ESP32 is silent, and its attempt 1
        # fails too: shown again, for window 5.
        script = [seg(2, res="RUN", att=1, mx=3, **HOME), seg(3, "IDLE", res="RUN", att=1, mx=3, **dict(HOME, **PASS202)),
                  seg(3, silent=True), seg(3, "IDLE", win=5, res="RUN", att=1, mx=3, **dict(HOME, fail="NTP")),
                  seg(1, "DONE", win=5, res="OK", att=2, mx=3, **HOME)]
        self.assertEqual(self.run_cli(SyncESP(script), "test"), 0, self.out)
        self.assertInOrder(['attempt 1 failed: "home" refused the login', "window 5 opened since",
                            'attempt 1 failed: joined "home", but no NTP server answered', "synced via"])

    def test_overall_timeout(self):
        self.assertEqual(self.run_cli(SyncESP([seg(1000, res="RUN", att=1, **HOME)]), "test"), 1)
        self.assertIn("no result after 190 s", self.out)
        t = float(self.lines[-1].split(" s ")[0])
        self.assertTrue(190 < t < 195, t)

    def test_sync_refused(self):
        for err, text in (("NONETS", "no network is saved"), ("BUSY", "a Wi-Fi scan is running"),
                          ("PORTAL", "the Wi-Fi setup portal is open")):
            with self.subTest(err=err):
                self.assertEqual(self.run_cli(SyncESP(SUCCESS, sync_reply=["ER", err]), "test"), 1)
                self.assertIn("can't start a sync: " + text, self.out)
        self.assertEqual(self.run_cli(SyncESP(SUCCESS, sync_reply=["ER", "STORE"]), "test"), 1)
        self.assertIn("ER STORE", self.out)

    def test_no_reply_is_exit_2(self):
        esp = SyncESP(SUCCESS)
        esp.c_HELLO = lambda: None
        port = ll.FakePort(lambda req: None)
        out = []
        rc = ll.main(["/dev/fake", "test"], open_port=lambda a: port, clock=port.clock, sleep=port.clock.sleep,
                     out=out.append)
        self.assertEqual(rc, 2)
        self.assertIn("no reply to HELLO", out[-1])
        # a DIAG that doesn't decode is a link error too
        esp = SyncESP(SUCCESS)
        esp.c_DIAG = lambda: ["OK", "1"]
        self.assertEqual(self.run_cli(esp, "test"), 2)
        self.assertIn("malformed reply to DIAG", self.out)

    def test_er_during_polling(self):
        esp = SyncESP([seg(2, res="RUN", att=1), seg(10, res="RUN", att=1)])
        orig = esp.c_STATUS
        esp.c_STATUS = lambda: ["ER", "PORTAL"] if esp.seg() is esp.script[1] else orig()
        self.assertEqual(self.run_cli(esp, "test"), 1)
        self.assertIn("ER PORTAL", self.out)

    def test_ctrl_c(self):
        def sleep(s):
            raise KeyboardInterrupt
        self.assertEqual(self.run_cli(SyncESP(SUCCESS), "test", sleep=sleep), 130)
        self.assertIn("interrupted: the sync window goes on on the ESP32", self.out)
        self.assertTrue(self.port.closed)

    def test_compare_clock(self):
        # ESP32 UTC 1765000008 at ~8 s after SYNC (whole seconds); this computer runs 5 s ahead, then 3 s behind.
        for offset, sign in ((5.0, "+"), (-3.0, "-")):
            esp = SyncESP(SUCCESS)

            def wall(esp=esp, offset=offset):
                return 1765000000 + (esp.clock() - esp.t_sync) + offset
            with self.subTest(offset=offset):
                self.assertEqual(self.run_cli(esp, "test", "--compare-clock", wall=wall), 0, self.out)
                line = [x for x in self.lines if x.startswith("this computer minus the ESP32: ")]
                self.assertEqual(len(line), 1, self.out)
                value = float(line[0].split(": ")[1].split(" s ")[0])
                self.assertEqual(line[0].split(": ")[1][0], sign)
                self.assertAlmostEqual(value, offset, delta=1.0)
                self.assertIn("+-1-2 s", line[0])
                self.assertEqual(self.out.count("ESP32 UTC: "), 1)

    def test_compare_clock_exact(self):
        # The ESP32 truncates: utc = 1765000000 when its true time is in [..00, ..01); midpoint correction.
        esp = SyncESP([seg(1000, "DONE", res="OK", att=1, **HOME)])
        esp.c_STATUS = lambda: ["OK", "1", "1765000000", "1765000000", "DONE", "OFF", "SET", "S", "-61", h(b"home"),
                                "pool.ntp.org", "0", "0"]
        self.assertEqual(self.run_cli(esp, "test", "--compare-clock", wall=lambda: 1765000002.5), 0)
        self.assertIn("this computer minus the ESP32: +2.0 s", self.out)
        self.assertIn("the reply took 0.00 s", self.out)

    def test_compare_clock_link_lost(self):
        esp = SyncESP([seg(1000, "DONE", res="OK", att=1, **HOME)])
        orig = esp.c_DIAG

        def diag_then_silence():
            r = orig()
            if esp.counts["DIAG"] == 3:         # baseline, then the poll's two: STATUS for the clock is lost
                esp.script = [seg(1000, silent=True)]
            return r
        esp.c_DIAG = diag_then_silence
        rc =self.run_cli(esp, "test", "--compare-clock", wall=lambda: 1765000000.0)
        self.assertEqual(rc, 0, self.out)
        self.assertIn("can't compare the clocks", self.out)

    def test_compare_clock_bad_time(self):
        esp = SyncESP([seg(1000, "DONE", res="OK", att=1, **HOME)])
        esp.c_STATUS = lambda: ["OK", "1", "-5", "-5", "DONE", "OFF", "SET", "S", "-61", h(b"home"), "?", "0", "0"]
        self.assertEqual(self.run_cli(esp, "test", "--compare-clock", wall=lambda: 1765000000.0), 0)
        self.assertIn("NTP server unknown", self.out)
        self.assertIn("ESP32 UTC: invalid", self.out)
        self.assertNotIn("computer minus", self.out)

    def test_redaction_still_holds(self):
        # DIAG carries no secrets; the add/raw guarantees stay (the full set runs in test_lua_link).
        esp = FakeESP()
        port = ll.FakePort(esp)
        log = []
        with mock.patch.object(ll.sys, "stdin", io.StringIO("sup3rsecret!\n")):
            ll.main(["/dev/fake", "-v", "add", "lab", "--password-stdin"], open_port=lambda a: port,
                    clock=port.clock, sleep=port.clock.sleep, out=[].append, log=log.append)
        assert_no_secret(self, "\n".join(log), [b"sup3rsecret!"])
        out = []
        rc = ll.main(["/dev/fake", "raw", "ADD", h(b"lab"), h(b"sup3rsecret!")], open_port=lambda a: port,
                     clock=port.clock, sleep=port.clock.sleep, out=out.append)
        self.assertEqual(rc, 2)


class BootSilentESP(SyncESP):
    """A SyncESP that doesn't answer for `quiet` s from the first line it sees (power-up: the boot and the first
    sync attempt's start), and drops what came meanwhile."""

    def __init__(self, script, quiet, **kw):
        SyncESP.__init__(self, script, **kw)
        self.quiet, self.t0 = quiet, None

    def __call__(self, line):
        if self.t0 is None:
            self.t0 = self.clock()
        if self.clock() - self.t0 < self.quiet:
            self.lines.append(line)
            return None
        return SyncESP.__call__(self, line)


class Silence(Base):
    """docs/lua-link.md section 5: the ESP32 can't answer while a sync attempt starts (~4 s measured, up to
    ~11 s), after SYNC, at power-up and after the first ADD. `sync --wait`, `scan`, `test` and `update` wait such
    a silence out; 15 s without any reply is "stopped answering"."""

    QUIET = "no answer: the ESP32 can't answer while a sync attempt starts"

    def test_sync_wait_survives_the_attempts_start(self):
        # The bench's case: STATUS right after SYNC went unanswered for ~4 s (3 tries in 3 s: "no reply").
        # Up to the code's worst case, ~11 s.
        for quiet in (4.1, 11.0):
            script = [seg(quiet, silent=True), seg(2, res="RUN", att=1, **HOME), seg(2, "NTP", res="RUN", att=1,
                                                                                     **HOME),
                      seg(1, "DONE", res="OK", att=1, **HOME)]
            self.assertEqual(self.run_cli(SyncESP(script), "sync", "--wait"), 0, self.out)
            self.assertIn(self.QUIET, self.out)
            self.assertInOrder(["STARTED", "CONNECT", "NTP", "DONE", "UTC time:"])

    def test_sync_wait_second_attempt_silence(self):
        # A second attempt of the window, 30 s later, starts with the same silence.
        script = [seg(4, silent=True), seg(30, res="RUN", att=1, **HOME), seg(6, silent=True),
                  seg(3, "NTP", res="RUN", att=2, **HOME), seg(1, "DONE", res="OK", att=2, **HOME)]
        self.assertEqual(self.run_cli(SyncESP(script), "sync", "--wait"), 0, self.out)
        self.assertEqual(self.out.count(self.QUIET), 2, self.out)

    def test_sync_wait_gives_up_after_15s_of_silence(self):
        esp = SyncESP([seg(1, res="RUN", att=1), seg(1000, silent=True)])
        self.assertEqual(self.run_cli(esp, "sync", "--wait"), 1, self.out)
        self.assertIn("no reply to STATUS for 15 s: the ESP32 stopped answering", self.out)
        self.assertLess(self.port.clock() - 1000.0, 20)   # FakeClock starts at 1000 s

    def test_sync_itself_waits_while_an_attempt_starts(self):
        esp = BootSilentESP(SUCCESS, quiet=6.0)
        self.assertEqual(self.run_cli(esp, "sync"), 0, self.out)
        self.assertIn("STARTED", self.out)

    def test_test_at_power_up(self):
        # Right after power-up: the boot and the first attempt's start. HELLO waits it out.
        esp = BootSilentESP(SUCCESS, quiet=12.0)
        self.assertEqual(self.run_cli(esp, "test"), 0, self.out)
        self.assertInOrder([self.QUIET, "ESP32: firmware", "sync started", 'synced via "home"'])

    def test_test_gives_up_at_power_up_after_15s(self):
        esp = BootSilentESP(SUCCESS, quiet=1000.0)
        self.assertEqual(self.run_cli(esp, "test"), 2, self.out)
        self.assertIn("no reply to HELLO for 15 s", self.out)

    def test_scan_waits_while_an_attempt_starts(self):
        # SCAN sent while the ESP32 is silent (a sync attempt starting, here one that has ended by the time it
        # answers); and silence between the SCANR polls.
        esp = BootSilentESP(SUCCESS, quiet=7.0)
        esp.state = "DONE"
        self.assertEqual(self.run_cli(esp, "scan"), 0, self.out)
        self.assertIn(self.QUIET, self.out)
        self.assertIn("-61   no  home", self.out)

    def test_one_shot_commands_give_up_after_3_tries(self):
        esp = BootSilentESP(SUCCESS, quiet=1000.0)
        self.assertEqual(self.run_cli(esp, "status"), 1, self.out)
        self.assertIn("no reply to STATUS after 3 tries", self.out)
        self.assertIn("try again", self.out)
        self.assertEqual(len(esp.lines), 4)             # RXWIN 0 (once, unanswered), STATUS 3 times
        self.assertIn(b" RXWIN 0*", esp.lines[0])


if __name__ == "__main__":
    unittest.main()
