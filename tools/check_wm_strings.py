#!/usr/bin/env python3
"""Checks include/tsync_wm_strings_en.h, this project's copy of WiFiManager's
English strings (WM_STRINGS_FILE in platformio.ini), against the library.

    tools/check_wm_strings.py                    the copy, after any `pio run`
    tools/check_wm_strings.py --firmware ENV...  also the built images

The copy must be, below its marker line, exactly the pinned WiFiManager's
wm_strings_en.h with the BLANKED strings emptied (the status line "No AP set"
and its siblings: the header says why). Fails if any WiFiManager in
.pio/libdeps differs from it in any other line, is not the version pinned in
platformio.ini, or the copy says it came from another version; so a pin bump
fails here until the copy is made again. With --firmware, each
.pio/build/ENV/firmware.bin must contain none of the blanked texts and still
contain WiFiManager's other page strings.
"""
import argparse
import difflib
import glob
import json
import os
import re
import sys

COPY = os.path.join("include", "tsync_wm_strings_en.h")
MARKER = "// ---- tsync: verbatim copy of WiFiManager's wm_strings_en.h below ----"
BLANKED = ("HTTP_STATUS_ON", "HTTP_STATUS_OFF", "HTTP_STATUS_NONE")
BLANK_TAIL = '""; // tsync: blanked'
# In every image: WiFiManager's menu and root page are still its own.
KEPT = ("HTTP_ROOT_MAIN", "HTTP_STATUS_OFFPW")
KEPT_TEXT = (b"<button>Configure WiFi</button>",)
STRING_LINE = r'^(const char (%s)\[\]\s+PROGMEM = )"((?:[^"\\]|\\.)*)";.*$'


class Failure(Exception):
    pass


def library_value(lib_text, name):
    """The literal of a one-line `const char NAME[] PROGMEM = "...";` in the library's file."""
    found = [m.group(3) for m in re.finditer(STRING_LINE % re.escape(name), lib_text, re.M)]
    if len(found) != 1:
        raise Failure("WiFiManager's wm_strings_en.h has %d one-line definitions of %s, not 1" % (len(found), name))
    return found[0].encode().decode("unicode_escape").encode("latin-1")


def expected_copy(lib_text):
    """The library's file with the BLANKED strings emptied."""
    out = []
    seen = []
    for line in lib_text.split("\n"):
        m = re.match(STRING_LINE % "|".join(BLANKED), line)
        if m:
            seen.append(m.group(2))
            line = m.group(1) + BLANK_TAIL
        out.append(line)
    if sorted(seen) != sorted(BLANKED):
        raise Failure("WiFiManager's wm_strings_en.h defines %s on one line each, expected %s"
                      % (", ".join(seen) or "none of them", ", ".join(BLANKED)))
    return "\n".join(out)


def read(path):
    try:
        with open(path, encoding="utf-8", newline="") as f:
            return f.read()
    except OSError as e:
        raise Failure("cannot read %s: %s" % (path, e))


def pinned_version(root):
    m = re.findall(r"^\s*tzapu/WiFiManager\s*@\s*(\S+)\s*$", read(os.path.join(root, "platformio.ini")), re.M)
    if len(m) != 1:
        raise Failure("platformio.ini must pin tzapu/WiFiManager exactly once (found %d)" % len(m))
    return m[0]


def check_copy(root):
    """The copy against every WiFiManager in .pio/libdeps; returns the library files checked."""
    pin = pinned_version(root)
    text = read(os.path.join(root, COPY))
    head, sep, body = text.partition(MARKER + "\n")
    if not sep:
        raise Failure("%s has no marker line %r" % (COPY, MARKER))
    m = re.findall(r'^#define TSYNC_WM_STRINGS_FROM "([^"]*)"$', head, re.M)
    if m != ["v" + pin]:
        raise Failure("%s says it was copied from %s, but platformio.ini pins WiFiManager %s: copy the pinned "
                      "version's wm_strings_en.h again" % (COPY, m or "no version", pin))
    libs = sorted(glob.glob(os.path.join(root, ".pio", "libdeps", "*", "WiFiManager", "wm_strings_en.h")))
    if not libs:
        raise Failure("no .pio/libdeps/*/WiFiManager/wm_strings_en.h: run 'pio run' first")
    for lib in libs:
        meta = os.path.join(os.path.dirname(lib), "library.json")
        try:
            version = json.loads(read(meta))["version"]
        except (ValueError, KeyError) as e:
            raise Failure("%s: no version (%s)" % (meta, e))
        if version != pin:
            raise Failure("%s is WiFiManager %s, platformio.ini pins %s" % (lib, version, pin))
        want = expected_copy(read(lib))
        if body != want:
            diff = "".join(difflib.unified_diff(want.splitlines(True), body.splitlines(True),
                                                "expected (%s, blanked)" % lib, COPY + " below the marker", n=1))
            raise Failure("%s does not match WiFiManager %s's wm_strings_en.h with %s blanked:\n%s"
                          % (COPY, version, ", ".join(BLANKED), diff))
    return libs


def check_firmware(root, env, lib_text):
    path = os.path.join(os.environ.get("PLATFORMIO_BUILD_DIR", os.path.join(root, ".pio", "build")), env,
                        "firmware.bin")
    try:
        with open(path, "rb") as f:
            image = f.read()
    except OSError as e:
        raise Failure("%s: %s (run 'pio run -e %s' first)" % (env, e, env))
    gone = [library_value(lib_text, n) for n in BLANKED] + [b"No AP set"]
    for text in gone:
        if text in image:
            raise Failure("%s: firmware.bin still contains %r" % (env, text.decode()))
    for text in [library_value(lib_text, n) for n in KEPT] + list(KEPT_TEXT):
        if text not in image:
            raise Failure("%s: firmware.bin lacks WiFiManager's %r" % (env, text.decode()))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--firmware", nargs="+", metavar="ENV", default=[], help="also check these built images")
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    help=argparse.SUPPRESS)
    args = ap.parse_args(argv)
    try:
        libs = check_copy(args.root)
        print("%s matches WiFiManager's strings (%d copies) except %s" % (COPY, len(libs), ", ".join(BLANKED)))
        lib_text = read(libs[0])
        for env in args.firmware:
            check_firmware(args.root, env, lib_text)
            print("%s: no WiFiManager status line in firmware.bin, its other strings present" % env)
    except Failure as e:
        print("check_wm_strings.py: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
