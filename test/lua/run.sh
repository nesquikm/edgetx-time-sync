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

status=0
for t in "$here"/test_*.lua; do
  echo "== $(basename "$t")"
  if ! TSYNC_ROOT="$root" "$lua" "$t"; then status=1; fi
done
if [ "$status" -ne 0 ]; then echo "Lua tests FAILED" >&2; else echo "Lua tests passed"; fi
exit "$status"
