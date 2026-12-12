#!/usr/bin/env bash
# Builds and checks the files of a GitHub release (CI runs it, .github/workflows/release.yml):
#   tools/package_release.sh <version> <outdir> [--repo-url URL] [--no-build [--build-dir DIR]]
# <version> is the X.Y.Z of TSYNC_FW_VERSION in src/config.h. <outdir> must be empty or new, and
# outside the repo or inside it in an ignored folder (e.g. dist/), so the tree stays clean.
#
# Writes into <outdir>:
#   merged-<env>.bin, firmware-<env>.bin   for the 4 environments (tools/merge_bin.sh);
#   TimeSync-lua-<version>.zip             the radio's tool as on the SD card: every
#                                          radio/SCRIPTS/TOOLS/TimeSync/*.lua of the commit (HEAD,
#                                          not the work tree) and an empty .../TimeSync/update/;
#   SHA256SUMS                             sha256sum format, every file above (written last);
#   release-notes.md                       .github/release-notes.md rendered (not an asset: the
#                                          release's text).
#
# Refuses (nothing is released unless it ends with "release set ready"):
#   - a version that isn't X.Y.Z or isn't config.h's, a HEAD without a 7-hex short hash;
#   - an <outdir> in the repo that git doesn't ignore, or one that isn't empty;
#   - a missing image; an app image without a valid head, appended SHA-256 or descriptor
#     (docs/lua-link.md §7.1), or whose descriptor isn't exactly
#     "TSYNC-IMAGE 1 <board> <variant> <version>+<HEAD's 7-hex>" for its environment: so no
#     -dirty build, no other commit, no NOLINK build, no other board or variant;
#   - a merged image whose app at 0x10000 isn't byte for byte the firmware-<env>.bin next to it;
#   - the private-build marker (TSYNC-PRIVATE-BUILD, src/main.cpp) in any file it wrote;
#   - main.lua or link.lua missing from the tool; a placeholder left in the notes.
#
# Without --no-build it runs tools/merge_bin.sh for each environment (which builds it, with
# merge_bin's own refusals: secrets.h, the marker, board and variant) and takes the files merge_bin
# writes into the repo root. --no-build takes them as they are from DIR (default: the repo root,
# where merge_bin.sh writes them), for a re-run without building; every check above still runs.
# --repo-url is the base of the notes' links (default: $GITHUB_SERVER_URL/$GITHUB_REPOSITORY,
# which GitHub Actions sets). Portable: bash 3.2 and later, python3 3.9 and later.
set -euo pipefail

die() { echo "package_release.sh: $*" >&2; exit 1; }
usage() { die "usage: $0 <version> <outdir> [--repo-url URL] [--no-build [--build-dir DIR]]"; }

ENVS="xiao_esp32c3 supermini_esp32c3 xiao_esp32c3_crsf supermini_esp32c3_crsf"
MARKER='TSYNC-PRIVATE-BUILD'  # must match kPrivateBuildMarker in src/main.cpp
LUA_DIR='radio/SCRIPTS/TOOLS/TimeSync'

root="$(cd "$(dirname "$0")/.." && pwd -P)"

version="" outdir="" build=1 build_dir="" repo_url=""
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) build=0 ;;
    --build-dir) [ $# -ge 2 ] || usage; build_dir="$2"; shift ;;
    --repo-url) [ $# -ge 2 ] || usage; repo_url="$2"; shift ;;
    -*) usage ;;
    *)
      if [ -z "$version" ]; then version="$1"
      elif [ -z "$outdir" ]; then outdir="$1"
      else usage
      fi ;;
  esac
  shift
done
[ -n "$version" ] && [ -n "$outdir" ] || usage
[ -z "$build_dir" ] || [ "$build" -eq 0 ] || die "--build-dir goes with --no-build"
if [ -z "$repo_url" ]; then
  [ -n "${GITHUB_SERVER_URL:-}" ] && [ -n "${GITHUB_REPOSITORY:-}" ] ||
    die "--repo-url is needed outside GitHub Actions (e.g. https://github.com/<owner>/<repo>)"
  repo_url="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY"
fi
[[ "$repo_url" =~ ^https://[A-Za-z0-9./_-]+$ ]] || die "--repo-url: not an https URL: $repo_url"
repo_url="${repo_url%/}"

# --- the version and the commit ---
[[ "$version" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] || die "version '$version' isn't X.Y.Z"
cfg_version="$(sed -n 's/^#define TSYNC_FW_VERSION "\([^"]*\)"[[:space:]]*$/\1/p' "$root/src/config.h")"
[ "$version" = "$cfg_version" ] || die "version $version isn't TSYNC_FW_VERSION in src/config.h ('$cfg_version')"
rev="$(git -C "$root" rev-parse --short=7 HEAD)" || die "git rev-parse HEAD failed"
[[ "$rev" =~ ^[0-9a-f]{7}$ ]] || die "HEAD's short hash '$rev' isn't 7 hex digits"
expected="$version+$rev"
tag="v$version"

# --- the output folder ---
created=0
[ -d "$outdir" ] || { mkdir -p "$outdir" && created=1; } || die "can't create $outdir"
out="$(cd "$outdir" && pwd -P)"
refuse_out() {
  [ "$created" -eq 0 ] || rmdir "$out" 2>/dev/null || true
  die "$@"
}
case "$out/" in
  "$root/"*)
    rel="${out#"$root"}"
    rel="${rel#/}"
    [ -n "$rel" ] || refuse_out "the output folder is the repo itself"
    case "$rel/" in .git/*) refuse_out "the output folder is inside .git" ;; esac
    # Exit 0: ignored; 1: not ignored; else: git failed.
    rc=0
    git -C "$root" check-ignore -q -- "$rel/" || rc=$?
    [ "$rc" -eq 0 ] || refuse_out "$rel/ is inside the repo and not ignored by git (it would make the tree dirty): use an ignored folder such as dist/ or one outside the repo"
    ;;
esac
[ -z "$(ls -A "$out")" ] || die "$out isn't empty: give a new or empty folder"

# --- the images ---
if [ "$build" -eq 1 ]; then
  for env in $ENVS; do
    "$root/tools/merge_bin.sh" "$env"
  done
  src="$root"
else
  src="$(cd "${build_dir:-$root}" && pwd -P)" || die "--build-dir ${build_dir}: no such folder"
fi
for env in $ENVS; do
  for f in "merged-$env.bin" "firmware-$env.bin"; do
    [ -f "$src/$f" ] || die "$src/$f is missing"
    cp "$src/$f" "$out/$f"
  done
done

# --- the Lua tool, the checks, the notes, SHA256SUMS (python3: the same bytes everywhere) ---
python3 - "$root" "$out" "$version" "$expected" "$rev" "$tag" "$repo_url" "$MARKER" "$LUA_DIR" "$ENVS" <<'PY'
import hashlib
import os
import re
import subprocess
import sys
import zipfile

root, out, version, expected, rev, tag, repo_url, marker, lua_dir, envs = sys.argv[1:]
envs = envs.split()


def die(msg):
    sys.stderr.write("package_release.sh: %s\n" % msg)
    sys.exit(1)


def read(name):
    with open(os.path.join(out, name), "rb") as f:
        return f.read()


# The Lua tool, from the commit: a file edited or added since doesn't slip in.
ls = subprocess.run(["git", "-C", root, "ls-tree", "-z", "HEAD", lua_dir + "/"],
                    stdout=subprocess.PIPE, check=True).stdout
lua = []
for entry in ls.split(b"\0"):
    if not entry:
        continue
    meta, path = entry.split(b"\t", 1)
    path = path.decode("utf-8")
    name = path[len(lua_dir) + 1:]
    if meta.split()[1] == b"blob" and name.endswith(".lua") and "/" not in name:
        lua.append(name)
for need in ("main.lua", "link.lua"):
    if need not in lua:
        die("%s/%s isn't in the commit" % (lua_dir, need))
sd = "SCRIPTS/TOOLS/TimeSync/"
entries = {"SCRIPTS/": None, "SCRIPTS/TOOLS/": None, sd: None, sd + "update/": None}
for name in lua:
    entries[sd + name] = subprocess.run(["git", "-C", root, "show", "HEAD:%s/%s" % (lua_dir, name)],
                                        stdout=subprocess.PIPE, check=True).stdout
zip_name = "TimeSync-lua-%s.zip" % version
with zipfile.ZipFile(os.path.join(out, zip_name), "w", zipfile.ZIP_STORED) as z:
    for name in sorted(entries):
        info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
        info.create_system = 3  # Unix: the modes below are read
        data = entries[name]
        if data is None:
            info.external_attr = (0o40755 << 16) | 0x10  # a folder
            data = b""
        else:
            info.external_attr = 0o100644 << 16
        z.writestr(info, data)

# The images.
BOARD = {"xiao": "XIAO", "supermini": "SUPERMINI"}
for env in envs:
    board = BOARD[env.split("_", 1)[0]]
    variant = "CRSF" if env.endswith("_crsf") else "NMEA"
    app_name = "firmware-%s.bin" % env
    app = read(app_name)
    if len(app) < 352 + 32:
        die("%s is too short for an app image" % app_name)
    if app[0] != 0xE9 or int.from_bytes(app[12:14], "little") != 0x0005 or app[23] != 1:
        die("%s isn't an ESP32-C3 app image with an appended SHA-256" % app_name)
    if int.from_bytes(app[32:36], "little") != 0xABCD5432:
        die("%s has no IDF app descriptor at offset 32" % app_name)
    if hashlib.sha256(app[:-32]).digest() != app[-32:]:
        die("%s: the appended SHA-256 doesn't match" % app_name)
    raw = app[288:352]
    text = raw.split(b"\0", 1)[0]
    want = ("TSYNC-IMAGE 1 %s %s %s" % (board, variant, expected)).encode("ascii")
    if text != want or raw[len(text):] != b"\0" * (64 - len(text)):
        die('%s: descriptor "%s", expected "%s" (NUL-padded)'
            % (app_name, text.decode("ascii", "replace"), want.decode()))
    merged_name = "merged-%s.bin" % env
    merged = read(merged_name)
    if len(merged) < 0x10000 + len(app) or merged[0] != 0xE9:
        die("%s is too short or doesn't start with a bootloader" % merged_name)
    if merged[0x10000:0x10000 + len(app)] != app:
        die("%s: the app at 0x10000 isn't %s" % (merged_name, app_name))

# The notes.
with open(os.path.join(root, ".github", "release-notes.md"), encoding="utf-8") as f:
    notes = f.read()
for key, value in (("VERSION", version), ("COMMIT", rev), ("TAG", tag), ("REPO_URL", repo_url)):
    notes = notes.replace("{{%s}}" % key, value)
left = re.search(r"\{\{[^}]*\}\}", notes)
if left:
    die("release-notes.md: unknown placeholder %s" % left.group(0))
with open(os.path.join(out, "release-notes.md"), "w", encoding="utf-8", newline="\n") as f:
    f.write(notes)

# No file goes out with the private-build marker in it.
assets = sorted(n for n in os.listdir(out) if n != "release-notes.md")
want_assets = sorted(["merged-%s.bin" % e for e in envs] + ["firmware-%s.bin" % e for e in envs]
                     + [zip_name])
if assets != want_assets:
    die("unexpected files in %s: %s" % (out, " ".join(sorted(set(assets) ^ set(want_assets)))))
for name in sorted(os.listdir(out)):
    if marker.encode("ascii") in read(name):
        die("%s contains %s: built with credentials, never publish it" % (name, marker))

# SHA256SUMS, last.
with open(os.path.join(out, "SHA256SUMS"), "w", newline="\n") as f:
    for name in assets:
        f.write("%s  %s\n" % (hashlib.sha256(read(name)).hexdigest(), name))

for name in sorted(os.listdir(out)):
    print("%10d  %s" % (os.path.getsize(os.path.join(out, name)), os.path.join(out, name)))
PY
echo "release set ready: $tag, version $expected, in $out"
