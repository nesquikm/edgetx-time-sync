"""Source checks on src/main.cpp's late retry glue (the firmware glue has no native test): the units
handed to the schedule, the calls that apply the settings, TIME's "gave up", and the portal page's refusals.

    python3 -m unittest discover -s test/python -v
"""
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, "..", "..", "src", "main.cpp")


def code(text):
    """`text` without // comments, every run of whitespace as one space."""
    return " ".join(re.sub(r"(?m)(^|\s)//.*$", "", text).split())


def body(src, head):
    """The code of the function that starts with the line `head`, up to its closing brace in column 0."""
    i = src.index("\n" + head)
    return code(src[i:src.index("\n}\n", i)])


class LateRetryGlue(unittest.TestCase):
    def setUp(self):
        with open(MAIN, encoding="utf-8") as f:
            self.src = f.read()

    def test_units(self):
        self.assertIn("g_sync.setLateRetry(r.on, r.minutes * 60000UL, r.capS * 1000UL);",
                      body(self.src, "void applyLateRetry() {"))

    def test_applied_at_boot_after_the_settings_are_read(self):
        setup = body(self.src, "void setup() {")
        self.assertLess(setup.index("g_nets.load("), setup.index(" applyLateRetry();"))
        self.assertLess(setup.index(" applyLateRetry();"), setup.index("g_sync.begin("))

    def test_applied_on_a_change_over_the_link(self):
        self.assertIn("void lateRetryChanged() override { applyLateRetry(); }", code(self.src))

    def test_time_says_still_trying(self):
        self.assertIn("t.gaveUp = !g_sync.stillTrying();", code(self.src))

    def test_the_page_is_registered(self):
        self.assertIn("wm.server->on(tsync::kRouteRetry, HTTP_ANY, [&wm]() { handleRetry(wm); });", code(self.src))

    def test_the_portal_refuses_before_it_saves(self):
        h = body(self.src, "void handleRetry(WiFiManager& wm) {")
        save = h.index("g_nets.setLateRetry(")
        for guard in (r"if \(s\.method\(\) != HTTP_POST\) \{ sendPage\(wm, 405,[^;]*; return; \}",
                      r'if \(!portalHostOk\(wm, "late retry change"\)\) return;',
                      r"if \(!editable\) \{ sendPage\(wm, 403,[^;]*; return; \}"):
            m = re.search(guard, h)
            self.assertIsNotNone(m, guard)
            self.assertLess(m.start(), save, guard)
        self.assertIn("editable = g_nets.portalAuth() != tsync::PortalAuth::OpenFirstSetup;", h)

    def test_the_form_fields(self):
        h = body(self.src, "void handleRetry(WiFiManager& wm) {")
        for name in ("on", "min", "cap"):
            self.assertIn('const String %s = s.arg("%s");' % (name, name), h)


if __name__ == "__main__":
    unittest.main()
