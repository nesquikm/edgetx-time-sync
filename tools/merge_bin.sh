#!/usr/bin/env bash
# Build one PlatformIO environment and merge bootloader + partitions + app
# into a single image that a browser flasher can write at address 0x0.
#   tools/merge_bin.sh supermini_esp32c3   ->  merged-supermini_esp32c3.bin (in the repo root)
#   tools/merge_bin.sh --allow-secrets supermini_esp32c3   (see below)
# Works from any directory.
#
# Refuses to run while include/secrets.h exists: its Wi-Fi passwords (and any
# portal password) would be baked into the image in plain text, and merged
# images are the ones people share. --allow-secrets builds it anyway, for
# your own device only.
set -euo pipefail
cd "$(dirname "$0")/.."

die() { echo "merge_bin.sh: $*" >&2; exit 1; }

allow_secrets=0
if [ "${1:-}" = "--allow-secrets" ]; then
  allow_secrets=1
  shift
fi
env="${1:?usage: $0 [--allow-secrets] <pio-env>}"
if [ -f include/secrets.h ] && [ "$allow_secrets" -ne 1 ]; then
  die "include/secrets.h exists, so the image would contain its Wi-Fi passwords in plain text.
  Move it away to build a shareable image, or pass --allow-secrets for an image only you will flash."
fi

command -v pio >/dev/null || die "pio not found on PATH (pip install platformio)"
pio run -e "$env"
b=".pio/build/$env"
for f in bootloader.bin partitions.bin firmware.bin; do
  [ -f "$b/$f" ] || die "$b/$f is missing: did 'pio run -e $env' build it?"
done

core="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}"
parts_dir="$core/packages/framework-arduinoespressif32/tools/partitions"
[ -d "$parts_dir" ] || die "$parts_dir not found: is the Arduino ESP32 framework installed in $core?"
boot_app0="$(find "$parts_dir" -name boot_app0.bin | head -1)"
[ -n "$boot_app0" ] && [ -f "$boot_app0" ] || die "boot_app0.bin not found under $parts_dir"

# 'pio pkg exec' runs esptool.py from the tool-esptoolpy package with the Python
# that runs PlatformIO itself, which has esptool's dependencies (pyserial...).
# dio although the board JSONs say qio: for Arduino builds the espressif32
# platform maps qio/qout to dio itself (builder/main.py _get_board_flash_mode),
# so this matches what 'pio run -t upload' writes. dio works on any C3 flash.
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 merge_bin -o "merged-$env.bin" \
  --flash_mode dio --flash_size 4MB \
  0x0 "$b/bootloader.bin" 0x8000 "$b/partitions.bin" 0xe000 "$boot_app0" 0x10000 "$b/firmware.bin"
echo "wrote merged-$env.bin (flash it at 0x0)"
