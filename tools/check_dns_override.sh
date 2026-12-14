#!/usr/bin/env bash
# Checks, after `pio run -e <env>`, that WiFiManager got this project's
# bounds-checked DNSServer (lib/DNSServer) and that the framework's
# DNSServer.cpp, which overflows on a crafted query, was neither compiled
# nor linked.
#   tools/check_dns_override.sh xiao_esp32c3 [more envs...]
# The build directory is $PLATFORMIO_BUILD_DIR if set, else .pio/build (a
# build_dir set in platformio.ini isn't followed).
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <pio-env>..." >&2; exit 2; }
cd "$(dirname "$0")/.."

die() { echo "check_dns_override.sh: $*" >&2; exit 1; }

# Every DNSServer:: function lib/DNSServer/src/DNSServer.h declares; any
# other DNSServer:: symbol in the firmware comes from somewhere else.
own='^DNSServer::(DNSServer|~DNSServer|start|stop|processNextRequest|setErrorReplyCode|setTTL)\('

# Paths in the .d files use / or, from a Windows build, \. Our header must be
# a whole dependency token, lib/DNSServer/src/DNSServer.h relative to the
# project (how PlatformIO writes it), never a longer path that merely ends the
# same way (another project's or library's lib/DNSServer). Should PlatformIO
# ever write it as an absolute path, this check fails: safe, and loud.
sep='[/\\]'
own_hdr="(^|[[:space:]])lib${sep}DNSServer${sep}src${sep}DNSServer\.h([[:space:]]|\$)"

for env in "$@"; do
  b="${PLATFORMIO_BUILD_DIR:-.pio/build}/$env"
  [ -f "$b/firmware.elf" ] || die "$b/firmware.elf is missing: run 'pio run -e $env' first"
  [ -f "$b/firmware.bin" ] || die "$b/firmware.bin is missing: run 'pio run -e $env' first"
  [ ! "$b/firmware.elf" -nt "$b/firmware.bin" ] || die "$b/firmware.bin is older than firmware.elf: rebuild"

  # 1. Nothing in the build depends on the framework's DNSServer sources.
  #    grep: 0 = found, 1 = not found, anything else = it couldn't search.
  rc=0
  grep -rlqE --include='*.d' "libraries${sep}DNSServer${sep}" "$b" || rc=$?
  [ $rc -ne 0 ] || die "$env: the framework DNSServer is part of the build"
  [ $rc -eq 1 ] || die "$env: could not search the dependency files (grep exit $rc)"
  # 2. WiFiManager was compiled against our header.
  wm_dep="$(find "$b" -name WiFiManager.cpp.d -print -quit)"
  [ -n "$wm_dep" ] || die "$env: WiFiManager.cpp.d not found"
  grep -Eq "$own_hdr" "$wm_dep" || die "$env: WiFiManager did not include lib/DNSServer/src/DNSServer.h"
  # 3. The firmware has our parser, and its DNSServer:: functions are all ours.
  syms="$(pio pkg exec -p toolchain-riscv32-esp -- riscv32-esp-elf-nm -C "$b/firmware.elf")"
  grep -q 'tsync::buildCaptiveDnsReply' <<<"$syms" || die "$env: tsync::buildCaptiveDnsReply is not linked"
  # nm lines: [address] type name; keep the names.
  dns="$(sed -E 's/^[[:xdigit:] ]*[[:alpha:]] //' <<<"$syms" | grep '^DNSServer::' || true)"
  grep -q '^DNSServer::processNextRequest(' <<<"$dns" || die "$env: no DNSServer::processNextRequest at all"
  foreign="$(grep -Ev "$own" <<<"$dns" || true)"
  [ -z "$foreign" ] || die "$env: DNSServer code that isn't ours is linked:
$foreign"
  echo "$env: DNS override OK"
done
