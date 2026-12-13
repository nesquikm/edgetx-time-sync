"""Tests for tools/lua_bench.py's pieces that need no serial device: its synthetic images pass the same
checks tools/lua_link.py applies (docs/lua-link.md section 7.1), its damaged ones fail the right one, and its
verdicts read a run's results as documented.

    python3 -m unittest discover -s test/python -v
"""
import hashlib
import importlib.util
import os
import tempfile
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
            cfg = open(os.path.join(tool, "lbench_cfg.lua")).read()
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


if __name__ == "__main__":
    unittest.main()
