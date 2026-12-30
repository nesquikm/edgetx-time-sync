"""Tests for tools/lua_bench.py's pieces that need no serial device: its synthetic images pass the same
checks tools/lua_link.py applies (docs/lua-link.md section 7.1), its damaged ones fail the right one, and its
verdicts read a run's results as documented.

    python3 -m unittest discover -s test/python -v
"""
import contextlib
import hashlib
import importlib.util
import os
import pathlib
import re
import select
import shlex
import shutil
import tempfile
import time
import types
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


ll = load("lua_link", os.path.join(HERE, "..", "..", "tools", "lua_link.py"))
lb = load("lua_bench", os.path.join(HERE, "..", "..", "tools", "lua_bench.py"))


class Images(unittest.TestCase):
    def test_synthetic_image_passes_the_hosts_checks(self):
        img = lb.make_image("0.3.0+emu", size=20000, seed=3)
        info = ll.check_image(img)
        self.assertEqual((info["board"], info["variant"], info["version"]), ("XIAO", "NMEA", "0.3.0+emu"))
        self.assertEqual(len(img), 20000)
        self.assertEqual(lb.image_desc(img), {"board": "XIAO", "variant": "NMEA", "version": "0.3.0+emu"})

    def test_with_board_keeps_the_hash_right(self):
        img = lb.with_board(lb.make_image("1.0", size=5000), "SUPERMINI")
        self.assertEqual(lb.image_desc(img)["board"], "SUPERMINI")
        self.assertEqual(hashlib.sha256(img[:-32]).digest(), img[-32:])

    def test_damaged_copies_fail_only_the_hash(self):
        img = lb.make_image("1.0", size=5000)
        for bad in (lb.flipped(img), img[:-1000]):
            self.assertEqual(bad[:352], img[:352])
            with self.assertRaises(ll.ImageError) as e:
                ll.check_image(bad)
            self.assertEqual(e.exception.code, "HASH")

    def test_sd_tree(self):
        with tempfile.TemporaryDirectory() as d:
            lb.make_sd(d, {"fw.bin": b"x"}, {"mode": "update", "file": "fw.bin", "cancel_at": 30, "force": False})
            tool = os.path.join(d, "SCRIPTS", "TOOLS", "TimeSync")
            for f in ("link.lua", "update.lua", "lbench.lua", "lbench_cfg.lua", os.path.join("update", "fw.bin")):
                self.assertTrue(os.path.exists(os.path.join(tool, f)), f)
            cfg = pathlib.Path(os.path.join(tool, "lbench_cfg.lua")).read_text()
            self.assertIn("cancel_at = 30,", cfg)
            self.assertIn("force = false,", cfg)
            self.assertIn("file = 'fw.bin',", cfg)


class Verdicts(unittest.TestCase):
    def kv(self, **k):
        base = {"after_fw": "2.0", "after_boot": "NEW", "after_sess": "IDLE", "result_kind": "updated",
                "result_text": "Updated: 1.0 -> 2.0", "restarts": "0"}
        base.update(k)
        return base

    def test_updated(self):
        self.assertTrue(lb.verdict("normal", self.kv(), "2.0", "1.0")[0])
        self.assertFalse(lb.verdict("normal", self.kv(after_boot="-"), "2.0", "1.0")[0])
        self.assertFalse(lb.verdict("normal", self.kv(after_fw="1.0"), "2.0", "1.0")[0])

    def test_untouched_line_needs_no_restart(self):
        # update.lua without its sector pacing still installs, at ~3 KB/s with restarts: that must fail
        for name in ("normal", "upgrade", "downgrade"):
            ok, bad = lb.verdict(name, self.kv(restarts="9"), "2.0", "1.0")
            self.assertFalse(ok, name)
            self.assertIn("restart", bad[0])

    def test_cut_short_needs_a_restart(self):
        self.assertFalse(lb.verdict("cut-short", self.kv(), "2.0", "1.0")[0])
        self.assertTrue(lb.verdict("cut-short", self.kv(restarts="2"), "2.0", "1.0")[0])

    def test_failures_keep_the_old_firmware(self):
        kv = self.kv(result_kind="failed", result_text="The file is damaged (its SHA-256 doesn't match)",
                     after_fw="1.0", after_boot="-")
        self.assertTrue(lb.verdict("flip", kv, "2.0", "1.0")[0])
        self.assertFalse(lb.verdict("flip", dict(kv, after_sess="RECV"), "2.0", "1.0")[0])
        self.assertFalse(lb.verdict("cancel", kv, "2.0", "1.0")[0])
        self.assertTrue(lb.verdict("cancel", dict(kv, result_kind="cancelled"), "2.0", "1.0")[0])

    def test_wrong_board(self):
        kv = self.kv(result_kind="refused", tool_refused="for SUPERMINI, this ESP32 is a XIAO", after_fw="1.0")
        self.assertTrue(lb.verdict("wrong-board", kv, "2.0", "1.0")[0])


class Throughput(unittest.TestCase):
    def test_counts_from_ubegins_answer(self):
        # a 2026-12-13 bench run's upgrade run: UBEGIN waited 12.4 s for v0.1.0's boot sync (ER BUSY); the bench
        # printed 4182 B/s over the whole span, the data phase itself ran at ~4423 B/s
        kv = {"t_start_ms": "1150", "t_data_start_ms": "13550", "t_data_end_ms": "228950"}
        rate, secs, wait = lb.throughput(kv, 952608)
        self.assertAlmostEqual(secs, 215.4)
        self.assertAlmostEqual(wait, 12.4)
        self.assertEqual(round(rate), 4423)

    def test_older_kv_counts_from_the_start(self):
        rate, secs, wait = lb.throughput({"t_start_ms": "1150", "t_data_end_ms": "228950"}, 952608)
        self.assertAlmostEqual(secs, 227.8)
        self.assertIsNone(wait)
        self.assertEqual(round(rate), 4182)

    def test_unreadable_data_start_counts_from_the_start(self):
        rate, secs, wait = lb.throughput({"t_start_ms": "1150", "t_data_start_ms": "x", "t_data_end_ms": "228950"},
                                         952608)
        self.assertAlmostEqual(secs, 227.8)
        self.assertIsNone(wait)

    def test_no_data_phase(self):
        self.assertEqual(lb.throughput({"t_start_ms": "100"}, 1000), (None, None, None))
        self.assertEqual(lb.throughput({}, 1000), (None, None, None))
        rate, secs, wait = lb.throughput({"t_start_ms": "100", "t_data_start_ms": "500", "t_data_end_ms": "500"}, 1000)
        self.assertIsNone(rate)
        self.assertAlmostEqual(wait, 0.4)

    def test_print_kv_names_line_bytes(self):
        import io
        out = io.StringIO()
        lb.print_kv({"line_bytes": "1428109", "t_data_start_ms": "13550", "notes": "3", "ubegins": "7"}, out)
        text = out.getvalue()
        self.assertIn("ubegins", text)
        self.assertIn("line_bytes", text)
        self.assertIn("t_data_start_ms", text)
        self.assertIn("notes", text)


class Tty(unittest.TestCase):
    def test_exclusive_and_given_back(self):
        # the emulator keeps its end of the pty open: a run's lock must not outlive the run
        master, slave = os.openpty()
        try:
            name = os.ttyname(slave)
            fd = lb.open_tty(name)
            with self.assertRaises(SystemExit):
                lb.open_tty(name)  # a second program on the line is refused
            lb.close_tty(fd)
            fd = lb.open_tty(name)  # and the next run gets it
            lb.close_tty(fd)
        finally:
            os.close(slave)
            os.close(master)


CXX = shlex.split(os.environ.get("CXX", "c++"))[0]


@unittest.skipUnless(shutil.which(CXX), "no C++ compiler")
class Emulator(unittest.TestCase):
    """test/hw/esp32_emu.cpp builds from EMU_SRC, and keeps the late retry's settings."""

    def ask(self, fd, rid, *tokens):
        os.write(fd, ll.encode_line(rid, list(tokens)))
        head = b"TS1 %s " % ll.format_id(rid).encode()
        got, end = b"", time.monotonic() + 5
        while time.monotonic() < end:
            if select.select([fd], [], [], 0.1)[0]:
                got += os.read(fd, 512)
            for line in got.split(b"\n")[:-1]:  # auto mode's junk comes before the first reply
                if line.startswith(head):
                    return line[len(head):].split(b"*")[0].decode()
        self.fail("no reply to %s: %r" % (tokens[0], got[-200:]))

    def test_late_retry_settings(self):
        with tempfile.TemporaryDirectory() as d:
            a = types.SimpleNamespace(work=d, emu_fw="1.0+emu", trial_s=20, boot_ms=50)
            p, port = lb.start_emu(a, os.path.join(d, "emu.log"))
            try:
                fd = lb.open_tty(port)
                try:
                    time.sleep(0.3)  # past its boot
                    self.assertEqual(self.ask(fd, 1, "RETRY"), "OK 0 30 90")
                    self.assertEqual(self.ask(fd, 2, "RETRYSET", "1", "31", "60"), "OK 1 31 60")
                    self.assertEqual(self.ask(fd, 3, "RETRY"), "OK 1 31 60")
                    time.sleep(0.6)  # the link's flash pacing (500 ms)
                    self.assertTrue(self.ask(fd, 4, "WIPE", "ERASE").startswith("OK"))
                    self.assertEqual(self.ask(fd, 5, "RETRY"), "OK 0 30 90")
                finally:
                    lb.close_tty(fd)
            finally:
                p.terminate()
                p.wait(timeout=5)
                p.stdout.close()


if __name__ == "__main__":
    unittest.main()


class Screens(unittest.TestCase):
    def test_flat_matches_wrapped_mono_text(self):
        text = "# TimeSync Sync now\n  The ESP32 doesn't\n  answer while it\n> scans: waiting."
        self.assertTrue(lb.shows(text, "doesn't answer while it scans"))
        self.assertFalse(lb.shows(text, "No answer"))

    def test_step_script_walks_and_times_out(self):
        import io
        sc = lb.StepScript([("wait", "Clock: synced", 5), ("press", "Sync now"), ("key", "ENTER"), ("menu", 2),
                            ("confirm",), ("sleep", 1)], io.StringIO())
        self.assertIsNone(sc.events(0.1))
        sc.on_screen(0.2, "# TimeSync\n  Clock: synced by NTP")
        self.assertIsNone(sc.events(0.3))  # the wait is met: the next step comes at the next run()
        self.assertEqual(sc.events(0.4), "P" + b"Sync now".hex().upper())
        self.assertEqual(sc.events(0.5), "KENTER")
        self.assertEqual(sc.events(0.6), "M2")
        self.assertEqual(sc.events(0.7), "C")
        self.assertIsNone(sc.events(1.0))
        self.assertIsNone(sc.events(1.69))
        self.assertIsNone(sc.events(1.71))
        self.assertEqual(sc.events(1.8), "END")
        late = lb.StepScript([("wait", "never", 2)], io.StringIO())
        self.assertIsNone(late.events(1.0))
        self.assertEqual(late.events(2.5), "END")
        self.assertIn("did not show within 2 s", late.failed)

    def test_verdict(self):
        import io
        sc = {"steps": [("sleep", 0)], "want": ["Synced."], "never": ["stopped answering"]}
        s = lb.StepScript(sc["steps"], io.StringIO())
        s.on_screen(1.0, "Syncing")
        s.on_screen(2.0, "Synced.")
        s.i = 1
        self.assertEqual(lb.screen_verdict(sc, s, "mono"), (True, []))
        s.on_screen(3.0, "The ESP32 stopped\nanswering.")
        ok, bad = lb.screen_verdict(sc, s, "mono")
        self.assertFalse(ok)
        self.assertIn("showed 'stopped answering' at 3.00 s", bad)

    def test_every_scenario_is_runnable(self):
        self.assertEqual(sorted(lb.SCREEN_ORDER), sorted(lb.SCREENS))
        for name, sc in lb.SCREENS.items():
            self.assertIn(sc["kind"], ("color", "mono"), name)
            for st in sc["steps"]:
                self.assertIn(st[0], ("wait", "sleep", "press", "key", "menu", "confirm"), name)

    def test_device_scenarios_need_no_emulator_fixture(self):
        # Bench, 2026-12-13: nets and scan wanted the emulator's SSIDs, so they could pass only there.
        # Steps and "want" texts must hold on any ESP32; the fixture's names go in "emu_want".
        fixture = ("home", "cafe", "work", "hotspot", "neighbour-5G")
        for name, sc in lb.SCREENS.items():
            texts = [st[1] for st in sc["steps"] if st[0] == "wait"] + sc.get("want", [])
            for t in texts:
                for f in fixture:
                    self.assertIsNone(re.search(r"\b%s\b" % re.escape(f), t),
                                      "%s: %r needs the emulator's %r" % (name, t, f))

    def test_emu_want_checked_only_with_emu(self):
        import io
        sc = {"steps": [], "want": ["Networks (tried top first)"], "emu_want": ["1. home"], "never": []}
        s = lb.StepScript(sc["steps"], io.StringIO())
        s.on_screen(1.0, "# TimeSync / Networks (tried top first)\n1. office")
        self.assertEqual(lb.screen_verdict(sc, s, "color"), (True, []))
        ok, bad = lb.screen_verdict(sc, s, "color", emu=True)
        self.assertFalse(ok)
        self.assertIn("never showed '1. home'", bad)

    def test_scan_checks_the_pick_on_a_device(self):
        # "Add a network" shows whether or not the pick filled the name in: on a device (no fixture names),
        # only the fixed "Network: <ssid>" line, and never the typed-name field, show that it did.
        sc = lb.SCREENS["scan"]
        steps = [st[1] for st in sc["steps"] if st[0] == "wait"]
        self.assertLess(steps.index("Add a network"), steps.index("Network: "))
        self.assertIn("Network name (SSID):", sc["never"])
        import io
        s = lb.StepScript([("wait", "Add a network", 1), ("wait", "Network: ", 1)], io.StringIO())
        s.on_screen(0.0, "# TimeSync / Add a network\nNetwork name (SSID):")
        for i in range(30):
            if s.events(0.05 * i) == "END":
                break
        self.assertIn("'Network: ' did not show", s.failed or "")

    def test_mono_status_waits_for_done(self):
        # Bench, 2026-12-13: "Sync: done" within ~15 s failed after a port-open boot whose NTP was slow.
        sc = lb.SCREENS["mono-status"]
        waits = {st[1]: st[2] for st in sc["steps"] if st[0] == "wait"}
        self.assertGreaterEqual(waits.get("Sync: done", 0), 8 + 10 + 30)
        self.assertIn("Sync: done", sc["want"])

    def test_color_sync_waits_for_done(self):
        # Bench, 2026-12-13: the colour sync waited 15 s for "done" after "joining Wi-Fi" and failed on an NTP
        # failover. It must cover a slow join (10 s) and the whole NTP timeout (30 s), like mono-status.
        sc = lb.SCREENS["sync"]
        waits = {st[1]: st[2] for st in sc["steps"] if st[0] == "wait"}
        self.assertGreaterEqual(waits["Sync schedule: done"], 10 + 30 + 2)
        self.assertEqual(waits["Sync schedule: done"], lb.SYNC_DONE_AFTER_JOIN_S)
        self.assertEqual(waits["Sync schedule: done"], 45)
        mono = {st[1]: st[2] for st in lb.SCREENS["mono-status"]["steps"] if st[0] == "wait"}
        self.assertEqual(mono["Sync: done"], lb.SYNC_DONE_AFTER_START_S)
        self.assertGreater(mono["Sync: done"], waits["Sync schedule: done"])  # it also waits out the scan

    def test_wire_log(self):
        import io
        w = io.StringIO()
        r = lb.Radio(-1, "/nonexistent", "lua", wire=w)
        r._wire(">", b"TS1 0001 HELLO*ABCD\n")
        r._wire("<", b"")
        r._wire("<", b"\x00\xff")
        lines = w.getvalue().splitlines()
        self.assertEqual(len(lines), 2)
        self.assertTrue(lines[0].endswith("> b'TS1 0001 HELLO*ABCD\\n'"), lines[0])
        self.assertTrue(lines[1].endswith("< b'\\x00\\xff'"), lines[1])
        out = io.StringIO()  # the option exists on the screens command
        with contextlib.redirect_stdout(out), self.assertRaises(SystemExit):
            lb.main(["screens", "--help"])
        self.assertIn("--wire LOG", out.getvalue())

    def test_screen_sd_has_the_whole_tool(self):
        with tempfile.TemporaryDirectory() as d:
            lb.make_screen_sd(d)
            tool = os.path.join(d, "SCRIPTS", "TOOLS", "TimeSync")
            for f in ("main.lua", "color.lua", "mono.lua", "monostat.lua", "link.lua", "selftest.lua"):
                self.assertTrue(os.path.exists(os.path.join(tool, f)), f)
            self.assertIn("mode: LUA", pathlib.Path(os.path.join(d, "RADIO", "radio.yml")).read_text())

    def test_one_connector_scenario(self):
        # Owner, TX16S MK3, 2026-12-14: one connector, AUX1 normally GPS, switched to LUA for the tool: the Test
        # page showed the LUA-only route's needs in red. The scenario runs that install on a radio with GPS mode.
        sc = lb.SCREENS["test-one"]
        self.assertTrue(sc["gps_mode"])
        self.assertIn("AUX1:\r\n      mode: LUA", sc["yml"])
        self.assertNotIn("mode: GPS", sc["yml"])
        self.assertIn("[red] No Global Function", sc["never"])
        with tempfile.TemporaryDirectory() as d:
            lb.make_screen_sd(d)
            path = pathlib.Path(os.path.join(d, "RADIO", "radio.yml"))
            lb.write_screen_yml(d, sc["yml"])
            self.assertEqual(path.read_text(), sc["yml"].replace("\r\n", "\n"))
            lb.write_screen_yml(d)  # the next scenario gets the default back
            self.assertIn("mode: GPS", path.read_text())

    def test_emu_sync_args(self):
        import argparse
        p = argparse.ArgumentParser()
        lb.add_emu_sync_opts(p)
        self.assertEqual(lb.emu_sync_args(p.parse_args([])), [])
        self.assertEqual(lb.emu_sync_args(p.parse_args(["--scan-ms", "7800", "--hold", "0", "--nets", "a,b"])),
                         ["--nets", "a,b", "--scan-ms", "7800", "--hold", "0"])
