#!/usr/bin/env bash
# The radio's real Lua inside EdgeTX v2.12.6's own test build (gtests-radio), talking to a real ESP32 on a serial
# device: test/edgetx/bridge_serial.cpp (docs/bench-test.md (f)).
#   test/edgetx/bridge.sh <tty> tsync                 # tsync.lua as a Global Function sets EdgeTX's RTC (X10, Boxer)
#   test/edgetx/bridge.sh <tty> update <file.bin>     # update.lua + link.lua install the file (X10: colour tool)
# <tty>: the USB-UART adapter (or Flipper bridge) wired to the ESP32's link, or the PTY that
# `tools/lua_bench.py emu` prints. Uses the EdgeTX tree and builds of test/edgetx/run.sh in WORK (default
# /tmp/edgetx-tsync: run that once first); a second run only rebuilds the test. TARGETS="x10 boxer" picks builds.
# Env: TSYNC_TZ (hours, tsync: default 2), TSYNC_RUN_MS (ms between run() calls, default 50),
# TSYNC_SHOW_LINES=1 (update: print every request/reply head). Builds and tests run under a watchdog (2 GB RSS,
# time limit), make -j4.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ $# -ge 2 ] || { sed -n '2,12p' "$0"; exit 2; }
tty="$1"; what="$2"; file="${3:-}"
W="${WORK:-/tmp/edgetx-tsync}"
[ -d "$W/src" ] || { echo "no EdgeTX tree in $W: run test/edgetx/run.sh first (WORK=$W)" >&2; exit 2; }
[ -e "$tty" ] || { echo "no such device: $tty" >&2; exit 2; }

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

T="$W/src/radio/src/tests"
cp "$root/test/edgetx/bridge_serial.cpp" "$T/bridge_serial.cpp"
mkdir -p "$T/SCRIPTS/FUNCTIONS"
cp "$root/radio/SCRIPTS/FUNCTIONS/tsync.lua" "$T/SCRIPTS/FUNCTIONS/tsync.lua"
[ -d "$W/venv" ] && export PATH="$W/venv/bin:$PATH"

case "$what" in
  tsync)  targets="${TARGETS:-x10 boxer}"; filter='TsyncBridge*'; limit=120 ;;
  update)
    [ -f "$file" ] || { echo "update needs the image file" >&2; exit 2; }
    targets="${TARGETS:-x10}"; filter='UpdateBridge*'
    size=$(wc -c < "$file" | tr -d ' ')
    limit=$(( size / 2000 + 300 ))
    sd="$W/bridge-sd"
    python3 "$root/tools/lua_bench.py" sd "$sd" --image "$file"
    export TSYNC_SD="$sd" TSYNC_SIZE="$size" TSYNC_LIMIT_S=$(( limit - 30 ))
    TSYNC_EXPECT_FW="$(PYTHONPATH="$root/tools" python3 -c \
      'import sys, lua_bench; print(lua_bench.image_desc(open(sys.argv[1], "rb").read())["version"])' "$file")"
    export TSYNC_EXPECT_FW
    echo "image: $file, $size bytes, version $TSYNC_EXPECT_FW" ;;
  *) echo "what: tsync or update" >&2; exit 2 ;;
esac

status=0
for n in $targets; do
  [ -d "$W/b-$n" ] || { echo "no build $W/b-$n: run test/edgetx/run.sh first" >&2; exit 2; }
  ( cd "$W/b-$n"
    wd 3600 make -j4 gtests-radio > bridge-build.log 2>&1 ||
      { echo "$n: build failed, see $W/b-$n/bridge-build.log" >&2; exit 1; }
    rm -f "$T/SCRIPTS/FUNCTIONS/tsync.luac"
    echo "== $n: $filter on $tty"
    TSYNC_TTY="$tty" wd "$limit" ./gtests-radio --gtest_filter="$filter" ) || status=1
done
exit "$status"
