"""Tests for tools/check_dns_override.sh on a faked build directory: the dependency files (.d) and the
symbol list are synthetic (a stand-in `pio` on PATH prints the nm output), so no build is needed.
They pin how the script reads the .d paths: our header only as a whole token, and Windows
separators as well as POSIX ones.

    python3 -m unittest discover -s test/python -v
"""
import os
import shutil
import stat
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "tools", "check_dns_override.sh")
ENV = "xiao_esp32c3"

NM_OURS = """\
42000010 T tsync::buildCaptiveDnsReply(unsigned char const*, unsigned int, tsync::CaptiveDnsConfig const&, unsigned char*, unsigned int)
42000100 T DNSServer::start(unsigned short const&, String const&, IPAddress const&)
42000200 T DNSServer::stop()
42000300 T DNSServer::processNextRequest()
"""

POSIX_DEP = "WiFiManager.cpp.o: .pio/libdeps/x/WiFiManager/WiFiManager.cpp \\\n lib/DNSServer/src/DNSServer.h \\\n lib/tsync_core/src/captive_dns.h\n"
WINDOWS_DEP = ("WiFiManager.cpp.o: .pio\\libdeps\\x\\WiFiManager\\WiFiManager.cpp \\\n"
               " lib\\DNSServer\\src\\DNSServer.h \\\n lib\\tsync_core\\src\\captive_dns.h\n")


@unittest.skipUnless(shutil.which("bash"), "no bash")
class CheckDnsOverride(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="tsync-dnscheck-")
        self.build = os.path.join(self.tmp, "build")
        self.envdir = os.path.join(self.build, ENV)
        os.makedirs(os.path.join(self.envdir, "lib7ef", "WiFiManager"))
        os.makedirs(os.path.join(self.envdir, "src"))
        for name in ("firmware.elf", "firmware.bin"):
            with open(os.path.join(self.envdir, name), "wb") as f:
                f.write(b"\0")
        # firmware.bin must not be older than firmware.elf
        elf = os.path.join(self.envdir, "firmware.elf")
        os.utime(elf, (1000, 1000))
        os.utime(os.path.join(self.envdir, "firmware.bin"), (2000, 2000))
        self.bin = os.path.join(self.tmp, "bin")
        os.makedirs(self.bin)
        with open(os.path.join(self.tmp, "nm.txt"), "w") as f:
            f.write(NM_OURS)
        pio = os.path.join(self.bin, "pio")
        with open(pio, "w") as f:
            f.write("#!/bin/sh\ncat '%s'\n" % os.path.join(self.tmp, "nm.txt"))
        os.chmod(pio, os.stat(pio).st_mode | stat.S_IXUSR)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def write_dep(self, rel, text):
        with open(os.path.join(self.envdir, rel), "w") as f:
            f.write(text)

    def run_script(self):
        env = dict(os.environ, PLATFORMIO_BUILD_DIR=self.build, PATH=self.bin + os.pathsep + os.environ["PATH"])
        return subprocess.run(["bash", SCRIPT, ENV], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True)

    def test_posix_paths_pass(self):
        self.write_dep("lib7ef/WiFiManager/WiFiManager.cpp.d", POSIX_DEP)
        r = self.run_script()
        self.assertEqual(0, r.returncode, r.stdout)
        self.assertIn("DNS override OK", r.stdout)

    def test_windows_paths_pass(self):
        self.write_dep("lib7ef/WiFiManager/WiFiManager.cpp.d", WINDOWS_DEP)
        r = self.run_script()
        self.assertEqual(0, r.returncode, r.stdout)
        self.assertIn("DNS override OK", r.stdout)

    def test_a_longer_path_ending_the_same_way_is_not_ours(self):
        # Another library's lib/DNSServer: the old substring grep took it for ours.
        dep = POSIX_DEP.replace(" lib/DNSServer/src/DNSServer.h", " .pio/libdeps/x/mylib/DNSServer/src/DNSServer.h")
        self.write_dep("lib7ef/WiFiManager/WiFiManager.cpp.d", dep)
        r = self.run_script()
        self.assertEqual(1, r.returncode, r.stdout)
        self.assertIn("did not include lib/DNSServer/src/DNSServer.h", r.stdout)

    def test_a_dot_in_the_name_is_literal(self):
        dep = POSIX_DEP.replace(" lib/DNSServer/src/DNSServer.h", " lib/DNSServer/src/DNSServerxh")
        self.write_dep("lib7ef/WiFiManager/WiFiManager.cpp.d", dep)
        r = self.run_script()
        self.assertEqual(1, r.returncode, r.stdout)

    def test_the_framework_dnsserver_is_caught_with_either_separator(self):
        for path in ("/core/framework-arduinoespressif32/libraries/DNSServer/src/DNSServer.cpp",
                     "C:\\core\\framework-arduinoespressif32\\libraries\\DNSServer\\src\\DNSServer.cpp"):
            with self.subTest(path=path):
                self.write_dep("lib7ef/WiFiManager/WiFiManager.cpp.d", POSIX_DEP)
                self.write_dep("src/main.cpp.d", "main.cpp.o: src/main.cpp \\\n %s\n" % path)
                r = self.run_script()
                self.assertEqual(1, r.returncode, r.stdout)
                self.assertIn("the framework DNSServer is part of the build", r.stdout)


if __name__ == "__main__":
    unittest.main()
