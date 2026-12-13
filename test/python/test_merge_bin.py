"""Tests for tools/merge_bin.sh: the three images it writes for one environment (merged-, update-
and firmware-<env>.bin), their offsets and their bytes. The build is faked (synthetic bootloader,
partition table and app image), esptool is the real one PlatformIO pins (`pio pkg exec -p
tool-esptoolpy`), and boot_app0.bin is the Arduino framework's.

Skipped when PlatformIO, its esptool or the framework isn't installed (before the first build),
unless TSYNC_REQUIRE_ESPTOOL=1, which CI sets for the run after its build.

    python3 -m unittest discover -s test/python -v
"""
import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "tools", "merge_bin.sh")
CORE = os.environ.get("PLATFORMIO_CORE_DIR") or os.path.expanduser("~/.platformio")
BOOT_APP0 = os.path.join(CORE, "packages", "framework-arduinoespressif32", "tools", "partitions",
                         "boot_app0.bin")
REAL_PIO = shutil.which("pio")
REQUIRE = os.environ.get("TSYNC_REQUIRE_ESPTOOL") == "1"
ENV = "xiao_esp32c3"
DESC = b"TSYNC-IMAGE 1 XIAO NMEA 0.1.0+abcdef0"


def esptool_missing():
    """Why the real esptool can't run here, or None."""
    if not shutil.which("bash"):
        return "no bash"
    if REAL_PIO is None:
        return "no pio on PATH"
    if not os.path.isfile(BOOT_APP0):
        return "no %s" % BOOT_APP0
    r = subprocess.run([REAL_PIO, "pkg", "exec", "-p", "tool-esptoolpy", "--", "esptool.py", "version"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        return "PlatformIO's tool-esptoolpy isn't installed"
    return None


MISSING = esptool_missing()


def make_app(size=7000):
    """An app image as merge_bin.sh checks it: the head and the TimeSync descriptor at 288."""
    body = bytearray((i * 29 + (i >> 8)) & 0xFF for i in range(size))
    for i in range(len(body)):  # never the private-build marker by chance
        if body[i] == ord("T"):
            body[i] = 0x55
    body[0], body[1] = 0xE9, 3
    body[2], body[3] = 0x02, 0x20  # a flash mode/size esptool must leave alone (not at 0x0)
    body[12:14] = (0x0005).to_bytes(2, "little")
    body[23] = 1
    body[32:36] = (0xABCD5432).to_bytes(4, "little")
    body[288:352] = DESC.ljust(64, b"\0")
    body = bytes(body)
    return body + hashlib.sha256(body).digest()


# Not valid ESP images: esptool leaves them as they are (it only patches a valid bootloader).
BOOTLOADER = b"\xe9\x03\x00\x10" + bytes(range(256)) * 20
PARTITIONS = b"\xaa\x50\x01\x02" + b"\x5a" * 0xBFC


@unittest.skipIf(MISSING and not REQUIRE, MISSING or "")
class MergeBin(unittest.TestCase):
    def setUp(self):
        if MISSING:
            self.fail("TSYNC_REQUIRE_ESPTOOL=1, but " + MISSING)
        self.tmp = tempfile.mkdtemp()
        self.repo = os.path.join(self.tmp, "repo")  # merge_bin.sh writes into its repo root
        os.makedirs(os.path.join(self.repo, "tools"))
        for d in ("include", "src", "lib"):
            os.makedirs(os.path.join(self.repo, d))
        shutil.copy(SCRIPT, os.path.join(self.repo, "tools", "merge_bin.sh"))
        self.build = os.path.join(self.tmp, "build")
        os.makedirs(os.path.join(self.build, ENV))
        self.app = make_app()
        for name, data in (("bootloader.bin", BOOTLOADER), ("partitions.bin", PARTITIONS),
                           ("firmware.bin", self.app)):
            with open(os.path.join(self.build, ENV, name), "wb") as f:
                f.write(data)
        # A pio whose `run` builds nothing (the files above are the build) and whose `pkg exec`
        # is the real one; FAKE_CORRUPT changes the update image esptool wrote.
        bindir = os.path.join(self.tmp, "bin")
        os.makedirs(bindir)
        with open(os.path.join(bindir, "pio"), "w") as f:
            f.write('#!/bin/sh\n'
                    'case "$1" in\n'
                    '  run) exit 0 ;;\n'
                    '  pkg) "%s" "$@" || exit $?\n'
                    '       if [ -n "$FAKE_CORRUPT" ]; then\n'
                    '         for u in update-*.bin; do\n'
                    '           [ -f "$u" ] || continue\n'
                    '           case "$FAKE_CORRUPT" in\n'
                    '             short) head -c $(($(wc -c <"$u") - 1)) "$u" >"$u.t" && mv "$u.t" "$u" ;;\n'
                    '             long) printf "\\377" >>"$u" ;;\n'
                    '             *) printf "\\176" | dd of="$u" bs=1 seek=$FAKE_CORRUPT conv=notrunc 2>/dev/null ;;\n'
                    '           esac\n'
                    '         done\n'
                    '       fi\n'
                    '       exit 0 ;;\n'
                    'esac\n'
                    'exit 99\n' % REAL_PIO)
        os.chmod(os.path.join(bindir, "pio"), 0o755)
        self.env = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"],
                        PLATFORMIO_BUILD_DIR=self.build, PLATFORMIO_CORE_DIR=CORE)
        self.env.pop("FAKE_CORRUPT", None)
        with open(BOOT_APP0, "rb") as f:
            self.boot_app0 = f.read()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def run_script(self, *args, **env):
        e = dict(self.env, **env)
        return subprocess.run(["bash", os.path.join(self.repo, "tools", "merge_bin.sh")] + list(args),
                              cwd=self.tmp, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True)

    def read(self, name):
        with open(os.path.join(self.repo, name), "rb") as f:
            return f.read()

    def check_images(self, suffix=""):
        merged = self.read("merged-%s%s.bin" % (ENV, suffix))
        update = self.read("update-%s%s.bin" % (ENV, suffix))
        app = self.read("firmware-%s%s.bin" % (ENV, suffix))
        self.assertEqual(app, self.app)
        self.assertEqual(len(self.boot_app0), 0x2000)  # otadata: two 4 KB sectors
        # The merged image: bootloader at 0x0, partition table at 0x8000, otadata at 0xe000, app at
        # 0x10000, 0xFF between them: the settings area (NVS, 0x9000-0xDFFF) included.
        self.assertEqual(merged[:len(BOOTLOADER)], BOOTLOADER)
        self.assertEqual(merged[len(BOOTLOADER):0x8000], b"\xff" * (0x8000 - len(BOOTLOADER)))
        self.assertEqual(merged[0x8000:0x8000 + len(PARTITIONS)], PARTITIONS)
        self.assertEqual(merged[0x9000:0xE000], b"\xff" * 0x5000)
        self.assertEqual(merged[0xE000:0x10000], self.boot_app0)
        self.assertEqual(merged[0x10000:], self.app)
        # The update image, flashed at 0xe000: boot_app0 at file offset 0, the app at 0x2000, as
        # they are (no flash mode or size patched in), and nothing after the app.
        self.assertEqual(update[:0x2000], self.boot_app0)
        self.assertEqual(update[0x2000:], self.app)
        self.assertEqual(update[0x2000:0x2004], b"\xe9\x03\x02\x20")
        self.assertEqual(update, merged[0xE000:])
        return merged, update

    def test_the_three_images(self):
        r = self.run_script(ENV)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.check_images()
        self.assertIn("update-%s.bin (flash it at 0xe000: keeps settings)" % ENV, r.stdout)
        self.assertIn("merged-%s.bin (flash it at 0x0: erases settings)" % ENV, r.stdout)
        self.assertIn("WARNING", r.stderr)
        self.assertNotIn("-PRIVATE", " ".join(os.listdir(self.repo)))

    def test_private_names(self):
        with open(os.path.join(self.repo, "include", "secrets.h"), "w") as f:
            f.write("#define X 1\n")
        r = self.run_script(ENV)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("secrets.h", r.stderr)
        self.assertEqual([n for n in os.listdir(self.repo) if n.endswith(".bin")], [])
        r = self.run_script("--allow-secrets", ENV)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.check_images("-PRIVATE")
        self.assertEqual(sorted(n for n in os.listdir(self.repo) if n.endswith(".bin")),
                         sorted("%s-%s-PRIVATE.bin" % (k, ENV) for k in ("merged", "update", "firmware")))

    def test_refuses_an_update_image_that_isnt_the_merged_tail(self):
        # The second esptool run (the update image) comes out wrong: in otadata, in the app, one
        # byte short, one byte long (0xFF, as padding would be).
        for at in ("0", str(0x2000 + 100), "short", "long"):
            r = self.run_script(ENV, FAKE_CORRUPT=at)
            self.assertNotEqual(r.returncode, 0, r.stdout)
            self.assertIn("isn't the tail of merged-%s.bin from 0xe000 on" % ENV, r.stderr)
            self.assertFalse(os.path.exists(os.path.join(self.repo, "merged-%s.bin" % ENV)))
            self.assertFalse(os.path.exists(os.path.join(self.repo, "update-%s.bin" % ENV)))


if __name__ == "__main__":
    unittest.main()
