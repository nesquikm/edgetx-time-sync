> ⚠️ **Pre-release, untested on hardware**: designed from the EdgeTX source and datasheets, unit-tested, built by
> CI; please report results. Read the [hardware warnings]({{REPO_URL}}/blob/{{TAG}}/docs/electrical.md#measure-before-you-plug-in)
> and [installing it in the radio]({{REPO_URL}}/blob/{{TAG}}/README.md#installing-it-in-the-radio) before you open
> the radio.

TimeSync **{{VERSION}}**: CI build of commit `{{COMMIT}}` (the tag `{{TAG}}`). The TimeSync tool and the USB log
show this firmware as **`{{VERSION}}+{{COMMIT}}`**.

## Which file for what

| File | What it is | Use it for |
|---|---|---|
| `merged-xiao_esp32c3.bin` | Seeed XIAO ESP32C3, NMEA (GPS on AUX1, Lua link on AUX2): bootloader + partitions + app | First install over USB, at address **0x0** |
| `merged-supermini_esp32c3.bin` | ESP32-C3 SuperMini, NMEA: bootloader + partitions + app | First install over USB, at address **0x0** |
| `merged-xiao_esp32c3_crsf.bin` | XIAO, [CRSF route]({{REPO_URL}}/blob/{{TAG}}/docs/crsf-bay.md): bootloader + partitions + app | Install over USB, at address **0x0** |
| `merged-supermini_esp32c3_crsf.bin` | SuperMini, CRSF route: bootloader + partitions + app | Install over USB, at address **0x0** |
| `firmware-xiao_esp32c3.bin` | XIAO, NMEA: the app image alone | Update from the radio's SD card over the Lua link |
| `firmware-supermini_esp32c3.bin` | SuperMini, NMEA: the app image alone | Update from the radio's SD card over the Lua link |
| `firmware-xiao_esp32c3_crsf.bin` | XIAO, CRSF: the app image alone | USB only (`esptool` at **0x10000**); not installable over the Lua link |
| `firmware-supermini_esp32c3_crsf.bin` | SuperMini, CRSF: the app image alone | USB only (`esptool` at **0x10000**); not installable over the Lua link |
| `TimeSync-lua-{{VERSION}}.zip` | The radio's TimeSync tool, laid out as on the SD card | Unzip onto the SD card's root |
| `SHA256SUMS` | SHA-256 of every file above | Checking the downloads |

A **XIAO image never goes onto a SuperMini** and vice versa (their LED and flash settings differ). A
`firmware-*_crsf.bin` can't be installed over the Lua link: the CRSF builds have no link, and the NMEA firmware
refuses a CRSF image. For CRSF use the merged image, or `esptool` at 0x10000. Never flash a `firmware-*.bin` at 0x0.

## Flash over USB (first install)

XIAO: **attach the U.FL antenna before the first USB power-up**, flashing included.

- In the browser (Chrome or Edge): Espressif's web flasher (esptool-js), **https://espressif.github.io/esptool-js/**.
  Connect the board (if it doesn't connect: hold **BOOT**, tap **RESET**, release **BOOT**), then flash
  `merged-<env>.bin` at address **0x0**.
- Or from a terminal: `esptool.py --chip esp32c3 write_flash 0x0 merged-<env>.bin` (esptool v5 spells it
  `esptool --chip esp32c3 write-flash 0x0 merged-<env>.bin`).

## Update from the radio (NMEA builds with the Lua link wired)

1. Copy `firmware-<env>.bin` onto the SD card into **`/SCRIPTS/TOOLS/TimeSync/update/`**.
2. Update the radio's tool from the same release (the zip below).
3. *SYS → Tools → TimeSync → **Update firmware***, pick the file, and keep the radio on and the tool open until it
   says **"Updated"** (about 4 minutes). Details: [updating the firmware from the radio]({{REPO_URL}}/blob/{{TAG}}/README.md#updating-the-firmware-from-the-radio).

## The radio's Lua tool

Unzip `TimeSync-lua-{{VERSION}}.zip` onto the **root** of the radio's SD card: it holds
`SCRIPTS/TOOLS/TimeSync/` (the tool's `*.lua` files) and the empty `SCRIPTS/TOOLS/TimeSync/update/` folder for
firmware updates. Replace the older files when asked.

## Check the downloads

In the folder with the downloads:

```sh
shasum -a 256 -c SHA256SUMS    # macOS
sha256sum -c SHA256SUMS        # Linux
```

Every line must say `OK` (with only some of the files downloaded, add `--ignore-missing`).

Everything else (wiring, radio settings, Wi-Fi setup, troubleshooting): the [README]({{REPO_URL}}/blob/{{TAG}}/README.md).
