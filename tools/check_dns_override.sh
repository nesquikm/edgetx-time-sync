#!/usr/bin/env bash
# Checks, after `pio run -e <env>`, that WiFiManager got this project's
# bounds-checked DNSServer (lib/DNSServer) and that the framework's
# DNSServer.cpp, which overflows on a crafted query, was neither compiled
# nor linked.
#   tools/check_dns_override.sh xiao_esp32c3 [more envs...]
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <pio-env>..." >&2; exit 2; }
cd "$(dirname "$0")/.."

die() { echo "check_dns_override.sh: $*" >&2; exit 1; }

for env in "$@"; do
  b=".pio/build/$env"
  [ -f "$b/firmware.elf" ] || die "$b/firmware.elf is missing: run 'pio run -e $env' first"

  # 1. Nothing in the build depends on the framework's DNSServer sources.
  if grep -rl --include='*.d' 'libraries/DNSServer/' "$b" >/dev/null; then
    die "$env: the framework DNSServer is part of the build"
  fi
  # 2. WiFiManager was compiled against our header.
  wm_dep="$(find "$b" -name WiFiManager.cpp.d | head -1)"
  [ -n "$wm_dep" ] || die "$env: WiFiManager.cpp.d not found"
  grep -q 'lib/DNSServer/src/DNSServer.h' "$wm_dep" || die "$env: WiFiManager did not include lib/DNSServer/src/DNSServer.h"
  # 3. The firmware has our parser and none of the framework DNSServer's own methods.
  syms="$(pio pkg exec -p toolchain-riscv32-esp -- riscv32-esp-elf-nm -C "$b/firmware.elf")"
  grep -q 'tsync::buildCaptiveDnsReply' <<<"$syms" || die "$env: tsync::buildCaptiveDnsReply is not linked"
  grep -q 'DNSServer::processNextRequest' <<<"$syms" || die "$env: no DNSServer::processNextRequest at all"
  if grep -E 'DNSServer::(replyWithIP|replyWithCustomCode|downcaseAndRemoveWwwPrefix|requestIncludesOnlyOneQuestion)' <<<"$syms"; then
    die "$env: framework DNSServer code is linked"
  fi
  echo "$env: DNS override OK"
done
