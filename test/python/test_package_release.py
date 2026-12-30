"""Tests for tools/package_release.sh --no-build: the release set it writes and everything it
refuses, in a throwaway git repository with fake images (no PlatformIO needed).

    python3 -m unittest discover -s test/python -v
"""
import hashlib
import os
import pathlib
import shutil
import subprocess
import tempfile
import time
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "tools", "package_release.sh")
NOTES = os.path.join(REPO, ".github", "release-notes.md")

ENVS = ["xiao_esp32c3", "supermini_esp32c3", "xiao_esp32c3_crsf", "supermini_esp32c3_crsf"]
APP_ENVS = ["xiao_esp32c3", "supermini_esp32c3"]  # firmware-<env>.bin published for these only
MARKER = b"TSYNC-PRIVATE-BUILD"
URL = "https://github.com/example/tsync"
VERSION = "0.1.0"
HAVE_TOOLS = all(shutil.which(t) for t in ("git", "bash"))


def board_variant(env):
    return ("XIAO" if env.startswith("xiao_") else "SUPERMINI",
            "CRSF" if env.endswith("_crsf") else "NMEA")


def make_app(env, version, size=6000, desc=None, extra=b""):
    """An app image with the docs/lua-link.md section 7.1 head and its SHA-256 appended."""
    body = bytearray((i * 37 + len(env) * 11 + (i >> 7)) & 0xFF for i in range(size))
    for i in range(len(body)):  # never the marker by chance
        if body[i] == ord("T"):
            body[i] = 0x55
    body[0], body[1] = 0xE9, 3
    body[12:14] = (0x0005).to_bytes(2, "little")
    body[23] = 1
    body[24:28] = (0x3C000020).to_bytes(4, "little")
    body[28:32] = (0x2000).to_bytes(4, "little")
    body[32:36] = (0xABCD5432).to_bytes(4, "little")
    if desc is None:
        desc = ("TSYNC-IMAGE 1 %s %s %s" % (board_variant(env) + (version,))).encode()
    body[288:352] = desc.ljust(64, b"\0")[:64]
    body += extra
    return bytes(body) + hashlib.sha256(bytes(body)).digest()


def make_merged(app):
    boot = bytearray(b"\xff" * 0x10000)
    boot[0:4] = b"\xe9\x03\x02\x20"
    boot[0x8000:0x8004] = b"\xaa\x50\x01\x02"
    boot[0xE000:0xE004] = b"\x01\x00\x00\x00"  # otadata (boot_app0): sequence 1, then its CRC
    boot[0xE01C:0xE020] = b"\x9a\x98\x43\x47"
    boot[0xF000:0xF004] = b"\x00\x00\x00\x00"
    return bytes(boot) + app


def write_images(folder, version, apps=None):
    """merged-, update- and firmware-<env>.bin for every environment, as merge_bin.sh writes:
    update-<env>.bin is the merged image from 0xe000 on."""
    os.makedirs(folder, exist_ok=True)
    for env in ENVS:
        app = (apps or {}).get(env) or make_app(env, version)
        merged = make_merged(app)
        for name, data in (("firmware", app), ("merged", merged), ("update", merged[0xE000:])):
            with open(os.path.join(folder, "%s-%s.bin" % (name, env)), "wb") as f:
                f.write(data)


def git(repo, *args):
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", TZ="UTC")
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
         "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"] + list(args),
        cwd=repo, env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ).stdout.decode().strip()


LUA = {"main.lua": b"-- main\nreturn {}\n", "link.lua": b"-- link\nreturn {}\n",
       "update.lua": b"-- update\nreturn {}\n", "color.lua": b"-- color\nreturn {}\n",
       "mono.lua": b"-- mono\nreturn {}\n", "monostat.lua": b"-- stat\n", "monoclk.lua": b"-- clk\n",
       "monochk.lua": b"-- chk\n", "mononet.lua": b"-- net\n", "monolate.lua": b"-- late\n",
       "monohelp.lua": b"-- help\n"}
TSYNC = b"-- tsync\nreturn {}\n"
TSYNC_PATH = "radio/SCRIPTS/FUNCTIONS/tsync.lua"


@unittest.skipUnless(HAVE_TOOLS, "needs git and bash")
class PackageRelease(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.repo = os.path.join(self.tmp, "repo")
        self.put("tools/package_release.sh", pathlib.Path(SCRIPT).read_bytes(), mode=0o755)
        self.put(".github/release-notes.md", pathlib.Path(NOTES).read_bytes())
        self.put("src/config.h", b'#ifndef TSYNC_FW_VERSION\n#define TSYNC_FW_VERSION "%s"\n#endif\n'
                 % VERSION.encode())
        self.put(".gitignore", b"*.bin\ndist/\n")
        self.put("CHANGELOG.md", b"# Changelog\n\n## %s (2026-12-14)\n\n- things\n" % VERSION.encode())
        for name, data in LUA.items():
            self.put("radio/SCRIPTS/TOOLS/TimeSync/" + name, data)
        self.put(TSYNC_PATH, TSYNC)
        self.put("radio/SCRIPTS/TOOLS/TimeSync/notes.txt", b"not a Lua file\n")
        self.commit()
        self.images = os.path.join(self.tmp, "images")
        write_images(self.images, self.expected)
        self.out = os.path.join(self.tmp, "out")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def put(self, rel, data, mode=0o644):
        path = os.path.join(self.repo, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        os.chmod(path, mode)

    def commit(self):
        if not os.path.isdir(os.path.join(self.repo, ".git")):
            git(self.repo, "init", "-q")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-qm", "c")
        self.rev = git(self.repo, "rev-parse", "--short=7", "HEAD")
        self.expected = "%s+%s" % (VERSION, self.rev)

    def run_script(self, *extra, version=VERSION, out=None, images=None, url=True, env=None):
        args = ["bash", os.path.join(self.repo, "tools", "package_release.sh"), version,
                out or self.out, "--no-build", "--build-dir", images or self.images]
        if url:
            args += ["--repo-url", URL]
        e = dict(os.environ)
        for name in ("GITHUB_SERVER_URL", "GITHUB_REPOSITORY", "GITHUB_ACTIONS"):
            e.pop(name, None)
        e.update(env or {})
        return subprocess.run(args + list(extra), cwd=self.tmp, env=e, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, universal_newlines=True)

    def ok(self, *a, **kw):
        r = self.run_script(*a, **kw)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def refused(self, why, *a, keep=(), **kw):
        r = self.run_script(*a, **kw)
        self.assertNotEqual(r.returncode, 0, r.stdout)
        self.assertIn(why, r.stderr)
        self.assertNotIn("release set ready", r.stdout)
        self.assertNotIn("LOCAL DRY RUN", r.stdout)
        out = kw.get("out") or self.out
        # Nothing it wrote stays behind (only what was there before: keep).
        self.assertEqual(sorted(os.listdir(out)) if os.path.exists(out) else [], sorted(keep))
        if out == self.out:
            shutil.rmtree(out, ignore_errors=True)
        return r

    def file(self, name):
        with open(os.path.join(self.out, name), "rb") as f:
            return f.read()

    # ---- the release set ----

    def test_the_full_set(self):
        r = self.ok()
        zip_name = "TimeSync-lua-%s.zip" % VERSION
        assets = sorted(["merged-%s.bin" % e for e in ENVS] + ["update-%s.bin" % e for e in ENVS]
                        + ["firmware-%s.bin" % e for e in APP_ENVS] + [zip_name])
        self.assertEqual(sorted(os.listdir(self.out)),
                         sorted(assets + ["SHA256SUMS", "release-notes.md"]))
        self.assertEqual(len(assets), 11)  # the CRSF app images stay out: USB takes an image
        for name in [a for a in assets if a.endswith(".bin")]:
            with open(os.path.join(self.images, name), "rb") as f:
                self.assertEqual(self.file(name), f.read())
        for env in ENVS:  # the update image is the merged one from 0xe000 on
            self.assertEqual(self.file("update-%s.bin" % env), self.file("merged-%s.bin" % env)[0xE000:])
        sums = self.file("SHA256SUMS").decode()
        self.assertEqual(sums, "".join("%s  %s\n" % (hashlib.sha256(self.file(n)).hexdigest(), n)
                                       for n in assets))
        for name in os.listdir(self.out):  # every file listed with its size
            self.assertIn("%d  %s" % (len(self.file(name)), os.path.join(os.path.realpath(self.out), name)),
                          r.stdout)
        self.assertIn("release set ready: v%s, version %s" % (VERSION, self.expected), r.stdout)

    def test_checksums_verify_with_the_system_tool(self):
        self.ok()
        tool = (["sha256sum", "-c", "SHA256SUMS"] if shutil.which("sha256sum")
                else ["shasum", "-a", "256", "-c", "SHA256SUMS"])
        if not shutil.which(tool[0]):
            self.skipTest("no sha256sum or shasum")
        subprocess.run(tool, cwd=self.out, check=True, stdout=subprocess.PIPE)

    def test_the_lua_zip(self):
        self.ok()
        z = zipfile.ZipFile(os.path.join(self.out, "TimeSync-lua-%s.zip" % VERSION))
        names = [i.filename for i in z.infolist()]
        sd = "SCRIPTS/TOOLS/TimeSync/"
        self.assertEqual(names, ["SCRIPTS/", "SCRIPTS/FUNCTIONS/", "SCRIPTS/FUNCTIONS/tsync.lua", "SCRIPTS/TOOLS/", sd,
                                 sd + "color.lua", sd + "link.lua", sd + "main.lua", sd + "mono.lua",
                                 sd + "monochk.lua", sd + "monoclk.lua", sd + "monohelp.lua", sd + "monolate.lua",
                                 sd + "mononet.lua", sd + "monostat.lua",
                                 sd + "update.lua", sd + "update/"])
        # the commit's date: EdgeTX only recompiles a script that is newer than its .luac
        stamp = int(git(self.repo, "show", "-s", "--format=%ct", "HEAD"))
        want = time.gmtime(stamp - stamp % 2)[:6]
        self.assertGreater(want, (2026, 1, 1, 0, 0, 0))
        for info in z.infolist():
            self.assertEqual(info.date_time, want)
            self.assertEqual(info.compress_type, zipfile.ZIP_STORED)
            if info.filename.endswith("/"):
                self.assertEqual(info.file_size, 0)
                self.assertTrue(info.external_attr & 0x10)
            elif info.filename == "SCRIPTS/FUNCTIONS/tsync.lua":
                self.assertEqual(z.read(info), TSYNC)
                self.assertEqual(info.external_attr >> 16, 0o100644)
            else:
                self.assertEqual(z.read(info), LUA[info.filename[len(sd):]])
                self.assertEqual(info.external_attr >> 16, 0o100644)

    def test_the_zip_is_deterministic(self):
        self.ok()
        first = self.file("TimeSync-lua-%s.zip" % VERSION)
        sums = self.file("SHA256SUMS")
        shutil.rmtree(self.out)
        os.utime(os.path.join(self.repo, "radio/SCRIPTS/TOOLS/TimeSync/main.lua"), (1e9, 1e9))
        self.ok()
        self.assertEqual(self.file("TimeSync-lua-%s.zip" % VERSION), first)
        self.assertEqual(self.file("SHA256SUMS"), sums)

    def test_the_zip_takes_the_commit_not_the_work_tree(self):
        self.put("radio/SCRIPTS/TOOLS/TimeSync/main.lua", b"-- edited, not committed\n")
        self.put("radio/SCRIPTS/TOOLS/TimeSync/new.lua", b"-- untracked\n")
        self.ok()
        z = zipfile.ZipFile(os.path.join(self.out, "TimeSync-lua-%s.zip" % VERSION))
        self.assertEqual(z.read("SCRIPTS/TOOLS/TimeSync/main.lua"), LUA["main.lua"])
        self.assertNotIn("SCRIPTS/TOOLS/TimeSync/new.lua", z.namelist())

    def test_every_lua_file_of_the_commit(self):
        self.put("radio/SCRIPTS/TOOLS/TimeSync/selftest.lua", b"-- test\n")
        self.put("radio/SCRIPTS/TOOLS/TimeSync/sub/deep.lua", b"-- not on the card\n")
        self.commit()
        write_images(self.images, self.expected)
        self.ok()
        z = zipfile.ZipFile(os.path.join(self.out, "TimeSync-lua-%s.zip" % VERSION))
        self.assertEqual(z.read("SCRIPTS/TOOLS/TimeSync/selftest.lua"), b"-- test\n")
        self.assertNotIn("SCRIPTS/TOOLS/TimeSync/sub/deep.lua", z.namelist())

    def test_the_notes(self):
        self.ok()
        notes = self.file("release-notes.md").decode()
        self.assertTrue(notes.startswith("> ⚠️ **Early release, tested in one radio so far**"))
        self.assertIn("%s+%s" % (VERSION, self.rev), notes)
        self.assertIn("%s/blob/v%s/README.md" % (URL, VERSION), notes)
        self.assertIn("TimeSync-lua-%s.zip" % VERSION, notes)
        self.assertNotIn("{{", notes)
        for env in ENVS:
            self.assertIn("`merged-%s.bin`" % env, notes)
            self.assertIn("update-%s.bin" % env, notes)
        for env in APP_ENVS:
            self.assertIn("`firmware-%s.bin`" % env, notes)
        for env in ENVS:
            if env not in APP_ENVS:
                self.assertNotIn("firmware-%s.bin" % env, notes)

    def test_repo_url_from_github_actions(self):
        self.ok(url=False, env={"GITHUB_SERVER_URL": "https://github.com",
                                "GITHUB_REPOSITORY": "someone/fork"})
        self.assertIn("https://github.com/someone/fork/blob/v%s/" % VERSION,
                      self.file("release-notes.md").decode())

    def test_images_from_the_repo_root_by_default(self):
        write_images(self.repo, self.expected)  # where merge_bin.sh writes them (*.bin: ignored)
        args = ["bash", os.path.join(self.repo, "tools", "package_release.sh"), VERSION, self.out,
                "--no-build", "--repo-url", URL]
        r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           universal_newlines=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_an_ignored_folder_in_the_repo(self):
        out = os.path.join(self.repo, "dist", "rel")
        self.ok(out=out)
        self.assertTrue(os.path.isfile(os.path.join(out, "SHA256SUMS")))
        self.assertEqual(git(self.repo, "status", "--porcelain"), "")

    # ---- refusals ----

    def test_refuses_an_output_folder_the_repo_tracks(self):
        out = os.path.join(self.repo, "release")
        self.refused("not ignored by git", out=out)
        self.assertFalse(os.path.exists(out))  # and leaves no folder behind
        self.assertEqual(git(self.repo, "status", "--porcelain"), "")

    def test_refuses_the_repo_and_git_folders(self):
        self.refused("the repo itself", out=self.repo, keep=os.listdir(self.repo))
        self.refused("inside .git", out=os.path.join(self.repo, ".git", "x"))

    def test_refuses_a_folder_that_isnt_empty(self):
        os.makedirs(self.out)
        # Someone else's files, even with an asset's name, are left alone.
        for name in ("old.bin", "merged-xiao_esp32c3.bin", "SHA256SUMS"):
            pathlib.Path(os.path.join(self.out, name)).write_bytes(b"")
        self.refused("isn't empty", keep=("old.bin", "merged-xiao_esp32c3.bin", "SHA256SUMS"))

    def test_refuses_a_missing_image(self):
        for name in ("merged-supermini_esp32c3_crsf.bin", "firmware-xiao_esp32c3.bin",
                     "firmware-xiao_esp32c3_crsf.bin", "update-xiao_esp32c3.bin",
                     "update-supermini_esp32c3_crsf.bin"):
            os.remove(os.path.join(self.images, name))
            self.refused(name + " is missing")
            write_images(self.images, self.expected)

    def test_refuses_the_marker_anywhere(self):
        app = make_app("xiao_esp32c3", self.expected, extra=b"..." + MARKER + b"...")
        write_images(self.images, self.expected, {"xiao_esp32c3": app})
        self.refused("firmware-xiao_esp32c3.bin contains TSYNC-PRIVATE-BUILD")

    def test_refuses_the_marker_in_a_merged_image_only(self):
        path = os.path.join(self.images, "merged-supermini_esp32c3.bin")
        data = bytearray(pathlib.Path(path).read_bytes())
        data[0x100:0x100 + len(MARKER)] = MARKER  # in the bootloader part
        pathlib.Path(path).write_bytes(bytes(data))
        self.refused("merged-supermini_esp32c3.bin contains TSYNC-PRIVATE-BUILD")

    def test_refuses_the_marker_in_the_lua_zip(self):
        self.put("radio/SCRIPTS/TOOLS/TimeSync/main.lua", b"-- " + MARKER + b"\n")
        self.commit()
        write_images(self.images, self.expected)
        self.refused("TimeSync-lua-%s.zip contains TSYNC-PRIVATE-BUILD" % VERSION)

    def check_descriptor_refused(self, env, version=None, desc=None, why="descriptor"):
        app = make_app(env, version or self.expected, desc=desc)
        write_images(self.images, self.expected, {env: app})
        self.refused(why)

    def test_refuses_a_dirty_build(self):
        self.check_descriptor_refused("supermini_esp32c3", self.expected + "-dirty",
                                      why='descriptor "TSYNC-IMAGE 1 SUPERMINI NMEA %s-dirty"'
                                      % self.expected)

    def test_refuses_another_commit_or_version(self):
        self.check_descriptor_refused("xiao_esp32c3", VERSION + "+0000000")
        self.check_descriptor_refused("xiao_esp32c3", VERSION)
        self.check_descriptor_refused("xiao_esp32c3", "0.1.1+" + self.rev)
        self.check_descriptor_refused("xiao_esp32c3", self.expected + "x")

    def test_refuses_another_board_or_variant(self):
        for env, desc in (("xiao_esp32c3", "TSYNC-IMAGE 1 SUPERMINI NMEA %s"),
                          ("xiao_esp32c3", "TSYNC-IMAGE 1 XIAO NOLINK %s"),
                          ("xiao_esp32c3", "TSYNC-IMAGE 1 XIAO CRSF %s"),
                          ("supermini_esp32c3_crsf", "TSYNC-IMAGE 1 SUPERMINI NMEA %s"),
                          ("supermini_esp32c3_crsf", "TSYNC-IMAGE 1 XIAO CRSF %s"),
                          ("supermini_esp32c3_crsf", "TSYNC-IMAGE 2 SUPERMINI CRSF %s")):
            self.check_descriptor_refused(env, desc=(desc % self.expected).encode())

    def test_refuses_a_descriptor_that_isnt_nul_padded(self):
        desc = ("TSYNC-IMAGE 1 XIAO NMEA %s" % self.expected).encode() + b"\0junk"
        self.check_descriptor_refused("xiao_esp32c3", desc=desc, why="NUL-padded")

    def test_refuses_a_broken_app_head_or_hash(self):
        good = make_app("xiao_esp32c3", self.expected)
        for i, why in ((0, "isn't an ESP32-C3 app image"), (12, "isn't an ESP32-C3 app image"),
                       (23, "isn't an ESP32-C3 app image"), (32, "no IDF app descriptor"),
                       (1000, "appended SHA-256")):
            bad = bytearray(good)
            bad[i] ^= 0x01
            if i != 1000:  # keep the hash right, so the head check is what refuses
                bad[-32:] = hashlib.sha256(bytes(bad[:-32])).digest()
            write_images(self.images, self.expected, {"xiao_esp32c3": bytes(bad)})
            self.refused(why)
        write_images(self.images, self.expected, {"xiao_esp32c3": good[:300]})
        self.refused("too short")

    def test_refuses_a_merged_image_of_another_build(self):
        other = make_app("xiao_esp32c3", self.expected, size=6001)
        with open(os.path.join(self.images, "merged-xiao_esp32c3.bin"), "wb") as f:
            f.write(make_merged(other))
        self.refused("the app at 0x10000 isn't firmware-xiao_esp32c3.bin")

    def test_refuses_a_crsf_merged_image_of_another_build(self):
        # The CRSF app image isn't published, but its merged image is still checked against it.
        other = make_app("supermini_esp32c3_crsf", self.expected, size=6001)
        with open(os.path.join(self.images, "merged-supermini_esp32c3_crsf.bin"), "wb") as f:
            f.write(make_merged(other))
        self.refused("the app at 0x10000 isn't firmware-supermini_esp32c3_crsf.bin")

    def update_refused(self, env, change):
        path = os.path.join(self.images, "update-%s.bin" % env)
        with open(path, "rb") as f:
            data = bytearray(f.read())
        data = change(data)
        with open(path, "wb") as f:
            f.write(bytes(data))
        self.refused("update-%s.bin isn't merged-%s.bin from 0xe000 to the end of its app" % (env, env))
        write_images(self.images, self.expected)

    def test_refuses_an_update_image_that_isnt_the_merged_tail(self):
        def flip(at):
            def change(data):
                data[at] ^= 0x01
                return data
            return change
        for env in ENVS:  # one byte off: in otadata, at the app's start, in its middle, at its end
            for at in (0, 0x1C, 0x1000, 0x1FFF, 0x2000, 0x2000 + 288, 0x2000 + 3000, -1):
                self.update_refused(env, flip(at))
        self.update_refused("xiao_esp32c3", lambda d: d[:-1])  # one byte short
        self.update_refused("xiao_esp32c3", lambda d: d + b"\xff")  # one byte long
        self.update_refused("xiao_esp32c3", lambda d: d[0x2000:])  # the app alone
        self.update_refused("xiao_esp32c3", lambda d: b"\xff" * 0x2000 + d)  # starting at 0xc000
        self.update_refused("xiao_esp32c3", lambda d: d[0x1000:])  # starting at 0xf000
        # Another build's update image (its own merged image's tail).
        other = make_merged(make_app("supermini_esp32c3_crsf", self.expected, size=6001))[0xE000:]
        self.update_refused("supermini_esp32c3_crsf", lambda d: bytearray(other))
        # Another environment's.
        with open(os.path.join(self.images, "update-supermini_esp32c3.bin"), "rb") as f:
            sibling = f.read()
        self.update_refused("xiao_esp32c3", lambda d: bytearray(sibling))

    def test_refuses_a_crsf_build_of_another_commit(self):
        self.check_descriptor_refused("xiao_esp32c3_crsf", self.expected + "-dirty")

    def test_cleans_up_a_folder_it_created(self):
        out = os.path.join(self.repo, "dist", "rel")
        app = make_app("xiao_esp32c3", self.expected, extra=MARKER)
        write_images(self.images, self.expected, {"xiao_esp32c3": app})
        self.refused("contains TSYNC-PRIVATE-BUILD", out=out)
        self.assertFalse(os.path.exists(out))
        self.assertEqual(git(self.repo, "status", "--porcelain"), "")

    def test_cleans_up_a_folder_it_was_given(self):
        self.put(".github/release-notes.md", b"{{NOPE}}\n")
        os.makedirs(self.out)
        self.refused("unknown placeholder {{NOPE}}")  # an empty folder given stays, empty
        os.makedirs(self.out)
        write_images(self.images, self.expected,
                     {"supermini_esp32c3": make_app("supermini_esp32c3", self.expected, extra=b"/Users/x/")})
        self.put(".github/release-notes.md", pathlib.Path(NOTES).read_bytes())
        r = self.run_script()
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(os.listdir(self.out), [])  # SHA256SUMS never written, the rest removed

    # ---- local paths ----

    def with_bytes(self, data, env="xiao_esp32c3"):
        write_images(self.images, self.expected, {env: make_app(env, self.expected, extra=data)})

    def test_refuses_a_local_path(self):
        for path in (b"/Users/someone/.platformio/x.c", b"/private/var/x.c",
                     b"/var/folders/ab/cd/T/x.c", b"/home/alice/.platformio/x.c", b"/home/runnerx/x.c",
                     b"/home//x", b"/opt/pio/packages/framework-arduinoespressif32/cores/esp32/x.c",
                     b"/opt/p/packages/toolchain-riscv32-esp/x.h",
                     b"/home/runner/x/packages/framework-arduinoespressif32/x.c"):
            for env in ("supermini_esp32c3", "xiao_esp32c3_crsf"):
                self.with_bytes(b"\0" + path + b"\0", env)
                r = self.refused("contains a local path")
                self.assertIn(path.decode(), r.stderr)
                self.assertIn("--allow-local-paths", r.stderr)

    def test_refuses_a_local_path_in_the_bootloader_part(self):
        path = os.path.join(self.images, "merged-xiao_esp32c3.bin")
        data = bytearray(pathlib.Path(path).read_bytes())
        data[0x200:0x200 + 9] = b"/Users/x/"
        pathlib.Path(path).write_bytes(bytes(data))
        self.refused("merged-xiao_esp32c3.bin contains a local path (/Users/x/")

    def test_refuses_a_local_path_in_the_lua_zip(self):
        self.put("radio/SCRIPTS/TOOLS/TimeSync/main.lua", b"-- /home/someone/x\n")
        self.commit()
        write_images(self.images, self.expected)
        self.refused("TimeSync-lua-%s.zip contains a local path" % VERSION)

    def test_a_runners_paths_are_fine(self):
        self.with_bytes(b"\0/home/runner/.platformio/packages/framework-arduinoespressif32/cores/x.c\0"
                        b"/home/runner/.platformio/packages/toolchain-riscv32-esp/y.h\0"
                        b"/home/runner/work/esp32-arduino-lib-builder/esp-idf/z.c\0/IDF/components/a.c\0"
                        b"/builds/idf/crosstool-NG/b.c\0/Users\0/privatex/\0")
        r = self.ok()
        self.assertIn("release set ready", r.stdout)

    def test_allow_local_paths_is_a_dry_run(self):
        self.with_bytes(b"\0/Users/someone/.platformio/x.c\0")
        r = self.ok("--allow-local-paths")
        self.assertNotIn("release set ready", r.stdout)
        self.assertIn("LOCAL DRY RUN", r.stdout)
        self.assertIn("never publish", r.stdout)
        self.assertIn("NOTE: --allow-local-paths", r.stderr)
        self.assertIn("firmware-xiao_esp32c3.bin contains a local path (/Users/someone/", r.stderr)
        self.assertIn("SHA256SUMS", os.listdir(self.out))
        for name in os.listdir(self.out):  # the set is listed
            self.assertIn(os.path.join(os.path.realpath(self.out), name), r.stdout)

    def test_allow_local_paths_keeps_every_other_check(self):
        self.with_bytes(b"\0/Users/x/\0" + MARKER)
        self.refused("contains TSYNC-PRIVATE-BUILD", "--allow-local-paths")

    def test_allow_local_paths_never_in_github_actions(self):
        self.refused("never in GitHub Actions", "--allow-local-paths", env={"GITHUB_ACTIONS": "true"})

    # ---- secrets.h, with --no-build too ----

    def test_refuses_a_secrets_h_anywhere(self):
        for rel in ("include/secrets.h", "src/Secrets.H", "secrets.h", "test/deep/SECRETS.h"):
            self.put(rel, b"#define X 1\n")
            self.refused("secrets.h found")
            os.remove(os.path.join(self.repo, rel))
        self.ok()

    def test_a_secrets_h_in_git_or_pio_is_not_the_tree(self):
        self.put(".pio/libdeps/x/secrets.h", b"")
        self.put(".git/secrets.h", b"")
        self.put("include/secrets.example.h", b"")
        self.put("include/secrets.h.bak", b"")
        self.ok()

    def test_refuses_notes_that_dont_name_an_asset(self):
        notes = pathlib.Path(NOTES).read_bytes()
        for name in (b"`firmware-supermini_esp32c3.bin`", b"`merged-xiao_esp32c3_crsf.bin`", b"SHA256SUMS",
                     b"update-supermini_esp32c3.bin", b"update-xiao_esp32c3_crsf.bin"):
            self.put(".github/release-notes.md", notes.replace(name, b"x"))
            self.refused("doesn't name the asset %s" % name.decode().strip("`"))

    def test_refuses_notes_that_name_a_crsf_app_image(self):
        notes = pathlib.Path(NOTES).read_bytes()
        for env in ENVS:
            if env not in APP_ENVS:
                self.put(".github/release-notes.md", notes + b"\n`firmware-%s.bin`\n" % env.encode())
                self.refused("names firmware-%s.bin, which isn't released" % env)

    def test_refuses_a_short_merged_image(self):
        path = os.path.join(self.images, "merged-xiao_esp32c3.bin")
        data = pathlib.Path(path).read_bytes()
        pathlib.Path(path).write_bytes(data[:-1])
        self.refused("too short or doesn't start with a bootloader")

    def test_refuses_a_changelog_without_the_version(self):
        self.put("CHANGELOG.md", b"# Changelog\n\n## 0.1.1\n\n## 0.1.00\n\n### 0.1.0\n")
        self.commit()
        write_images(self.images, self.expected)
        self.refused("CHANGELOG.md has no '## %s' section" % VERSION)
        os.remove(os.path.join(self.repo, "CHANGELOG.md"))
        self.commit()
        write_images(self.images, self.expected)
        self.refused("CHANGELOG.md has no '## %s' section" % VERSION)

    def test_changelog_heading_forms(self):
        for head in (b"## 0.1.0", b"## 0.1.0 (2026-12-14)", b"## 0.1.0 - 2026-12-14"):
            self.put("CHANGELOG.md", b"# Changelog\n\n" + head + b"\n")
            self.commit()
            write_images(self.images, self.expected)
            shutil.rmtree(self.out, ignore_errors=True)
            self.ok()

    def test_notes_point_at_the_changelog(self):
        self.ok()
        with open(os.path.join(self.out, "release-notes.md"), encoding="utf-8") as f:
            notes = f.read()
        self.assertIn("## Changes since the last release", notes)
        self.assertIn("%s/blob/v%s/CHANGELOG.md" % (URL, VERSION), notes)

    def test_refuses_a_version_that_isnt_config_h(self):
        self.refused("isn't TSYNC_FW_VERSION in src/config.h", version="0.1.1")

    def test_refuses_a_version_that_isnt_semver(self):
        for v in ("v0.1.0", "0.1", "0.1.0-rc1", "01.1.0", "0.1.0+abc"):
            self.refused("isn't X.Y.Z", version=v)

    def test_refuses_a_missing_main_or_link_lua(self):
        for name in ("main.lua", "link.lua", "color.lua", "mono.lua", "monochk.lua", "monolate.lua", "monohelp.lua"):
            git(self.repo, "rm", "-q", "radio/SCRIPTS/TOOLS/TimeSync/" + name)
            self.commit()
            write_images(self.images, self.expected)
            self.refused("%s isn't in the commit" % name)
            self.put("radio/SCRIPTS/TOOLS/TimeSync/" + name, LUA[name])
            self.commit()

    def test_refuses_a_missing_tsync_lua(self):
        git(self.repo, "rm", "-q", TSYNC_PATH)
        self.commit()
        write_images(self.images, self.expected)
        self.refused("radio/SCRIPTS/FUNCTIONS/tsync.lua isn't in the commit")

    def test_refuses_the_marker_in_tsync_lua(self):
        self.put(TSYNC_PATH, b"-- " + MARKER + b"\n")
        self.commit()
        write_images(self.images, self.expected)
        self.refused("TimeSync-lua-%s.zip contains TSYNC-PRIVATE-BUILD" % VERSION)

    def test_refuses_an_unknown_placeholder(self):
        self.put(".github/release-notes.md", b"{{VERSION}} {{WHAT}}\n")
        self.refused("unknown placeholder {{WHAT}}")

    def test_refuses_without_a_repo_url(self):
        self.refused("--repo-url is needed", url=False)
        self.refused("not an https URL", "--repo-url", "http://example.com/x", url=False)

    def test_refuses_an_odd_short_hash(self):
        # A git that answers rev-parse oddly (here: upper case); everything else is the real git.
        bindir = os.path.join(self.tmp, "bin")
        os.makedirs(bindir)
        wrapper = os.path.join(bindir, "git")
        with open(wrapper, "w") as f:
            f.write('#!/bin/sh\ncase "$*" in *rev-parse*) echo 1A2B3C4; exit 0 ;; esac\n'
                    'exec "%s" "$@"\n' % shutil.which("git"))
        os.chmod(wrapper, 0o755)
        write_images(self.images, VERSION + "+1A2B3C4")
        self.refused("isn't 7 hex digits", env={"PATH": bindir + os.pathsep + os.environ["PATH"]})

    def test_refuses_build_dir_without_no_build(self):
        r = subprocess.run(["bash", os.path.join(self.repo, "tools", "package_release.sh"), VERSION,
                            self.out, "--build-dir", self.images, "--repo-url", URL],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("--build-dir goes with --no-build", r.stderr)


if __name__ == "__main__":
    unittest.main()
