"""Tests for tools/fw_version.py: the commit (and the -dirty flag) it stamps into the
firmware version, against real throwaway git repositories and a faked git.

    python3 -m unittest discover -s test/python -v
"""
import importlib.util
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "fw_version.py")
_spec = importlib.util.spec_from_file_location("fw_version", TOOL)
fv = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(fv)

HAVE_GIT = shutil.which("git") is not None


def git(repo, *args):
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_SYSTEM=os.devnull,
               GIT_CONFIG_NOSYSTEM="1")
    return subprocess.run(
        ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
         "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"] + list(args),
        cwd=repo, env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ).stdout.decode().strip()


@unittest.skipUnless(HAVE_GIT, "git not installed")
class RealRepo(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        git(self.dir, "init", "-q")
        self.write(".gitignore", "*.bin\nbuild/\n")
        self.write("a.txt", "one\n")
        git(self.dir, "add", ".")
        git(self.dir, "commit", "-qm", "first")
        self.head = git(self.dir, "rev-parse", "--short=7", "HEAD")

    def tearDown(self):
        shutil.rmtree(self.dir)

    def write(self, name, text):
        path = os.path.join(self.dir, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def test_clean(self):
        self.assertEqual(fv.git_rev(self.dir), self.head)

    def test_ignored_files_keep_it_clean(self):
        self.write("merged-x.bin", "image")
        self.write("build/out.o", "obj")
        self.assertEqual(fv.git_rev(self.dir), self.head)

    def test_modified(self):
        self.write("a.txt", "two\n")
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_staged(self):
        self.write("a.txt", "two\n")
        git(self.dir, "add", "a.txt")
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_deleted(self):
        os.remove(os.path.join(self.dir, "a.txt"))
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_untracked(self):
        self.write("new.txt", "x")
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_untracked_in_a_new_folder(self):
        self.write("sub/new.txt", "x")
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_non_ascii_untracked_name(self):
        self.write("né.txt", "x")
        self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")

    def test_new_commit_is_clean_again(self):
        self.write("a.txt", "two\n")
        git(self.dir, "commit", "-qam", "second")
        head = git(self.dir, "rev-parse", "--short=7", "HEAD")
        self.assertNotEqual(head, self.head)
        self.assertEqual(fv.git_rev(self.dir), head)

    def test_no_commit_yet(self):
        empty = tempfile.mkdtemp()
        try:
            git(empty, "init", "-q")
            self.assertIsNone(fv.git_rev(empty))
        finally:
            shutil.rmtree(empty)

    def test_not_a_repo(self):
        plain = tempfile.mkdtemp()
        try:
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=os.path.dirname(plain))
            with mock.patch.dict(os.environ, env):
                self.assertIsNone(fv.git_rev(plain))
        finally:
            shutil.rmtree(plain)

    def test_status_takes_no_index_lock(self):
        # A commit running elsewhere holds index.lock; the build must still get an answer.
        lock = os.path.join(self.dir, ".git", "index.lock")
        open(lock, "w").close()
        try:
            self.write("a.txt", "two\n")
            self.assertEqual(fv.git_rev(self.dir), self.head + "-dirty")
        finally:
            os.remove(lock)


class Done:
    def __init__(self, rc, out):
        self.returncode, self.stdout = rc, out


class FakeGit(unittest.TestCase):
    """Odd answers from git: no define at all, never a half-made revision."""

    def run_with(self, rev, status):
        def fake(cmd, **kw):
            self.assertEqual(cmd[:2], ["git", "--no-optional-locks"])
            self.assertEqual(kw.get("cwd"), "/proj")
            if cmd[2] == "rev-parse":
                self.assertEqual(cmd[2:], ["rev-parse", "--short=7", "HEAD"])
                ans = rev
            else:
                self.assertEqual(cmd[2:], ["status", "--porcelain"])
                ans = status
            if isinstance(ans, BaseException):
                raise ans
            return ans
        with mock.patch.object(fv.subprocess, "run", side_effect=fake):
            return fv.git_rev("/proj")

    def test_clean_and_dirty(self):
        self.assertEqual(self.run_with(Done(0, b"1a2b3c4\n"), Done(0, b"")), "1a2b3c4")
        self.assertEqual(self.run_with(Done(0, b"1a2b3c4\n"), Done(0, b"\n")), "1a2b3c4")
        self.assertEqual(self.run_with(Done(0, b"1a2b3c4\n"), Done(0, b"?? x\n")),
                         "1a2b3c4-dirty")
        self.assertEqual(self.run_with(Done(0, b"1a2b3c4\n"), Done(0, b" M \xff\n")),
                         "1a2b3c4-dirty")

    def test_status_fails(self):
        self.assertIsNone(self.run_with(Done(0, b"1a2b3c4\n"), Done(128, b"")))
        self.assertIsNone(self.run_with(Done(0, b"1a2b3c4\n"), OSError("gone")))
        self.assertIsNone(self.run_with(Done(0, b"1a2b3c4\n"),
                                        subprocess.TimeoutExpired("git", 10)))

    def test_odd_revisions(self):
        clean = Done(0, b"")
        for out in (b"1A2B3C4\n", b"1a2b3c\n", b"1a2b3c45\n", b"/home/me\n", b"", b"\xff" * 7):
            self.assertIsNone(self.run_with(Done(0, out), clean), out)
        self.assertIsNone(self.run_with(Done(1, b"1a2b3c4\n"), clean))
        self.assertIsNone(self.run_with(OSError("no git"), clean))


if __name__ == "__main__":
    unittest.main()
