# PlatformIO extra script (the ESP32-C3 environments only): stamps the git
# commit into the firmware version, TSYNC_FW_REV = the 7-digit short hash of
# HEAD, so the image's descriptor reads e.g. "1.1.0+1a2b3c4" (src/config.h,
# docs/lua-link.md §7.1). A work tree with changes (`git status --porcelain`
# lists anything: modified, staged, deleted or untracked files that aren't
# ignored) gives "<hash>-dirty", e.g. "1.1.0+1a2b3c4-dirty": such a build is
# not that commit. Without git, outside a work tree, or with any other
# answer, nothing is defined and the version stays the plain semver.
# Only the commit goes in: no paths, no user or host names.
#
# A post: script so that the define reaches the project's own sources only
# (projenv): a new commit then recompiles src/, not the whole framework.
# Importable without PlatformIO (the unit tests call git_rev()).
import re
import subprocess

_REV = re.compile(r"^[0-9a-f]{7}$")


def _git(project_dir, *args):
    """stdout of `git <args>` as text, or None if it didn't run or failed."""
    try:
        out = subprocess.run(
            # --no-optional-locks: `git status` must not take the index lock
            # (it may refresh the index otherwise) while a commit is running.
            ["git", "--no-optional-locks"] + list(args),
            cwd=project_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            stdin=subprocess.DEVNULL,
            timeout=10,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if out.returncode != 0:
        return None
    try:
        return out.stdout.decode("ascii")
    except UnicodeDecodeError:  # a non-ASCII path in the status: still a change
        return "?"


def git_rev(project_dir):
    """'1a2b3c4', '1a2b3c4-dirty', or None (no define)."""
    rev = _git(project_dir, "rev-parse", "--short=7", "HEAD")
    if rev is None:
        return None
    rev = rev.strip()
    if not _REV.match(rev):
        return None
    status = _git(project_dir, "status", "--porcelain")
    if status is None:
        return None
    return rev + "-dirty" if status.strip() else rev


try:
    Import("projenv")  # noqa: F821 (provided by PlatformIO)
except NameError:  # imported outside PlatformIO
    projenv = None

if projenv is not None:
    _rev = git_rev(projenv.subst("$PROJECT_DIR"))
    if _rev is not None:
        projenv.Append(CPPDEFINES=[("TSYNC_FW_REV", projenv.StringifyMacro(_rev))])
