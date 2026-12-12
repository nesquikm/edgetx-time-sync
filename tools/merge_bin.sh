#!/usr/bin/env bash
# Build one PlatformIO environment and merge bootloader + partitions + app
# into a single image that a browser flasher can write at address 0x0.
#   tools/merge_bin.sh supermini_esp32c3   ->  merged-supermini_esp32c3.bin
set -euo pipefail
env="${1:?usage: $0 <pio-env>}"
pio run -e "$env"
b=".pio/build/$env"
core="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}"
boot_app0="$(find "$core/packages/framework-arduinoespressif32/tools/partitions" -name boot_app0.bin | head -1)"
esptool="$(find "$core/packages/tool-esptoolpy" -name esptool.py | head -1)"
# Use the Python that runs PlatformIO: it has esptool's dependencies (pyserial...).
py="$(dirname "$(command -v pio)")/python"
[ -x "$py" ] || py="$(dirname "$(command -v pio)")/python3"
[ -x "$py" ] || py=python3
"$py" "$esptool" --chip esp32c3 merge_bin -o "merged-$env.bin" \
  --flash_mode dio --flash_size 4MB \
  0x0 "$b/bootloader.bin" 0x8000 "$b/partitions.bin" 0xe000 "$boot_app0" 0x10000 "$b/firmware.bin"
echo "wrote merged-$env.bin (flash it at 0x0)"
