#!/usr/bin/env bash
# Build one PlatformIO environment and write its three files (in the repo
# root):
#   merged-<env>.bin    bootloader + partitions + app in one image, for a
#                       browser flasher (or esptool) at address 0x0: the first
#                       install, over USB. It also covers the settings area
#                       (NVS, 0x9000-0xDFFF) with 0xFF: it erases the saved
#                       networks and the portal password;
#   update-<env>.bin    boot_app0 (otadata) + app, from 0xe000 on: an update
#                       over USB, at address 0xe000. It keeps the settings
#                       (it starts after NVS) and resets otadata, so the next
#                       boot is the app it brings (app0). It is byte for byte
#                       the merged image from 0xe000 on. Never flash it at 0x0;
#   firmware-<env>.bin  the app image alone, for an update over the Lua link
#                       (docs/lua-link.md §7): copy it to the radio's SD card,
#                       /SCRIPTS/TOOLS/TimeSync/update/, or send it with
#                       tools/lua_link.py update. Never flash it at 0x0.
#   tools/merge_bin.sh supermini_esp32c3
#       ->  merged-supermini_esp32c3.bin, update-supermini_esp32c3.bin, firmware-supermini_esp32c3.bin
#   tools/merge_bin.sh --allow-secrets supermini_esp32c3
#       ->  the same names with -PRIVATE before .bin (see below)
# Works from any directory. The build directory is $PLATFORMIO_BUILD_DIR if
# set, else .pio/build (a build_dir set in platformio.ini isn't followed).
#
# These images are for your own boards. Published images come only from CI
# (RELEASING.md): an image built on your computer embeds its local paths
# (e.g. your home folder, from the framework's __FILE__ strings) and its local
# build time, so it warns (on stderr) not to share one publicly.
#
# Refuses to build an image with credentials in it, which would sit there in
# plain text (and an image gets copied around more often than planned):
#   - if a secrets.h (any case) exists under include/, src/ or lib/: config.h
#     picks one up from any of those;
#   - if the built firmware contains the marker that src/main.cpp compiles in
#     whenever secrets.h or TSYNC_PORTAL_PASSWORD is defined, which also
#     catches -D flags (e.g. PLATFORMIO_BUILD_FLAGS).
# --allow-secrets builds them anyway, for your own device only, and names them
# merged-<env>-PRIVATE.bin, update-<env>-PRIVATE.bin and firmware-<env>-PRIVATE.bin.
# Either way it refuses an app image whose TimeSync descriptor (64 bytes at
# offset 288, docs/lua-link.md §7.1) is missing or names another board or
# variant than the environment's (xiao_* XIAO, supermini_* SUPERMINI, else
# OTHER; *_crsf CRSF, else NMEA, or NOLINK for a -DTSYNC_LUA_LINK=0 build):
# the radio would refuse it anyway.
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
suffix=""
[ "$allow_secrets" -eq 1 ] && suffix="-PRIVATE"
out="merged-$env$suffix.bin"
upd="update-$env$suffix.bin"
app="firmware-$env$suffix.bin"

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

# The descriptor: "TSYNC-IMAGE 1 <board> <variant> <version>", then NULs.
case "$env" in
  xiao_*) want_board=XIAO ;;
  supermini_*) want_board=SUPERMINI ;;
  *) want_board=OTHER ;;
esac
case "$env" in
  *_crsf) want_variant=CRSF ;;
  *) want_variant="NMEA or NOLINK" ;;
esac
hex="$(dd if="$b/firmware.bin" bs=1 skip=288 count=64 2>/dev/null | od -An -v -tx1 | tr -d ' \n')"
[ "${#hex}" -eq 128 ] || die "$b/firmware.bin is too short for a TimeSync descriptor"
desc=""
i=0
while [ "$i" -lt 128 ]; do
  byte="${hex:$i:2}"
  [ "$byte" = 00 ] && break
  [ $((16#$byte)) -ge 32 ] && [ $((16#$byte)) -le 126 ] || die "$b/firmware.bin: no TimeSync descriptor at offset 288"
  desc="$desc$(printf '%b' "\\x$byte")"
  i=$((i + 2))
done
[[ "${hex:$i}" =~ ^(00)*$ ]] || die "$b/firmware.bin: the descriptor at offset 288 isn't NUL-padded"
re='^TSYNC-IMAGE 1 ([A-Z]+) ([A-Z]+) ([^ *]{1,32})$'
[[ "$desc" =~ $re ]] || die "$b/firmware.bin: no TimeSync descriptor at offset 288 (found \"$desc\")"
case "${BASH_REMATCH[2]}" in
  CRSF) variant_ok=$([ "$want_variant" = CRSF ] && echo 1 || echo 0) ;;
  NMEA | NOLINK) variant_ok=$([ "$want_variant" != CRSF ] && echo 1 || echo 0) ;;
  *) variant_ok=0 ;;
esac
[ "${BASH_REMATCH[1]}" = "$want_board" ] && [ "$variant_ok" -eq 1 ] ||
  die "$b/firmware.bin is for ${BASH_REMATCH[1]} ${BASH_REMATCH[2]}, but $env means $want_board $want_variant"
version="${BASH_REMATCH[3]}"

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
esptool() { pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 "$@"; }
esptool merge_bin -o "$out" --flash_mode dio --flash_size 4MB \
  0x0 "$b/bootloader.bin" 0x8000 "$b/partitions.bin" 0xe000 "$boot_app0" 0x10000 "$b/firmware.bin"
# The update image: the same two files from 0xe000 on. No --flash_mode/--flash_size: esptool only
# patches those into an image at the bootloader's address (0x0), and there is none here.
esptool merge_bin -o "$upd" --target-offset 0xe000 \
  0xe000 "$boot_app0" 0x10000 "$b/firmware.bin"
# It must be the merged image's tail, byte for byte, and as long (GNU and BSD cmp alike take the
# skip operands, and both fail at the end of either file).
cmp -s "$upd" "$out" 0 $((0xe000)) || {
  rm -f "$out" "$upd"
  die "$upd isn't the tail of $out from 0xe000 on: both removed"
}
cp "$b/firmware.bin" "$app"
echo "merge_bin.sh: WARNING: $out, $upd and $app are a local build: they embed this computer's paths and local
  build time. Flash them on your own boards, but don't share them publicly: releases are built by CI (RELEASING.md)." >&2
if [ "${BASH_REMATCH[2]}" = NOLINK ]; then
  echo "wrote $out (flash it at 0x0: erases settings), $upd (flash it at 0xe000: keeps settings)"
  echo "  and $app (a build without the Lua link: never installed over it), version $version"
elif [ "${BASH_REMATCH[2]}" = CRSF ]; then
  echo "wrote $out (flash it at 0x0: erases settings), $upd (flash it at 0xe000: keeps settings)"
  echo "  and $app (not for USB, and a CRSF build has no Lua link: not published), version $version"
else
  echo "wrote $out (flash it at 0x0: erases settings), $upd (flash it at 0xe000: keeps settings)"
  echo "  and $app (update over the Lua link), version $version"
fi
