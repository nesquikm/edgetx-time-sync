#!/usr/bin/env bash
# Builds and checks the files of a GitHub release (CI runs it, .github/workflows/release.yml):
#   tools/package_release.sh <version> <outdir> [--repo-url URL] [--no-build [--build-dir DIR]]
#                            [--allow-local-paths]
# <version> is the X.Y.Z of TSYNC_FW_VERSION in src/config.h. <outdir> must be empty or new, and
# outside the repo or inside it in an ignored folder (e.g. dist/), so the tree stays clean.
# Steps to cut a release: RELEASING.md.
#
# Writes into <outdir> (the release's assets, and nothing else):
#   merged-<env>.bin                       for the 4 environments (tools/merge_bin.sh): USB, at 0x0
#                                          (the first install: it erases the settings);
#   update-<env>.bin                       for the 4 environments: USB, at 0xe000 (an update that
#                                          keeps the settings): boot_app0 + app, from 0xe000 on;
#   firmware-<env>.bin                     the app images of the 2 NMEA environments, for an update
#                                          over the Lua link (the CRSF builds have no link, so their
#                                          app images aren't published: USB takes the merged image);
#   TimeSync-lua-<version>.zip             the radio's scripts as on the SD card: every
#                                          radio/SCRIPTS/TOOLS/TimeSync/*.lua of the commit (HEAD,
#                                          not the work tree), an empty .../TimeSync/update/, and
#                                          radio/SCRIPTS/FUNCTIONS/tsync.lua (the LUA-only route's
#                                          background clock) as SCRIPTS/FUNCTIONS/tsync.lua;
#   SHA256SUMS                             sha256sum format, every file above (written last);
#   release-notes.md                       .github/release-notes.md rendered (not an asset: the
#                                          release's text).
#
# Refuses (nothing is released unless it ends with "release set ready"; after a refusal the files it
# wrote into <outdir> are removed again):
#   - a version that isn't X.Y.Z or isn't config.h's, a HEAD without a 7-hex short hash, a
#     CHANGELOG.md without a "## <version>" section;
#   - a secrets.h (any case) anywhere in the tree outside .git and .pio, with or without --no-build;
#   - an <outdir> in the repo that git doesn't ignore, or one that isn't empty;
#   - a missing image; an app image without a valid head, appended SHA-256 or descriptor
#     (docs/lua-link.md §7.1), or whose descriptor isn't exactly
#     "TSYNC-IMAGE 1 <board> <variant> <version>+<HEAD's 7-hex>" for its environment: so no
#     -dirty build, no other commit, no NOLINK build, no other board or variant;
#   - a merged image whose app at 0x10000 isn't byte for byte the firmware-<env>.bin of its build
#     (for the CRSF environments read from the build folder, not published);
#   - an update image that isn't byte for byte the merged image from 0xe000 to its end (the end of
#     the app);
#   - the private-build marker (TSYNC-PRIVATE-BUILD, src/main.cpp) in any file it wrote;
#   - a local path in any file it wrote or in a CRSF firmware-<env>.bin it compared: /Users/,
#     /private/, /var/folders/, /home/<anyone but runner>/, or a PlatformIO package path
#     (.../packages/framework-* or toolchain-*) outside /home/runner/.platformio/. Images built on a
#     computer carry its paths (framework __FILE__ strings); a GitHub runner's are /home/runner/.
#     --allow-local-paths turns this refusal into a warning, for a dry run of a local build only:
#     such a set must never be published (it then ends with "LOCAL DRY RUN", and the flag is
#     refused under GitHub Actions);
#   - a file the tool loads missing from it (main.lua, color.lua, link.lua, mono.lua and its page
#     files), or SCRIPTS/FUNCTIONS/tsync.lua missing; a placeholder left in the notes, an asset the
#     notes don't name, or an app image they name that isn't released (firmware-<CRSF env>.bin).
#
# Without --no-build it runs tools/merge_bin.sh for each environment (which builds it, with
# merge_bin's own refusals: secrets.h, the marker, board and variant) and takes the files merge_bin
# writes into the repo root. --no-build takes them as they are from DIR (default: the repo root,
# where merge_bin.sh writes them), for a re-run without building; every check above still runs.
# --repo-url is the base of the notes' links (default: $GITHUB_SERVER_URL/$GITHUB_REPOSITORY,
# which GitHub Actions sets). Portable: bash 3.2 and later, python3 3.9 and later.
set -euo pipefail

die() { echo "package_release.sh: $*" >&2; exit 1; }
usage() { die "usage: $0 <version> <outdir> [--repo-url URL] [--no-build [--build-dir DIR]] [--allow-local-paths]"; }

ENVS="xiao_esp32c3 supermini_esp32c3 xiao_esp32c3_crsf supermini_esp32c3_crsf"  # merged-, update-<env>.bin
APP_ENVS="xiao_esp32c3 supermini_esp32c3"  # firmware-<env>.bin: the ones with the Lua link
MARKER='TSYNC-PRIVATE-BUILD'  # must match kPrivateBuildMarker in src/main.cpp
LUA_DIR='radio/SCRIPTS/TOOLS/TimeSync'

root="$(cd "$(dirname "$0")/.." && pwd -P)"

version="" outdir="" build=1 build_dir="" repo_url="" allow_local=0
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) build=0 ;;
    --build-dir) [ $# -ge 2 ] || usage; build_dir="$2"; shift ;;
    --repo-url) [ $# -ge 2 ] || usage; repo_url="$2"; shift ;;
    --allow-local-paths) allow_local=1 ;;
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
if [ "$allow_local" -eq 1 ]; then
  [ "${GITHUB_ACTIONS:-}" != true ] || die "--allow-local-paths is for a local dry run, never in GitHub Actions"
  echo "package_release.sh: NOTE: --allow-local-paths: a LOCAL DRY RUN. These files are never to be published:" >&2
  echo "package_release.sh: NOTE: a local build embeds this computer's paths and build time. Releases come from CI." >&2
fi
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
# The notes point at CHANGELOG.md for what changed: it must have this version's section.
version_re="$(printf '%s' "$version" | sed 's/\./\\./g')"
[ -f "$root/CHANGELOG.md" ] && grep -Eq "^## $version_re( |\$)" "$root/CHANGELOG.md" ||
  die "CHANGELOG.md has no '## $version' section (what changed since the last release)"
rev="$(git -C "$root" rev-parse --short=7 HEAD)" || die "git rev-parse HEAD failed"
[[ "$rev" =~ ^[0-9a-f]{7}$ ]] || die "HEAD's short hash '$rev' isn't 7 hex digits"
expected="$version+$rev"
tag="v$version"

# --- no credentials in the tree (as release.yml checks; merge_bin.sh checks include/ src/ lib/) ---
found="$(find "$root" \( -path "$root/.git" -o -path "$root/.pio" \) -prune -o -iname secrets.h -print)" ||
  die "could not search $root for secrets.h"
[ -z "$found" ] || die "secrets.h found, never package a release with it in the tree: $(echo "$found" | tr '\n' ' ')"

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

# From here on the folder holds only what this script writes: on any refusal those files go
# again (by name, nothing else), and the folder too if this script created it.
finished=0
clean_out() {
  [ "$finished" -eq 0 ] || return 0
  local name
  for name in $(for e in $ENVS; do echo "merged-$e.bin update-$e.bin"; done) \
              $(for e in $APP_ENVS; do echo "firmware-$e.bin"; done) \
              "TimeSync-lua-$version.zip" release-notes.md SHA256SUMS; do
    rm -f "$out/$name"
  done
  [ "$created" -eq 0 ] || rmdir "$out" 2>/dev/null || true
}
trap clean_out EXIT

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
  [ -f "$src/merged-$env.bin" ] || die "$src/merged-$env.bin is missing"
  [ -f "$src/update-$env.bin" ] || die "$src/update-$env.bin is missing"
  # Every merged image is checked against its build's app image; only the NMEA ones are published.
  [ -f "$src/firmware-$env.bin" ] || die "$src/firmware-$env.bin is missing"
  cp "$src/merged-$env.bin" "$out/merged-$env.bin"
  cp "$src/update-$env.bin" "$out/update-$env.bin"
done
for env in $APP_ENVS; do
  cp "$src/firmware-$env.bin" "$out/firmware-$env.bin"
done

# --- the Lua tool, the checks, the notes, SHA256SUMS (python3: the same bytes everywhere) ---
python3 - "$root" "$out" "$version" "$expected" "$rev" "$tag" "$repo_url" "$MARKER" "$LUA_DIR" "$ENVS" "$APP_ENVS" "$src" "$allow_local" <<'PY'
import hashlib
import os
import re
import subprocess
import sys
import time
import zipfile

root, out, version, expected, rev, tag, repo_url, marker, lua_dir, envs, app_envs, src, allow_local = \
    sys.argv[1:]
envs = envs.split()
app_envs = app_envs.split()
allow_local = allow_local == "1"


def die(msg):
    sys.stderr.write("package_release.sh: %s\n" % msg)
    sys.exit(1)


def read(name, folder=out):
    with open(os.path.join(folder, name), "rb") as f:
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
# main.lua loads color.lua (colour radios) or mono.lua, which loads its page files.
for need in ("main.lua", "color.lua", "link.lua", "mono.lua", "monostat.lua", "monoclk.lua", "monochk.lua",
             "mononet.lua", "monolate.lua", "monohelp.lua"):
    if need not in lua:
        die("%s/%s isn't in the commit" % (lua_dir, need))
sd = "SCRIPTS/TOOLS/TimeSync/"
entries = {"SCRIPTS/": None, "SCRIPTS/TOOLS/": None, sd: None, sd + "update/": None, "SCRIPTS/FUNCTIONS/": None}
for name in lua:
    entries[sd + name] = subprocess.run(["git", "-C", root, "show", "HEAD:%s/%s" % (lua_dir, name)],
                                        stdout=subprocess.PIPE, check=True).stdout
# The LUA-only route's background clock (a Global Function's script, docs/lua-only-route.md).
fn = os.path.join(os.path.dirname(os.path.dirname(lua_dir)), "FUNCTIONS", "tsync.lua")
got = subprocess.run(["git", "-C", root, "show", "HEAD:%s" % fn], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
if got.returncode != 0:
    die("%s isn't in the commit" % fn)
entries["SCRIPTS/FUNCTIONS/tsync.lua"] = got.stdout
# Dated by the commit (UTC), not a fixed old date: EdgeTX keeps a compiled .luac beside each .lua, with the
# .lua's date, and compiles again only when the .lua is newer (lua/interface.cpp, luaLoadScriptFileToState).
# Up to 0.2.3 every file said 1980-01-01, so a radio went on running the old scripts after an update.
stamp = int(subprocess.run(["git", "-C", root, "show", "-s", "--format=%ct", "HEAD"], stdout=subprocess.PIPE,
                           check=True).stdout)
date_time = time.gmtime(stamp - stamp % 2)[:6]  # zip and FAT dates have 2 s steps
if date_time[0] < 2026:
    die("the commit is dated %04d-%02d-%02d: a radio would take these scripts for old ones" % date_time[:3])
zip_name = "TimeSync-lua-%s.zip" % version
with zipfile.ZipFile(os.path.join(out, zip_name), "w", zipfile.ZIP_STORED) as z:
    for name in sorted(entries):
        info = zipfile.ZipInfo(name, date_time=date_time)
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
    # A published app image as written; a CRSF one from the build, only to check its merged image.
    app = read(app_name, out if env in app_envs else src)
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
    # The update image is flashed at 0xe000: otadata (boot_app0), then the app at 0x10000.
    update_name = "update-%s.bin" % env
    if read(update_name) != merged[0xE000:0x10000 + len(app)]:
        die("%s isn't %s from 0xe000 to the end of its app" % (update_name, merged_name))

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

# Exactly the asset set, each one named in the notes.
assets = sorted(n for n in os.listdir(out) if n != "release-notes.md")
want_assets = sorted(["merged-%s.bin" % e for e in envs] + ["update-%s.bin" % e for e in envs]
                     + ["firmware-%s.bin" % e for e in app_envs] + [zip_name])
if assets != want_assets:
    die("unexpected files in %s: %s" % (out, " ".join(sorted(set(assets) ^ set(want_assets)))))
for name in want_assets + ["SHA256SUMS"]:
    if name not in notes:
        die("release-notes.md doesn't name the asset %s" % name)
for e in envs:
    if e not in app_envs and ("firmware-%s.bin" % e) in notes:
        die("release-notes.md names firmware-%s.bin, which isn't released (USB takes the merged image)" % e)

# No file goes out with the private-build marker in it.
for name in sorted(os.listdir(out)):
    if marker.encode("ascii") in read(name):
        die("%s contains %s: built with credentials, never publish it" % (name, marker))

# No file goes out with a path of the computer that built it (a GitHub runner's are /home/runner/).
LOCAL = re.compile(rb"/Users/|/private/|/var/folders/|/home/(?!runner/)")
PKG = re.compile(rb"/packages/(?:framework|toolchain)-")
CI_CORE = b"/home/runner/.platformio"


def local_path(data):
    """The first local path in data, as text with some context, or None."""
    hits = [m.start() for m in LOCAL.finditer(data)]
    hits += [m.start() for m in PKG.finditer(data)
             if data[max(0, m.start() - len(CI_CORE)):m.start()] != CI_CORE]
    if not hits:
        return None
    at = min(hits)
    lo = at
    while lo > 0 and at - lo < 80 and 0x20 < data[lo - 1] < 0x7F:
        lo -= 1
    return data[lo:at + 80].split(b"\0", 1)[0].decode("ascii", "replace")


checked = [(n, read(n)) for n in sorted(os.listdir(out))]
checked += [("firmware-%s.bin (build folder, in its merged image)" % e, read("firmware-%s.bin" % e, src))
            for e in envs if e not in app_envs]
for name, data in checked:
    found = local_path(data)
    if found is None:
        continue
    if allow_local:
        sys.stderr.write("package_release.sh: NOTE: %s contains a local path (%s): never publish it\n"
                         % (name, found))
    else:
        die("%s contains a local path (%s): built outside CI, never publish it "
            "(--allow-local-paths only for a local dry run, RELEASING.md)" % (name, found))

# SHA256SUMS, last.
with open(os.path.join(out, "SHA256SUMS"), "w", newline="\n") as f:
    for name in assets:
        f.write("%s  %s\n" % (hashlib.sha256(read(name)).hexdigest(), name))

for name in sorted(os.listdir(out)):
    print("%10d  %s" % (os.path.getsize(os.path.join(out, name)), os.path.join(out, name)))
PY
finished=1
if [ "$allow_local" -eq 1 ]; then
  echo "LOCAL DRY RUN (--allow-local-paths), NOT a release set: never publish these files: $tag, version $expected, in $out"
else
  echo "release set ready: $tag, version $expected, in $out"
fi
