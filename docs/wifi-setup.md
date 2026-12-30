# Wi-Fi setup: no credentials in the repo

Pick either option, or both (and with the [Lua link](radio-tools.md) wired, the radio's TimeSync tool edits the same
portal list):

## A. Setup portal (no recompiling)

The ESP32 opens a Wi-Fi access point **`TimeSync-Setup`** (the v0.1.0 release still calls it `TX16S-TimeSync`), which closes after
5 minutes without use, and after 10 minutes in any case (a client that stalls a request can delay that by at most 30 s more: a watchdog then
switches Wi-Fi off and restarts). Connect to it with a phone, choose *Configure WiFi* (it scans for networks first: the page can take a few seconds, up to
~10 s with many networks around), pick
your network and enter its password. The portal keeps **up to 5 networks** in the ESP32's flash. When the portal
closes (timeout, *Exit* or a successful save), the ESP32 **restarts**, then syncs as after any power-up (the restart
doesn't count towards the three quick power-ups).

**First setup sets the portal's password** (✅ on a XIAO ESP32-C3 from an iPhone and an iPad, 2026-12-14; 🟡 Android
not tried). The very first time (and after a
[reset](#forgot-the-portal-password)) the access point is **open**, and the Wi-Fi form has two extra fields: a
password for the access point itself, 8–63 printable ASCII characters, typed twice. Saving a network there requires
it. From then on the access point always asks for that password (WPA2); it is never open again. Images from the
browser flasher can't carry a password, which is why it's set this way. If you build yourself you can compile one
in instead: `#define TSYNC_PORTAL_PASSWORD "..."` (8–63 characters; the build fails otherwise) in
`include/secrets.h` (see [option B](#b-compile-time-list)). It is then always used, the first-setup fields never appear, and it can't be
changed from the portal. The networks and the portal password are stored **unencrypted** in the ESP32's flash, as
before: anyone who has the ESP32 in hand can read them. A password set in the portal is not compiled in, so it never
makes an image private (`tools/merge_bin.sh`).

**Saving a network.** The ESP32 first checks the input (and that there is room), then tries to join the network for
up to 20 s while the access point stays up. Only a successful join saves it; a failed one saves nothing, and the
portal keeps running: try again. Saving a network that is already in the list changes its password and keeps its
place. A **new network goes to the bottom** of the list. When the list is full (5), a new one is **refused**: forget
one first. Nothing is ever pushed out to make room. During an open first setup the portal only adds: a network
already in the list is not changed (and with a full list nothing can be saved there; set the portal password or
forget a network with the TimeSync tool, or use the BOOT reset).

The menu's last line is the firmware version and the board, the same text the radio tool shows.

**Saved networks page** (menu button *Saved networks*): first, read-only, the networks built in from `secrets.h`
(tried first); below them the portal's networks in priority order, each with **Up**, **Down** and **Forget**, plus
*Forget all*. It shows
names (SSIDs) only, never passwords. On an open first-setup access point it shows only how many there are, and
changes nothing. Every page you reach from the menu (Configure WiFi, Saved networks, Late retry, the pages after a
save or a change) has a **Back** button to the menu; only *Exit* has none, because it closes the portal. The sign-in window
that iPhones and iPads open for the portal has no browser Back button.

**Which network is used.** All known networks form one priority list: **the `secrets.h` networks first**, in file
order, **then the portal's networks** in their portal order. So a network that someone else saved on your portal is only used when none of yours
from `secrets.h` is in range. At each sync the ESP32 scans once and tries, **top to bottom**, every known network the
scan saw (signal strength doesn't change the order; networks weaker than −85 dBm, `TSYNC_WIFI_MIN_RSSI`, are
skipped). Each gets up to 10 s (less if it fails for sure, e.g. a wrong password), all of them together up to 30 s;
the first one that connects is used. A name that is in both lists with the **same** password is tried once, at its
`secrets.h` place; with a **different** password it is tried at both places, the `secrets.h` password first (so a
password you changed in the portal still works when `secrets.h` has the old one). If several access points share a
name, the strongest is joined. Example: home first, phone hotspot second. At home the ESP32 joins home, even when
the hotspot is stronger; away from home it falls through to the hotspot.

### Late retry

By default the ESP32 tries to get the time only around power-up: two attempts, over within about 3 minutes. If both
fail (say, your phone's hotspot was still off), it leaves Wi-Fi off until the next power-up. With the **late retry**
on, it then tries once more every few minutes, until the first successful sync; after that Wi-Fi stays off.

⚠️ **A retry can switch Wi-Fi on in flight; a small telemetry loss is possible.** The ESP32 can't tell whether you
are flying. That is why it is **off by default**. 🟡 Unit-tested, not yet tried on hardware.

Change it on the portal's **Late retry** page (menu button *Late retry*) or, with the [Lua link](radio-tools.md)
wired, from the radio:

| Setting | Range | Default |
|---|---|---|
| On or off | | off |
| Interval: minutes from giving up to the next try | 5–240 | 30 |
| Hard cap: Wi-Fi is forced off this many seconds after a try started (a scan still running then can take up to ~10 s more) | 30–150 | 90 |

- Each retry is **one** attempt; it ends earlier when it gets the time or fails.
- A value out of range is refused with a message, and nothing changes. What you save in the portal is used once the
  portal has closed and the ESP32 has restarted; from the radio it counts at once.
- On an open first-setup access point the page only shows the settings: save a network first, which sets the
  portal's password.
- *Wipe* in the radio tool and the [BOOT reset](#forgot-the-portal-password) set it back to the defaults (off, unless
  you built the firmware with [other ones](firmware.md#options)); *Forget all* leaves it alone. Settings the ESP32
  can't read count as off.
- With no network known there is no retry. The CRSF builds have no Lua link: there only the portal changes it.

> **Who can change the networks, and what remains.** While the portal runs, anyone in Wi-Fi range who knows the
> portal password (anyone at all, during an open first setup) can reach WiFiManager's web pages and its DNS server.
> What this firmware does about that:
> - WiFiManager's firmware-upload (OTA), erase, restart and info pages are blocked (they answer 404), and its own
>   save is replaced by ours: checked first, stored only after a successful join, static IP and DNS fields ignored;
> - WiFiManager's DNS server is replaced by this project's own, which checks every packet's bounds
>   (`lib/DNSServer`; the stock arduino-esp32 one overflows a heap buffer on a single crafted packet);
> - every network name shown on our pages is HTML-escaped, and every change is a POST that names the entry by
>   position **and** name;
> - the ESP32 restarts after the portal, so nothing a visitor typed stays active.
>
> What remains: **a visitor who knows the portal password can add a network**. It lands at the bottom of the
> portal's list, and the whole portal list comes after the built-in `secrets.h` networks, so it is only tried when
> none of the networks above it (yours in `secrets.h`, then the portal's) can be joined. If the ESP32 joins it, it takes its time from it, so a fake NTP
> answer there would set a **wrong radio clock** (at the radio's next once-a-minute check, if it is more than 20 s
> off). The same visitor can also reorder or forget the portal's networks, see their names (never their
> passwords), and change the late retry. During an **open first setup** the first person to save a network also chooses the portal password,
> and you would then need the [reset](#forgot-the-portal-password). So do the first setup right away, keep portal
> sessions short, and after each one check the USB log: it lists `[portal] saved networks, in order` as the portal
> closes, and `[wifi] network 1: <SSID> (portal)` etc. at every boot. The web server and Wi-Fi stack underneath are
> third-party code that this project has not audited line by line: a flaw there would be reachable by anyone in
> range while the portal runs.

## Opening the portal

- on the bench: plug in USB, then **press the BOOT button within 3 seconds** (the SuperMini's LED flickers during that
  window) and let go. Don't hold BOOT *while* plugging in: that starts the ESP32's ROM bootloader instead of this
  firmware.
- inside the closed radio, only on a port with *Port power* ([radios.md](radios.md)): **toggle the AUX port's
  *Port power* OFF → ON three times in a row** (SYS → Hardware). If the radio's TX is wired to the ESP32 (any install
  with the Lua link), this needs the diode of [electrical.md §1.3](electrical.md#13-when-the-radio-tx-line-needs-a-schottky-diode);
  without it, use the tool's Portal button instead.
  Leave each OFF for **at least 2 s** (so the ESP32 really loses power), and each ON for **at least 1 s** (so the
  ESP32 gets to save the count) but switch back OFF **within 2 s** (before the ESP32 starts Wi-Fi, ~3 s); the third
  ON opens the portal. A reset loop caused by Wi-Fi (brownout)
  or a crash never opens it. Three quick presses of the board's RESET (EN) button count too: the ESP32-C3 reports
  them as power-ups. 🟡 Untested on a radio: the USB log prints the reset reason and the count if it
  doesn't trigger. This relies on the port's 5 V following that switch, so check it once with a meter.
- with the [Lua link](radio-tools.md) wired: the radio tool's **Open setup portal** (Portal) button. The wire is
  physical access, like the other triggers, so this makes the power trick unnecessary. **Prefer it.**

The portal only opens on one of those triggers, but the power trick can happen **by accident**: any three quick
power-ups in a row count, e.g. switching the radio on and off quickly three times (🟡 depends on how fast the port's
5 V follows the radio's power, not measured), or, with the CRSF build, three quick model switches (the bay power
follows the external module). The portal then runs until 5 minutes after the last page load (10 minutes at most). A
2.4 GHz access point next to your ELRS module at the field would be a bad idea: don't flick the power on and off
before a flight.

## Forgot the portal password?

Only physical access resets it (🟡 untested on hardware); there is no remote reset. On the bench: plug in USB, press
**BOOT within 3 s** and **keep it held for 10 s** from the moment you pressed it. On the SuperMini the LED stays on
while you hold, then flashes fast for a second: let go. That erases the portal password **and the portal's saved
networks** (the `secrets.h` ones stay; a compiled-in `TSYNC_PORTAL_PASSWORD` stays too, as it is in the firmware), sets
the [late retry](#late-retry) back to its defaults, and opens the portal for first setup, open, at once. Let go before 10 s and it's just the normal portal. The power-cycle
trigger never erases anything. As above, BOOT only counts *after* the ESP32 has started: held at power-up (or at any
reset, e.g. a brownout while you hold it) it starts the ROM bootloader instead. Inside the radio this means taking
the ESP32 out, or reflashing it over USB with `merged-<env>.bin` at 0x0, which erases all the settings
([which image](firmware.md#download-a-release)).

**Upgrading from a firmware whose portal kept one network:** upgrade with `pio run -t upload` or with
`update-<env>.bin` at 0xe000 (that firmware has no Lua link to update over). Both keep the settings area, so on the
first boot that network is moved into the new list (once) and erased from the Wi-Fi driver's own storage. A
`merged-<env>.bin` at 0x0 erases it along with everything else: add it again in the portal. Either way the first
portal session after the upgrade is a first setup (open, asks for the portal password), unless one is compiled in.

## B. Compile-time list

Copy `include/secrets.example.h` to `include/secrets.h` (git-ignored), fill in your
networks **in priority order** and flash. Tip: **add your phone's hotspot** last. Then "hotspot on, radio on" syncs
the clock anywhere.

Both lists are used, as one priority list (above). Networks must be **2.4 GHz** and **visible**: the firmware only
joins networks it finds in a scan, so a hidden SSID won't work. The SSID can be at most **31 characters**, although
Wi-Fi allows 32, and a password must be empty (open network), 8–63 characters, or 64 hex digits; a `secrets.h` entry
that breaks this is skipped (the USB log says so).
