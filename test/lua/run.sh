#!/usr/bin/env bash
# Runs the radio tool's Lua tests (test/lua/test_*.lua) on a host Lua 5.3 built like EdgeTX's:
# LUA_32BITS (32-bit integers, single floats). Refuses any other build: integer overflow and
# float precision are exactly what the radio code must get right.
#   LUA=/path/to/lua test/lua/run.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"

lua="${LUA:-}"
if [ -z "$lua" ]; then
  for c in lua5.3 lua; do
    if command -v "$c" >/dev/null 2>&1; then lua="$c"; break; fi
  done
fi
if [ -z "$lua" ]; then
  echo "no Lua found: set LUA=/path/to/lua (5.3, built with -DLUA_32BITS)" >&2
  exit 2
fi

"$lua" -v
"$lua" -e 'assert(_VERSION == "Lua 5.3", "need Lua 5.3, this is " .. _VERSION)' || exit 2
if ! "$lua" -e 'if math.maxinteger ~= 2147483647 then os.exit(1) end'; then
  echo "refusing to run: $lua is not a LUA_32BITS build (math.maxinteger ~= 2147483647)." >&2
  echo "EdgeTX runs Lua 5.3 with 32-bit integers; build one with: make macosx MYCFLAGS=-DLUA_32BITS" >&2
  exit 2
fi

# test_color.lua builds the colour tool's pages: it runs once per colour screen size (logical LCD_W x LCD_H):
# TX16S MK3; TX16S MK1/MK2, T16, T18, X10, H17...; TX15, GX15, T15, PL18...; NV14, EL18, NB4+ (portrait);
# GX10, V12, PA01.
SCREENS="800x480 480x272 480x320 320x480 320x240"

status=0
for t in "$here"/test_*.lua; do
  if [ "$(basename "$t")" = test_color.lua ]; then
    for lcd in $SCREENS; do
      echo "== $(basename "$t") ($lcd)"
      if ! TSYNC_LCD="$lcd" TSYNC_ROOT="$root" "$lua" "$t"; then status=1; fi
    done
  else
    echo "== $(basename "$t")"
    if ! TSYNC_ROOT="$root" "$lua" "$t"; then status=1; fi
  fi
done
if [ "$status" -ne 0 ]; then echo "Lua tests FAILED" >&2; else echo "Lua tests passed"; fi
exit "$status"
