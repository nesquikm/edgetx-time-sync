"""Tests for tools/check_wm_strings.py on a faked project (platformio.ini, the copy, a WiFiManager in
.pio/libdeps, a firmware.bin), so no build is needed; plus the real copy's blanked lines.

    python3 -m unittest discover -s test/python -v
"""
import contextlib
import glob
import io
import json
import os
import re
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO, "tools"))
import check_wm_strings as cws  # noqa: E402

ENV = "xiao_esp32c3"
LIB = """\
#ifndef _WM_STRINGS_EN_H_
const char HTTP_ROOT_MAIN[]        PROGMEM = "<h1>{t}</h1><h3>{v}</h3>";
const char * const HTTP_PORTAL_MENU[] PROGMEM = {
"<form action='/wifi'    method='get'><button>Configure WiFi</button></form><br/>\\n", // MENU_WIFI
};
const char HTTP_STATUS_ON[]        PROGMEM = "<div class='msg S'><strong>Connected</strong> to {v}</div>";
const char HTTP_STATUS_OFF[]       PROGMEM = "<div class='msg {c}'><strong>Not connected</strong> to {v}{r}</div>"; // {c}
const char HTTP_STATUS_OFFPW[]     PROGMEM = "<br/>Authentication failure"; // no esp32
const char HTTP_STATUS_NONE[]      PROGMEM = "<div class='msg'>No AP set</div>";
#endif
"""
HEAD = '// why\n#define TSYNC_WM_STRINGS_FROM "v2.0.17"\n' + cws.MARKER + "\n"


def blank(text):
    for name in cws.BLANKED:
        text = re.sub(r"^(const char %s\[\]\s+PROGMEM = ).*$" % name, r"\g<1>" + cws.BLANK_TAIL.replace("\\", "\\\\"),
                      text, flags=re.M)
    return text


GOOD_IMAGE = (b"\0<h1>{t}</h1><h3>{v}</h3>\0<form action='/wifi'    method='get'><button>Configure WiFi</button>"
              b"</form><br/>\n\0<br/>Authentication failure\0")


class CheckWmStrings(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="tsync-wmstrings-")
        self.write("platformio.ini", "lib_deps =\n  tzapu/WiFiManager @ 2.0.17\n")
        self.write(cws.COPY, HEAD + blank(LIB))
        self.write(".pio/libdeps/%s/WiFiManager/wm_strings_en.h" % ENV, LIB)
        self.write(".pio/libdeps/%s/WiFiManager/library.json" % ENV, json.dumps({"version": "2.0.17"}))
        self.write_bin(GOOD_IMAGE)
        os.environ.pop("PLATFORMIO_BUILD_DIR", None)

    def tearDown(self):
        shutil.rmtree(self.root)

    def write(self, rel, text):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", newline="") as f:
            f.write(text)

    def write_bin(self, data):
        path = os.path.join(self.root, ".pio", "build", ENV, "firmware.bin")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)

    def run_check(self, *firmware):
        err = io.StringIO()
        args = ["--root", self.root] + (["--firmware"] + list(firmware) if firmware else [])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            rc = cws.main(args)
        return rc, err.getvalue()

    def assertFails(self, needle, *firmware):
        rc, err = self.run_check(*firmware)
        self.assertEqual(rc, 1)
        self.assertIn(needle, err)

    def test_good_project_passes(self):
        self.assertEqual(self.run_check(ENV), (0, ""))

    def test_unblanked_copy_fails(self):
        self.write(cws.COPY, HEAD + LIB)
        self.assertFails("does not match")

    def test_partly_blanked_copy_fails(self):
        self.write(cws.COPY, HEAD + blank(LIB).replace('HTTP_STATUS_ON[]        PROGMEM = ""; // tsync: blanked',
                                                        'HTTP_STATUS_ON[]        PROGMEM = "<b>on</b>";'))
        self.assertFails("does not match")

    def test_library_changed_elsewhere_fails(self):
        self.write(".pio/libdeps/%s/WiFiManager/wm_strings_en.h" % ENV, LIB.replace("{t}</h1>", "{t}</h2>"))
        self.assertFails("does not match")

    def test_library_without_a_blanked_string_fails(self):
        self.write(".pio/libdeps/%s/WiFiManager/wm_strings_en.h" % ENV,
                   "\n".join(l for l in LIB.split("\n") if "HTTP_STATUS_NONE" not in l))
        self.assertFails("expected HTTP_STATUS_ON, HTTP_STATUS_OFF, HTTP_STATUS_NONE")

    def test_pin_bump_fails(self):
        self.write("platformio.ini", "lib_deps =\n  tzapu/WiFiManager @ 2.0.18\n")
        self.assertFails("copy the pinned version")

    def test_library_version_other_than_pin_fails(self):
        self.write(".pio/libdeps/%s/WiFiManager/library.json" % ENV, json.dumps({"version": "2.0.18"}))
        self.assertFails("platformio.ini pins 2.0.17")

    def test_no_libdeps_fails(self):
        shutil.rmtree(os.path.join(self.root, ".pio", "libdeps"))
        self.assertFails("run 'pio run' first")

    def test_missing_marker_fails(self):
        self.write(cws.COPY, blank(LIB))
        self.assertFails("no marker line")

    def test_image_with_status_line_fails(self):
        self.write_bin(GOOD_IMAGE + b"<div class='msg'>No AP set</div>\0")
        self.assertFails("No AP set", ENV)

    def test_image_with_other_status_fails(self):
        self.write_bin(GOOD_IMAGE + b"<div class='msg S'><strong>Connected</strong> to {v}</div>\0")
        self.assertFails("Connected", ENV)

    def test_image_without_menu_fails(self):
        self.write_bin(GOOD_IMAGE.replace(b"Configure WiFi", b"Configure"))
        self.assertFails("lacks", ENV)

    def test_missing_image_fails(self):
        self.assertFails("run 'pio run -e other' first", "other")


class RealCopy(unittest.TestCase):
    """The checked-in copy, without a build: its blanked lines and its version."""

    def test_real_copy_blanks_the_status_lines(self):
        with open(os.path.join(REPO, cws.COPY), encoding="utf-8") as f:
            head, sep, body = f.read().partition(cws.MARKER + "\n")
        self.assertTrue(sep)
        self.assertNotIn("No AP set", body)
        for name in cws.BLANKED:
            self.assertEqual(len(re.findall(r"^const char %s\[\]\s+PROGMEM = %s$" % (name, re.escape(cws.BLANK_TAIL)),
                                            body, re.M)), 1, name)
        self.assertIn('#define TSYNC_WM_STRINGS_FROM "v%s"' % cws.pinned_version(REPO), head)

    def test_build_uses_the_copy(self):
        with open(os.path.join(REPO, "platformio.ini"), encoding="utf-8") as f:
            ini = f.read()
        self.assertIn("'-DWM_STRINGS_FILE=\"tsync_wm_strings_en.h\"'", ini)

    @unittest.skipUnless(glob.glob(os.path.join(REPO, ".pio", "libdeps", "*", "WiFiManager")), "no build yet")
    def test_real_copy_matches_the_library(self):
        self.assertTrue(cws.check_copy(REPO))


if __name__ == "__main__":
    unittest.main()
