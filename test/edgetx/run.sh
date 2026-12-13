#!/usr/bin/env bash
# Runs radio/SCRIPTS/FUNCTIONS/tsync.lua inside EdgeTX v2.12.6's own test build (gtests-radio) for a colour
# radio (X10) and a monochrome one (Boxer): test/edgetx/tsync_real.cpp (docs/lua-only-route.md).
#   WORK=/tmp/edgetx-tsync test/edgetx/run.sh
# Needs: a C++ compiler, cmake, python3 (a venv with EdgeTX's build helpers is made in WORK), network for the
# first clone. WORK keeps the EdgeTX tree and both builds (~1 GB); a second run only rebuilds the test.
# Every build and test runs under a watchdog: its process group is killed above 2 GB RSS or after a time limit.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="${WORK:-/tmp/edgetx-tsync}"
mkdir -p "$W"
cd "$W"

wd() { # wd <seconds> cmd...: the command in its own process group, killed above 2 GB RSS or after <seconds>
  python3 - "$@" <<'PY'
import os, signal, subprocess, sys, time
limit, cmd = float(sys.argv[1]), sys.argv[2:]
p = subprocess.Popen(cmd, start_new_session=True)
g, t0, why = os.getpgid(p.pid), time.time(), None
def rss_mb():
    out = subprocess.run(["ps", "-o", "pgid=,rss=", "-A"], capture_output=True, text=True).stdout
    return sum(int(r) for pg, r in (l.split() for l in out.splitlines() if l.strip()) if int(pg) == g) / 1024
while p.poll() is None:
    if rss_mb() > 2048: why = "RSS above 2 GB"
    elif time.time() - t0 > limit: why = "time limit"
    if why:
        os.killpg(g, signal.SIGKILL); p.wait(); print("watchdog: killed (" + why + ")", file=sys.stderr); sys.exit(137)
    time.sleep(0.5)
try: os.killpg(g, signal.SIGKILL)
except ProcessLookupError: pass
sys.exit(p.returncode)
PY
}

[ -d src ] || git clone --depth 1 --branch v2.12.6 --recurse-submodules https://github.com/EdgeTX/edgetx.git src
[ -d venv ] || { python3 -m venv venv && ./venv/bin/pip -q install jinja2 pillow lz4 pyelftools "clang>=20,<22"; }
export PATH="$W/venv/bin:$PATH"
T="src/radio/src/tests"
cp "$root/test/edgetx/tsync_real.cpp" "$T/tsync_real.cpp"
mkdir -p "$T/SCRIPTS/FUNCTIONS"
cp "$root/radio/SCRIPTS/FUNCTIONS/tsync.lua" "$T/SCRIPTS/FUNCTIONS/tsync.lua"

status=0
for t in "x10:-DPCB=X10" "boxer:-DPCB=X7 -DPCBREV=BOXER"; do
  n="${t%%:*}"; flags="${t#*:}"
  mkdir -p "b-$n"
  ( cd "b-$n"
    [ -f CMakeCache.txt ] || cmake ../src -DCMAKE_TOOLCHAIN_FILE=../src/cmake/toolchain/native.cmake \
      -DEdgeTX_SUPERBUILD=OFF -DNATIVE_BUILD=ON -DDISABLE_COMPANION=ON $flags -DCMAKE_BUILD_TYPE=Debug \
      -DPython3_EXECUTABLE="$(command -v python3)" -DTESTS_ASAN=OFF > cfg.log
    wd 3600 make -j4 gtests-radio > build.log 2>&1 || { echo "$n: build failed, see $W/b-$n/build.log" >&2; exit 1; }
    rm -f "../$T/SCRIPTS/FUNCTIONS/tsync.luac" # EdgeTX would load an older compiled copy
    echo "== $n"
    wd 300 ./gtests-radio --gtest_filter='TsyncReal*' ) || status=1
done
exit "$status"
