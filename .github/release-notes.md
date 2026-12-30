> ⚠️ **Early release, tested in one radio so far** (a TX16S MK3 on the GPS port route): designed from the EdgeTX source
> and datasheets, unit-tested, built by CI, bench-tested on an ESP32-C3; please report results. Read the [hardware warnings]({{REPO_URL}}/blob/{{TAG}}/docs/electrical.md#measure-before-you-plug-in)
> and [installing it in the radio]({{REPO_URL}}/blob/{{TAG}}/docs/install.md) before you open the radio. Which radios
> and routes: [radios.md]({{REPO_URL}}/blob/{{TAG}}/docs/radios.md).
>
> **What to expect:** EdgeTX corrects its clock only when it is **more than 20 s off** (21 s is the smallest offset
> it fixes), never in the first minute after power-on, then at most once a minute, and only with *Adjust RTC* ON.
> The clock ends up right to within 20 s, not to the second: [what to expect]({{REPO_URL}}/blob/{{TAG}}/README.md#what-to-expect).

TimeSync **{{VERSION}}**: CI build of commit `{{COMMIT}}` (the tag `{{TAG}}`). The TimeSync tool and the USB log
show this firmware as **`{{VERSION}}+{{COMMIT}}`**.

## Changes since the last release

> 🟡 **What 0.3.0 adds (the late retry, the portal's new page and version line, the tools' new pages and texts) is tested
> in software only, not yet on an ESP32 or a radio.** The late retry is **off** until you switch it on.

What changed in {{VERSION}}, and in every release before it: [CHANGELOG.md]({{REPO_URL}}/blob/{{TAG}}/CHANGELOG.md).

Coming from **v0.1.0**: that firmware's Wi-Fi setup network is still called **`TX16S-TimeSync`** until you update
it; this release's is **`TimeSync-Setup`**.

## Which file for what

| File | What it is | Use it for |
|---|---|---|
| `merged-xiao_esp32c3.bin` | Seeed XIAO ESP32C3, NMEA (the GPS port and LUA-only routes, Lua link): bootloader + partitions + app | First install over USB (or to erase everything), at address **0x0**: erases the saved networks and the portal password |
| `merged-supermini_esp32c3.bin` | ESP32-C3 SuperMini, NMEA: bootloader + partitions + app | First install over USB (or to erase everything), at address **0x0**: erases the saved networks and the portal password |
| `merged-xiao_esp32c3_crsf.bin` | XIAO, [CRSF route]({{REPO_URL}}/blob/{{TAG}}/docs/crsf-bay.md): bootloader + partitions + app | First install over USB (or to erase everything), at address **0x0**: erases the saved networks and the portal password |
| `merged-supermini_esp32c3_crsf.bin` | SuperMini, CRSF route: bootloader + partitions + app | First install over USB (or to erase everything), at address **0x0**: erases the saved networks and the portal password |
| `update-xiao_esp32c3.bin` | XIAO, NMEA: boot selection + app | Update over USB keeping the settings, at address **0xe000** (never 0x0) |
| `update-supermini_esp32c3.bin` | SuperMini, NMEA: boot selection + app | Update over USB keeping the settings, at address **0xe000** (never 0x0) |
| `update-xiao_esp32c3_crsf.bin` | XIAO, CRSF route: boot selection + app | Update over USB keeping the settings, at address **0xe000** (never 0x0) |
| `update-supermini_esp32c3_crsf.bin` | SuperMini, CRSF route: boot selection + app | Update over USB keeping the settings, at address **0xe000** (never 0x0) |
| `firmware-xiao_esp32c3.bin` | XIAO, NMEA: the app image alone | Update from the radio's SD card over the Lua link only |
| `firmware-supermini_esp32c3.bin` | SuperMini, NMEA: the app image alone | Update from the radio's SD card over the Lua link only |
| `TimeSync-lua-{{VERSION}}.zip` | The radio's Lua scripts, laid out as on the SD card | Unzip onto the SD card's root |
| `SHA256SUMS` | SHA-256 of every file above | Checking the downloads |

A **XIAO image never goes onto a SuperMini** and vice versa (the LED pin and the board identity differ; the tool
then refuses updates meant for the real board). The CRSF builds have no Lua link, so they come as merged and update
images only. Over USB:

- **First install (or to erase everything): `merged-<env>.bin` at 0x0, which erases saved networks and the portal
  password.** It covers the settings area (NVS) with blank flash; the next setup portal is an open first setup again.
- **Update over USB, keeping settings: `update-<env>.bin` at 0xe000.** It starts after the settings area and resets
  the boot selection, so the new firmware boots even after updates over the Lua link. `pio run -t upload` and an
  update over the Lua link keep the settings too.

> ⚠️ **`update-<env>.bin` at 0x0 stops the board booting** (it overwrites the bootloader). Nothing is damaged: flash
> `merged-<env>.bin` at **0x0** and it boots again (with the settings erased).

A `firmware-*.bin` is not for USB (at 0x10000 it may leave the old firmware running; at 0x0 it doesn't boot).

## Flash over USB

XIAO: **attach the U.FL antenna before the first USB power-up**, flashing included.

- In the browser (Chrome or Edge): Espressif's web flasher (esptool-js), **https://espressif.github.io/esptool-js/**.
  Connect the board (if it doesn't connect: hold **BOOT**, tap **RESET**, release **BOOT**), then flash
  `merged-<env>.bin` at address **0x0** (first install; erases the settings) or `update-<env>.bin` at address
  **0xe000** (update; keeps them).
- Or from a terminal, first install: `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin`; update:
  `esptool.py --chip esp32c3 write_flash 0xe000 update-<env>.bin` (esptool v5 spells them
  `esptool --chip esp32c3 write-flash 0x0 merged-<env>.bin` and
  `esptool --chip esp32c3 write-flash 0xe000 update-<env>.bin`).

## Update from the radio (colour radios; NMEA builds with the Lua link wired)

Monochrome radios update over USB only (above).

1. Copy `firmware-<env>.bin` onto the SD card into **`/SCRIPTS/TOOLS/TimeSync/update/`**.
2. Update the radio's tool from the same release (the zip below).
3. *SYS → Apps → TimeSync → **Update firmware***, pick the file, and keep the radio on and the tool open until it
   says **"Updated"** (about 4 minutes). Details: [updating the firmware from the radio]({{REPO_URL}}/blob/{{TAG}}/docs/radio-tools.md#updating-the-firmware-from-the-radio).

## The radio's Lua scripts

Unzip `TimeSync-lua-{{VERSION}}.zip` onto the **root** of the radio's SD card. Replace the older files when asked.
If the tool still looks like the old one, delete the `*.luac` files in `SCRIPTS/TOOLS/TimeSync/` and
`SCRIPTS/FUNCTIONS/tsync.luac` (EdgeTX's compiled copies; it makes new ones by itself). Delete them too when
you go back to an older version.
It holds:
- `SCRIPTS/TOOLS/TimeSync/`: the tool (*SYS → Apps → TimeSync* on colour radios, *SYS → Tools* on monochrome ones).
  `main.lua` picks `color.lua` or the monochrome `mono.lua` (with its `mono*.lua` pages); both use the same port.
  The empty `update/` folder is for firmware updates from a colour radio.
- `SCRIPTS/FUNCTIONS/tsync.lua`: the **LUA-only route**'s background clock, for radios with no GPS mode. Run it as a
  Global Function (switch ON, *Lua Script*, `tsync`), turn **Adjust RTC** on, and give each model a *Date* sensor.
  Setup: [the LUA-only route]({{REPO_URL}}/blob/{{TAG}}/docs/lua-only-route.md). Radios using the GPS port route
  don't need it.

What goes where: [radio-tools.md]({{REPO_URL}}/blob/{{TAG}}/docs/radio-tools.md#install-the-scripts).

## Check the downloads

In the folder with the downloads:

```sh
shasum -a 256 -c SHA256SUMS    # macOS
sha256sum -c SHA256SUMS        # Linux
```

Every line must say `OK` (with only some of the files downloaded, add `--ignore-missing`).

Everything else (wiring, radio settings, Wi-Fi setup, troubleshooting): the [README]({{REPO_URL}}/blob/{{TAG}}/README.md).
