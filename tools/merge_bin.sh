#!/usr/bin/env bash
# Build one PlatformIO environment and merge bootloader + partitions + app
# into a single image that a browser flasher can write at address 0x0.
#   tools/merge_bin.sh supermini_esp32c3   ->  merged-supermini_esp32c3.bin (in the repo root)
#   tools/merge_bin.sh --allow-secrets supermini_esp32c3
#                                          ->  merged-supermini_esp32c3-PRIVATE.bin (see below)
# Works from any directory. The build directory is $PLATFORMIO_BUILD_DIR if
# set, else .pio/build (a build_dir set in platformio.ini isn't followed).
#
# Refuses to build a shareable image with credentials in it, which would sit
# there in plain text (merged images are the ones people share):
#   - if a secrets.h (any case) exists under include/, src/ or lib/: config.h
#     picks one up from any of those;
#   - if the built firmware contains the marker that src/main.cpp compiles in
#     whenever secrets.h or TSYNC_PORTAL_PASSWORD is defined, which also
#     catches -D flags (e.g. PLATFORMIO_BUILD_FLAGS).
# --allow-secrets builds it anyway, for your own device only, and names it
# merged-<env>-PRIVATE.bin.
set -euo pipefail
cd "$(dirname "$0")/.."

die() { echo "merge_bin.sh: $*" >&2; exit 1; }

marker='TSYNC-PRIVATE-BUILD'  # must match kPrivateBuildMarker in src/main.cpp

allow_secrets=0
if [ "${1:-}" = "--allow-secrets" ]; then
  allow_secrets=1
  shift
fi
env="${1:?usage: $0 [--allow-secrets] <pio-env>}"
out="merged-$env.bin"
[ "$allow_secrets" -eq 1 ] && out="merged-$env-PRIVATE.bin"

if [ "$allow_secrets" -ne 1 ]; then
  found="$(find include src lib -iname secrets.h -print | tr '\n' ' ')"
  [ -z "$found" ] || die "${found}exists, so the image would contain its Wi-Fi passwords in plain text.
  Move it away to build a shareable image, or pass --allow-secrets for an image only you will flash."
fi

command -v pio >/dev/null || die "pio not found on PATH (pip install platformio)"
pio run -e "$env"
b="${PLATFORMIO_BUILD_DIR:-.pio/build}/$env"
for f in bootloader.bin partitions.bin firmware.bin; do
  [ -f "$b/$f" ] || die "$b/$f is missing: did 'pio run -e $env' build it?"
done
# The image is built from firmware.bin, which is made from firmware.elf: an
# older .bin would be a stale image.
[ ! "$b/firmware.elf" -nt "$b/firmware.bin" ] || die "$b/firmware.bin is older than firmware.elf"

if [ "$allow_secrets" -ne 1 ]; then
  rc=0
  LC_ALL=C grep -aqF "$marker" "$b/firmware.bin" || rc=$?
  case $rc in
    0) die "$b/firmware.bin was built with credentials ($marker found: secrets.h or a TSYNC_PORTAL_PASSWORD -D flag).
  Build without them for a shareable image, or pass --allow-secrets for an image only you will flash." ;;
    1) ;;
    *) die "could not search $b/firmware.bin (grep exit $rc)" ;;
  esac
fi

core="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}"
parts_dir="$core/packages/framework-arduinoespressif32/tools/partitions"
[ -d "$parts_dir" ] || die "$parts_dir not found: is the Arduino ESP32 framework installed in $core?"
boot_app0="$(find "$parts_dir" -name boot_app0.bin -print -quit)"
[ -n "$boot_app0" ] && [ -f "$boot_app0" ] || die "boot_app0.bin not found under $parts_dir"

# 'pio pkg exec' runs esptool.py from the tool-esptoolpy package with the Python
# that runs PlatformIO itself, which has esptool's dependencies (pyserial...).
# dio although the board JSONs say qio: for Arduino builds the espressif32
# platform maps qio/qout to dio itself (builder/main.py _get_board_flash_mode),
# so this matches what 'pio run -t upload' writes. dio works on any C3 flash.
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 merge_bin -o "$out" \
  --flash_mode dio --flash_size 4MB \
  0x0 "$b/bootloader.bin" 0x8000 "$b/partitions.bin" 0xe000 "$boot_app0" 0x10000 "$b/firmware.bin"
echo "wrote $out (flash it at 0x0)"
