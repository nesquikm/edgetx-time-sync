"""Source checks on src/main.cpp's Wi-Fi TX power cap (the firmware glue has no native test, and the
cap only matters with real hardware): it is checked once after each step that can change it, never
polled on a timer, and the setup portal logs the driver's value at start.

    python3 -m unittest discover -s test/python -v
"""
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, "..", "..", "src", "main.cpp")


def source():
    with open(MAIN, encoding="utf-8") as f:
        return f.read()


class TxPowerChecks(unittest.TestCase):
    def test_no_timer_poll(self):
        # A `if (... >= <ms>) { ...; ... txPowerWithinCap()` block: the old 250 ms polls
        src = source()
        polls = re.findall(r">=\s*\d+\)\s*\{[^{}]{0,200}?txPowerWithinCap\(\)", src)
        self.assertEqual(polls, [])

    def test_checked_after_each_step(self):
        src = source()
        # portal start, the join inside the portal (after enableSTA and after the join), sync
        # attempts (station start, NTP start), the link scan's start
        self.assertGreaterEqual(src.count("txPowerWithinCap()"), 6)
        self.assertTrue(re.search(r"Once after the join[^\n]*\n\s*if \(!txPowerWithinCap\(\)\) abortPortal", src),
                        "no cap check right after the portal's join")

    def test_portal_logs_the_value_at_start(self):
        src = source()
        i = src.index("startConfigPortal(")
        j = src.index("logTxPower(\"portal\")", i)
        k = src.index("while (wm.getConfigPortalActive())", i)
        self.assertLess(j, k)

    def test_hook_comment_says_the_cap_persists(self):
        src = source()
        self.assertNotIn("doesn't document whether a mode change", src)
        self.assertIn("A mode change keeps max_tx_power", src)


if __name__ == "__main__":
    unittest.main()
