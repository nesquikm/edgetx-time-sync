"""Tests for tools/package_release.sh --no-build: the release set it writes and everything it
refuses, in a throwaway git repository with fake images (no PlatformIO needed).

    python3 -m unittest discover -s test/python -v
"""
import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "tools", "package_release.sh")
NOTES = os.path.join(REPO, ".github", "release-notes.md")

ENVS = ["xiao_esp32c3", "supermini_esp32c3", "xiao_esp32c3_crsf", "supermini_esp32c3_crsf"]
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
    return bytes(boot) + app


def write_images(folder, version, apps=None):
    """merged-<env>.bin and firmware-<env>.bin for every environment, as merge_bin.sh writes."""
    os.makedirs(folder, exist_ok=True)
    for env in ENVS:
        app = (apps or {}).get(env) or make_app(env, version)
        with open(os.path.join(folder, "firmware-%s.bin" % env), "wb") as f:
            f.write(app)
        with open(os.path.join(folder, "merged-%s.bin" % env), "wb") as f:
            f.write(make_merged(app))


def git(repo, *args):
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", TZ="UTC")
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
         "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"] + list(args),
        cwd=repo, env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ).stdout.decode().strip()


LUA = {"main.lua": b"-- main\nreturn {}\n", "link.lua": b"-- link\nreturn {}\n",
       "update.lua": b"-- update\nreturn {}\n"}


@unittest.skipUnless(HAVE_TOOLS, "needs git and bash")
class PackageRelease(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.repo = os.path.join(self.tmp, "repo")
        self.put("tools/package_release.sh", open(SCRIPT, "rb").read(), mode=0o755)
        self.put(".github/release-notes.md", open(NOTES, "rb").read())
        self.put("src/config.h", b'#ifndef TSYNC_FW_VERSION\n#define TSYNC_FW_VERSION "%s"\n#endif\n'
                 % VERSION.encode())
        self.put(".gitignore", b"*.bin\ndist/\n")
        for name, data in LUA.items():
            self.put("radio/SCRIPTS/TOOLS/TimeSync/" + name, data)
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
        e.pop("GITHUB_SERVER_URL", None)
        e.pop("GITHUB_REPOSITORY", None)
        e.update(env or {})
        return subprocess.run(args + list(extra), cwd=self.tmp, env=e, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, universal_newlines=True)

    def ok(self, *a, **kw):
        r = self.run_script(*a, **kw)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def refused(self, why, *a, **kw):
        r = self.run_script(*a, **kw)
        self.assertNotEqual(r.returncode, 0, r.stdout)
        self.assertIn(why, r.stderr)
        self.assertNotIn("release set ready", r.stdout)
        out = kw.get("out") or self.out
        self.assertFalse(os.path.exists(os.path.join(out, "SHA256SUMS")))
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
        assets = sorted(["merged-%s.bin" % e for e in ENVS] + ["firmware-%s.bin" % e for e in ENVS]
                        + [zip_name])
        self.assertEqual(sorted(os.listdir(self.out)),
                         sorted(assets + ["SHA256SUMS", "release-notes.md"]))
        for env in ENVS:
            with open(os.path.join(self.images, "firmware-%s.bin" % env), "rb") as f:
                self.assertEqual(self.file("firmware-%s.bin" % env), f.read())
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
        self.assertEqual(names, ["SCRIPTS/", "SCRIPTS/TOOLS/", sd, sd + "link.lua", sd + "main.lua",
                                 sd + "update.lua", sd + "update/"])
        for info in z.infolist():
            self.assertEqual(info.date_time, (1980, 1, 1, 0, 0, 0))
            self.assertEqual(info.compress_type, zipfile.ZIP_STORED)
            if info.filename.endswith("/"):
                self.assertEqual(info.file_size, 0)
                self.assertTrue(info.external_attr & 0x10)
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
        self.assertTrue(notes.startswith("> ⚠️ **Pre-release, untested on hardware**"))
        self.assertIn("%s+%s" % (VERSION, self.rev), notes)
        self.assertIn("%s/blob/v%s/README.md" % (URL, VERSION), notes)
        self.assertIn("TimeSync-lua-%s.zip" % VERSION, notes)
        self.assertNotIn("{{", notes)
        for env in ENVS:
            self.assertIn("`merged-%s.bin`" % env, notes)
            self.assertIn("`firmware-%s.bin`" % env, notes)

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
        self.refused("the repo itself", out=self.repo)
        self.refused("inside .git", out=os.path.join(self.repo, ".git", "x"))

    def test_refuses_a_folder_that_isnt_empty(self):
        os.makedirs(self.out)
        open(os.path.join(self.out, "old.bin"), "w").close()
        self.refused("isn't empty")

    def test_refuses_a_missing_image(self):
        for name in ("merged-supermini_esp32c3_crsf.bin", "firmware-xiao_esp32c3.bin"):
            os.remove(os.path.join(self.images, name))
            self.refused(name + " is missing")
            write_images(self.images, self.expected)

    def test_refuses_the_marker_anywhere(self):
        app = make_app("xiao_esp32c3", self.expected, extra=b"..." + MARKER + b"...")
        write_images(self.images, self.expected, {"xiao_esp32c3": app})
        self.refused("firmware-xiao_esp32c3.bin contains TSYNC-PRIVATE-BUILD")

    def test_refuses_the_marker_in_a_merged_image_only(self):
        path = os.path.join(self.images, "merged-supermini_esp32c3.bin")
        data = bytearray(open(path, "rb").read())
        data[0x100:0x100 + len(MARKER)] = MARKER  # in the bootloader part
        open(path, "wb").write(bytes(data))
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

    def test_refuses_a_short_merged_image(self):
        path = os.path.join(self.images, "merged-xiao_esp32c3.bin")
        data = open(path, "rb").read()
        open(path, "wb").write(data[:-1])
        self.refused("too short or doesn't start with a bootloader")

    def test_refuses_a_version_that_isnt_config_h(self):
        self.refused("isn't TSYNC_FW_VERSION in src/config.h", version="0.1.1")

    def test_refuses_a_version_that_isnt_semver(self):
        for v in ("v0.1.0", "0.1", "0.1.0-rc1", "01.1.0", "0.1.0+abc"):
            self.refused("isn't X.Y.Z", version=v)

    def test_refuses_a_missing_main_or_link_lua(self):
        for name in ("main.lua", "link.lua"):
            git(self.repo, "rm", "-q", "radio/SCRIPTS/TOOLS/TimeSync/" + name)
            self.commit()
            write_images(self.images, self.expected)
            self.refused("%s isn't in the commit" % name)
            self.put("radio/SCRIPTS/TOOLS/TimeSync/" + name, LUA[name])
            self.commit()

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
