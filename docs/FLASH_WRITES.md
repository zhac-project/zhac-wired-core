<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# What the hub writes to flash, and how often

Flash wears out, and while a page is being erased or programmed the flash chip is busy. This page lists everything the
hub firmware writes to flash while it runs and handles Zigbee traffic, how often, and what already keeps the writes
down. The numbers come from reading the code, not from a measurement: nothing here has been measured on a running hub
yet.

## How the hub stores things

| Where | Size | What lives there |
|-------|------|------------------|
| `nvs` | 64 KB | Settings: sign-in, network options, rules, device timers, Safety panel, groups, sound, GPIO, update policy, and the other small records below. |
| `zhac_data` | 1 MB | The device list, each device's attribute cache and options, and the Home Assistant discovery lists. |
| `zb_storage` | 128 KB | The Zigbee stack's own data: network keys and frame counters, the child table, bindings, groups. |
| `scripts` | 704 KB | Lua scripts (SPIFFS). |
| `coredump` | 64 KB | The crash dump of the last crash. |
| `ota_0`, `ota_1` | 7 MB each | The two firmware slots. |

The sizes are those of the current partition table. A hub flashed with an earlier table keeps that table's sizes: 6 MB
firmware slots and a 16 KB `zb_storage`.

The three `nvs`-type partitions use ESP-IDF's NVS. Two properties of NVS matter here:

- It spreads writes over the whole partition (wear levelling), and a changed value is appended, not rewritten in
  place. A write of a few hundred bytes costs about one 32-byte entry per 32 bytes plus a header entry.
- It does not write a value that is byte-for-byte the same as the one it already holds. An unchanged rewrite costs a
  read, not a flash write.

On both boards the firmware runs from PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`), so a flash write does not switch the
code cache off. A write still keeps the flash chip busy, and anything else that needs flash waits for it.

## Writes while Zigbee traffic runs

"Per device" below means per Zigbee device in the list.

| What | What starts the write | How often under traffic | Size | Kept down by |
|------|----------------------|-------------------------|------|--------------|
| Attribute cache (`zhac_data`, `zap_shadow`) | A device report that changes a value or adds an attribute | At most once per device per 5 minutes if the set of attributes changed, once per 30 minutes if only values moved. Nothing if the bytes are the same as on flash. A device whose first report after boot comes in the first minutes is written about 5 minutes after boot. | One record per device, roughly 20 to 30 bytes per attribute (a device with 15 attributes: about 400 bytes) | A per-device wait, a write after the radio path has returned (a background task, never the radio task), a checksum of the last saved bytes, and a list of attributes that are not saved at all: link quality, last seen, the device timers' read-back times, long texts. |
| Attribute cache, forced write | A report from a contact or hazard sensor that the Safety panel uses (motion sensors are not forced: the panel keeps no motion value across a restart) | Within a second of each state change of such a sensor (a door contact that opens and closes 50 times a day is 100 writes: opening and closing each write) | Same record | Not batched, on purpose (see below). |
| Device record (`zhac_data`) | An interview that found the device's identity, a rename, a finished repair of a device's bindings or alarm-zone enrolment: written within 5 seconds. A device announcing or rejoining, a configure result, a battery percentage that changed, a device leaving: written within 5 minutes. | At most once per device per 5 seconds for an interview, a rename or a repair; at most once per device per 5 minutes for an announce, rejoin, configure result, battery change or leave, however often it is marked. When the 64-slot table of waiting marks is full, a mark is written at once instead of waiting. | 522 bytes | A write-back table in RAM that merges marks for the same device, with two ages (5 seconds, 5 minutes); an unchanged record costs no flash write. |
| Last-seen list (`zhac_data`, `lseen`) | A timer | Every 10 minutes, only if some device was heard since the last write | 12 bytes per device (1.2 KB for 100 devices) | One record for all devices; a checksum skips an unchanged list. |
| Meter multiplier and divisor (`zhac_data`) | A meter answers with a different pair | Rare: once when a device is first read, again only if the pair changes | Up to 768 bytes per device | Written by a background task, once per change. |
| Per-device options and filters | A person changes an option or the web UI re-sends one | On a person's action only | A few hundred bytes | A checksum: re-sending an unchanged option writes nothing. |
| Zigbee stack: outgoing network frame counter (`zb_storage`) | Every 1024th secured frame the hub sends | About once per 1024 frames: at 1 frame per second that is once in 17 minutes | A few bytes | The stack saves the counter 1024 ahead of the current value, so after a power cut it restarts above anything it had sent. |
| Zigbee stack: link-key frame counters (`zb_storage`) | Every 1024th frame under a device's link key | Same, per key | A few bytes | Same. |
| Zigbee stack: children, keys, bindings, groups, network settings (`zb_storage`) | A device joins, rejoins, leaves or is authorised; a binding or group changes; a network key switch, channel change or PAN conflict | Per event, not per frame | Tens of bytes each | The stack writes only on these events. Read from the Zigbee library's object code (it ships without source); not verified on a running hub. |
| Device timers (`nvs`) | A timer is set, cancelled or fires | Within about a second of the change | One record for all timers (up to a few hundred bytes) | One record for all timers, and a pass that merges changes made within the same second. |
| Safety panel (`nvs`) | A change in the panel's settings, or a profile arming, disarming or going off | On a person's action, and when a profile changes state | Up to 256 bytes for the states | The panel writes states only when they differ from what flash holds. |
| Rules (`nvs`) | A person creates, edits, enables or deletes a rule | On a person's action only | Up to the rule's text | A write-back table that merges edits within 5 seconds. |
| GPIO pin levels (`nvs`) | An output pin set to restore its last level changes | 3 seconds after the last change in a burst | A few bytes per pin | The write waits until changes stop for 3 seconds. |
| Home Assistant discovery lists (`zhac_data`) | A device's discovery set is published or retracted | When a device joins, is configured differently or is removed | A few hundred bytes per device | Skipped when the partition is nearly full; an identical list costs no flash write. |
| Everything a person sets: sign-in, groups, sound, Wi-Fi, MQTT, NTP and Telegram options, update policy, time zone | A person saves a setting | On a person's action only | Under 1 KB each | Nothing needed. |
| WireGuard client's clock (`nvs`, `ml_wg`), only in a build with `ZHAC_WIREGUARD` and a client file set | The library, so that a restarted hub is not taken for a replay | Every 10 minutes | 8 bytes | Nothing needed: about 140 small entries a day over a 64 KB partition. |
| Lua scripts (`scripts`) | A person saves or deletes a script | On a person's action only | The script, written to a temporary file first, plus a backup copy | Nothing needed. |
| Firmware update (`ota_0`, `ota_1`, a few `nvs` flags) | An update runs | Once per update | The firmware image | Nothing needed. |
| Crash dump (`coredump`) | The hub crashes | Once per crash | Up to 64 KB | Nothing needed. |

Nothing else reaches flash while the hub runs, except the one-time radio (PHY) calibration data that ESP-IDF writes at
the first boot. The log, the metrics, device availability and the event history live in RAM only.

## What this adds up to

For a hub with 100 devices, all of them reporting values that change, the writes above add up to roughly 2 to 3 MB a
day: the attribute cache about 2 MB, the last-seen list about 0.2 MB, the stack's counters and the other lists a few
hundred KB. NVS keeps the 1 MB device partition spread over 256 sectors, so every sector would be erased a handful of
times a day. Flash of this kind is rated for tens of thousands of erase cycles per sector, so wear is not the limit.
These are estimates.

## What is left alone, and why

- **The stack's counters and keys.** A frame counter that went backwards after a power cut makes every device drop the
  hub's frames until the network is re-joined. The stack already batches them (one write per 1024 frames, saved ahead of
  the real value), and the network key and join data are written once per event. The firmware does not touch them.
- **Safety panel sensors.** A door that opened, or a hazard that was reported, must survive a power cut: a hub that
  forgot it would come back up quiet. These forced writes follow each state change of such a sensor.
- **A person's changes.** A setting or rule a person just saved is written within seconds, because losing it would be
  worse than a flash write.
- **The interview result, a rename and a finished repair.** Written within 5 seconds for the same reason.

## Where the writes could be smoothed later

- Every device the hub heard from in its first five minutes, and whose saved bytes differ from what flash holds, is
  written at the same moment, five minutes after boot, and those devices come due again together every 30 minutes. For
  100 such devices that is a short burst of 100 small writes.
  Spreading the first write over the five minutes would flatten it. It is not worth doing without a measurement.
- The last-seen list could be written every 30 minutes instead of 10 if flash space ever matters. That also widens the
  window of "last seen" that a power cut can lose, from 10 minutes to 30.
