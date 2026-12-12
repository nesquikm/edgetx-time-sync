# PlatformIO extra script (the ESP32-C3 environments only): stamps the git
# commit into the firmware version, TSYNC_FW_REV = the 7-digit short hash of
# HEAD, so the image's descriptor reads e.g. "1.1.0+1a2b3c4" (src/config.h,
# docs/lua-link.md §7.1). Without git, outside a work tree, or with any
# other answer, nothing is defined and the version stays the plain semver.
# Only the commit goes in: no paths, no user or host names, no dirty flag.
#
# A post: script so that the define reaches the project's own sources only
# (projenv): a new commit then recompiles src/, not the whole framework.
import re
import subprocess

Import("projenv")  # noqa: F821 (provided by PlatformIO)

_REV = re.compile(r"^[0-9a-f]{7}$")


def git_rev(project_dir):
    try:
        out = subprocess.run(
            ["git", "rev-parse", "--short=7", "HEAD"],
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
    rev = out.stdout.decode("ascii", "replace").strip()
    return rev if _REV.match(rev) else None


rev = git_rev(projenv.subst("$PROJECT_DIR"))  # noqa: F821
if rev is not None:
    projenv.Append(CPPDEFINES=[("TSYNC_FW_REV", projenv.StringifyMacro(rev))])  # noqa: F821
