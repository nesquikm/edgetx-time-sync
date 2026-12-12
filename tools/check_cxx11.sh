#!/usr/bin/env bash
# The firmware is built as -std=gnu++11 (the ESP32 Arduino core), while the
# native tests run as gnu++17, which would let C++14/17 slip into lib/ unseen.
# This compiles every lib/tsync_core source, and every header on its own, as
# gnu++11 with the host compiler (syntax and semantics only, no linking).
#   tools/check_cxx11.sh            uses $CXX, else c++
set -euo pipefail
cd "$(dirname "$0")/.."
cxx="${CXX:-c++}"
flags=(-std=gnu++11 -Wall -Wextra -Werror -pedantic -fsyntax-only -Ilib/tsync_core/src)
fail=0
for f in lib/tsync_core/src/*.cpp; do
  "$cxx" "${flags[@]}" "$f" || { echo "check_cxx11.sh: $f is not C++11" >&2; fail=1; }
done
for h in lib/tsync_core/src/*.h; do
  printf '#include "%s"\n' "$(basename "$h")" | "$cxx" "${flags[@]}" -x c++ - ||
    { echo "check_cxx11.sh: $h is not C++11 on its own" >&2; fail=1; }
done
[ "$fail" -eq 0 ] && echo "lib/tsync_core: C++11 OK"
exit "$fail"
