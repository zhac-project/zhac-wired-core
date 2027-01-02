<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# ZHAC wired hub — one board, plug in Ethernet, done

[![Latest release](https://img.shields.io/github/v/release/zhac-project/zhac-wired-core)](https://github.com/zhac-project/zhac-wired-core/releases/latest)
[![Build](https://github.com/zhac-project/zhac-wired-core/actions/workflows/build.yml/badge.svg)](https://github.com/zhac-project/zhac-wired-core/actions/workflows/build.yml)
[![License: AGPL-3.0-or-later](https://img.shields.io/badge/license-AGPL--3.0--or--later-blue)](LICENSE)

ZHAC is a Zigbee hub that runs entirely on one ESP32 board: the coordinator, a device library
of about 5,000 device definitions (ported from zigbee2mqtt's converter library), rules, Lua
scripts, MQTT, Home Assistant discovery and the web UI. No Linux box, no Docker, no cloud account.

![The Devices page of the hub's own web UI](https://zhac.org/assets/hub-devices.webp)

**[Flash a board from the browser](https://zhac.org/flash/)** ·
[Is my device supported?](https://zhac.org/devices/) ·
[First 20 minutes](https://github.com/zhac-project/zhac-docs/blob/master/FIRST_20_MINUTES.md) ·
[Questions and answers](https://github.com/zhac-project/zhac-docs/blob/master/FAQ.md)

## Why ZHAC

- **One board is the whole hub.** A board for about $25, USB-C power and an Ethernet cable. No
  Raspberry Pi, no Docker, no SD card, no operating system to keep patched.
- **Running in about ten minutes.** Flash it from the browser, with nothing to install and no
  configuration files to write. The web UI is part of the firmware.
- **It keeps working when everything else is down.** Devices, rules, timers and scripts run on
  the hub itself, so the lights still switch without the internet and without a server. There
  is no account to create.
- **About 5,000 device definitions from almost 500 manufacturers**, ported from zigbee2mqtt's
  converter library. [Look up your exact model](https://zhac.org/devices/) before you buy.
- **Automations at every level.** Rules from ready recipes, device timers that need no rule at
  all, and Lua scripts written in the browser when a rule is not enough.
- **More than a coordinator.** A built-in alarm for intrusion, water, fire and gas, a live map
  of the Zigbee mesh, Telegram messages through your own bot, sounds through a speaker
  connected to the board, and the board's own pins for relays, buttons and LED strips.
- **Works with Home Assistant, and without it.** MQTT discovery adds your devices to Home
  Assistant with the right controls and units; the hub's own rules keep running while Home
  Assistant restarts. The REST, WebSocket and MQTT APIs are documented.
- **Safe to update, and backed up.** New firmware goes to a spare slot, and an update that does
  not come up healthy rolls back by itself. A full backup holds the whole hub, the Zigbee
  network included, in one password-encrypted file.
- **Open source.** The firmware and the web UI are AGPL-3.0-or-later, the device library is
  Apache-2.0. Read the code, change it, build it yourself.

What it cannot do yet is under [Limits, honestly](#limits-honestly), and what has run on real
hardware is under [Status](#status--2026-12-06).

## Choose your board

All of them run the same firmware and the same feature list (below). **The recommended board
is the Waveshare ESP32-P4-NANO**: the maintainer's own hub runs on this kind of board, so new
releases are tested on it first.

| | ESP32-P4 + C6: Waveshare ESP32-P4-NANO (recommended) or Guition JC-ESP32P4-M3-DEV | Espressif ESP32-S31 Function-CoreBoard |
|---|---|---|
| Price | P4-NANO ≈ $16–20 plus $4–5 shipping; Guition ≈ $25 delivered, ≈ $14 bare (AliExpress, December 2026) | ≈ $19 plus shipping (AliExpress, December 2026) |
| Where to buy | P4-NANO: [AliExpress](https://www.aliexpress.com/item/1005009295677168.html); Guition: [AliExpress](https://www.aliexpress.com/item/1005013278013002.html) | [AliExpress](https://www.aliexpress.com/item/1005013174212520.html) |
| Zigbee radio | the ESP32-C6 next to the P4, running `ot_rcp` over UART | the S31's own 802.15.4 (native) |
| CPU / RAM | dual-core, 360–400 MHz; 32 MB PSRAM | dual-core RISC-V, 320 MHz; 512 KB SRAM + up to 32 MB PSRAM |
| Setup | one-time radio install, then flash the hub (two steps) | one flash |
| Status | Ethernet and the coordinator verified on hardware 2026-09-26 (v1.x silicon). The same firmware, built for v3.x silicon, has run the maintainer's own hub (a P4-NANO-style board, more than 20 Zigbee devices) since 2026-10-13; new features are tested there first | ran as the maintainer's own hub until 2026-10-13; releases since then are built by CI and not re-run on this board |

Ten-minute starts are below; every board needs a USB-C cable, an Ethernet cable, and Chrome or
Edge on a desktop computer.

## Get one running in ten minutes

### Waveshare ESP32-P4-NANO or Guition JC-ESP32P4-M3-DEV (ESP32-P4 + C6)

1. Connect the board's USB-to-UART port to the computer: the USB-C port on the P4-NANO, the
   **CH340** USB-C port on the Guition.
2. Open **https://zhac.org/flash/**, under *ESP32-P4*: press **1.
   Install the Zigbee radio** (fresh board only, about a minute), then **2. Install the hub**
   (about four minutes). See [Zigbee radio (ESP32-C6)](#zigbee-radio-esp32-c6) below for what
   the radio step does and why it is only needed once.
3. Plug in Ethernet and open **http://zhac.local**. The first visit asks you to set a password.
4. Devices → **+ Add a device**, put your Zigbee device in pairing mode. The web UI shows when
   the device joins (neither board has a status LED wired by default).

Updates come from the web UI (the **OTA** page) and keep your devices, rules and settings.
Building and flashing from source is in [Build from source](#build-from-source) below.

### Espressif ESP32-S31 Function-CoreBoard

1. Connect the board's **USB-to-UART** port (the USB-C next to the RJ45 jack) to the computer.
2. Open **https://zhac.org/flash/**, press **Install** under
   *ESP32-S31*, pick the serial port. About four minutes.
3. Plug in Ethernet and open **http://zhac.local**. The first visit asks you to set a password.
4. Devices → **+ Add a device**, put your Zigbee device in pairing mode. The LED blinks green
   while the join window is open and flashes blue on every Zigbee frame.

Updates come from the web UI (the **OTA** page) and keep your devices, rules and settings.
Prefer a terminal? `pip install esptool`, then from the
[releases page](https://github.com/zhac-project/zhac-wired-core/releases):

```sh
esptool --chip esp32s31 --port /dev/ttyUSB0 write-flash \
  0x2000 zhac-wired-s31-<version>-bootloader.bin 0xC000 zhac-wired-s31-<version>-partition-table.bin \
  0x1D000 zhac-wired-s31-<version>-otadata.bin 0x20000 zhac-wired-s31-<version>-ota.bin
```

That keeps devices, rules and settings. The single merged `zhac-wired-s31-<version>.bin` written at
`0x0` is a clean start: it covers the settings area and erases it.

## What it does today

Everything below is in the current release, on both boards unless a line says otherwise. The
guides are in [zhac-docs](https://github.com/zhac-project/zhac-docs#documentation).

- **Zigbee:** pairing, interviews of sleepy battery devices, configure and bind, Tuya datapoint
  devices, groups, native ZCL group membership so zone remotes (MiBoxer FUT089Z and the like)
  are heard, and a live map of the mesh.
- **Automations:** rules (a small DSL, with recipes in the web UI), device timers ("on for 30
  minutes", "off in an hour") that the hub keeps through a restart, and Lua scripts. Rules can check conditions
  (`IF`), wait (`FOR`), follow sunrise and sunset, and use home modes. Rules and scripts can call web servers you allow.
- **Safety:** a built-in alarm with profiles for intrusion, water, fire and gas, with sirens,
  keypads and Telegram messages.
- **The board itself:** its own pins as relays, buttons, LEDs, voltage inputs and WS2812
  strips; sounds through a speaker connected to the board; a status LED on the S31 board.
- **Integrations:** MQTT with a state topic per device, Home Assistant discovery (Settings →
  MQTT), REST and WebSocket APIs.
- **Wall panels:** up to four HomeTiles touch panels connect straight to the hub over your network,
  without a broker or a server ([PANELS.md](https://github.com/zhac-project/zhac-docs/blob/master/PANELS.md)).
- **Several hubs:** a rule on one hub can start a rule on another one in the same network
  ([HUBS.md](https://github.com/zhac-project/zhac-docs/blob/master/HUBS.md); not tried between two boards yet).
- **Web UI:** devices, the mesh map, groups, the alarm, rules, scripts, logs, diagnostics
  (tasks, heap, unhandled frames), updates and backups. A boot guard keeps the UI up if the
  radio ever dies.

## Limits, honestly

- Ethernet only. The S31 has Wi-Fi 6, BLE and 802.15.4; this firmware uses the wire and the
  802.15.4 radio, nothing else. That is the point of a hub, but say so before buying. Wi-Fi
  through an extra ESP32-C5 board is in testing and off by default.
- Zigbee only: no Matter, Thread or Bluetooth devices.
- A new coordinator is a new Zigbee network. Devices you pair to ZHAC leave the network they
  were on, and there is no import from zigbee2mqtt or ZHA. Start with a few spare devices.
- A definition in the device library is not the same as a device tested on real hardware. If
  yours misbehaves, [report it](https://github.com/zhac-project/zhac-docs/issues/new/choose).
- Board only: no case yet (a printable one is welcome), no PoE; powered over USB-C.
- The first over-the-air update from the web UI has been built and tested against a release
  feed, not yet through a full release cycle. The browser flasher always works.
- A full backup (Settings → Backup) holds the whole hub, the Zigbee network included, in one
  password-encrypted file. Download and restore have run on the maintainer's hub; a restore
  onto a different board has not been confirmed on hardware yet.
- ESP-IDF v6.1 is the first release with the S31. Releases ship prebuilt, so you do not need it
  unless you build yourself (below).

Bugs, missing devices and reports about other boards go to the
[ZHAC issue tracker](https://github.com/zhac-project/zhac-docs/issues/new/choose).

## Status — 2026-12-06

What has run on real hardware, and what has only been built.

| Target | Board | Zigbee radio | State |
|---|---|---|---|
| `esp32p4`, `-p4-rev3x-` images | A Waveshare-style ESP32-P4 + C6 board with v3.2 silicon | the ESP32-C6 on the module, running `ot_rcp` | **The maintainer's own hub since 2026-10-13**, with more than 20 Zigbee devices and Home Assistant on MQTT discovery. Pairing, rules, Lua and MQTT are in daily use; device timers, the alarm, sounds and the full backup were each tested on it. |
| `esp32p4`, `-p4-rev1x-` images | Guition JC-ESP32P4-M3-DEV, v1.x silicon | the ESP32-C6 on the module, running `ot_rcp` | Ethernet and the Zigbee coordinator verified on hardware 2026-09-26, with the radio installed through the [C6 RCP installer](#zigbee-radio-esp32-c6). Built by CI for every release from the same sources as the v3.x images. |
| `esp32s31` | Espressif ESP32-S31 Function-CoreBoard | the S31's own 802.15.4 | Ran as the maintainer's own hub until 2026-10-13 with 22 devices: pairing, rules, MQTT and Home Assistant, groups, LED, update page. Releases since then are built by CI and have not been re-run on this board. |

A report from your own board, working or not, is welcome: use the
[board report form](https://github.com/zhac-project/zhac-docs/issues/new/choose).

## Boards

| Board | SoC | Ethernet | Zigbee radio | Status |
|---|---|---|---|---|
| **Waveshare ESP32-P4-NANO (recommended)** (≈ $16–20 plus $4–5 shipping, [AliExpress](https://www.aliexpress.com/item/1005009295677168.html)) and boards like it (same P4 ↔ C6 and Ethernet wiring) | ESP32-P4, silicon v3.x on the maintainer's board | IP101, 100 Mbit, RMII | on-module ESP32-C6 running `ot_rcp` | the maintainer's hub since 2026-10-13 |
| Guition JC-ESP32P4-M3-DEV (≈ $25 delivered, ≈ $14 bare, [AliExpress](https://www.aliexpress.com/item/1005013278013002.html)) | ESP32-P4, silicon v1.x | IP101, 100 Mbit, RMII | on-module ESP32-C6 running `ot_rcp` | Ethernet + coordinator run on hardware (2026-09-26) |
| Espressif ESP32-S31 Function-CoreBoard (≈ $19 plus shipping, [AliExpress](https://www.aliexpress.com/item/1005013174212520.html)) | ESP32-S31 | YT8531, 1 Gbit, RGMII | the S31's own 802.15.4 | the maintainer's hub until 2026-10-13; not re-run on hardware since |
| Any other ESP32-P4 board | check the revision first | set the `ZHAC_ETH_*` pins in menuconfig | an 802.15.4 ESP chip running `ot_rcp` | untested |

The WT0132P4-A1 board has **no Ethernet PHY** and cannot run this firmware past a boot
smoke test.

### Check your P4's silicon revision before flashing

ESP32-P4 silicon comes in two families that cannot run each other's binaries: v0.x–v1.x
and v3.x. Each release carries both: `-p4-rev1x-` and `-p4-rev3x-` files. The browser
flasher and the hub's OTA page pick the right one themselves; with esptool, check yours:

```sh
esptool --port /dev/ttyACM0 flash-id      # esptool v4: esptool.py --port /dev/ttyACM0 flash_id
```

The chip line shows the revision:

```
Chip type:          ESP32-P4 (revision v1.3)
```

- **v0.x or v1.x** — the `-p4-rev1x-` files.
- **v3.x** — the `-p4-rev3x-` files (hub and C6 radio installer). Built from the same
  sources with `sdkconfig.defaults.p4rev3x` on top (`tools/build-p4-rev3x.sh`); runs a
  Waveshare v3.2 board as a live hub since 2026-10-13.

The wrong family does not boot, and the failure only shows up at flash time.

#### How the build pins the revision

One Kconfig picks which family a binary targets:

| `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` | rev choices | `REV_MAX_FULL` |
|---|---|---|
| `y` ← **the `rev1x` images**, matching `zhac-main-core` | v0.0 / v0.1 / v1.0 | 199 |
| `n` (IDF default) ← **the `rev3x` images**, min v3.1, 400 MHz | v3.0 / v3.1 | 399 |

The chip config here is taken wholesale from `zhac-main-core` — the one validated on ZHAC
P4 hardware — and all eight settings resolve identically: revision family,
`SPIRAM_MODE_HEX` @ 200 MHz, 360 MHz CPU, QIO flash @ 40 MHz, 16 MB. Both ZHAC P4 boards
fall inside v0.0 – v1.99, so one build serves both:

| board | revision |
|---|---|
| Guition JC-ESP32P4-M3-DEV | v1.x *(confirmed 2026-08-14)* |
| WT0132P4-A1 bench rig | v1.3 |

> **Setting `CONFIG_ESP32P4_REV_MIN_0=y` without the gate is silently useless.** kconfgen
> knows the symbol but cannot select it, so it drops to the default `_301` **with no warning
> of any kind** — not even "unknown kconfig symbol". A revision mismatch then fails at
> *flash* time, long after a green build. `tools/check_resolved_config.sh` exists to catch
> exactly this, by asserting what came out rather than what went in.

### Zigbee radio (ESP32-C6)

The ESP32-P4 has no radio. On the Guition module the ESP32-C6 next to it is the Zigbee
radio, running Espressif's stock `ot_rcp` re-pinned to the traces that join the two
chips (`rcp/sdkconfig.defaults`). A new board ships the C6 with its factory ESP-Hosted
Wi-Fi co-processor firmware instead, so `ot_rcp` has to be installed onto it **once**
before the hub can use it.

**Fresh Guition M3-DEV — two steps:**

1. **Install the Zigbee radio (one time).** Use the **1. Install the Zigbee radio** button on the
   [browser flasher](https://zhac.org/flash/), or write
   `zhac-c6-rcp-installer-p4-rev1x-<version>-app.bin` (`-rev3x-` on v3.x silicon) at `0x20000`, next to
   the hub's bootloader, partition table and otadata (the command is in the release notes). A hub's
   devices, rules and settings stay. This is a one-off
   ESP32-P4 app: over the SDIO pins the P4 and C6 already share, it talks to the C6's
   factory ESP-Hosted slave, OTA-writes `ot_rcp` into its inactive slot, resets the C6 and
   checks it answers spinel — no JP1, no wires, no USB-serial adapter needed. Allow 5 to
   30 seconds; if you have no serial monitor open, that is enough time on real hardware
   (the OTA itself takes a few seconds, most of the rest is a retried SDIO connect). To
   confirm it worked, either watch the console (`idf.py -p PORT monitor`, or any terminal
   at 115200) for the line `C6-INSTALL: SUCCESS …`, or just go on to step 2 and check the
   hub's web UI does not report a radio-down / `radio_crashed` state.
   **This is one-way:** afterwards the C6 no longer runs ESP-Hosted, so this tool cannot
   be used again to update the radio later — see "Advanced" below. Running it again on an
   already-installed C6 is safe: it detects spinel and writes nothing.
2. **Install the hub.** The browser flasher's **2. Install the hub** button, or on a new board the normal
   `zhac-wired-p4-rev1x-<version>.bin` image (`-rev3x-` on v3.x) at `0x0`, as in
   [Build from source](#build-from-source). That image erases a hub's devices, rules and settings; the button
   keeps them.

Full detail — build commands, the exact byte offsets, and what to do if a step
fails — is in [`tools/c6-rcp-installer/README.md`](tools/c6-rcp-installer/README.md).

<details>
<summary>Advanced: flashing the C6 by wire (JP1) — for a later radio update, or if you
have an ESP-Prog</summary>

The installer above is one-way, so updating `ot_rcp` again later, or recovering a C6 that
never got ESP-Hosted in the first place, needs the C6's own debug header, **JP1** (2×13,
2.54 mm; labels below are from the **M3-DEV's own schematic**, not the sibling
JC4880P443C board referenced by earlier notes): `C6_U0RXD` pin 20, `C6_U0TXD` pin 22,
`C6_IO9` pin 24, `C6_CHIP_PU` pin 26, GND on pins 5 and 6 (pins 16/18 are ambiguous in the
schematic — use 5/6).

1. Stop the P4 so it stops resetting the C6: hold **BOOT**, tap **RESET**, release BOOT.
2. Wire a **3.3 V** USB-serial adapter — a 5 V TTL adapter will damage the C6: adapter
   **TX → JP1-20**, adapter **RX → JP1-22**, adapter **GND → JP1-6**; leave the adapter's
   3V3/5V pin unconnected.
3. Put the C6 in download mode: jumper **JP1-24 → JP1-5** (GND), then briefly touch
   **JP1-26** to GND and release.
4. `esptool --chip esp32c6 --port /dev/ttyUSB0 erase-flash`, then
   `esptool --chip esp32c6 --port /dev/ttyUSB0 write-flash 0x0 zhac-rcp-c6-<version>.bin`
   (or the **Zigbee radio** button on the browser flasher, picking the adapter's port).
   Build the image yourself with `tools/build-rcp.sh build.rcp/zhac-rcp-c6.bin` after
   sourcing ESP-IDF v6.0.
5. Remove the IO9 jumper, power-cycle the board.

This route did not produce clean serial for the maintainer even with the wiring above
(garbled output on both directions) — treat it as a fallback, not the default path. An
ESP-Prog, which drives IO9/CHIP_PU itself, is more likely to work than a plain adapter.

</details>

Without a working radio the hub still boots. The first attempt to start it fails and
resets the board; the next boot skips the radio, serves the web UI and reports
`radio_error: "radio_crashed"`, which the UI shows. Reset to try again.

### Guition wiring

- ESP32-P4, 32 MB PSRAM, 16 MB NOR flash
- 100M Ethernet via an **IP101** PHY at SMI address 1, wired to ESP-IDF's default esp32p4
  EMAC pins — MDC 31, MDIO 52, REF_CLK-in 50, **PHY reset 51** (active low, held high;
  the schematic names it `PHY_RSTN`, not a power-enable line), data 28/29/30/34/35/49
- ESP32-C6 on the same module, reached over what were its SDIO traces
  (P4 14/15/54 ↔ C6 20/21/EN) — the Zigbee radio. The spinel UART runs C6 TX 20 →
  P4 RX 14 and P4 TX 15 → C6 RX 21, **confirmed on hardware 2026-09-26** (coordinator
  formed a PAN over this link at 460800 baud).

## First boot

The step-by-step version, with pictures, is
[Your first 20 minutes](https://github.com/zhac-project/zhac-docs/blob/master/FIRST_20_MINUTES.md).

1. Connect Ethernet to a network with DHCP, then power the board.
2. Open **http://zhac.local**. If that name does not resolve, use the address your router
   assigned — the board shows up there as `zhac` — or read it from the serial console.
3. Choose the **admin password** on the first visit — until then, anyone who reaches the
   hub first could claim it.
4. Go to **Devices → + Add a device**, then hold your device's pairing button; the panel says
   when the device has joined and when the hub has read what it is.

Two ZHAC boards on one LAN collide on the name: mDNS renames the second one, and its boot
log shows the name it got.

## Access

Sign-in is on by default: every REST call needs the API token
(`X-Api-Key`), every WebSocket must send it in a first `auth` message, and the web UI trades
the admin password for that token. Five wrong attempts in a minute lock that address out for
the rest of the minute.

**First claim.** A hub with no password lets the first visitor set one, but only in the first
ten minutes after power-on. After that the web UI says so and asks for a power cycle: a hub
that was never set up cannot be claimed by whoever finds it on the network a month later.
Status reports the seconds left as `auth_setup_secs_left`.

If the storage partition cannot be initialised at boot, the hub no longer erases it by itself:
it boots locked and empty, reports `storage_error`, and Settings offers the erase. If only the
sign-in storage cannot be opened, the hub likewise locks itself instead of opening up:
sign-in stays on with a token that exists only for that boot and is printed on the serial
console; set-up is refused until storage is reset.

Lost the password? The serial console prints the token at every boot; sign in with it
(**Login → Use API token instead**), then set a new password in Settings. Settings → *Auth*
turns sign-in off for a lab bench — then anyone on the LAN can run Lua, update the firmware
and reset the Zigbee network.

**Clock.** The boards have no real-time clock, so the hub sets its time once it has an
address: from the time server the router offers with its lease, if any, else from
`pool.ntp.org`. On a network with no internet access and a router that offers none, name a
time server on it under Settings → Time; otherwise the hub takes the time from the browser
that opens its web UI, and needs that again after every power cut. Until it has the
time, a device's "last seen" shows "—" and time-based rules (`Time#Cron`, `Time#Sunset`) wait.

## Build from source

The sibling repos must sit next to this one — `zhac-components`, `embedded-zhc` and
`www-spa`. Build the web UI
first: `idf.py build` never runs `npm`, and without `../www-spa/dist` the firmware is built
without the web UI (the build warns).

```sh
( cd ../www-spa && npm ci && npm run build )
source ~/.espressif/v6.0/esp-idf/export.sh
idf.py set-target esp32p4
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

### Building for `esp32s31`

ESP-IDF **v6.1-beta1** is required — no earlier release has the `esp32s31`
target. Its own `export.sh` does not work in this install (it looks for a
virtualenv the toolchain installer never created), so source the helper
instead:

```sh
. tools/s31-env.sh          # must be SOURCED, not executed
idf.py -B build.s31 build
idf.py -B build.s31 -p /dev/ttyACM0 flash monitor
```

The helper resolves the v6.1 venv, puts ninja / cmake / the RISC-V toolchain on
PATH, skips the missing constraints file, and sets `ESP_IDF_VERSION` (the
component manager crashes on `None` without it). Use it for every S31 build:
mixing it with a manually-invoked `python3 .../idf.py` leaves the build
directory recording a different interpreter and IDF then refuses to build until
`fullclean`.

The **P4** target is unaffected and still builds under v6.0, whose `export.sh`
is fine:

```sh
. ~/.espressif/v6.0/esp-idf/export.sh
idf.py -B build build
```

### WireGuard client (test variant)

Off in the ordinary images and not tried on hardware yet. A hub built with it joins your own WireGuard server as a client,
so you can open it from outside at its address in that VPN. It connects out by itself: the router needs no open port.

```sh
idf.py -B build.wg -D SDKCONFIG=build.wg/sdkconfig \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.wireguard" build
```

(For a P4 with a v3.x chip put `sdkconfig.defaults.p4rev3x` between the two; for the S31 source `tools/s31-env.sh` first and
add `--preview -D IDF_TARGET=esp32s31`.) On the server add a client for the hub, then paste that client's file under
Settings → VPN. What to know:

- Turn sign-in on first: everyone in the VPN reaches the hub's web page.
- One server, over Ethernet, IPv4 inside the tunnel, one or two ranges in `AllowedIPs`.
- With `AllowedIPs = 0.0.0.0/0`, or any range wider than a /8, the hub answers whoever comes through the tunnel, but its
  own way to the internet stays the router.
- Through the VPN open the hub at its address there, not at its LAN address. Nothing is passed on to your LAN.
- Once the tunnel is set up, what belongs in it does not leave outside it: while the server is away those connections fail.
- If a range in `AllowedIPs` is also your LAN's, the LAN wins.
- A full backup contains the file with its keys (encrypted with the backup password); the settings backup does not.
- An update to a released image removes the client: whoever is connected through the VPN loses the hub. Remove the VPN in
  Settings first, or the keys stay on the hub until its storage is reset.

On your machine every sibling is resolved by path, so the firmware picks up whatever is
checked out next to it. CI and releases do not: `release-manifest.json` names the exact
commit of each sibling, `build.yml` and `release.yml` check them out at those commits, and a
release ships the manifest and a `sources-<tag>.txt` next to the image. When the firmware needs
a newer sibling, commit and push the sibling first, then run `tools/bump_siblings.sh` (it
refuses dirty or unpushed checkouts) and commit the manifest with the change that needs it.

## Updates

The web UI's **OTA** page lists the published releases that fit the hub (read from GitHub by
the browser, matched on chip and silicon family) and installs the chosen one; a URL field for
an image that is not a release stays under *Advanced*.
The hub downloads it over HTTPS into the idle app slot and reboots into it. The new firmware
is then on trial: the hub keeps it only once its storage answers, its web server and event
dispatcher are up, its sign-in storage opened and, if the Zigbee radio worked before the
update, the radio works again -- an unplugged Ethernet
cable is deliberately not a reason to go back. Unmet after ten minutes, or a crash before
that, and the bootloader boots the previous version; status then reports why as
`ota_rollback_reason` and the OTA page shows it. Status reports `ota_state` (`pending` during
the trial, `verified` after) and refuses a second update while the trial runs. The web UI is packed into the app image (`tools/pack_spa.py`), so it is
updated together with the firmware — there is no separate UI partition to fall out of step.

Boards flashed before OTA existed have the old single-slot layout and need one full USB
flash (the browser flasher erases first) to move to this one.

**What an update's trust rests on.** The hub downloads over HTTPS and checks the server's
certificate against the built-in root bundle, so the bytes come from GitHub and nobody on the
path can change them. `SHA256SUMS` in the release lets you check a file you downloaded by
hand. `sources-<tag>.txt` names the exact commits every file was built from, so anyone can
rebuild and compare. Images are **not signed**: the hub does not check who published the file,
only that it came intact from the URL it was given. Install from the OTA page's list or from
the project's own releases page; an image from anywhere else runs with the hub's full access.

## Multi-target layout

One tree serves two SoCs. On the **ESP32-S31** the chip's own 802.15.4 radio replaces the
C6 and Ethernet is RGMII rather than RMII. The toolchain differs too: ESP-IDF has no
`esp32s31` target before **v6.1**, so the S31 builds with v6.1 (v6.1-beta1 locally, see
[Build from source](#build-from-source)) and the P4 with v6.0; CI and releases build both.
`esp-zigbee-lib` **2.0.4** is the floor (`^2.0.4`): it is the first version with `esp32s31`
libraries, including the `native` radio flavor.

Three things differ per target; everything else is shared.

| Concern | Mechanism |
|---|---|
| Chip config | `sdkconfig.defaults.<target>`, auto-applied **after** `sdkconfig.defaults` |
| Ethernet PHY | one `board_eth_new()` impl per board, picked by `IDF_TARGET` in `main/CMakeLists.txt` |
| Zigbee radio | Kconfig — `UART_RCP` on P4, `NATIVE` on S31 |

```
sdkconfig.defaults              shared, target-neutral
sdkconfig.defaults.esp32p4      P4: revision family, 360 MHz, QIO@40, runs from PSRAM
main/eth.h                      public API — no PHY or interface in it
main/eth_common.cpp             netif, DHCP, events, status   (no #if IDF_TARGET)
main/board_eth.h                the seam: board_eth_new(&mac, &phy)
main/eth_phy_ip101_rmii.cpp     P4  / IP101 / RMII
```

> `sdkconfig.defaults` **must exist** even if it were empty — per the IDF docs, the
> per-target file is loaded *"if and only if"* the base file does. Deleting it silently
> stops every `sdkconfig.defaults.<target>` from being read.

An unrecognised target fails at CMake time with a message naming the two files to add,
rather than as a mysterious link error.

Sibling repos are **read-only inputs**, resolved via `EXTRA_COMPONENT_DIRS` and
`EMBEDDED_ZHC_PATH`: `zhac-components`, `embedded-zhc`, `www-spa`. A change needed in one of them belongs in that repo, not here.

## Deliberate omissions

These are decisions, not gaps. `tools/check_sku_invariants.sh` makes them
build-breaking rather than conventions nobody reads.

| Absent | Why |
|---|---|
| **RainMaker** | not part of this SKU |
| **Wi-Fi / `esp_wifi`** | Ethernet-only by design |
| **BLE** | structurally impossible — the P4 has no radio of its own |

## Licence

AGPL-3.0-or-later. The license text is in `LICENSE`; the copyright, the CLA and the other notes
are in `NOTICE`. Every source file carries an SPDX header.

## Status LED

Boards with an addressable RGB LED (`CONFIG_ZHAC_STATUS_LED_GPIO`; the ESP32-S31 dev board has
one on GPIO 60) show: **green blink** while the join window is open, **blue flash** on Zigbee
traffic, off otherwise.
