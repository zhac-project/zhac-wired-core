<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# Changelog

All notable changes to `zhac-wired-core` are recorded here. Format follows the convention
used across the other ZHAC repos: an `## [Unreleased]` section accumulates work, and its
contents become the release-tag annotation at `just release`.

## [Unreleased]

## [v2027010201] - 2027-01-02

The device release: the hub knows over 80 more devices, and its device library follows Zigbee2MQTT 2.15.0 and the converters
v26.150.0 that came after it. Both boards. Sibling changes: embedded-zhc, zhac-components and www-spa CHANGELOG.md.

### Summary

- **Some devices call their fields differently now**, above all switches with several channels: one `state` became
  `state_left`, `state_right` and so on. A rule, a script or a dashboard that uses an old name stops working without a word.
  Look your devices up under "Renamed fields" below, correct the names and press **Re-interview** on the device's page once.
- **Over 80 new devices**, and 23 models that the hub recognised without their main function (leak, smoke, motion, air
  quality, buttons, arrival sensors) have it now.
- **Garage doors can be moved.** Openers with a Tuya TS0603 or a LoraTap GDC311ZBQ1 controller were read-only on purpose; now
  whoever can switch a lamp on the hub, a rule, MQTT and Home Assistant included, can open them too.
- **A hub installed before 2026-12-10 cannot take this version over the network:** the image does not fit its 6 MB firmware
  slots. Reinstall it once from the [browser flasher](https://zhac.org/flash/) with **Erase the whole flash first** unticked: the
  Zigbee network, devices, rules and settings stay.
- Tried on hardware: the firmware ran for hours on an ESP32-P4 with chip v3.2 and a network of 32 devices. None of the new
  devices was tried, and the S31 has not run this version yet.

### Renamed fields

Old name → new name. Model names are as the device's page shows them.

- **One key per channel.** The plain `state` is gone; every channel has its own key:
  - `_top` / `_bottom`: Dawon PM-S240-ZB, PM-S240R-ZB, PM-S250-ZB, Hej GLSK3ZB-1712, ShinaSystem SBM300Z2, SQM300Z2;
  - `_top_left`, `_center_left`, `_bottom_left` and the same on the right: the larger Hej and ShinaSystem models, Nue HGZB-44;
  - `_left` / `_right` (and `_middle` or `_center`): Simon S2100-1002 / -1003, 70E839TY, 70E840TY, 70E851TY, 70E852TY, Mercator
    SPP02G, SPP02GIP, SPP04G, SPPUSB02, Schneider MEG5116 / MEG5126, Aurora AU-A1ZBDSS (`power_left` / `_right` too), Orvibo
    T41W2Z (was `_l1` / `_l2`), Nue NUE-AUWZO2 (was `_top` / `_bottom`), Aqara ZNQBKG31LM, ZNQBKG26LM, WS-K08E;
  - `_switch`: Simon S2100-1001, 70E838TY, 70E850TY; `_holes` / `_usb`: Feibit TSKT106W-M1;
  - `_l1` / `_l2`: Heiman HS1RM-EF, Moes ZP-LZ-FR2U (its `power_on_behavior` is `power_outage_memory`);
  - `_p1` to `_p4`: ShinaSystem WCM-300Z, also `energy`, `power` and `button_lock_mode`;
  - `_button_light`, `_button_fan_high` / `_med` / `_low`: Nue NUE-ZBFLB; `_main_switch` / `_short_override`: Namron 1402790;
  - `_relay`: Busch-Jaeger 6735, 6736, 6737 (`brightness` too; `action_row_2` is `action` `on_row_2` and so on);
  - `_front` / `_back` on every light key: Philips Twilight 929003711201;
  - no plain `state` any more, it never followed a channel: Moes SFL02-Z-1 / -3 / -4, Nova Digital TPZ-1 / -3 / -4. Their scene keys
    publish `action` `scene_1` … `scene_4` instead of a number.
- **Models told apart by their endpoints**, whose plain keys are gone: Shelly 2PM Gen4 in switch mode (`_l1` / `_l2`), EcoDim
  Eco-Dim.05 (`_left` / `_right`), ShenzhenHoma HOMA1001, OSRAM 4062172044776, Profalux MAI-ZTM20C, AwoX lamps and remote with the
  factory id.
- **Thermostats:**
  - `current_heating_setpoint` → `occupied_heating_setpoint`: Namron 4512758, 4512759 and Edge, Schneider EER50000, EER51000,
    S520619, WDE011680, Centralite 3156105, Stelpro, Stello, Plugwise 158-01, Pushok POK020, Elko 4523430;
  - `current_cooling_setpoint` → `occupied_cooling_setpoint`: Owon AC201, AC221, PCT504, Airzone;
  - ENGO EONE (models EONE-230 and EONE-BAT): `brightness` → `backlight`, `holiday_temp_set` → `holiday_temperature`,
    `holiday_days_set` → `holiday_days`, `warm_floor` → `comfort_warm_floor` (`LEVEL1..5` → `7_min..23_min`), `system_mode` off →
    `state` off, `external_on_off` → `occupancy`, `sensor_choose` `internal` → `disabled`, `floor_temp` → `floor`,
    `temp_resolution` `one` / `five` → `0.1` / `0.5`, `sensor_error` `Normal` → `normal`;
  - words instead of numbers: `keypad_lockout` of Stelpro and Stello, `system_mode` of Plugwise 158-01, POK020 and Intuis. Intuis
    lists its keys with `_1`;
  - Multiterm ZC0101: `state`, `state_9`, `state_10` → `silent_mode`, `heating_cooling`, `electric_valve`;
  - Moes ZWT100: `faultalarm`, `max_temperature_limit`, `factory_reset`, `sensor`, `deadzone_temperature` and `backlight_mode` have
    Zigbee2MQTT's names. `system_mode` of thermostat_4 (`pcdmj88b`) is read-only.
- **Sensors and alarms:**
  - IMOU ZD1-EN: `alarm` → `contact`, and true means closed, the opposite of before;
  - NoDieby ND-01: `occupancy` → `alarm`, `state` → `state_armed`, `volume` → `siren_volume`;
  - eWeLink sirens NAS-AB03B3 and NAS-AB06B3: `state` → `alarm`; Bitron AV2010/33: `vibration` → `occupancy`;
  - Lincukoo V04-Z10T and CZF02: `disarm` → `dismiss_alarm`, `silence_mode` → `silent_mode`, `click_sustain_time` →
    `button_hold_duration`, `arm_down_percent` → `arm_end_position`, `arm_up_percent` → `arm_start_position`; CZF02
    `auto_adjustment` takes the word `START`;
  - Heiman S1-E, S1-TL-AI, SC6, HM-636THV-AC-M, Develco SMSZB-120, HESZB-120: `tamper` is gone, `test` is new;
  - AirQMon: `temperature` → `temperature_l3`; Slacky water meter: `energy` → `volume_1` / `volume_2`.
- **Buttons and switches:** Orvibo SE20_O `state` → `action`; Yokis E2BP-UP / E2BPA-UP name the input (`on` → `on_1` / `on_2`); Iris
  3450-L `action_1` with `on` / `off` → `action` `on_1` … `off_4`; QA keypads report `scene_1`, not a number; Immax 07505L `action` is
  words; Schneider MEG5116 / MEG5151 `state_switch` → `state`; Candeo C-ZB-RD1P-DPM `state_l1`, `brightness_l1` → `state`,
  `brightness`; ZigUSB `link_to_outpu_l1` → `link_to_output_l1`, its `state_l1` was upside down; 11830304 `backlight_mode` is
  low / medium / high; Wirenboard v.4 `state_indicator` → `activity_led_indicator`, `is_connected` → `uart_connection`.
- **Covers and valves:** TS0601_cover_11 `work_state` → `motor_state`, `border` → `cover_limit`; `_TZE200_fzo2pocs` (ZM25TQ) no longer
  inverts its position; Profalux MAI-ZTM20C says open / close / stop; the ShinaSystem GCM-300Z gas valve can only be closed.
- **Fields that are gone, because the device never filled them:** a `state` or an on / off `action` of 75 thermostats, sensors, remotes
  and repeaters; Schneider S520619 `alarm`, `tamper`, `battery_low`, `energy`, `power`; WDE011680 `energy`, `power`; Bosch door
  contacts II `tamper`, `voltage`; Heiman HS2FD-EF1-3.0 and Philips COM001 `battery`, `voltage`; Namron 4512758 and 1402790
  `voltage`; Aurora AU-A1ZBDSS `voltage`, `current`; Moes ZM6LT1 / ZM7LT1 `active_energy`, `online_state`, `alarm_set_2`, `countdown_1`,
  `device_restart`; Lincukoo V06-Z10T `disarm`, `silence_mode`, `battery`; W10-Z10T `battery`, `alarm_ringtone`; W04-Z10T
  `battery_state`; Heiman S1-M `humidity`, `humidity_offset`, `shielding_sensor_detection`; Aqara LB-L18D `effect`, `hue`,
  `saturation`; `water_warning` of ZS-304Z, `auto` of Schneider CCTFR6700, `overload_protection` of Third Reality 3RSP02064Z, `tamper` of
  `_TZ3000_8yhypbo7`; fault, stroke limits and working mode of `_TZE28C1000000_alh14edn` and `_TZE28C1000000_hpyu4boh`.
- **Model names:** TS011F_2_gang_power (`_TZ3000_bep7ccew`) → WWS013-20UT, ZNQBKG16LM → ZNQBKG26LM, ZNWXKG01LM → ZNQBKG31LM, WS-K08D →
  WS-K08E, AirWick_nRF52840 → AERVOLA_nRF52840, WZ5_dim_2 → WZS5, Paulmann 50394 → Paulmann_CCT_Light_2200-6500K, Somfy "Sonesse2
  ULTRA 30 WF" → 1245934, TRV001 / TRV003 → Hive UK7004240.

### Devices

- **New, as in Zigbee2MQTT 2.15.0 and the converters v26.150.0:** among them the ETOP HT-22 wall thermostat with a schedule per
  day, the BSEED and MELERY UK double sockets with power monitoring, SONOFF, Aqara, Philips Hue, Legrand, Schneider, Shelly, Third
  Reality, Loocam, Excellux and Terncy models, and the ZBee154 e-paper panels. The
  [device list](https://github.com/zhac-project/zhac-docs/tree/master/supported-devices) names them by brand.
- **23 models have their main function now:** ZG-222Z, Aqara JTBZ01AQ, Bosch Twinguard 8750001213, IKEA E1525 / E1745 and E2112,
  Heiman HS8OS, HS8MIS and HS8MLS radar sensors, HS2AQ-EM, HS2AQ-EF-3.0, HS1EB, HS2SS, HS2WDSC-E and HS2WDSR-E, Philips Hue
  9290035639, ZG-102Z, `_TZE200_auin8mzr`, Slacky-DIY AirQ_Monitor_S01, Bosch BHI-US, Sber SBDV-00032, Iris 3450-L, SmartThings
  STS-PRS-251 and STSS-PRES-001. Re-interview such a device once.
- **Smoke detectors show their state without waiting for an alarm**, as soon as the detector reports or answers its status.
- **Arrival sensors go back to "away"** 100 seconds after their last message.
- **Settings that could not be used work:** 120 settings of 72 models list the words they take instead of a text field.
- **A newer command wins.** Some settings go out in two messages with a pause between them, such as a thermostat that is switched on
  and then gets its mode. A second command given within that pause was overtaken by the waiting message of the first one.
- **Door locks:** the tag and integration codes of Yale YMZB-100 and Easyiot ZB-ZL01 are neither logged nor kept.

### Rules

- **`ON Mqtt#<topic>="x"` is refused when it is saved**, with the reason. The comparison became part of the topic and the rule never
  ran. The trigger takes the topic only; the message is `%value%`. Rules already stored stay listed as they are.

### Added

- **WireGuard client, a build option that is off in the released images** (`ZHAC_WIREGUARD`, see "WireGuard client" in
  README.md). The hub joins your own WireGuard server as a client and can then be opened from outside at its address in that
  VPN; the router needs no open port. Settings > VPN takes the server's client file (`GET`, `PUT`, `DELETE /api/vpn`, API
  1.5). The file's keys are stored on the hub, never shown again and never logged. Not tested on hardware yet.
- **The hub runs on Linux**, as a third "board" beside the ESP32-P4 and the ESP32-S31: the same code, page, rules and API, with a
  USB Zigbee stick as its radio (TI chips with Z-Stack 3: CC2652P, CC2652R, CC1352P, CC2538). As a Docker image or a Debian
  package, for PCs and 64-bit ARM boards; about 20 MB of memory. Not there yet on Linux: updates from the page, GPIO, sound and
  LED, updates of device firmware, install codes, another channel or key for a running network, taking over a network from
  Zigbee2MQTT or ZHA. Tried with a CC2538 on a PC and one button; no ARM board was tried. This
  release has no ready files for it: build it as [linux/README.md](linux/README.md) says.
- **Neighbour hubs: a hub whose page is on another port than 80.** The hubs find it by themselves (the mDNS record and the
  hub's own greeting say the port), and an address may be typed in as `192.168.1.20:8080`. `GET /api/hubs` shows the port
  behind the address when it is not 80. A board stays on port 80. Such a hub and a hub with an older version cannot exchange
  events, in neither direction; update both. Hubs with an older version keep working with all the others. A hub that has such a
  neighbour and goes back to an older version has to join the group again.

### Fixed

- **A newly paired device could keep a generic description until its page was opened or the hub restarted.** It happened when
  the device's model arrived while one of its messages was being read: the presses of a button, for example, reached no rule
  and no MQTT topic. In the same case a plug's meter was not polled until a restart.
- **A full backup that waits for the restart and cannot be read no longer restarts the hub for ever.** The hub says so in the log,
  drops the copy and goes on with what it had.
- **The download of a full backup ends after two and a half minutes** when the connection is too slow for it. It used to hold the web
  server until the hub restarted itself.
- **Some metering plugs were never asked for their values.** Power, current and energy of TS011F plugs that do not report them by
  themselves, such as the Nous A1Z, are now read every minute. The hub knew these plugs by their firmware version when it showed
  them, but not when it chose which plugs to ask.
- **Diagnostics said that a frame it could not decode was last seen about 57 years ago.** Its age was the calendar's time minus
  the time since the hub's start; it is right now.

## [v2026123101] - 2026-12-31

Wall panels connect straight to the hub, rules get conditions and home modes, and several hubs can work together. Both boards.
Sibling changes: embedded-zhc, zhac-components, www-spa and zhac-docs CHANGELOG.md.

### Summary

- **A hub installed before 2026-12-10 cannot take this version over the network:** the image has outgrown its 6 MB firmware slots
  (P4 6.39 MB, S31 6.33 MB). Reinstall it once from the [browser flasher](https://zhac.org/flash/) with **Erase the whole flash
  first** unticked: the Zigbee network, devices, rules and settings stay. The OTA page says so before it changes anything.
- **HomeTiles wall panels** work with the hub alone: no broker, no server, no internet.
- **Rules** ask before they act (`IF`), wait (`FOR`), start at sunrise and sunset, call web servers and reach other hubs.
- **Replace the API token and the network key** that an older version made: they are weaker than they should be (Security, below).
- Tried on an ESP32-P4 with chip v3.2: the panels. Not tried on hardware: what is marked so below, and the S31 with this version.

### Added

- **Wall panels.** Up to four HomeTiles panels connect straight to the hub over your own network, without a broker, a server or
  internet, and with the firmware they have: **Settings > Wall panels**. Each panel has its own token and shows and switches only
  the devices you choose for it; it cannot open a lock or change the alarm. Off until you switch it on; then the hub listens on port 8090.
  API 1.4: `GET` and `POST /api/panels`. Tried with one panel on an ESP32-P4; not with several at once, and not on the S31.
- **Rules can ask before they act, and wait.** `IF` reads up to four conditions when the trigger fires: a value of any device, a
  time range (`22:00..06:00`, `Sunset..Sunrise`), weekdays. `FOR 10m` runs the rule only after its comparison has held for that
  long: `ON door#contact=0 FOR 10m IF Home#mode="away" DO sound.play siren ENDON`. Going back to an older firmware leaves such
  rules out instead of running them without their condition. A rule you already have stops working only if its trigger names a
  device with ` IF ` in the name, or with ` FOR ` before a number (`Lamp FOR 2`): give the device's address there.
- **Home modes.** In **Settings > Home modes** you name what the whole home can be set to: a choice such as `home`, `away`,
  `night`, an on/off, or a number. The modes are attributes of a device named `Home`, so rules, scripts, MQTT and Home Assistant
  read and set them like any other, and they keep their values over a restart and a power cut. Without a mode there is no such
  device. API 1.4: `GET` and `PUT /api/modes`. Not tested on hardware yet.
- **24 hour charts.** The hub keeps every number the devices report, per ten minutes the lowest, the highest and the last, and
  the device page draws them. In memory only, at most 512 values (0.9 MB of PSRAM); after a restart it begins anew. WebSocket
  command `device.history`. Not tested on hardware yet.
- **A fixed IP address.** **Settings > Ethernet** sets the hub's address, netmask, gateway and DNS server, or goes back to DHCP. A new
  address is on trial for five minutes and is stored only when you have signed in on it and its gateway answers; otherwise the hub goes
  back by itself. If the gateway does not answer after a restart or a replug, because the router is a new one for example, the
  hub takes an address from the router after about five minutes; without a gateway it cannot notice that. API 1.4: `GET` and `PUT /api/net/address`. Hubs on DHCP work as before. Not tested on hardware yet.
- **Rules and scripts can call a web server.** Rules have `http.get` and `http.post`, scripts `zhac.http_get` and `zhac.http_post`, which
  wait for the answer. They reach only the hosts you list in **Settings > Misc**; the list is empty until you fill it. API: `http_allow` in
  `POST /api/settings` and `settings.set`, and in the status for signed-in callers on the local network only.
- **Rules at sunrise and sunset.** Give the hub its location in **Settings > Time** (latitude and longitude, two decimals are
  kept), and rules can start with `Time#Sunrise` or `Time#Sunset`, with minutes before or after: `Time#Sunset-30`. The hub works
  the times out itself, without internet. API: `location` in `POST /api/settings` and `settings.set`; `location`, `sunrise` and
  `sunset` in the status, for signed-in callers on the local network only. Scripts: `zhac.sun()`.
- **Events between hubs.** Several ZHAC hubs in one network can work together, without a server or internet: the rule action
  `hub.event house_b gate_open` fires `ON Event#house_a/gate_open` on the hub `house_b`, `hub.event * fire` goes to every hub of
  the group, and `ON Event#*/fire` takes an event from any of them. The hubs form a group in **Settings > Neighbour hubs** with
  one shared code, and find each other through mDNS or by an address typed in. Every message is signed with the group's key and
  confirmed; an event that nobody confirmed is tried again for 10 seconds, then named in the log. The key allows events only.
  Off until a group is made.
- **API 1.4:** `GET` and `POST /api/hubs` (the group and its hubs), and `POST /api/hub-link`, which the hubs use among themselves and
  which needs no API key: a hub in no group refuses everything there.
- **How loud the Zigbee channels are** (Settings > Zigbee network > Measure noise; `zigbee.channel_scan` on the WebSocket). The
  hub listens to one channel after the other for 46 ms, ten times (25 s in all, in which messages from devices may come late or be lost), and says whether 11, 15, 20 or 25
  is clearly quieter than the channel in use. Not tested on hardware yet.
- **A new Zigbee network key, or another channel, without pairing the devices again** (Settings > Zigbee network;
  `zigbee.settings.set`). The hub sends the new key to the devices, then everybody switches, about 40 seconds; a channel
  takes about 10. A power cut on the way is finished at the next start. Devices on mains power must be on. Battery devices
  follow when they wake up; one that does not has to be paired again and keeps its name and rules. Make a new full backup
  afterwards. A network import and export carry the count of channel changes (`nwk_update_id`), without which the devices
  would ignore the next one. Not tested on hardware yet.

### Security

- **Keys and tokens are made from real random numbers again.** The chip's noise source was off while the firmware ran, so
  the API token, the salt of the password and the Zigbee network key of a new network were weaker than they should be, above
  all on the ESP32-S31. The source is now on from the start. **What an older version made stays as it is until you replace
  it:** change the admin password (Settings), which also makes a new API token; programs that use the token, such as Home
  Assistant, then need the new one. Settings says so while the token is an old one, and the Zigbee network card while the network key is
  (give the network a new key there). On an ESP32-P4 chip before v3 an `adc` pin takes that source away: the hub then
  refuses a new network key and marks a new token until the pin is removed and the hub restarted. Not tested on hardware yet.

### Fixed

- **ESP32-S31, local builds:** the Ethernet MAC address is now the one the releases use. IDF v6.1-beta1 and v6.1 derive it
  differently, so a board that went from a local build to a release got a new IP address. Releases keep their address.
- **A new smoke, door, motion or leak sensor shows its state right after pairing.** The hub now has the device's model before
  it enrols the sensor, so a status sent at that moment is no longer lost, and it asks the sensor for its status once
  afterwards (also when a sensor is enrolled again after a reset). Before, a Tuya TS0205 smoke detector showed only its
  battery until the first alarm or test. Some sensors answer only with a change, as in Zigbee2MQTT. Not tested on hardware
  yet.

## [v2026122801] - 2026-12-28

The ESP32-P4 firmware runs from PSRAM, the hub's page speaks Ukrainian, and rules get more room. Both boards.
Sibling changes: embedded-zhc, zhac-components, www-spa and zhac-docs CHANGELOG.md.

### Summary

- **ESP32-P4:** almost twice as much internal memory is free, and the hub no longer stops for a moment at every write to
  flash. Tried on chip v3.2 only: on a board with a v1.x chip the update is built and checked, but not run yet.
- **Page** (www-spa): **English or Ukrainian**, in Settings > Appearance.
- **Rules** move to the large storage area once the update has run for a day. **An older version installed by hand after
  that shows no rules** until you update again. Make a backup first.
- **Aqara and Xiaomi** (embedded-zhc): 14 sensors list their temperature, humidity, pressure, contact or light, so Home
  Assistant gets an entity for them. **Breaking:** `illuminance` of the GZCGQ01LM is in lux.

### Changed

- **Rules no longer share the small settings area.** They move from `nvs` (64 KB) to `zhac_data` (1 MB), where the device
  list lives, so a home with many rules keeps room for device options and other settings. It happens by itself when the
  new version has run for a day, or at the first start of a hub that has no other version to go back to. **An older
  version installed by hand after that shows no rules**; they are still there and come back with the next update,
  joined by the ones made on the older version within a day.
- **REST and WebSocket save rules and scripts through the same code.** `PUT /api/rules/<id>` takes `base` (the fingerprint
  of the text you opened) and answers `409` when the rule changed since; a refused save is always
  `{"ok": false, "err": "…"}`, also for a missing `dsl` or an `enabled` that is no boolean, which were plain text. API
  version 1.3.
- **ESP32-P4: the firmware runs from PSRAM, as on the S31.** The hub no longer stops for 9–15 ms at every flash write,
  and a hub with 30 devices has about 315 KB of internal memory free instead of 160 KB. It takes about 6 MB of the
  32 MB PSRAM, and the start is up to 0.4 s longer.

### Fixed

- A long rule sent over REST was answered `400 no body` when its request was over 639 bytes. Requests up to 4 KB are read
  now, and a longer one gets `413`.
- A 17th script saved over REST is refused with the reason, not `write failed`.

## [v2026122501] - 2026-12-25

More fixes from the audit of the hub, its page and the device definitions. Both boards.
Sibling changes: embedded-zhc, zhac-components, www-spa and zhac-docs CHANGELOG.md.

### Summary

- **Look through your rules before the update.** A stored rule with extra spaces or a line break in its trigger was saved
  and never ran; it starts to run now.
- **Rules** (zhac-components): all rules on one event or one time run (only the first 16 did), a schedule is not lost while
  another rule's action takes seconds, and a rule that could never run is refused with the reason.
- **Home Assistant and MQTT** (zhac-components): every value arrives after a reconnect, commands no longer wait until all
  devices are announced, a removed device goes away also after an outage, and the devices show as unavailable once MQTT is
  switched off on the hub.
- **Devices** (embedded-zhc): Moes ZTS-EU switches can set `power_on_behavior` and `indicate_light` (Re-interview once),
  SH4-ZB shows its battery, the target temperature of six Tuya thermostats and valves can be set, sixteen Tuya products
  show their name. **Breaking:** actions of the Moes remotes ZT-B-EU2 and EU3 may arrive as `1_single` … `3_hold`, and
  `running_state` of Zen Zen-01-W is a word.
- **Page** (www-spa): a saved device option stays as saved, Log's Clear stays cleared, group members show by name, and a
  script that does not compile is not saved.

### Added

- **`GET /metrics`: the hub's internal counters as Prometheus text**, while Metrics is on in Settings → Misc (off by
  default). It needs the API token like the other routes. A build with `CONFIG_METRICS_ENABLED=n` leaves it out. API
  version 1.2.

### Fixed

- **A light no longer stays on because the hub restarted.** Motion that was on at the restart now ends after the sensor's
  own interval, and rules that wait for it run (zhac-components). The page's motion light recipe uses the light's own off
  timer, which survives a restart (www-spa).
- **Arming names a silent sensor.** The notice says "Armed (Away), but Front door is offline"; until now a door sensor with
  a dead battery was guarded in name only. One silent since before the hub's restart is named too. A sensor removed while
  its door was open no longer refuses every arm.
- **Rules that could never run are refused when they are saved**, with the reason (zhac-components). Rules that are
  already stored stay as they are.
- **Extra spaces in a rule's trigger no longer keep it from running** (zhac-components): `ON motion#occupancy   DO …` and
  `ON door#contact = 1 DO …` were saved and never ran. **Such a rule that is already stored starts to run after the
  update**: look through your rules first.
- **`device.bind` refuses a target other than the hub.** It used to answer OK and bind the device to the hub.
- **Switching a rule on or off over the API needs `true` or `false`.** `1` or `"true"` used to switch the rule off and
  answer OK; now they are refused. A missing `enabled` still means off.
- **A battery device that slept through its pairing is recognised later.** The hub asks for its model again when it next
  sends something (at most once every 10 minutes); until now it stayed an unknown device until it was paired again.
- **The Groups page shows every group of a large home.** It came up empty from about 220 memberships on.
- **A group change that flash refused says so** ("not saved: the hub's storage is full or did not answer"; REST answers
  500), not "no such group". Two people who edit one group at the same time no longer undo each other's change.
- **"Refresh from device" on a group no longer stops the radio** for up to 4 seconds when the radio's buffers are full.

### Removed

- The leftovers of the two-chip hub (`hap_master`, `hap_slave`, `mono_bridge`, the local copy of `zigbee_mgr`), the build
  option for a hub without a radio (`ZHAC_ESP_ZIGBEE`) and helper functions nobody called. The API is unchanged.
- **`tools/zhac_backup.py decrypt` no longer prints a command that writes a full backup over USB.** Lamps and plugs
  ignored every command of a hub restored that way, because their message counter was ahead of it. Flash the firmware,
  then restore the file on the hub's page: Settings > Backup.

## [v2026122301] - 2026-12-23

Fixes from an audit of the hub, its page and the device definitions. Both boards.
Sibling changes: embedded-zhc, zhac-components, www-spa and zhac-docs CHANGELOG.md.

### Summary

- **Sensors that stayed silent now report** (embedded-zhc): 37 models of door, leak, smoke and motion sensors, sirens and
  doorbell buttons, among them IKEA PARASOLL and BADRING. **Breaking:** most of them called the value `alarm`; it is now `contact`, `water_leak`,
  `smoke` or `occupancy`, as in Zigbee2MQTT. Rules, scripts and automations that used `alarm` need the new name.
- **Device settings take `true` / `false` and `1` / `0` alike** (embedded-zhc); `1` / `0` did nothing on 186 settings of
  71 models. **Breaking on a few devices:** on 52 settings `1` / `0` did something else than the page's switch, and
  `system_mode` of several thermostats is now a word (`heat`), not a number. The models are in embedded-zhc's
  CHANGELOG.md.
- **Fourteen Tuya and Moes devices get their real controls** (embedded-zhc). **Breaking:** raw `dp_<number>` values have
  names now. Re-interview such a device once after the update.
- **Moes BHT-002:** the weekly schedule is a table on the device page (www-spa).
- **Rules:** "Rule saved" means it is in flash; a rule timer over 71 minutes no longer fires early.
- **Sleeping devices and Re-interview:** a setting sent to a sleeping valve is no longer lost to its old value, and a
  Re-interview of a device that is off no longer breaks it.
- **Report throttle** holds the last value of each key instead of dropping it.
- **Installing the Zigbee radio again (ESP32-P4) no longer wipes the hub.**

### Added

- **Push `attr.removed` `{ieee, key}`: the hub dropped a stored value.** Re-interview, a deleted safety profile and a
  renamed or removed Hub I/O pin take a value away, but a client learnt it only by asking for the device again. API
  version 1.1.
- **Push `device.renamed`: a new device name reaches the other open pages and the remote link at once.** Until now they
  kept the old name until they read the whole list again. It carries the device's `device.list` row. API version 1.1.

### Fixed

- **The device page shows the saved Report throttle.** `device.get` left `throttle_ms` out, so the box was empty after a
  reload although the hub had stored the value and used it. The throttle itself no longer drops values (zhac-components).
- **Re-interview of a device that is asleep or switched off no longer breaks it.** The hub put "endpoint 1, no clusters"
  over the endpoints it knew when the device did not answer, and saved that: a Hue bulb (endpoint 11) that was off at the
  wall got every later command on an endpoint it does not have, until a Re-interview with the bulb on. What the device
  does not answer now stays as it was. Not tested on hardware yet.
- **After a restart during an alarm the valve closes and the siren stops, also when the device is not back yet.** A minute
  after the restart the hub sent each output its stop (a water valve its "close") once and looked no further, so one that
  was still out of reach stayed open or on. It now waits for the device to show it and sends again after 15 s, 60 s and
  5 minutes, as for every other alarm command; so do the stops for outputs that a settings save took out of a profile.
  It does not do so, or stops doing so, when somebody switches the output the other way from the hub (a page, a rule,
  MQTT, a group), so a valve you open again stays open. One opened at its own button within those minutes can still be
  closed again. Another restart ends the repeats, but one within the first minute starts it all over: a valve opened
  before it is closed again.
- **A device that comes back keeps its name for remote clients, and an offline one stays offline.** The push
  `device.added`, sent every time a known device announces itself (each mains lamp after a power cut), carried an empty
  name, which took the place of the real one. It now carries the device's `device.list` row. And the list a remote client
  reads left out `offline`, `local` and `weak`, so after a reconnect a dead plug looked online; its rows are now the same
  as the hub page's.
- **A password change that fails halfway no longer locks you out.** The password was stored as two records; when the
  settings store was full or the power went between them, the hub took neither the old nor the new password after the
  next restart. Now one of the two always works. A password set before stays, and the hub still has its password if it
  goes back to older firmware; what a power cut kept from being written for that, the next start writes.
- **Settings that could not be saved are no longer answered "OK".** The timezone, the metrics switches and the set-up
  access point switch applied until the next restart and then silently went back when the settings store was full. The
  page now gets an error, as for the other settings.
- **"Rule saved" means it is saved.** Creating, changing, deleting or switching a rule answered OK before the rule was in
  flash, so with the settings store full the change was gone after a restart. The hub now waits for the write, 2 seconds
  at most, and otherwise answers with the reason: a new rule is not added, any other change works until a restart while
  the hub goes on trying to save it. Pressing Save again then saves, and does not say that somebody else changed the rule.
- **Installing the Zigbee radio again (ESP32-P4) no longer wipes the hub.** The release had the radio installer as one
  image for offset 0, which also cleared the rules, the password and the settings. It now has only the installer's app
  (`-app.bin`), which is written next to the hub's own bootloader, partition table and otadata.
- **"Download backup" and the Rules page leave out no rule.** The hub cut its rule list at 16 KB without saying so. Rules
  with long texts reach that at about 27 of the 64 a hub can hold, so a backup lacked the rest, and a restore could
  create a second copy of a rule it did not see. The page now gets every rule. Take a new backup if you have more long
  rules than that; the 64 rules fit if they are short.
- **Re-interview clears the values a device no longer has.** v2026120401 promised it, but the change was made in a file
  this firmware does not contain, so a value that an update took out of the device's definition (`state` on a Moes
  BHT-002, now `system_mode`) stayed on the page and in rules. The button now forgets such a value if it has not come
  since the hub started, and after the interview the hub configures the device again, which it skipped for a configured
  one, so that it sends its values. What the definition still names stays: the last state of a sleeping sensor, and
  settings only the hub keeps. A few values the hub knows only from a device's reports (extra readings of some
  thermostats, locks and covers) can go as well and come back with the next one. If the join queue is full the button
  reports a failure and nothing is forgotten. Not tested on hardware yet.

## [v2026122101] - 2026-12-21

### Added

- **Move a Zigbee network to this hub** (both boards; web UI: Settings, the card "Move a network to this hub", see
  www-spa CHANGELOG). The hub takes over the network of a Zigbee2MQTT, ZHA or zigpy install, so devices that already
  know that network find the hub with their old key, PAN, extended PAN and channel. They are expected to come back on
  their own, without re-pairing; a sleepy end device may need a button press. Not tested on hardware yet. The web UI
  reads the old install's files (z2m: `coordinator_backup.json`, `database.db` and optionally `configuration.yaml`;
  `database.db` is not optional for an ember or ezsp (Silicon Labs) install, and deCONZ gets its devices from it too;
  ZHA and zigpy: the open coordinator backup) and sends the hub one JSON file ("ZHAC network import v1", at most 256
  KiB).
  - **Import:** `POST /api/network/import/preview` answers what would change (network, device counts, warnings) and
    changes nothing. `POST /api/network/import/apply` (body `{"confirm":"IMPORT","import":...}`, JSON only) forgets
    the hub's Zigbee devices, stores the imported ones as records, stages the network in NVS and restarts the hub; the
    hub's own devices (Hub I/O, speaker) stay. At that boot the hub erases its old network, pins the old coordinator's
    address, forms the network with the imported key, PAN, extended PAN and channel, and raises the NWK frame counter
    above the old one (the full restore's rule: the file's counter, the time since the file was made at 20 frames a
    second, a margin of 100 000; a counter of 0 or none counts as 90 days of frames from 0), so devices do not drop
    its frames. The floor is kept across later restarts.
  - **Refused when:** this hub has not sent a full backup in the last 30 minutes (Settings > Backup; a restart forgets
    it) and has Zigbee devices (409 `take a full backup first`); a firmware update is still on trial (about 5 minutes
    after the restart that starts it, up to 10), as a rollback would restart the hub with the import half done (409
    `on_trial`); an import is already restarting the hub (409 `restarting`); the hub's Zigbee network is not running
    (preview and apply answer 409 `zigbee_not_running`; the export answers 503). A file with a bad address, a channel
    outside 11 to 26, more than 8 endpoints on a device or more devices than the hub holds is refused whole, with the
    reason (400). A network whose key was changed since it was formed (key sequence number not 0) is refused too (400
    `key_seq_unsupported`) until the hub can switch to that sequence number.
  - **Export:** `GET /api/network/backup?confirm=1` returns this hub's network (network key and frame counter, device
    addresses, no device link keys; not cached) in the open coordinator backup format that zigpy (ZHA) and
    Zigbee2MQTT use; not tested with them yet.
  - **What does not come over:** the devices' own trust-centre link keys, the coordinator's child table, groups and
    bindings. A device the file does not describe (every ZHA/zigpy device; a z2m device missing from `database.db`) is
    interviewed again: its next frame queues the interview (at most once every 10 minutes, and only while 4 of the join
    queue's 16 slots stay free: announces and **Re-interview** go to the front of the queue), so it is identified when
    it next talks. A device that is still unidentified after it talks: wake it and press **Re-interview** on its page.
    End devices that had the old coordinator as their parent have to rejoin by themselves. The old coordinator must be
    switched off before the import: two coordinators on one network break it.
  - **The key stays secret:** this code never logs the key, and it is not in a preview or an error text; the request
    body, the staged copy and the buffers are wiped after use, and the staged network is erased from NVS at the boot
    that uses it (or at the next boot when its mark was never written).
  - Host test `test/host/zb_import` (parsing, preview, export, apply order, boot steps, byte order of the addresses,
    refusals); the interview a frame queues: `components/esp_zigbee_backend/test/host` (`iv_requeue`).
- **`device.get` says how well the hub supports the device** (Zigbee devices only, not the hub's own Hub I/O, Alarm
  and Hub Sound). New fields: `support` (`definition`, `generic_complete`, `generic_partial`, `none` or `unknown`) and
  `support_gaps`, the reasons the support is not complete: clusters the hub does not map, output clusters (the
  commands a remote sends) it ignores, Tuya datapoints no definition decodes, and frames no converter took; also
  `interview` (the interview state), `clusters_out` (each endpoint's output clusters), `app_version` (when the hub
  has one) and `secret_keys` (the names of any secret attributes, such as a keypad code, whose values a page must
  hide). It is worked out when asked and nothing is stored; `device.list` is unchanged. It needs zhac-components with
  the support status. Not tested on hardware yet.
- **The hub names the version of its API**, `"1.0"`. It is `api_version` in `GET /api/status` and WS `status` for a
  signed-in caller, and in the WS `auth` reply, which now carries `data`
  (`{"id":…,"ok":true,"data":{"api_version":"1.0"}}`) instead of a bare ok. A client that gets no version is talking to
  an older hub and can assume 1.0. Not tested on hardware yet.
- **`api/api.json` lists the hub's API:** every REST route (method, path and whether it needs the token), every WS
  command, and every push (whether it reaches local clients, the remote link or both), with the build option each one
  depends on. `tools/api_contract.py --write` generates it from the code. The build CI fails when the file is out of
  date; when a route, command or push of the last release is gone, or a public route needs the token, without a major
  version bump; and when something new comes without a version bump. A push that loses reach (it no longer
  reaches the local clients, or no longer reaches the remote link) counts as a removal. The check needs the release tags: in a
  shallow clone it stops with an error instead of passing. The scanner stops with an error, and names the file and line,
  when it meets a registration, a push or a command it cannot attribute; the limits (headers and test directories are
  not read, an emitter reached through a function pointer needs an entry in the tool's table, MQTT is not covered) are in
  `docs/API_CONTRACT.md`. `api/schemas.json` (JSON Schema 2020-12) describes the arguments and replies of the commands
  and pushes that outside clients use most. `docs/API_CONTRACT.md` says when to bump the version.
- **Signed firmware releases** (both boards; the hub side is off by default until the project's release key is built
  in). With the new build option `ZHAC_OTA_REQUIRE_SIGNATURE` on ("Install an update only with a valid release
  signature"), an update started from the web UI or with an image URL first fetches `<image URL>.sig` (a detached
  ECDSA P-256 signature of the whole image), then downloads the image into the spare slot, reads it back from flash
  and checks the signature against the public release keys built into the firmware (one or two). Only then does the
  hub switch the boot slot. The private key is never on a hub. Flashing over USB or from the browser flasher is not
  checked. Not tested on hardware yet.
  - **A refused update:** a missing, unreadable or non-matching signature stops the update; the hub keeps running the
    current firmware, the update dialog shows the reason ("signature missing", "signature unreadable", "signature does
    not match a release key" or "signature check failed"), and the log says the same. A `.sig` server that cannot be
    reached, or redirects to `http://` or too often, is reported in the same words as for the image. A missing `.sig`
    is found before any image byte is downloaded. After an update that stopped once it had written image bytes, the
    first block of the spare slot is erased, so that the bootloader's fallback scan cannot boot a complete image the
    check refused; an update that stopped before its first write leaves the firmware in that slot alone.
  - **Off by default for now:** the option is `default n`, and `main/release_keys.h` holds only a throwaway test key.
    The commit that adds the real release keys turns the option on. The hub that installs the first release with the
    keys built in still runs the older firmware, so that one update goes in unchecked; every update after it is checked.
  - **Release CI:** once a real key is compiled in, the release workflow signs every `-ota.bin` (the key is a secret of
    a protected GitHub environment whose reviewers must approve; no script from the repository runs while the key is
    on disk), uploads `<asset>.sig` next to it, downloads every `-ota.bin` of the draft release again and checks it
    against its `.sig`, and only then publishes the release; until then the release stays a draft. Until a real key
    is in, releases are published as before, unsigned, with a warning. After the builds the workflow reads the
    option as each hub build resolved it and fails the release when it does not match the key table: on with only
    the test key, or off with a release key. The release workflow also refuses a `main/release_keys.h` that holds an
    `#if`, `#ifdef`, `#else`, `#define` or similar line, since a key in an excluded region would not be compiled in.
    Re-run only the failed job of a release run, never "Re-run all jobs"
    (the rebuilt images would no longer match the signatures). Setup, a test build on two hubs before the first
    signed release, rotation and the messages: `docs/RELEASE_SIGNING.md`; key script: `tools/release-key.sh`.
  - The update task now logs how much of its stack was never used, once per update, for the hardware check.
  - Host test `test/host/release_sig` (DER to raw signature, key table, PSA verify, texts, the order of the calls).
- **Fuzz tests for the hub's input parsers:** the device OTA file header, the full-backup header, the network import,
  the WebSocket command JSON helpers, rules and device commands. A replay of committed seeds runs with the host tests
  (`test/host/fuzz_replay`). CI fuzzes each target for 45 seconds on every pull request and every push to master with
  libFuzzer, and keeps any failing input as a download. See `test/fuzz/README.md`.
- **Add a device's install code** (both boards): the new command `zigbee.install_code.add` takes the code as printed on
  the device (hex with its CRC) or the text of its QR code, checks the CRC and passes it to the Zigbee stack. It does
  not open pairing. Add the code shortly before pairing: whether the stack keeps it across a restart is not confirmed.
  Not tested on hardware yet.
  - The command's arguments are `code` (at most 160 characters), `ieee` (needed only when the text has none) and
    `fix_crc`. It reads the QR forms of Ubisys, Danfoss, Inovelli, Ledvance, Aqara, Philips Hue and the 95-character
    one, `<ieee>|<key>` and `<ieee> <key>`, and a bare key. A code is 8, 10, 14 or 18 bytes with its CRC-16/X-25 (low
    byte first); a wrong CRC is refused, unless `fix_crc` is true: some labels print a wrong CRC and the hub then
    writes the right one. The reply names the IEEE and the length. The code is never logged.
  - A key printed in groups ("83FE D340 ...", or with dashes) is read as one key outside a QR text. A reply of "the
    Zigbee stack is busy; try again" means the stack's lock was not free in time; "refused" is the stack's own answer.
  - Host test `components/esp_zigbee_backend/test/host` (`install_code`): the vectors of zigbee-herdsman's tests.
- **Pair a client with the hub's button instead of copying the token**: a client asks (`POST /api/auth/pair`), then
  holding the hub's BOOT button for 3 to 10 seconds within a minute gives it the API token, once
  (`GET /api/auth/pair/<id>`). On the S31 board the button is BOOT (GPIO61) and the status LED blinks white while a
  request waits; boards without a usable button (the P4 boards: BOOT is the Ethernet line) answer that the hub has no
  button, and a button on another pin can be set with `ZHAC_PAIR_BUTTON_GPIO`. Not tested on hardware yet.
  - Both routes answer only the hub's own page and share the sign-in lockout; a second ask while one is open, a wrong
    or foreign id and a wrong address count as failures. The token goes only to the address that asked, once, and the
    token and the request id are never logged. A button already down when the request arrives, a hold under 3 or over
    10 seconds, or one that ends after the minute approves nothing. Answers are never cached. A button whose pin or
    timer will not start answers 500 and leaves no request open. `GET /api/status` says `pair_button`.
- **Find my hub**: the new command `hub.identify` plays a short beep sequence on the hub's speaker and blinks the status
  LED white, both for ten seconds. The S31 board has both, the P4 boards only the speaker; a muted speaker is respected,
  and a board with neither answers with an error. `GET /api/status` (signed in) reports `identify`. Not tested on
  hardware yet.
  - The reply says what happened: `{"sound":true,"led":false}`. A second call restarts the ten seconds. The command is
    WebSocket only and is not relayed from the remote link. Host test `main/test/host` (`hub_identify_core`).
  - The white blink has two askers, a waiting pairing request and Find my hub, each with its own time: one ending or
    being answered never cuts the other's blink. The beeps end by the speaker's own time limit, so they cannot cut a
    sound a rule started later. A blink or flash that ended is cleared, so the LED no longer shows a stale state after
    about 25 days without traffic (host test `status_led_core`).
- **Weak-link flags and a live network map**: the hub now keeps, per device, the last signal strength, route changes,
  failed deliveries and rejoins of the last 24 hours, and flags a device whose signal or link looks weak (`link` in
  `device.get`, `weak` in the device list). The limits are settings (`link_thresholds`: signal 80, -85 dBm, 12 route
  changes, 20 % failed sends, 3 rejoins by default). The new `net.map.passive` command draws the network from what the
  hub already knows, without sending anything; the scan stays. Statistics start at zero after a restart. Not tested on
  hardware yet.
  - A device that has just paired and announces again while it is being interviewed does not count as rejoining: its
    announces in the first minute are ignored. The same holds when a device is paired again after a leave or a delete,
    and its old counters are dropped.
  - A frame's signal strength is that of the last radio hop, so for a device behind a relay it is the relay's link: the
    signal flags (`lqi`, `rssi`) are raised for devices the hub hears directly only, and the relay carries its own flag.
    Failed sends to a device that is offline are not counted, a route error report is no longer counted as a route
    change, and a route that changed counts once per device per check (every 30 s). `net.map.passive` answers a busy
    error when the Zigbee stack's lock is not free in time, instead of an out-of-memory one.
  - `device.get` carries `link` for a Zigbee device the hub has statistics for: `rssi`, `rssi_avg`, `lqi`, `heard_s`
    (once a frame came in since the start), `direct` (once the hub has read its tables: true for a neighbour of the hub,
    false when no table says so) and `last_hop` (only when a table names it: the relay's short address, 0 = the hub),
    the 24 hour counters `route_changes`, `deliveries`, `failed`
    and `rejoins`, and `weak`, the names of the flags that are set. A row of the hub's own device list has `weak` only
    when something is weak.
  - `settings.set` and `POST /api/settings` take `link_thresholds` (`lqi`, `rssi`, `route_changes`, `fail_pct`,
    `rejoins`, any subset; a value out of range or not a whole number refuses the whole request; 0 turns a flag off).
    The limits are saved, apply at once, and are in `status` (signed in). `net.map.passive` is WebSocket only and is
    not relayed from the remote link; its links may carry `rssi` and `age_s`, and a device the hub reaches through a
    relay carries `via`, the node id of the hub's next hop toward it (a routing-table row is not drawn as a link: for a
    path of three hops or more it would say who hears whom wrongly). Host tests: `main/test/host`
    (`link_settings`), `test/host/device_get`, `test/host/switch`.
- **Last crash in the web UI**: the hub now keeps the summary of the last crash for as long as its core dump is stored
  in flash, not only for the boot right after it, and the web UI can show it, download the dump and clear it without
  the remote link. Not tested on hardware yet. A new crash replaces the old dump.
  - `system.crash.get` answers `{"present":false}`, or `{"present":true,"id":"<8 hex>","size":<bytes>,"fresh":<bool>}`
    with the summary's `task`, `pc`, `cause` and `elf` (the firmware's ELF id) when it could be read. `fresh` is true
    only on the boot that the crash caused. `last_crash` in `GET /api/status` (signed in) is unchanged (that boot only,
    until cleared).
  - `GET /api/system/coredump` (signed in) sends the stored dump (a raw partition image, not a plain ELF) as
    `application/octet-stream`, named `zhac-coredump-<id>.bin`, in 4 KB pieces, never cached; 404 `{"error":"no_dump"}`
    when none is stored. Attach it to a bug report, with the firmware version the web UI shows. With the `.elf` of the
    same build: `esp-coredump info_corefile -t raw -c <file> zhac-wired-core.elf`. The hub does not list a backtrace
    itself. The dump leaves the hub only through this route and is never logged.
  - `system.crash.clear` erases the dump (the flash erase takes a few hundred milliseconds), forgets its summary and
    drops a crash report the remote link has not had yet; with no dump stored it answers ok too, and a failed erase
    answers an error and keeps the dump. The commands are WebSocket only and are not relayed from the remote link.
  - The hub is now at 64 of 64 web server URI handlers: the next REST route needs `WS_SERVER_MAX_URI_HANDLERS` raised
    in `zhac-components`. Host tests: `main/test/host` (`coredump_stream`, `log_cloud_core`).
- **Update check for Zigbee devices**: the hub can look up a newer firmware for a device in its maker's public update
  list (IKEA, LEDVANCE, SONOFF, Third Reality, Inovelli) and send it. Not tested on hardware yet.
  - The hub contacts a list only when asked to check a device (LEDVANCE: one question about that device's model), and
    downloads an image only when its transfer starts. Requests carry the fixed User-Agent `ZHAC-hub` and nothing about
    the hub. SONOFF, Third Reality and Inovelli (production releases) are on; IKEA (documented as plain http only)
    and LEDVANCE (download address not confirmed) stay off until the setting `ota_extra_feeds` is on.
  - What a list says is not trusted: an index is read up to 64 KiB, an image up to 1 MiB, an entry whose address is
    not https on that maker's own host (IKEA's http is read as https on its host) or whose image type, size or version
    does not fit is skipped, and a redirect is not followed. A download ends at its time budget (30 s for a list, 180 s
    for an image) even when the server keeps sending a trickle of bytes. Before anything is sent to the device, the
    image's OTA header must carry the manufacturer, image type and version the list named, and the list's SHA-256
    when it gives one; a LEDVANCE entry without a checksum is refused. A device only moves to a newer version; one on
    the listed version or above is left alone.
  - The version a device runs comes from its own Query Next Image, which the hub now records for every device. The
    update itself is the same as an uploaded file (one at a time); the REST upload is unchanged. Host tests:
    `main/test/host` (`ota_feed_core`), `test/host/device_ota`.
- **Update policy per device**: a device can be set to update by itself inside a time window (default: manual). Not
  tested on hardware yet.
  - The policy is three device options, saved with the device's others and restored at boot: `ota_policy` (`manual` or
    `auto`), and for `auto` the window as `ota_start` and `ota_end`, whole minutes after midnight in the hub's time
    zone (0 to 1440, different; `ota_start` after `ota_end` crosses midnight, 0 to 1440 is always). The three travel
    together; a call with an unknown policy, half a window, equal ends or a minute past 1440 is refused and changes
    nothing. The stored record can now reach 197 bytes (the limit moved from 192 to 256).
  - Once a minute the hub looks at the devices set to `auto`. Only inside its window, with the hub's clock set, and
    for a device that is not offline, it looks the device up in its maker's list (at most every 6 hours) and, when a
    newer version is found, starts the update. Nothing starts or is looked up outside the window or before the clock
    is set. One device at a time: an update starts only when no other update is downloading, waiting or sending.
  - A transfer that is sending runs to its end, whatever the clock says. One waiting for the device when the window
    closes is ended (`window_closed`), and one the device never asked for within 30 minutes is ended too
    (`not_asked`), so a sleeping device does not hold the hub. A download still running when the window closes is
    marked ended at once; the hub reads the file to its end, then drops it without telling the device. An automatic
    start whose download ends after the window closed does the same (`window_closed`, no failed try counted). After a
    failed automatic start the same version waits 6 hours; three failures stop that version until a newer one
    is found or the policy is saved again.
  - One update at a time now covers the download too: from the first byte of a download from a maker's list the
    update shows as `fetching`, and an upload, a second start or the scheduler is refused until it ends (a start
    answers `too_many`). A device that reports a finished update is not offered the same image again, even if it
    does not ask for hours. Host tests: `main/test/host` (`ota_policy_core`), `test/host/device_ota`,
    `test/host/options_transition`.
- **Update check and policy in the web UI's API** (WebSocket only; web UI: the device page's Firmware update card). Not
  tested on hardware yet.
  - `device.get` of a Zigbee device carries `ota`: what the device runs (`current`, from its own request for an update;
    `null` until it has asked), an update its maker's list offered (`available`, with the list's name), the last check
    (`check`: `state`, and why it failed) and the policy (`manual`, or `auto` with `start` and `end` as `HH:MM`).
  - `device.ota.get {ieee}` answers that object and the hub's one update (`session`: downloading, waiting, sending, done,
    failed). `device.ota.check {ieee}` and `device.ota.start {ieee}` answer ok when the job is queued, or why not:
    `no_source`, `busy`, `clock_not_set`, `hub_busy`, `radio_down`, and for start `no_update` and `too_many` (one update
    at a time). A check can end `failed` with `no_identity`, `index_too_large`, `index_bad` or `unreachable`.
    `device.ota.policy.set {ieee, policy, start?, end?}` takes the window as `HH:MM` text and answers `bad_policy` or
    `bad_window`.
  - Only the hub's own page can use them. The remote link relays none of the four commands, and `device.options.set` and
    `settings.set` from the remote link are answered `local_only` when they carry the update policy (`ota_policy`,
    `ota_start`, `ota_end`, even as `null`) or `ota_extra_feeds`. `device.get` itself, with its `ota` object, can be read
    over the remote link.
  - `ota` also carries `update_start` (`queued`, `reason`): `device.ota.start` answers ok once the update worker has the
    job, and the worker can still refuse it (`no_update`, `too_many`, `busy`, `unknown_device`, `radio_down`) or the
    download can fail; that reason is now sent, so the page shows it. A policy key sent as `null` is refused
    (`bad_policy` / `bad_window`) instead of being stored: it used to make the device's stored options unreadable at the
    next boot.
  - New setting `ota_extra_feeds` (`settings.set`, and in the signed-in `status`): off by default; on, IKEA's (plain
    http) and LEDVANCE's update lists can be asked too.
  - `api/api.json` lists the four commands (81 WebSocket commands); there is no new REST route (still 64 of 64).
    Host tests: `main/test/host` (`ota_json`, `ota_policy_core`), `test/host/device_ota_ws`, `test/host/device_get`,
    `test/host/switch`.

### Changed

- **Releases carry each board's ELF** (`zhac-wired-<board>-<tag>.elf.xz`), so a core dump saved from the web UI
  can be decoded with the ELF of the very build that wrote it (builds are not reproducible). The release notes say how.
- **ESP32-S31: the radio's frame-pending table now holds all 32 children.** The radio answers a sleepy child's data
  request "frame pending" only for children in this table, which the Zigbee stack fills while a frame is queued for the
  child. It held 20 entries (ESP-IDF's default) while the hub allows 32 children; with more than 20 sleepy children
  waiting for a frame at once, the stack would give up on the table and answer every request "pending", so each sleepy
  child stayed awake until its poll timed out (nothing was lost, but batteries drained faster). The table is now 32
  (`CONFIG_IEEE802154_PENDING_TABLE_SIZE`, 328 bytes of RAM instead of 206), the build stops if it is ever smaller than
  the child limit, and `tools/check_resolved_config.sh` checks it. A local `build.s31/sdkconfig` made before this change
  keeps 20 (or the file a build's `-D SDKCONFIG=` names): delete it, then run `. tools/s31-env.sh` and
  `idf.py -B build.s31 --preview set-target esp32s31`, which writes it again from the defaults files. On the ESP32-P4
  board the table is part of the ESP32-C6 radio image (`ot_rcp`), whose table was also 20 (ESP-IDF's default) and
  now has room for 32 as well; it takes effect when the C6 is flashed with a new radio image. Not tested on hardware
  yet.
- **New page, `docs/FLASH_WRITES.md`:** what the hub writes to flash while Zigbee traffic runs, how often, and what keeps
  it down. No write behaviour changed.

### Fixed

- **Tuya PJ-1203A energy meter:** a power reading of -2147483648 (0x80000000) no longer hits undefined behaviour in the
  device library; it is shown as the largest positive value instead. Every other reading is unchanged (embedded-zhc).
- **Diagnostics, unhandled ZCL frames:** a report was listed under its command id, and a manufacturer-specific frame
  under a byte of its manufacturer code. The frame is now read by its real header, so the attribute or command column
  is right, and each device keeps its own short log of the frames no converter took (cleared when the device is
  removed, and by a network reset or import). Not tested on hardware yet.
- **A full-backup restore refuses a file whose partitions add up to more than 1 GiB.** The partition sizes were added
  in 32 bits, so a file whose partitions added up past 4 GiB wrapped around in the restore's length checks. Not
  tested on hardware yet.

## [v2026121601] - 2026-12-16

Fixes from a code review of the hub firmware (2026-12-16, 21 findings, all confirmed in the code). Both boards.
Sibling changes: zhac-components, www-spa and zhac-docs CHANGELOG.md (review 2026-12-16 entries).

### Summary

- **Alarm:** outputs (relay, valve, Tuya siren) are confirmed by the device's report and sent again at +15 s, +60 s
  and +5 min, with a notice when the start is not confirmed; a door's opening is no longer lost on a busy hub.
- **Device timers:** an "On for" is saved before the device goes on; timers set just after a restart fire on time.
- **A slow browser no longer holds up rules, alarm and timers** (WebSocket pushes go through a queue, zhac-components).
- **Restarts:** after three restarts in a row for the same stall the hub stays up and says why; rules, alarm or
  timers that did not start show on the Settings page, and a firmware update that breaks them is undone.
- **MQTT:** a device state the broker missed is sent again.
- **Full restore:** the decrypted copy is erased once applied; cut writes are counted; a restore that leaves the
  scripts out says so before the restart. `tools/zhac_backup.py decrypt` now takes the target hub's partition table
  (`--table`): its fixed offsets wrote the scripts over the second firmware slot on hubs with 7 MB slots.
- **Settings:** every value is checked before any applies; a sign-in switch that could not be saved answers an error.
- **Lua:** `os.clock()` counts on the P4 boards too (it stood still).

### Changed

- **CI runs every host test and builds the web UI** (review 2026-12-16 R20): `test/host/run.sh` ran 10 of the 30
  suites; it now runs every directory that has a `run.sh`. The new `tools/host_tests.sh` runs those, the CTest trees
  `main/test/host` and `components/esp_zigbee_backend/test/host`, and every zhac-components host tree, and
  `build.yml` runs it on the P4 row in the build's IDF image (plus OpenSSL headers and Python's cryptography; a
  runner sysctl so ThreadSanitizer can map memory). `build.yml` also builds the SPA first, as `release.yml` does,
  so CI's image and its slot check include the real web UI.
- **Registry components at exact versions** (R20): mdns 1.15.1, mqtt 1.1.0, esp-zigbee-lib 2.1.0, led_strip 3.1.1
  (were ranges), the versions the builds resolved; a release takes what was tested. No committed
  `dependencies.lock`: the manifest has local paths and Kconfig rules, for which IDF advises against one.

### Fixed

- **MQTT: a device state the broker did not get is sent again** (review 2026-12-16 R18): a state publish that the
  client's queue dropped, or a report while the broker was away, left the broker's retained state stale until the
  device reported again. Such devices are kept in a list (`main/mqtt_stale.h`) and republished two at a time after
  each later report's own state or a ping; every reconnect (not the first connect after a start, when the broker may
  hold newer states than the shadow saved) marks every device in the pool, as QoS 0 loses what went out while the
  broker was away. One that cannot go moves to the back; an empty shadow is never published; a removed device is
  never brought back.
- **Full restore: the decrypted copy is erased once applied** (review 2026-12-16 R08): the backup, decrypted into
  the idle firmware slot, stayed there in plain text until the next update. Its data is erased as soon as the
  storage holds it (a boot cut before that erases it next time), and when it is discarded (bad checksum, partitions
  that no longer fit); the short header stays after a restore, as every boot takes the NWK frame counter target
  from it.
- **Full restore: a cut write followed by a bad copy, or a lasting flash error** (review 2026-12-16 R11): each boot
  that starts writing the storage is counted in the copy's first sector before the first erase. A copy that fails
  its checksum after such a boot says the storage may be part old, part restored (not "storage kept"); after three
  such boots (a flash error or a power cut each) the hub starts and says so (`start_failure`) instead of restarting
  for ever. Either way the NWK frame counter is still raised to the backup's target, as the network may be the
  backup's already.
- **Settings: every value checked before any applies** (review 2026-12-16 R19): a bad timezone or NTP host answered
  "bad settings" after the MQTT fields had been saved and applied, and a bad MQTT certificate pin answered OK with
  only a log line. `system_apply_settings` now checks MQTT (`mqtt_glue_check_settings`), NTP, timezone, cloud
  control and log-to-cloud first; an MQTT value NVS did not keep answers an error. Switch suite: 7 checks, mutants
  `mqtt_unchecked`, `tz_late`, `mqtt_unsaved_ok`.
- **The supervisor stops restarting after three stalls in a row, and watches the event pump** (review 2026-12-16
  R15): a stall that came back after every start restarted the hub every few minutes for ever. Its restarts are
  counted in no-init RAM (no flash wear; a power-on or brownout clears them, and so do 10 minutes with every
  watched part answering); after three it logs why, keeps
  the hub running and shows `start_failure`. The event pump (rules, alarm, timers, browser pushes) is watched too:
  no round for 3 minutes counts as a stall. Rule host-checked in `test/host/supervisor`.
- **Device timers: an "On for" is saved before the device goes on** (review 2026-12-16 R02): the ON went out at once
  and the OFF reached flash up to a second later; a restart in between left the device on with no timer. The hook
  now has the timer task save first (2 s at most) and sends the ON after; a timer the hub could not save switches
  nothing on and answers the new `DEVCMD_NOT_SAVED` (HTTP 503). The timer task now starts with the hook
  (device_timer_init), before httpd, MQTT, the cloud link and Lua. A deliberate restart's flush has the task write
  the timers too.
- **Device timers set during the boot wait fire on time** (review 2026-12-16 R10): for up to 2 minutes after a
  restart (network, then clock) the task only saved; a timer set then fired after the wait. It fires on time now;
  the stored timers still wait for the restore.
- **Alarm outputs are checked and sent again** (review 2026-12-16 R03): each output command went out once and a
  refusal was a log line. Now a `state` output (relay, valve) or an `alarm` output (Tuya siren) is confirmed by
  the device's report of the value it was told; without one the hub sends the command again at +15 s, +60 s and
  +5 min (as device timers do), then gives up; for an alarm's start the +60 s one notifies "<device> (<profile>) has
  not confirmed the alarm's command: sent again". A resend a newer command overtook (the alarm's end in the same
  second) is dropped, as is one planned under a config a save replaced. A `warning` output (IAS siren, no report) is sent again only after a refusal. A newer
  command for the device replaces a waiting one; a disarm drops the alarm's starts; a save drops all. The task
  wakes for the next resend instead of polling.
- **Alarm: a door's opening is not lost on a busy hub** (review 2026-12-16 R04): sensor reports reached the alarm
  through its event queue (16, oldest out); while the event pump was held up (a slow browser, R16) a burst could push
  out an "open" and keep its "closed", which looks like no change. The alarm's filter now hands a configured sensor's
  value to the panel in the reporting task, in order, before anything can be dropped; the queue carries only the
  prompt-write hint and keypads. At boot a report that comes while the sensors' last values are read is kept over
  the older value.
- **Update trial error paths** (review 2026-12-16 R14): a health-check timer that could not start is logged (the trial
  then ends at the next restart, undone by the bootloader); a rollback the system refuses (no other firmware to go
  back to) is logged with its reason, keeps the state "pending" instead of "rolling_back" for ever, and drops the
  saved "update undone" reason, as nothing was undone.
- **Rules, alarm or device timers that did not start** (review 2026-12-16 R13): a refused event subscription or a
  task that did not start was only logged, so the hub looked healthy and a firmware update that broke them was kept.
  Now the first such failure shows as `start_failure` in status and on the Settings page, and the post-update health
  check counts it (the update is undone). The device timers' three subscriptions were chained with `||`: one refused
  skipped the others; each is tried now.
- **Sign-in switch that could not be saved** (review 2026-12-16 R06): turning sign-in on or off applies at once, but a
  failed NVS save used to answer OK, and a restart then brought the saved setting back (sign-in off included). Now
  the settings call answers "bad settings" (REST 400), as the cloud switches already do, and the log says so.
- **Full restore of an earlier-layout backup** (review 2026-12-16 R12): the reply now says
  `"scripts_skipped": true` when the backup's scripts partition has another size than this hub's (a 6 MB-slot
  backup onto a hub with 7 MB slots), so the page can say so before the restart. Before, only the log said it, after
  the restart.
- **`tools/zhac_backup.py`, USB restore** (review 2026-12-16 R01): `decrypt` no longer prints fixed offsets. They
  fitted only the 6 MB-slot layout: on a hub with 7 MB slots the command wrote the scripts into the second firmware
  slot (0xC20000), on a hub from before 2026-10-25 a 128 KB zb_storage over the coredump. Now
  `decrypt FILE DIR --table TABLE` takes the partition table of the hub that gets the files
  (`esptool read-flash 0xC000 0xC00`, checked by its MD5) and prints each partition at that table's offset, matched
  by name and size as the hub's own restore does: a missing or too small partition refuses the command, scripts of
  another size are left out (and said so), a larger NVS partition gets its file padded with 0xFF so the write
  erases the rest. Without `--table` it writes the files and says how to read the table.

## [v2026121501] - 2026-12-15

Tuya devices and writable settings at Zigbee2MQTT parity; the device work is in embedded-zhc's CHANGELOG.md.

### Added

- **Coordinator endpoint 110** (both boards): the hub registers a third endpoint beside 1 and 11 (Home Automation,
  Basic server only), so a converter that sends from source endpoint 110 reaches the air, as Zigbee2MQTT does (Terncy
  `led_feedback_mode`). If the stack refuses the set, the hub keeps 1 + 11, then 1 alone, and says so in the boot log
  (`coordinator endpoint 110 (Basic): registered / not registered`); a bind to 110 without it goes to endpoint 1.
  Nothing else changes for the devices already paired.

### Fixed

- **Long model and vendor names:** the device list, the device page, REST, the cloud link and the Home Assistant
  card cut a z2m model name of 32 characters or more (up to 48, e.g. `TS0601_illuminance_temperature_humidity_sensor_2`)
  and the 35-character vendor `Dongguan Pinjia Technology Co.,LTD.`; they now show in full. The labels also follow the
  device's application version (TLSR82xx remote, ZXB3-125, ZG-101Z/D).

## [v2026121101] - 2026-12-11

SONOFF and MiBoxer at Zigbee2MQTT parity. Every SONOFF and MiBoxer device z2m v26.139.0 knows (77 definitions) was
checked by hand against z2m's code, not only by property names; 280 differences were found and closed, except a
few history / record values the hub cannot show. Both boards.

### Summary

- **SONOFF S60ZBTPF / S60ZBTPG plugs:** current, voltage and power decode again (they come on the eWeLink cluster
  0xFC11), 0 while the plug is off; energy today / yesterday / month, inching, child lock, overload protection,
  network indicator.
- **SONOFF buttons and sensors:** SNZB-01 click types fixed (single / double / long were swapped); SNZB-04 door
  sensors publish `contact`; SNZB-03P and MG1_5RZ publish occupancy; SNZB-01-KF and SNZB-01M are buttons; S61SZBTPB
  energy is no longer ~1000× too large; SWV valves accept `irrigation_plan_remove` as z2m sends it.
- **SONOFF temperature / humidity sensors:** screen and comfort settings, calibration, dew point and VPD (SNZB-02B,
  02M, 02UL), SNZB-02DR2 remote temperature source, SNZB-02UL remote sensors and weather.
- **SONOFF relays, switches, dimmer, curtain, valves, TRVs:** the eWeLink settings z2m has (inching per channel,
  detach relay, external trigger, delayed power-on, turbo, motor calibration, protection limits), on/off reporting
  as z2m, power source, fractional TRV bounds.
- **MiBoxer:** FUT035Z+ / E2-ZR / PZ2 and FUT036Z with effects, Tuya brightness and z2m's configure order (magic
  packet first); the FUT035Z+ RF variant no longer shows a bogus colour temperature; FUT037Z / FUT038Z colour
  lights, PIR1-ZB motion sensor and FUT089Z remote as z2m.
- **Breaking (rules and automations):** SNZB-01 / SBTZB-110 `action` values; SNZB-04 `alarm` → `contact` (true =
  closed); remotes' colour keys are now `action_color_temperature` / `action_hue` / `action_saturation` (FUT089Z
  and ~60 other remotes, as z2m); vendor "Sonoff" → "SONOFF", "Miboxer" → "MiBoxer"; ZBMINIR2 units show model
  ZBMINIR2; TS0501B has no `color_temp`; some devices drop `voltage` / `state` z2m does not have. Full list:
  embedded-zhc CHANGELOG.

Siblings: embedded-zhc e8a0f473, zhac-components 67592b6, www-spa c2d61a8, zhac-docs 890b868.

### Changed
- `release-manifest.json`: embedded-zhc 8e4c6253 → e8a0f473 (SONOFF + MiBoxer parity round; no firmware source
  change in this repo).

## [v2026121002] - 2026-12-10

Room to grow: 7 MB firmware slots and a much smaller web UI. Both boards.

### Summary

- **7 MB firmware slots** instead of 6 MB; Lua scripts move to the end of the flash. A hub installed earlier keeps
  its 6 MB slots and updates over the network as before while the image fits them (this one does: P4 5.81 MB,
  S31 5.75 MB). Once a release needs more, the update says so and the hub is reinstalled once from the browser
  flasher with **Erase** unticked: network, devices, rules, settings and sign-in stay, scripts are copied over.
- **Light script editor** (www-spa): a plain field with Lua highlighting, line numbers and the hub's syntax
  check; no completions. The web UI packed into the image shrinks from ~251 KB to ~121 KB.
- **Full backups of the old layout** restore everything but the Lua scripts.

Siblings: zhac-components 67592b6, embedded-zhc 8e4c6253 (tests and CI only since a50c2e25), www-spa c2d61a8,
zhac-docs 890b868.

### Changed
- **7 MB firmware slots** (`partitions.csv`, both boards). `ota_0` and `ota_1` grow from 6 MB to 7 MB; `scripts`
  moves from 0xC20000 (2 MB) to the flash tail at 0xF50000 (704 KB: 16 scripts of 16 KB with their backups take
  512 KB at most). `nvs`, `zb_storage` and `zhac_data` keep the addresses every earlier table had, so the
  browser flasher (which writes bootloader, table, otadata and the app, and erases nothing) moves an installed
  hub to the new layout with its network, devices, rules and settings; the old scripts are copied over on the
  first boot (zhac-components lua_engine). Until then a hub keeps its 6 MB slots and takes network updates
  that fit them. `tools/check_app_fits.sh` gates at 95 % of 7 MB and notes an image over 6 MB.
- **A full-backup restore leaves out scripts of another size** instead of refusing the file (`backup_format.h`
  `skipped()`, `backup_core.h` `apply()`, host test). A backup of the 6 MB layout restores onto the 7 MB one
  without its scripts; the boot log says "scripts not restored".

### Fixed
- **An update that does not fit the hub's firmware slot is refused before anything is erased**
  (`ota_update.cpp`), with "the image (X MB) does not fit this hub's Y MB firmware slot: reinstall once from
  zhac.org/flash (devices, network and rules are kept)". It used to fail half-way through the download.

## [v2026121001] - 2026-12-10

The Zigbee2MQTT parity release: device definitions follow zigbee-herdsman-converters v26.139.0 (embedded-zhc),
with the hub changes they need (zhac-components and this repo). Everything applies to both boards (ESP32-S31
and ESP32-P4 + C6) unless a line says otherwise. The summary comes first; the detail follows. Device-level
changes, including the **renamed keys that rules, device timers, Lua and Home Assistant automations must
follow**, are listed in embedded-zhc's CHANGELOG.

### Summary

- **Devices behave as in Zigbee2MQTT.** Of the 4,423 definitions with a Zigbee2MQTT counterpart, 427 still
  miss a Zigbee2MQTT property (before: 2,567 of 4,192), about 110 more devices are recognised, and settings
  write exactly what Zigbee2MQTT writes. Some keys were renamed (thermostat setpoints, per-channel switch keys,
  cover direction, Aqara contact sensors): see embedded-zhc's CHANGELOG before updating rules and automations.
  The supported-devices list holds 5,448 definitions from 458 manufacturers.
- **One set message of several keys**: REST `POST /api/device/attr/set` and WebSocket `device.attr.set` take
  `values: {key: value, …}`; MQTT takes Zigbee2MQTT's device topic `<root>/devices/<IEEE>/set` with a JSON
  object (or `ON` / `OFF` / `TOGGLE` …); Lua `zhac.set_attr(ieee, {…})`. `{"state": "ON", "brightness": 200}`
  is one frame.
- **Settings sent in the background** (Shelly Gen4 settings): REST answers `202 {"ok":true,"status":"queued"}`,
  WebSocket `{"ok":true,"data":{"status":"queued"}}`, Lua `"queued"`; the value shows once the device confirms
  it. REST answers `503` when the hub had no memory for a set or four background settings already wait (try
  again), and `409` when it has no room to keep a value.
- **Long and structured values**: a text value up to 1,023 bytes reaches the hub page, REST, MQTT and Home
  Assistant whole (it was cut at 95 bytes); an object or array value can be set; devices with up to 320 keys
  and long exposes lists show everything.
- **Coordinator endpoint 11**: the hub registers a second endpoint, so Schneider EER53000 (Wiser radiator
  valve) settings, binds and read answers go from endpoint 11, as Zigbee2MQTT does. **An EER53000 configured
  before this release needs a re-configure** (device page → Configure).
- **IAS zones are enrolled at interview**, as zigbee-herdsman does: a leak, smoke, gas, contact or motion
  sensor without a binding can now report its alarms. **After updating, re-interview an IAS sensor that never
  sent an alarm to the hub, then test its alarm once.**
- **The hub answers devices as Zigbee2MQTT does**: Salus SQ610 thermostats get their time sync, the DAEWOO
  WKE502Z keypad its arm acknowledgement, the SONOFF SWV-ZF2 valve Zigbee2MQTT's time answer; a genTime read
  gets local time with daylight saving. The interview reads applicationVersion, which tells some look-alike
  devices apart (a device paired before gets it at its next re-interview).
- **Safety** watches per-channel sensor keys (`water_leak_alarm_1`, `contact_l1`, `occupancy_left`) and keeps
  each channel apart.
- **MQTT**: a gang's `action_<x>` and Inovelli `notificationComplete` are presses, never retained.
- **Memory**: on the P4 hub with 28 devices about 181 KB of internal heap stays free after boot (about 139 KB
  on v2026120401); queues and the device library's static buffers live in PSRAM. On the S31, NVS's page cache
  moved to PSRAM.
- **Firmware size**: the device tables shrank by about 0.9 MB; the P4 rev3x image is about 94 % of its 6 MB
  app slot and the S31 image about 93 %. The CI size gate is now 95 %.

### Added
- **Endpoint 11 binds replace the old endpoint-1 bind**: a bind to the hub's endpoint 11 first drops the device's bind of the same
  cluster to endpoint 1 (a valve configured before reported twice); when the stack refused endpoint 11 at boot the
  bind goes to endpoint 1 with a warning. A reply from endpoint 11 is flag 0x80 (`kStepFlagSrcEndpoint11`).
  Also: the endpoint-1 bind is dropped only after the endpoint-11 bind succeeded, so the device always keeps one;
  the flag is `ZHAC_CMD_FLAG_SRC_EP11` (zhc_adapter.h, static_assert-ed to the library's).
- **Binds to endpoint 11 and replies from it**: the esp-zigbee backend registers
  `zhac_adapter_register_configure_bind_to` (a definition's `bind_dst_endpoint`: Schneider EER53000 binds its
  genBasic / genPowerCfg / hvacThermostat to the hub's endpoint 11, as z2m), and a converter's reply with
  `kStepFlagSrcEndpoint11` (EER53000's read responses) goes from endpoint 11 (`esp_zb_af_send_from`).
- **Coordinator endpoint 11, and frames sent from it**.
  The hub registers a second endpoint, 11 (Home Automation, Basic server only, as endpoint 1's device id), next to
  endpoint 1; a converter that sends from it (Schneider EER53000's queued settings, z2m `srcEndpoint: 11`) now goes
  out from endpoint 11, also when resent after an address lookup. Endpoint 1 keeps everything else (groups, OTA,
  every other frame); if the stack refuses endpoint 11, endpoint 1 is registered alone, as before. The boot log says
  which endpoints were registered.
- **IAS zones are enrolled at interview, as zigbee-herdsman does** (both boards). For every endpoint with an IAS Zone input cluster the interview reads `iasCieAddr` + `zoneState`; unless the zone is already enrolled to this hub it writes the hub's address, waits 500 ms, sends the auto-enroll Zone Enroll Response (zone id 23, herdsman's) and reads `zoneState` every 500 ms (20 times) until it is enrolled. Many sensors send their Zone Enroll Request only after the CIE address is written, so one without a binding (Pulsar LPC-V1, xyzroe ZigUSB_C6) never enrolled before. Unlike herdsman the hub never fails the interview on it: a zone that does not answer (asleep) or does not enrol gets the CIE write and the enroll response again when the device next sends a frame (the FIX_CIE repair, on every IAS zone of the device; it is not read back). A device that comes back after leaving (factory reset, paired again; no re-interview, its identity is known) is enrolled again at its next frame too. The answer to a Zone Enroll Request now carries the request's TSN and zone id 23, with no default response, as herdsman's. Devices paired before this release are unchanged until re-interviewed or re-paired.
  - **Also:** the repair at the next frame covers every IAS zone endpoint (it stopped at the first), and drops its flag only when every send was queued. A device whose Basic read went unanswered at interview (no identity yet) gets the repair at its next frame instead of no enrolment at all. The interview's IAS read takes only its own answer (TSN, endpoint, profile-wide Read Attributes Response). Another device's announce no longer cuts short the enrolment of a device that answers: only a read left unanswered for 1 s gives way to the newcomer.
  - **Also:** a zone counts as enrolled only when its `iasCieAddr` is this hub's address, also after the write (herdsman checks only `zoneState`). A sensor moved from another coordinator (zigbee2mqtt) that still reads enrolled with the old address gets the CIE write and the enroll response; if it keeps the old address, the repair tries again at its next frame.
  - **Safety:** a water-leak, smoke, gas, contact or motion sensor that has no binding to the hub can now report its alarms: the hub writes its address into every IAS zone at interview, or when the sensor next talks if it was asleep. Sensors paired before this release are not touched until then: after updating, re-interview (or re-pair) an IAS sensor that never sent an alarm to the hub, then test its alarm once.
- **One set message of several keys** (zhac-components `device_cmd_set_json`). REST `POST /api/device/attr/set` and WebSocket `device.attr.set` take `values: {key: value, ...}` instead of `key` / `value`; MQTT takes z2m's device topic `<root>/devices/<IEEE>/set` with a JSON object (`transition` in it is the fade). The keys reach the converters together (Hue gradient + gradient_style is one frame) and a converter's extra frames go out with it. The answer is the first key that failed.
  - **Also:** the MQTT device topic also takes z2m's plain words (`ON`, `OFF`, `TOGGLE`, …) as `{"state": word}`; a state OFF with a brightness only turns the light off. The console logs the stack high-water of the tasks the set path runs on (TaskEventBus and rule_cron, 10 KB; dtimer and alarm, 8 KB) once a minute when one drops 64 B; TaskEventBus is 10 KB now (+2 KB internal RAM on the P4).
  - **Also:** REST `POST /api/device_state` (and `/api/device/attr/set`) answers 503 (not 500) when the hub had no memory for the message (`DEVCMD_NO_MEMORY`, nothing sent): try again. With zhac-components / embedded-zhc phase C, `{state: "ON", brightness}` to a generic light is one frame, and the level is mirrored as z2m publishes it.
- **Devices with up to 320 keys** (Danfoss Icon2: 276): the device page, the REST list, MQTT state and Home Assistant attributes carry all of them.
- **Long values, object values and settings kept without a frame**. A text value up to 1,023 bytes (a schedule with many transitions, a zone list, a valve's history as JSON text) reaches the hub page, REST, MQTT and Home Assistant whole; before, anything past 95 bytes was cut. WS `device.attr.set` and REST `PUT` take an object or array value and hand it to the device's converter as its JSON text (z2m composite writes such as Ubisys LD6 `configure_device_setup`); the REST body now takes up to 2,304 bytes. A long text is kept in RAM only: after a restart it shows again when the device next reports it. A setting zigbee2mqtt keeps in the device's state without sending anything is kept and published the same way, and definitions can ask the hub to read attributes on an interval as zigbee2mqtt polls them (the definitions that use both come with the library update). Also: a list or composite value a definition marks as JSON (the FP400 zone list) appears on the hub page, REST and MQTT as JSON, as zigbee2mqtt publishes it, not as a quoted string; a text value of 1,024 bytes or more is refused with "text value too long (max 1023 bytes)"; a setting kept without a frame now triggers rules and Lua like any state change. Also: JSON whose text decodes to a control character is shown as text, so the hub page, REST and MQTT never get invalid JSON from a device; REST answers 400 for a text value that is too long; the device attributes of `device.get` and the REST device list come from one builder.
- **Device replies, follow-up:** a device's genTime read is answered as zigbee2mqtt does: every Time attribute, LocalTime in the hub's time zone with daylight saving (it was UTC). A device's repeated command whose answer was lost (a Salus thermostat's time request, a keypad's arm frame) is answered again, without a second state update. Reads, writes and reporting setups go out with the default response off, as zigbee2mqtt sends them (interview reads, configure reads / writes / reporting, read-backs, meter polls and availability pings).
- **The hub answers devices the way zigbee2mqtt does** (esp-zigbee backend). A definition's reply now leaves with the manufacturer code, the server-to-client direction, as a profile-wide frame or on the answered frame's sequence number, and a Device Announce reaches the definition. Salus SQ610RFNH / SQ610NH thermostats get the time sync they need to stay on the network; the DAEWOO WKE502Z keypad gets its arm acknowledgement and its hub mode back after a power cut; the SONOFF SWV-ZF2 valve gets zigbee2mqtt's time answer (with time zone and daylight saving) instead of the hub's generic one; the Aqara FP400 retries a refused zone update as an append. EcoSmart D1531 / D1532 / D1533 / D1523 bulbs, whose model ids start with NUL bytes, are recognised (a bulb paired before needs a re-interview).

### Changed
- **Internal RAM on the P4 (with zhac-components and embedded-zhc).** The event-bus and Home Assistant queues
  and the device library's static buffers moved to PSRAM: the P4 hub with 28 devices keeps about 181 KB of
  internal heap free after boot (about 139 KB on v2026120401).
  `main/psram_bss.lf` maps nothing on the P4 (no XIP there); its comment says so.
- **README: more than 5,400 device definitions from over 450 manufacturers.**
- **CI size gate raised to 95 % of the 6 MB app slot** (`tools/check_app_fits.sh`; owner 2026-12-09). The z2m-parity round brings the images to about 94 % (P4 rev3x 5.94 MB, S31 5.88 MB) after deduplicating the definition tables; the gate still fails a build while about 300 KB are left.
- **REST: a value the hub cannot keep answers 409** (`DEVCMD_NOT_KEPT`, the shadow's table full), as "Too many timers" does; it was 500.
- **Configure reporting accepts time of day, date and UTCTime attributes (0xE0 / 0xE1 / 0xE2)** (`esp_zigbee_backend/esp_zb_zcl_frame.h`). The esp-zigbee encoder refused these types, so a definition reporting genTime `time` (Slacky-DIY Router-ZG-807Z-SlD, uptime) failed its mandatory report row and the configure aborted and retried forever. They are analog in zigbee-herdsman (`isAnalogDataType`), so the record now carries a 4-byte reportable change, as z2m sends it; same table as zhac-components' ZNP path. Host test `zcl_frame`.
- **Every shadow key reaches the page, REST, MQTT and Home Assistant**, with zhac-components' wider keys (48) and texts (96) and up to 255 keys a device. `device.get`, `GET /api/devices`, the MQTT state and the Home Assistant snapshot read the shadow through `device_shadow_copy_attrs()` (PSRAM, every key) instead of a 32-slot stack array. `device.get`, the MQTT state and the Home Assistant attributes are serialised into a PSRAM buffer sized to the document (`measureJson`; a 255-key device is ~40 KB) with PSRAM JSON pools (`psram_json()`, also for the REST row); out of memory, `device.get` answers `oom`, the state and the snapshot are logged and not sent, a REST row is left out -- never JSON cut at a fixed buffer (it was 8/16 KB, 4/8 KB and 1.5/8 KB). The `attr.changed` push is 512 B (was 288) and a value's MQTT JSON holds a 95-byte text (was 63). A group command takes any z2m key (was 23 characters). The device timers' store keeps its layout (`dtimer::kTimerKeyMax` = 28, timer gangs as before) and its core moved to PSRAM, as did the alarm's attr scratch: 4.2 KB of static internal RAM moved to PSRAM on both boards (the event-bus queues grow 25.8 KB, internal on the P4, see zhac-components). Host tests: `device_timer_core` (`saved_layout_kept`, the 28-character gang limit), `mqtt_state` (a 47-character key, a 90-byte text and a 40th key in the state; a 255-key device's state and HA attributes whole, nothing sent out of memory), new `device_get` (a 255-key device's reply whole, out of memory an error); the `groups`, `alarm_glue` and `device_timer_glue` harnesses build with the new headers.
- **README refreshed (2026-12-06).** A "Why ZHAC" summary with badges and a screenshot at the top; the Waveshare ESP32-P4-NANO is the recommended board and comes first in "Choose your board", the ten-minute starts and the board table, with AliExpress links and December 2026 prices for it, the Guition JC-ESP32P4-M3-DEV and the S31; "What it does today" lists the current release's features; "Status" is dated 2026-12-06 and says what has run on real hardware (the P4 + C6 is the maintainer's own hub since 2026-10-13; the S31 was until then and has not been re-run since); "Limits" names the full backup, the new-network rule, Zigbee-only and Wi-Fi in testing. Stale lines are gone: "pairing and soak pending" for the P4, "backup/restore is not there yet", "CI and releases build the P4 only", the pointers to the dropped two-chip build and to private files, "Settings → Update" (the page is OTA), "Permit join" (the button is "+ Add a device"), and the two-minute flash time (about four at 115200 baud).

### Fixed
- **A frame goes out with its converter's APS profile** (`esp_zigbee_backend`). The adapter's send hook takes the profile (`esp_zb_af_send_profile`), and the APSDE request carries it, also on the resend after an address lookup (`tx_track::Frame::profile`, +2 B per tracked frame in PSRAM). Shelly Gen4 RPC writes (endpoint 239, profile 0xC001) now reach the device; every other frame stays Home Automation (0x0104). **Also:** a frame with a converter's own profile is one part of an RPC, so it is never resent alone after the address lookup (`tx_track::repeatable`); it could land inside the next RPC. The adapter's RPC task has failed that RPC already.
- **Shelly RPC settings never block the web server, MQTT, rules or Lua** (via zhac-components). They go to the adapter's RPC task and the caller is answered at once; the value is mirrored only once the device took it. REST answers 503 when four such settings wait already (`DEVCMD_BUSY`), as it does when the hub is out of memory.
  Also: such a setting is answered as queued, not done: REST `/api/device_state` / `/api/device/attr/set` 202 `{"ok":true,"status":"queued"}`, WS `device.attr.set` `{"ok":true,"data":{"status":"queued"}}`, MQTT / Home Assistant and room groups count it as taken. The state changes once the device confirms; a refusal or silence leaves it as it was and is logged. When a message's later key finds the queue full, the error (REST 503, WS) names the keys queued all the same: "…; queued, will still apply: switch_type_sw1, switch_type_sw2".
- **The interview reads the device's Basic applicationVersion** (`esp_zb_interview.cpp`; the attribute was already in the read, mislabelled manufacturer code) and hands it to the adapter (`zhac_adapter_set_app_version`) for definition matching (HOBEIAN ZG-101Z vs ZG-101ZD, as z2m). **Also:** the interview reads Basic again for a device whose identity is known but whose version the hub does not keep (a re-interview, or an identity from the late path; `interview_reads_basic`). Any Basic answer or report the backend sees also hands the version over. So a device paired before gets its version by re-interview, without re-pairing.
- **A Tuya siren's duration with fractional bounds is clamped to the whole number inside them** (`alarm.cpp`). The check read only whole bounds; a 0.5..1799.5 duration is now clamped to 1..1799 rather than left unclamped.
- **Inovelli `notificationComplete` on `<root>/devices/<IEEE>/state` is an event** (`mqtt_glue.cpp`). Like a press: published once with the state, not retained, and left out of every later retained state message. It stayed in the retained state JSON, so every later report of the switch (power, energy) repeated the last completion to an MQTT consumer written for z2m, which publishes `""` right after it.
- **A gang's `action_<x>` on `<root>/devices/<IEEE>/state` is a press** (via zhac-components `ha::state_retained`): published once with the state, not retained, never in a later retained state. z2m never caches `action_.*`, so a new subscriber no longer gets an old press. `click` / `event` / `scene` stay in the state, as in z2m.
- **A frame over 82 bytes is refused with a clear log line** (`esp_zigbee_backend`). esp-zigbee takes at most 82 bytes in one APS frame without APS security or fragmentation (its `aps_get_max_asdu`; over it the request fails with APS status 0xA0, ASDU_TOO_LONG, logged only as error 928). The backend now refuses such a frame before the stack: "frame to 0x… cluster 0x… not sent: N bytes, one Zigbee frame carries 82 at most". The hub's encoder already stops at 82, so this guards the backend's own callers.
- **NVS's in-RAM page objects and hash lists live in PSRAM on the S31** (`sdkconfig.defaults.esp32s31`, `CONFIG_NVS_ALLOCATE_CACHE_IN_SPIRAM`). NVS keeps a Page object per flash page (84 B) and 128-byte hash-list blocks for the items on each page for as long as a partition is mounted. malloc put everything under 4 KB in internal RAM: the `nvs` and `zb_storage` page arrays (about 4 KB) and every hash-list block (about 136 B per 29 items of the device store, the shadow cache and Home Assistant's discovery lists, which this release added). Safe on the S31: the firmware runs from PSRAM, so flash operations leave the cache on, and esp_flash copies a buffer outside DRAM through an internal one outside the cache-off window anyway. `tools/check_resolved_config.sh` checks it; an old local `sdkconfig.s31` keeps the old value until it is deleted. The P4 stays as it is (owner ruling 2026-10-14 on PSRAM routing there).
- **Home Assistant keeps a device's timer entities when the hub is short of memory** (`mqtt_glue.cpp`, `device_timer.cpp`). A snapshot goes out marked partial when its timer gangs could not be allocated, or when the adapter found no memory for a datapoint device's gang list (`device_timer_gangs(..., bool* whole)`, from `ZHAC_ADAPTER_NO_MEMORY`). Either way the bridge does not clear the timer entities the snapshot lacks. Host tests `mqtt_state` (the gang list short of memory: partial), `device_timer_glue` (no gangs, and not whole).
- **Devices with long exposes lists show them** (`ws_bridge.cpp`, `mqtt_glue.cpp`, `alarm.cpp`, `alarm_core.cpp`, needs zhac-components `zhac_adapter_exposes_json`). The device page (`device.get`), MQTT / Home Assistant and the alarm read a device's exposes into fixed buffers (2 KB on the device page's stack, 2 KB in PSRAM for Home Assistant and the siren set-up, 8 KB for an alarm save), and a list that did not fit was dropped whole: 71 definitions were past 2 KB, among them QS-Zigbee-SEC02-Mod and SR-ZG9032A-MW. They now take the whole list from the adapter, in PSRAM sized to it; the device page's task stack is 2 KB lighter. The alarm parses it in PSRAM too (`psram_json()`: the Tuya siren set-up, and the sensor and output checks of a save, where `alarm_output_misfit()` now takes an allocator), not in ArduinoJson's default heap, which is internal RAM. A device whose list cannot be had (out of memory) is not sent to Home Assistant that time, rather than sent with none. Host tests `device_get`, `mqtt_state`, `alarm_glue`.
- **Safety watches the keys z2m names per channel** (`alarm.cpp`, `alarm_core.cpp`, needs zhac-components `zcl_attr_key_channel`). With the parity round's z2m names a leak controller reports `water_leak_alarm_1` / `_2` (Pulsar LPC-V1) and a multi-channel sensor `contact_l1` or `occupancy_left`, and the panel matched `water_leak`, `contact`, ... exactly: such a device could not be saved as a sensor and never went off. A key now counts by its base when its suffix is z2m's `alarm_<n>` or an endpoint label's shape (`<n>`, `l<n>`, `left`, `right`); `water_leak_alarm_delay`, `contact_sensitivity`, `occupancy_timeout` and every other z2m property that starts with a sensor key still do not. Each channel is its own sensor: the panel keeps its open or wet apart (one channel going dry no longer dries the other, and the other going wet is a new alarm), a sensor counts as open while any channel is, and a restart seeds every channel from the shadow. A forced arm bypasses the contact channels that were open, not the whole sensor: with window 1 of an Owon SLC631 open, window 2 opening still sets the profile off; the bypass follows a config save.
- **A restart short of memory still knows each sensor's last values** (`alarm.cpp`; needs zhac-components `device_shadow_visit_attrs`). The per-channel seeds copied each sensor's shadow into a new buffer, and a copy that found no memory left the sensor unseeded: a door open since before the restart then read as a new opening. The seeds now read the shadow in place (`device_shadow_visit_attrs`: no copy, no allocation), so every channel is seeded exactly. A sensor the shadow holds no values for starts unknown and its first report counts, as before (fail secure: a false alarm rather than a missed one), with a log line; so do all sensors when the seed table itself cannot be had. (which could swallow a real opening: removed.)

## [v2026120401] - 2026-12-04

Everything up to and including v2026120401. This list was not split per release before, so it also
holds earlier releases since the last version heading below.

### Security

- **"Cloud control" and "Allow the cloud to disarm the alarm"** (review 2026-11-26 HL-03, HL-02). The hub page sets how far the cloud reaches, `view`, `devices` or `full` (NVS `sys_cfg/remote_level`), and whether the cloud may do more to the Alarm device than arm it while no other profile is armed (`sys_cfg/remote_alarm`, off on every hub; arming one intrusion profile stops the others, so an arm that would replace Away is refused). The first start of this firmware writes the level once: `full` for a hub that already stores a cloud token, `view` for every other one, also after a storage reset or when linked later. `POST /api/settings` and WS `settings.set` take `remote_level` (`"view"|"devices"|"full"`) and `remote_alarm` (bool); the cloud relay may not change either. A lowering applies at once and a raise only once saved, and a failed save answers an error. `/api/status`, `status.get` and `hub.caps` carry `remote_level` and `remote_alarm`. Every cloud write to the Alarm device the hub takes, and every cloud rule save, `rule.run` or enabling `rule.enable` that writes to it, raises an alert, `Set to <value> from the cloud (<key>) by <account id>` (kind `alarm_changed_by_cloud`, also on Telegram and in the hub log); with the switch off, `rule.run` or an enabling `rule.enable` of a stored rule that writes to it is refused.

### Added

- **Device timers: "On for", "Turn on in", "Turn off in"** (spec `extra/docs/superpowers/specs/2026-12-03-device-timers-design.md`). Every mains on/off gang (`state`, `state_<label>`) of a Zigbee device takes three hub-owned write keys in whole minutes, 1 to 1440, 0 cancels: `on_for` (on now, off after N; `on_for 0` cancels both), `on_in`, `off_in` (suffixed like the gang: `on_for_l1`). They are written like any attribute, from WS `device.attr.set`, REST, MQTT, Home Assistant, rules, Lua and the cloud relay, and never reach the radio.
  - **Answers:** a value that is not a whole number in range is the bad-value error; an off at or before a pending on is "Turn-off time is before turn-on time" (REST 400); a 33rd timer is "Too many timers" (REST 409); a battery device, a Hub I/O pin or a key that names no gang of the device is "no converter".
  - **Reading:** the hub publishes `on_at` / `off_at` (`on_at_<label>` ...) as `YYYY-MM-DDTHH:MM:SSZ`, or `unknown` before the clock is set, on set, cancel, fire and when the clock gets set, never per minute; when a timer ends it publishes `""` and then drops the key. `device.get` carries `timers`, the device's gang keys, when it has any; Home Assistant gets five entities per gang.
  - **Firing:** the hub sends `state` ON or OFF through the normal command path and resends it at +15 s, +60 s and +5 min until the device reports it, then gives up with a logged warning. Another client's OFF to the device (not a group's), or the device's own ON-to-OFF report, cancels a running off, except in the 10 s after a hub ON (it may have raced that ON to the radio): then the off stays and later sends a harmless OFF.
  - **Restarts:** the timers are kept in NVS (`dev_timer/slots`, written on set, cancel and fire only) and restored by the timer task once the Zigbee stack is up and SNTP has set the clock (2 minutes at most; a timer set during that wait is saved and shown at once): an off whose time passed goes at once, an on whose time passed is dropped unless its off is still ahead; with no clock, every off goes at once and every on is dropped. A device deleted from the hub loses all its timers. One that leaves the network or is soft-removed (also a leave to rejoin at once) loses only its pending turn-ons: its turn-offs still go out, and its `on_at` / `off_at` are shown again when it is back.
  - New task `dtimer` (8 KB internal RAM, priority 3). Host test: `test/host/device_timer_glue/run.sh` (the glue over the real core; `MUTANT=` shows it can fail).

- **A light's `transition`: a per-device option and one per command** (spec `extra/docs/superpowers/specs/2026-12-02-fp-gating-light-parity-design.md` §5). In seconds as in z2m, 0 to 6553.4 with one decimal (rounded to the nearest tenth; the wire and the shadow keep tenths). A command without one fades by the device's option, and with neither the frames are what they always were.
  - **The option:** `transition` in `device.options.set` and `POST /api/device/options` (also `/api/device/options/set`), kept in the device's NVS record (`zhac_opt`) and restored at boot. `null` takes it back to none; 0 is an instant change, not "none". A record written by an older firmware restores as it was, with the transition unset: the record is plain JSON and nothing is rewritten. `device.get` carries `transition` (seconds, or `null`).
  - **Per command:** an optional `transition` next to `value` in WS `device.attr.set` and `POST /api/device_state` (`/api/device/attr/set`), and next to `key` / `val` or `cluster` / `cmd` in `group.cmd` (`POST /api/group/cmd`), the same for every member. A value that is not a number, is negative, NaN or past 6553.4 is refused with the bad-value error before anything is sent. A group command with a transition, or to a group with a member whose own option fades, goes to the members one by one instead of one groupcast, which cannot fade. MQTT, Home Assistant, rules and Lua send no transition of their own and take the device's option.
  - Host tests: `test/host/options_transition/run.sh` (the parser, the option through the real `device_options.cpp` and a fake NVS, `null`, an old record) and `test/host/groups/run.sh` (the group fan-out). `test/host/nvs_fake` learned strings and the key walk.

- **Safety profiles** (spec `extra/docs/superpowers/specs/2026-11-24-safety-profiles-design.md`). The alarm panel now runs up to 8 profiles, each with its own sensors, outputs, delays and state, in place of the three fixed modes. The hub page that shows and edits them is now named **Safety** (`#/security` still opens it); the device stays **Alarm** and the commands stay `alarm.*`.
  - **A profile has a class:** intrusion, fire, water, gas or other. Intrusion profiles replace each other as away / home / night did. The others guard side by side: a Flood or Fire profile stays armed whatever the intrusion profiles do, a keypad disarm or the main Disarm only silences it, and a new one is armed as soon as it is saved.
  - **Sensors:** contact, motion, presence and vibration as before, and now water leak, smoke, gas and carbon monoxide. A hazard sensor that is already active when its profile gets armed raises the alarm then; one that is still active when the alarm ends stays quiet until it has cleared. A door or a hazard of a guarded sensor goes to flash at the device cache's next sweep, not up to 30 minutes later, so a restart after a power cut starts from what it last reported; motion is never taken from flash. An arm delay that ends while an output command is slow counts at once: a door opened then sets off the alarm.
  - **Outputs:** sirens as before, and a switch, plug or valve set on or off. One marked "leave it so" is never switched back: a valve closed by a leak stays closed. It is set for every alarm of its profile, also one that is silenced before the hub got to its outputs, and again when the hub switches the sirens off a minute after a restart during an alarm (the restart may have come before its command). A new alarm while the siren still sounds starts it again for its whole time. A device listed by two sounding profiles plays the one of the higher class (fire, gas, water, other, intrusion) and goes on for the other when the first ends.
  - **The Alarm device** has one attribute per profile, named by its id (`disarmed`, `arming`, `armed`, `pending`, `triggered`; set `armed` or `disarmed`), and the events `Event#alarm_<state>_<id>` and `Event#alarm_arm_failed_<id>`. `alarm_state`, `alarm_sensor` and the stage 1 events stay as the summary of the intrusion profiles, with `armed_<id>` for each of them.
  - **WS:** `alarm.arm {id, force?}` (`mode` is still read as the id), `alarm.disarm {id?}` (without an id: intrusion profiles disarmed, the others silenced), new `alarm.silence {id}`. `alarm.get` and `alarm.changed` carry each profile's status. `alarm.config.set` takes the profile shape and is refused while an alarm is running ("an alarm is running: disarm or wait, then save"), and when a profile keeps its id but changes its class; `profiles` must be a list ("profiles must be a list": a body without one is not read as a stage 1 config), and a siren's melody and volume UTF-8 text. Only a missing `id` means none: a `null`, empty or non-text `id` is answered "no such profile". `alarm.get` answers `oom` instead of a cut config when the hub runs out of memory for it. The largest config is about 22 KB in one frame: the hub page's socket now takes frames up to 32 KB (zhac-components `ws_server`, 8583cb5; it was 8 KB), and the documents that hold a command, a reply or the alarm status take their memory from PSRAM (`ws_rx`, `reply_data`, `alarm.changed`), not from internal RAM.
  - **Notifications** name the profile: "Front door (Away)", "Not armed (Away): Bathroom window is open", "Armed (Night)", "Disarmed (Fire)".
  - **A hub updated from v2026112401** keeps its config (as the profiles `away`, `home` and `night`), its armed state and every rule written against `alarm_state`, `alarm_sensor` and `Event#alarm_*`. The new config and states live under new NVS keys (`cfg2`, `st2`); the stage 1 config record is never rewritten and the stage 1 state record is kept current, so a hub that falls back to v2026112401 is still armed and still has its sensors. When such a hub is updated again, what was armed or disarmed on v2026112401 holds for the intrusion profiles (the new state record remembers the stage 1 record it was written beside, and a boot that finds another one takes it). A config changed on v2026112401 in between is carried over while the Safety page has not saved yet; its first save writes the new config record, which wins from then on. The state records are written whenever flash holds other states than the hub, also when nothing visible changed (a disarm and an arm while a write was under way, a boot that read other records). A write that fails is tried again at the next change of state, or 5 minutes later (on a nearly full flash each try can cost an erase), and logged once until one lands.
  - Host tests: `main/test/host` (`alarm_core_tests`: the profiles, the state machines, the config and the records) and `test/host/alarm_glue/run.sh` (the real `alarm.cpp` with its task on a fake clock: a day of use, a burst of changes while an output blocks, a restart during an alarm from the new and from the stage 1 records, a boot after a fall back) and `test/host/alarm_ws/run.sh` (the `alarm.*` commands cut out of `ws_bridge.cpp`: ids, `alarm.get` out of memory); `sh test/host/run.sh` runs both.

- **Security mode: an alarm panel on the hub** (stage 1, spec `extra/docs/superpowers/specs/2026-11-24-security-mode-design.md`). An **Alarm** device (on the hub itself, like Hub I/O) with `alarm_state` (disarmed, arming, armed_away / armed_home / armed_night, pending, triggered) and `alarm_sensor`:
  - **Guards** the chosen contact, motion, presence and vibration sensors, each in the modes it belongs to (away / home / night); an entry sensor starts the entry delay, the others trigger at once. Exit delay (away), entry delay and siren time are set on the hub page.
  - **Arm and disarm** from the hub page (WS `alarm.get`, `alarm.arm {mode, force?}`, `alarm.disarm`, `alarm.config.set`, push `alarm.changed`), from rules and Lua (`zigbee.set Alarm alarm_state armed_away`), and from IAS ACE keypads (disarm needs a code unless the keypad is trusted; panic and emergency trigger from any state). An open door or window refuses arming unless forced (the hub page only), and a forced arm ignores it until disarm. An arm from a keypad, a button, a rule, Lua, MQTT or Home Assistant that is refused for open doors or windows sends a notification ("Not armed (away): Bathroom window is open") and fires `Event#alarm_arm_failed`.
  - **On alarm:** the sirens sound for the siren time (IAS WD `warning` with the chosen mode / level / strobe, a Tuya siren's tone, volume and duration, or a switch), the cloud sends an alert (push + inbox) and Telegram a message, each with the time it happened; an alert raised while the network is down waits for it (zhac-components `remote_client`, `tg_gw`). `Event#alarm_<state>` and `Alarm#alarm_state` let rules and Lua add any other reaction. Saving the settings refuses a siren whose device has nothing to set for its kind (a smoke sensor's `alarm` is only a reading).
  - Config and state live in NVS; a restart during an alarm comes back to the state before the alarm and, a minute later, says so once and switches the sirens off.
- Hub devices (Hub I/O, Alarm) share one local-device hook (`local_dev`); Zigbee-only commands refuse both and the status LED ignores both.
- **Zigbee device firmware update from the hub page** (research 2026-11-18 C2). `POST /api/device/ota?ieee=...` takes a device's OTA file (at most 4 MB, held in PSRAM; vendor prefixes and trailing bytes allowed), loads it into the stack's OTA Upgrade server, now declared on endpoint 1, and sends the device an Image Notify; only that device is served (a same-model device that asks gets "no image", blocks asked by any other device are aborted). `GET /api/device/ota` reports waiting / sending N % / done / failed with a reason code / cancelled and the version the device runs once it asked; `POST /api/device/ota/cancel` stops it. One update at a time, nothing kept across a restart; the hub fetches no images. A device that already runs the file's version, or a newer one, is not sent it (no downgrades); a download with no block request for 10 minutes ends as `device_silent`. With no file loaded, devices' Query Next Image now get "no image available" (before: ZHAC's own Default Response, which it no longer sends on the OTA cluster: the stack answers those frames). Core and its host check: `main/device_ota_core.h`, `test/host/device_ota/`.
- **Full backup and restore** (research 2026-11-18 C1). `POST /api/backup/full` downloads the whole hub (`nvs`, `zb_storage`, `zhac_data`, `scripts`: the Zigbee network with its keys, devices, rules, scripts, settings, sign-in) as one `.zhacbak` file the hub encrypts with a password (PBKDF2-HMAC-SHA256, 100 000 rounds; AES-256-GCM); all four partitions are copied as of one instant. `POST /api/backup/restore` checks a file against this hub (partitions, firmware version, password; NVS partitions may be larger here, so a backup of a hub installed before 2026-10-25 with its 16 KB `zb_storage` restores onto a newly flashed one), stages it in the idle OTA slot and restarts; the top of `app_main` writes it over the storage before anything opens it, and the restored network sends above every NWK frame counter the old hub used. Refused while a firmware update runs or is on trial. `tools/zhac_backup.py` reads, decrypts (printing the `esptool` command for a USB restore) and makes the same files; host check `test/host/backup/` (fake NOR flash with power cuts, vectors and files cross-checked with Python).
- **A command a device did not take is sent again after an address lookup** (research 2026-11-18 B1). When the stack reports a frame to a mains device undelivered, the hub asks the network for the device's address (ZDO `NWK_addr_req`, as zigbee-herdsman does) and resends the frame once, to the new address when the device moved; not a Toggle, a level or colour step or a setpoint raise/lower (it may have run with only its acks lost), and not a command a newer one to the same endpoint and cluster has replaced. When nobody answers within the stack's timeout, the device is offline at once, as after an unanswered ping; a lookup the stack could not send leaves it as it is. Sleepy devices are only logged; their writes already wait for the next wake. The hub starts at most 4 such broadcasts in 9 s, shared with the collection groupcasts.
- **A collection that is exactly a native ZCL group switches with one groupcast** (research B5). `group.cmd` On / Off / Toggle (`{cluster:6, cmd}` or `state` = `ON` / `OFF` / `TOGGLE`) goes out as one genOnOff groupcast when the device pages' group mirror shows a group holding exactly the collection's members (at least two, none asleep, each with the Groups and genOnOff servers on its endpoint, so a Tuya data-point switch keeps one command per member), so they no longer switch one after the other. Booleans, other keys, a spent broadcast budget or a refused send fall back to one command per member. The copy of the groupcast the stack hands back to the hub's own endpoint is dropped before the decoder.
- **Devices that stop answering the availability ping show offline** (research 2026-11-18 B7): unavailable in Home Assistant, an Offline badge on the hub page (`attr.bulk` entries carry `offline`, and `device.list` / `device.get` list it), and an `Offline#<device>` rule trigger. Any frame from the device counts as an answer, also one no definition decodes, and Home Assistant's availability is checked against the hub's verdict every second.
- **Full device state on `<root>/devices/<IEEE>/state`** (research A12b): `{"ieee", "attrs":{every attribute}}`, once per report as zigbee2mqtt publishes it, retained while Home Assistant discovery is off (with it on, that topic is also the bare `state` value Home Assistant reads); momentary values (`action`) and secrets go out non-retained; cleared when the device is removed.
- **Home Assistant device triggers for button presses** (research A11).
- **Hub pins (GPIO control).** Settings › I/O (`GET`/`PUT /api/io`) configures up to 16 free pins as `out`, `pwm`, `in`, `adc` or `strip` (WS2812). Only configured pins can be used, by rules (`gpio.set`, `gpio.toggle`, `pwm.set`), Lua (`zhac.gpio_write`, `gpio_toggle`, `gpio_read`, `pwm_write`, `adc_read`, `ws_write`), the hub page, the cloud and Home Assistant. They show as one **Hub I/O** device whose attributes are the pin names: outputs and PWM are writable, inputs (debounced) and ADC readings (every `interval` s, when moved by `delta`) are published and work as rule triggers. Outputs can start `off`, `on` or at their `last` level after a restart. The pins offered come from `CONFIG_ZHAC_IO_PINS` (per board, narrower on Wi-Fi co-processor builds) minus every pin the build uses itself. Zigbee-only commands (bind, configure, re-interview, groups) refuse the Hub I/O device; the bind-repair pass and a Zigbee reset leave it alone. Docs: zhac-docs `GPIO.md`.
- **Hub sounds** (spec `extra/docs/superpowers/specs/2026-11-25-hub-sounds-design.md`). The hub plays generated sounds (no files) through the board's ES8311 codec and amplifier, on the P4-NANO kit and the S31 board that have one; a board without it runs as before, and Settings › Sound says "No speaker found on this board". 16 built-in sounds (`beep`, `double_beep`, `triple_beep`, `chime`, `doorbell`, `westminster`, `notify`, `success`, `error`, `warning`, `armed`, `disarmed`, `alarm`, `siren`, `fire`, `co`) plus a tone and a melody of up to 32 notes. Rules: `sound.play <name> [<0-100>] [loop]` and `sound.stop [<name>]`. Lua: `zhac.sound_play(name [, volume [, loop]])`, `sound_tone(hz, ms [, volume])`, `sound_melody({{hz, ms}, ...} [, volume])`, `sound_stop([name])`, `sound_volume([v])` and `sound_playing()`; each returns `true` or `nil, err`. REST: `GET`/`PUT /api/sound` (`{volume, muted}`), `POST /api/sound/play` (`{name, volume?}`) and `POST /api/sound/stop`; Settings › Sound has the volume, mute and a test button per sound. One sound plays at a time and a new one replaces it, but mute silences every sound except the urgent ones (`alarm`, `siren`, `fire`, `co`), which also never give way to a normal one. A looping sound ends after 10 minutes. The volume (default 40) and mute are kept across restarts, and no volume is louder than 70 (`CONFIG_ZHAC_AUDIO_MAX_VOLUME`). `/api/sound` adds 4 URI handlers (58 of 64 now, zhac-components `ws_server`).
- **Hub Sound device**: an alarm siren output, the hub's own device with one settable `warning` in the IAS WD shape (`mode,level,strobe,seconds`: `stop`/`burglar`/`fire`/`emergency` with a level of `low` to `very_high`, up to 600 s; a Bool or an integer is a siren of 10 s or n s). It appears in the Safety page's output list like a Zigbee siren and plays as the alarm's siren; a `false` stops only the sound it started.
- **Rules drive WS281x strips**: `strip.set <pin> <#RRGGBB> [<0-100>]` fills a strip pin with one colour and `strip.off <pin>` turns it off (Lua's `zhac.ws_write` stays the way to set single LEDs); the rule check refuses a pin that is not a strip.

### Changed

- **Wi-Fi co-processor (ESP32-C5, test variant): Handshake and Data Ready move to C5 GPIO 0 and 1** (were 23 and 24), so the 2x9-pin ESP32-C5 Mini works as well as the C5-DevKitC-1. Reflash the C5 image and move those two wires. The P4 and S31 pins are unchanged. The wiring tables now give the P4-NANO header pins.
- **Device support: fingerprint gating and light parity** (embedded-zhc `29453f3`, zhac-components `bf5470c`; embedded-zhc's CHANGELOG lists every case). Some devices now resolve to another definition, and one rule needs editing:
  - **Moes BHT-002: `state` is now `system_mode` (`off` / `heat`)**, as in z2m. Rules and automations that used `state` on these thermostats must switch to `system_mode`. A thermostat that reported `state` before the update keeps that old row (a rule on it keeps reading the frozen value) until you press **Re-interview** once on its page, which now clears the device's cached rows; they come back as it reports.
  - **Devices resolve by the exact (model, manufacturer) pair, as z2m does** (170 definitions). A model that z2m lists only together with a manufacturer no longer resolves for another manufacturer (about 380 pairs, e.g. AduroSmart, Candeo, Heatit, Paulmann): such a device is unknown now, where the first definition listing the model took it before. The DOMRAEM DOM-Z-105P controllers are no longer taken for Paulmann or CTM lights, and a Tuya `TS011F` plug from the five Lidl manufacturers is a Lidl HG06337.
  - **Tuya `TS0219` ("panic button v2") is removed**: no upstream definition matches it and every z2m `TS0219` is a siren. A `TS0219` unit from a manufacturer no definition lists resolves to Immax 07504L, z2m's only plain `TS0219`; Cleverio SA100 and Woox R7051 keep their manufacturer gates.
  - **Eight Tuya soil sensors** (`_TZE200_myd45weu` and seven more) share one `TS0601_soil` definition, as in z2m. The model reads `TS0601_soil` (was `TS0601__TZE200_myd45weu` etc.), and pairing sends the Tuya configure handshake; for a unit already paired, press Configure on its page and wake it. Datapoints and exposes are unchanged.
  - **Hourly time push for the Tuya devices z2m flags** (`forceTimeUpdates`, 65 definitions, among them the BHT-002): the hub pushes the time to the 41 of them that have a clock, at most once an hour, along with any frame the device sends. It waits for the hub's own clock (NTP); without it nothing goes out.
  - **The Aqara smoke detector's self-test no longer repeats on every wake.** A held write ends when the device answers it; the detector answers its self-test but never reports the key, so the hub sent it again at each check-in.
  - **New light keys on the DOMRAEM DOM-Z-105P:** `effect`, `power_on_behavior`, `color_temp_startup` (settable; shown when the light reports it) and the brightness, colour temperature, hue and saturation move / step commands.

- **`LICENSE` is the plain AGPL-3.0 text**, so GitHub shows the license. The copyright, the contribution terms and the web UI note moved to the new `NOTICE`, and `CLA.md`, which those terms cite, is added (the same text as in the other ZHAC repos).
- **A keypad PIN no longer reaches the cloud**: `attr.changed` for `action_code` and `pin_code` goes to the hub page only.
- **Device support follows zigbee-herdsman-converters v26.133.0** (embedded-zhc cad6000, was v26.125.0;
  pinned in `release-manifest.json` with the P1–P8 siblings): devices that landed on the wrong definition get
  their own, and new Tuya, ZCL, Aqara, Philips and OSRAM definitions; embedded-zhc's CHANGELOG lists them.
- **A locked-out address gets `429` on every route that needs the token** (`auth.cpp`): it got `401`,
  even with the right token, so a client could take its valid token for a bad one. Same answer as
  login: `{"error":"too_many_attempts"}` with `Retry-After: 60`. The WebSocket `auth` still answers
  `auth failed`.
- **`main` requires `lua` itself** (`main/CMakeLists.txt`): `lua_io.cpp` calls the Lua C API and
  got it only through `lua_engine`. `lua_engine`, `lua_cjson` and `tg_gw` are listed with the other
  zhac-components, not as local components; the host tests set `ZHAC_COMPONENTS` once.
- **Built from zhac-components, embedded-zhc and www-spa only.** `ws_server`, `remote_client`, `lua_engine` and `lua_cjson` now live in zhac-components (moved with their history). The two `path:` dependencies on zhac-net-core and the `components/lua_engine` / `components/lua_cjson` wrappers that compiled zhac-main-core's sources are gone, and so are both repos from `release-manifest.json`, `build.yml` and `release.yml` (the two repos are archived). `georgik/lua` comes from lua_engine's own manifest. The host suites that read `utf8_seq.h`, the cloud allow-list or the Lua engine use zhac-components and this repo's `managed_components/georgik__lua`. The firmware is unchanged. Bugs and reports go to zhac-docs' issue tracker.
- **Binds and group-membership commands no longer hold up the hub page** (research 2026-11-18 B2). `device.bind` and `device.groups.add` / `remove` / `refresh` waited for the device (up to 10 s, 20 s behind another radio command) on the web server's only task. The web server now checks the request and queues it; a worker sends one at a time and answers when the device did. With one running and four waiting, another gets `busy -- another radio command is still running, try again`. An answer for a page that went away is not sent. Commands from the cloud still run on the cloud link's task, which alone may send its replies.
- **Rules and Lua no longer see the hub's own MQTT messages** (research 2026-11-18 A12d): what it publishes under the root (`devices/`, `log/`, `bridge/`, `availability`) is dropped on arrival; `/set` commands and every other topic still pass.
- **Lua's `on_mqtt` gets the whole payload, up to 1 KB** (research A12c); it was cut at 31 bytes.
- **More free internal RAM** (P4 and S31, research 2026-11-18 A7/A8):
  - all Lua allocations in PSRAM on the P4 (`LUA_ENGINE_INTERNAL_SMALL_THRESHOLD` 0, as on the S31);
  - `malloc` above 4 KB goes to PSRAM (`SPIRAM_MALLOC_ALWAYSINTERNAL` 16384 → 4096, review XC-02);
  - lwIP IRAM optimisation off (~14 KB);
  - MQTT buffers and outbox in PSRAM on the P4;
  - one-slot event queues for the status LED;
  - the groups list, the options-key migration and the coordinator address check take heap scratch per call instead of ~15 KB of statics (review WC-10);
  - the pin poll task (6 KB stack, 20 ms wake-ups) starts only with the first configured pin.
- **Smaller firmware image** (research A14): the common CA bundle instead of the full one (a server on a rare root CA fails TLS), and mbedTLS client-only.
- **The heap log line adds `main-largest`** (research A8): the largest block of the main internal heap, which the overall largest block (LP RAM, TCM) can hide.
- **The hub asks DHCP for its last address after a restart** (`LWIP_DHCP_RESTORE_LAST_IP`, research 2026-11-18 A9), so its IP no longer wanders between reboots. The cloud hello carries `lan_ip` (the Wi-Fi address on a hub without a cable).
- **TLS buffers in PSRAM on the P4 too** (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`, as the S31 since 2026-09-21). The cloud link held about 25 KB of internal RAM, and every extra HTTPS session (OTA, Telegram) needed a free 16 KB internal block beside it; the P4 had about 60 KB internal free after boot. `tools/check_resolved_config.sh` now fails a build whose sdkconfig still allocates TLS internally. Espressif prefers internal RAM for TLS keys; without flash encryption the flash holding the Zigbee key and tokens is just as readable.
- **P4: GPIO53 is the speaker amplifier pin.** It left the default user pins (`CONFIG_ZHAC_IO_PINS`). A hub with a stored user pin on 53 drops that row at boot (the boot log says why) and Settings › I/O no longer lists it; add the pin again on another GPIO. The S31's lists had none of its audio pins.
- **`rule.check` errors can be up to 191 characters** (was 95): a sound or strip refusal from the firmware is kept whole.

### Fixed

- **A battery device no longer shows offline after half an hour** (zhac-components `zhc_adapter`, owner 2026-11-27). A battery sensor whose power source the interview missed, parented by a router, was pinged as a mains device, could not answer and showed offline (a HOBEIAN ZG-102ZA, 26 minutes after its last report). Only routers not on battery and devices on single-phase mains are pinged now, as zigbee2mqtt does. A pinged device is offline on the hub page, in Home Assistant and for `Offline#<device>` once it has sent nothing for an hour with its ping unanswered (also after a command nothing reached, which no longer counts at once); a battery device once it has sent nothing for 48 hours (in Home Assistant: was 25 hours). `Offline#<device>` now fires for battery devices too. A device's announce (a light switched back on at the wall) brings it back at once (`esp_zb_interview.cpp` calls `zhac_adapter_heard()`).
- **Hub sounds, small fixes from the review** (`main/sound_synth.cpp`, `sound.cpp`, `lua_io.cpp`, `api_sound.cpp`).
  - A tone or melody note above 7900 Hz is refused as a bad value. At the 16 kHz sample rate, 8000 Hz played as silence.
  - `zhac.sound_play`, `zhac.sound_tone` and `zhac.sound_melody` answer a volume, pitch or length that is not a whole number (`40.5`, `"loud"`) with `nil, err`. Before, the script ended with an error.
  - When the codec answers but does not start, a play from REST, Lua or a rule is refused with `speaker off: <why>` (for example `speaker off: I2S setup failed: ESP_ERR_INVALID_STATE`), not `no speaker on this hub`. A rule with `sound.play` or `sound.stop` is refused with that text when it is saved, as on a board without a speaker; rules saved earlier still load.
- **The log says when the web UI's route is not registered** (`main/spa_serve.cpp`). With the URI handler table full, the hub logged `SPA catchall GET /* registered` while the web UI answered 404. It now logs an error with the reason, and names `WS_SERVER_MAX_URI_HANDLERS` when the table is full.
- **Safety profiles: restarts, records and memory** (`main/alarm.cpp`, `ws_bridge.cpp`). After a restart during an alarm, the outputs stopped a minute later are the ones that sounded at the restart, also when a save in that minute changed the profile's outputs (it stopped the new siren and left the old relay on), and none of them is sent the opposite of the value the config in force leaves it at; a disarm in that minute switches them off at once; and a second restart in that minute still tells and stops them (the job is kept in a new NVS key `bt` in namespace `alarm` until it is done; firmware without it ignores it). A save writes the states with the config, so a power cut right after it brings every profile back as it was, a new one too; a sensor the save adds has its last values written by the device cache's next sweep. A boot that cannot read the stored config (no memory for it, or the record is unreadable) runs on the default or the stage 1 profiles as before, but no longer overwrites the saved states of the profiles it lacks: it saves no state until a config is saved. A valve closed by an alarm the hub had not acted on yet closes by the config it went off under, also when a save in between removed it (and a valve the save added is left alone). A state record that flash comes to agree with ends its run of failures, so the next one is logged. The open-door list of a refused `alarm.arm` and 7 KB of the alarm's buffers moved from internal RAM to PSRAM. The glue host test gains chained boots on one flash (`restart` mode).
- **Safety profiles, small fixes in the alarm core** (`main/alarm_core.*`): a save that takes a sensor out of an armed profile no longer leaves its bypass there for a later save to bring back; `pin_code`, `action_code` and `color_hex` are reserved as profile ids (a stored profile whose id is now reserved still loads, but every save is refused until that profile is deleted); a 49th sensor in one profile is refused with `profiles[0].sensors[48]: more than 48 different sensors`, as 49 over several profiles are; an error naming a sensor gives the row the page listed it at; `alarm_events` takes a null summary; more host tests (config limits and text, the hazard check, skipped steps, the class order of an output device).
- **A change of the alarm can no longer be dropped when many come at once.** The alarm queued every change for its task and dropped one when eight were waiting: that state was then not saved, the sirens not driven and the alert not sent. The task now asks the panel what differs from what it acted on last. Under load it may skip the steps in between, but each profile's final state is saved, shown and acted on, and every alarm is notified.
- **A push to the hub page larger than 1 KB is sent, not dropped** (`ws_push` sizes its buffer to fit): `alarm.changed` with eight profiles runs to kilobytes.
- **A light setting the light never reports keeps the value set** (zhac-components 08eaa7f, embedded-zhc
  afd00bd; pinned in `release-manifest.json`). `color_power_on_behavior` and `do_not_disturb` on Tuya lights
  (TS0505B, TS0503B / TS0505B `_hs`, TS0052, YSR-MINI-01 RGB+CCT) were write-only: the hub page offered them on
  the Commands tab, whose list always starts on the first value (`initial`), and the hub kept nothing it sent.
  They carry state now, as in zigbee2mqtt, and a text value sent to a key with state is kept until the device
  reports one.
- **`/set` commands work with Home Assistant discovery off** (research 2026-11-18 A12a).
- **`main-largest` in the heap log reports the main internal heap only** (P2 review 2026-11-19). It also counted the 32 KB DMA reserve PSRAM keeps aside, and showed that pool's size once the main heap fragmented.
- **Early crashes put the hub in safe mode before any rollback** (`ota_update`, `boot_guard_rule.h`, research 2026-11-18 A1). Three crashes soon after boot rolled the firmware back before the radio guard or the Lua hold could act, so a stuck C6 or a crashing script downgraded the hub. Now 3–4 early crashes in a row mean safe mode; 5 roll back only an image that has run under 24 h and whose other slot boots.
- **Crash reports are no longer lost** (`log_cloud`, `api_status`, research A2). The core dump was read only after some panics and marked reported before any upload. It is now read at every boot: `/api/status` (`reset_reason`, `last_crash`) and the Info page show it on the boot right after a crash, and the cloud gets it with the next log tail while cloud logs are on. Nothing is uploaded while they are off.
- **"Restart hub" flushes the store on a 6 KB stack** (`ws_bridge`, research A3). It ran on 2 KB, and the restart runs the store flush (NVS writes) on that stack.
- **"Erase storage" keeps the coordinator address pin** (`ws_bridge`, `esp_zigbee_backend`, research A4). The Zigbee network is kept; the pin was wiped, so a network moved from another board came back under the radio's address and its devices' binds pointed nowhere. When the main NVS cannot mount (full, or written by a newer IDF: the case Settings offers the erase for), the pin is read straight from the partition's bytes. Devices stay paired and come back once Permit join is on.
- **Configure waits for each Configure Reporting answer, like z2m** (`esp_zigbee_backend`, research A5). A device that refused reporting, or never heard it, stayed "configured" and never reported. A refusal or no answer within 10 s now fails the report: optional reports are skipped as before, a mandatory one fails the run and the retry queue tries again. While a device is awake its configure is queued again at most 3 times past the queue's 5 tries (z2m tries 3 per run); then it stays failed until it pairs again or Configure is pressed.
- **Configure no longer freezes the web pages** (`ws_bridge`, `api_devices`, P1 review 2026-11-19). Configure (`device.configure`, `POST /api/device/configure`) ran on the web server's only task and, with the waits above, held every page for a minute or more on a sleepy device. It is queued to the configure worker with a fresh start (its failed tries forgotten) and replies at once; the outcome shows in the device's configure state.
- **A wedged C6 is reset through its EN line on every boot** (`esp_zigbee_backend`, P4 + C6 boards, research A6). `CONFIG_ZHAC_RCP_RESET_GPIO` (GPIO54) was never driven, so a stuck C6 survived every P4 restart. UART-RCP builds only; the S31 is unchanged.
- **Lua's `zhac.telegram_settoken`, `telegram_setchat` and `telegram_send` work** (P4 and S31). They returned `false` on every wired build (`tg_gw_stub`); the hub now sends with your own bot through zhac-components' single-chip `tg_gw`, and `tg_gw_init()` loads the saved token and chat at boot. The sender task (16 KB stack: internal RAM on the P4, PSRAM on the S31) starts on the first message, so a hub that never sends pays nothing.
- **A power cut no longer opens the setup access point on a hub that is already set up** (`wifi_hosted`, review 2026-11-09 WN-01, WN-02).
  - **Before:** the open setup AP came up 30 s after boot whenever no network was up yet, so a router that booted slower than the hub left it open. The "Disable AP" setting was ignored on wired builds.
  - **Fresh hub:** still opens the AP after 30 s without a network.
  - **Set-up hub** (Wi-Fi saved, or Ethernet seen once, kept in NVS): opens it only after 15 min without a network, as a way back in after a router change.
  - **Closing:** the AP closes once a network has held for 2 min, or after 30 min in any case. It opens at most once per boot, and never after a network has held 2 min in that boot, so a later outage or a jammed Wi-Fi opens nothing (power-cycle the hub to get it back after a router change).
  - **"Disable AP":** keeps the AP shut, and closes it if open.
  - Host test: `test/host/ap_policy/run.sh`.

- **A build with certificate dates off now fails** (review 2026-11-03 K-04). `sdkconfig.defaults` turns on `CONFIG_MBEDTLS_HAVE_TIME_DATE` (a764fb8), but menuconfig or a custom sdkconfig could turn it off again, and `check_resolved_config.sh` runs only in CI and the build scripts. `ota_update.cpp` now stops every such build with an error, so no image ships that accepts expired certificates.
- **Lua's `telegram_*` say plainly that this hub has no Telegram gateway** (`tg_gw_stub`, review 2026-10-28). The P4 build linked the dual-chip half, whose HAP send to nowhere failed with a HAP error; the stub now answers on every target (false, and a log line). The cloud's Telegram bot is the way to Telegram from a wired hub. The P4 image is 3.8 KB smaller.
- **`rule.create` can create a rule Off** (`ws_bridge`, `api_rules`, review 2026-10-28 R-08). Optional `enabled` (absent or null: On; anything but a boolean is refused); the answer echoes `"enabled"`. `POST /api/rules` takes it too. The new capability `rules.v2` (next to `rules.v1`) tells the cloud before it sends, so it can create a rule Off in one step, or refuse to on older firmware rather than create it live.
- **An update whose store move cannot be marked final keeps trying, and a restart meanwhile loses nothing** (`ota_update`, review 2026-10-28 R-03, fix review S1; review 2026-10-29 N-05 and its fix review M-1, M-3, M-4). The health check dropped a failed confirmation, so the next boot copied the store from before the update over the one in use. It now retries, from 5 s backing off to once an hour (each try logs its failed writes), on the boot that kept the image and on every later boot that still finds the move unmarked, and shows `ota_store_unconfirmed: true` in `/api/status`; the old copy stays on `nvs` until a mark sticks. zhac-components keeps the copy while `nvs` is unchanged, so a restart or a newer update in between keeps what was saved since (as long as `nvs` reads back whole at that boot; see zhac-components), and the update refusal that stood in for this is gone. An older version is still refused meanwhile ("Allow an older version"): it would run on the copy from before the update, and the next update would copy that over what changed since. A rollback by the early-crash guard cannot be refused that way.
- **The update code starts before the web server and the cloud link** (`main.cpp`, `ota_update`, review 2026-10-29 fix re-review N1, N3). It ran after them, so a request in a boot's first moments saw a trial image as already kept and an unfinished store move as final: an update, or an older version, could get through. The older-version check now asks the device store whether its move is final (zhac-components `zap_store_move_final()`) instead of a flag the health check set a step after "verified". With zhac-components' N1 fix, the start-up check no longer marks the move final on a boot that kept the device store shut; such a boot no longer retries either (nothing can be marked before the next boot, and status already says `storage_error`; fix re-review M-a). `release-manifest.json` pins the new zhac-components, zhac-docs and www-spa heads (www-spa: the Storage error card says to restart first, N2).
- **One shutdown handler flushes the rule store, the shadow and the device store** (`main.cpp`, fix review M-5), in the order the three separate handlers ran. IDF has five slots and its clock takes one; Wi-Fi's default netif (the ESP-Hosted build) takes another, so three of ours left one to spare.
- **Fixes from zhac-components and zhac-net-core** (review 2026-10-28): every WebSocket frame, PING and CLOSE included, must arrive within about 8 s (R-04); a device-store move whose marks cannot be written keeps its source (R-03); a hard-deleted device stays deleted, its cached attributes and settings too (R-11); an over-wide cron step no longer overflows (R-10). `release-manifest.json` pins the new sibling heads.
- **The resolved-config check refuses cross-signed bundle verification** (`tools/check_resolved_config.sh`, LOW round review M3). It hands mbedTLS bundle roots dated year 0, so with certificate dates on, an IDF v6.0 build would refuse every TLS link once the clock is set.
- **TLS certificate dates are checked once the clock is set, and a home MQTT broker can use TLS with its own certificate** (`ota_update`, sdkconfig `CONFIG_MBEDTLS_HAVE_TIME_DATE`, zhac-components `zap_tls` and `mqtt_gw`; review 2026-10-24 HS-11, HS-13). The update download, the cloud link and an mqtts:// broker now refuse an expired or not-yet-valid certificate whenever the hub knows the time; until SNTP or the web UI sets the clock the dates are not judged, except that a certificate that ended before the firmware was built is always refused. A pinned broker certificate is trusted whatever its dates. Settings takes the SHA-256 fingerprint of a broker's own or self-signed certificate, and warns when the broker address sends its user name and password in clear. The status buffers grew to 4 KB for the new fields.
- **An update server that keeps redirecting the download can no longer hold the update task for good** (`ota_update`, review 2026-10-24 HS-09). The redirects before the download are walked and bounded, but esp_https_ota follows every redirect of the download itself with no limit, so a server that answered the check and then redirected the download kept the update task busy ("an update is already running") and the hub requesting whatever it named, until a restart. The first such redirect now ends the attempt: the page is told, and the hub restarts with nothing written (an update never starts while the last one is on trial, so the running firmware stays).
- **An older pre-release needs "Allow an older version" too** (`ota_image`, review 2026-10-24, the LOW round's review M3). Only an exact `vYYYYMMDDVV` counted as a release, so a `vYYYYMMDDVV-rcN` test build was never called older and installed over a newer release without asking. A pre-release now ranks just before its release (`-rc1` < `-rc2` < the release), on the hub and the update page alike; developer builds are still never called older.
- **With "Allow script changes from the cloud" off, the cloud cannot add a rule that runs a script** (zhac-net-core `remote_client`, review 2026-10-24 LU-04). A cloud `rule.create` or `rule.update` whose text has a `script.run` action is refused `scripts_off`, like a direct `script.run`; rules already on the hub keep running.
- **The S31's first API token is drawn with full entropy** (`auth`, review 2026-10-24 HS-15). The token a fresh hub makes at boot was drawn before the radio starts, when the S31's RNG has only its secondary entropy: the bootloader turns its entropy source off before the app runs. The source is now turned on for those bytes and off again before the radio starts, as IDF does for its own first-boot keys. The P4 has no radio, keeps its source on, and is unchanged. (The first set-up already rotated that token.)
- **`GET /api/status` tells a caller without the token only what the sign-in page needs, and every answer says nosniff and no-referrer** (`api_status`, `auth`, `spa_serve`; review 2026-10-24 HS-08, HS-14). With sign-in on, the public status named the firmware version, the MQTT broker, its client id and topic root, the Home Assistant prefix, the time server, the time zone, the MAC and IPv6 addresses, the cloud link state and more; without the API token (`X-Api-Key`) it now has only `sku` and the `auth_*` fields. Asking without a key is no guess and locks nobody out. A monitoring tool that reads other fields must send the token. The web UI's CSP let its WebSocket go to any host (`connect-src ws: wss:`); it now allows only this hub (`'self'`, and the ws:// and wss:// of the Host the page was loaded from, for older browsers). Every answer of the web server now carries `X-Content-Type-Options: nosniff` and `Referrer-Policy: no-referrer`, so links out of the hub page no longer send its LAN address.
- **A hard delete takes the device's options and group memberships with it, and a group delete cut by a power loss no longer loses its slot** (`device_options`, `dgm_store`, `groups_store`; review 2026-10-24 PB-08). A device's stored options and its rows in the group-membership mirror survived a hard delete, so a device paired again later inherited them, and the mirror (64 device endpoints) filled with rows of devices long gone, after which new memberships were dropped without a word. Both now go with the delete (zhac-components `device_cmd_set_removed_hook`), and the first boot drops the rows of devices no longer paired, when the device store came up whole. `grp_delete` cleared the group's bit after erasing its record, so a power cut in between left a slot that was never handed out again; the bit now goes first, and a record the bitmap does not mark is never read as a group.
- **Enabling or disabling a rule no longer races an edit of it** (`rule.enable`, `POST /api/rules/<id>/enable`, zhac-components `simple_rules_enable`; review 2026-10-24 LU-06). The toggle wrote the rule back without the edit lock every other rule change takes, so an edit saved at the same moment could be lost. Both doors now take the lock, and the engine reads and writes the rule under its own.
- **An update installs only this firmware, and an older release only when asked** (`ota_update`, review 2026-10-24 HS-10). esp_https_ota checks only that an image is valid for the chip, so the C6 radio installer, a dual-chip build or any older release installed; a wrong project took the hub off the network until a power cycle rolled it back. After `esp_https_ota_begin` the hub reads the image's app description and refuses another `project_name` ("the image is c6_rcp_installer, not the zhac-wired-core firmware"), and a release older than the running one unless `ota.update` carries `allow_older` (the hub page asks first). Only an exact `vYYYYMMDDVV` counts as a release, as on the hub page, so a developer build is never called older and calls nothing older. The image's own name and version reach the log and the hub page with control bytes as `?`, and a download with no app description says "not a firmware image, or it broke off". New `main/ota_image.h`, host test `test/host/ota_image`.
- **An alarm keypad's PIN is no longer logged, kept or saved** (zhac-components, review 2026-10-24 ZR-06). It goes out once with its press, to rules, Lua, the hub page and MQTT, without retain, and the topic older firmware retained is cleared. It shows as `<hidden>` in the decode log and the rule engine's "fired" line. `device.get` and the saved shadow no longer hold it, and a rule on it fires on every press. A lock PIN set through the hub (`pin_code`) is hidden in the send log and in a rejected Home Assistant command (`mqtt_glue`). The code still reaches ZHAC Cloud with the device's live updates.
- **WebSocket frames are read to their end** (zhac-net-core `ws_server`, review 2026-10-24 HS-12). A frame over 8 KB closes its session instead of garbling it; a binary or continuation frame, or a PONG (IDF 6.1), is read away instead of being taken for the next frame's header. The hub page checks a long script over REST (www-spa), so linting a script over about 8 KB no longer drops the page's connection.
- **The `ha_bridge` and `mqtt_pub` task stacks are in internal RAM on the P4** (zhac-components, review 2026-10-24 PB-09). The P4 build does not run from PSRAM, so a flash access from a PSRAM stack panics, and a Home Assistant command reaches the Zigbee library from `ha_bridge`. The S31, which runs from PSRAM, keeps both stacks there. About 18 KB more internal RAM on the P4.
- **The update page and TROUBLESHOOTING describe the update trial as it is** (www-spa, zhac-docs): kept after five healthy minutes in a row, rolled back on a restart before then.

- **An update is kept only after five healthy minutes; a crash loop rolls back or starts in safe mode** (`ota_update`, review 2026-10-24 PB-04). The health check kept a new image at its first passing tick, so a crash a minute later could no longer undo the update. The checks (storage, web server, event dispatcher, sign-in storage, the radio when it worked before) must now pass on every tick for 5 minutes in a row, within the 10-minute deadline; **a restart or power cut in those minutes undoes the update**. A kept image that crashes within 2 minutes of three boots in a row (panic, watchdog or CPU lock-up; a power-on clears the count) is rolled back to the other slot when that holds a bootable image, which then shows why (`ota_rollback_reason`); otherwise the hub starts in safe mode: no Lua scripts, MQTT, metrics stream, cloud link or cloud logs that boot, the web UI and the radio up, `safe_mode: true` in `/api/status`. A boot that lasts two minutes ends the count.
- **The hub restarts itself when its web server or Zigbee stack hangs** (`main/supervisor.cpp`, review 2026-10-24 PB-05). The task watchdog only warned, and the web server and the Zigbee stack run inside library code that cannot feed it. A watchdog-fed task now checks that the web server runs a probe queued every 30 s and that the Zigbee stack's heartbeat moves (`esp_zigbee_backend_heartbeat_us`); after three minutes of silence from either it restarts the hub. A radio that is not running is not watched. `CONFIG_ESP_TASK_WDT_PANIC=y`: a starved CPU1, or a hung supervisor, resets the hub after 10 s instead of only logging.
- **Updates from a GitHub release URL keep the download's signature** (`ota_update`, found while porting review 2026-10-24 F-04 to zhac-net-core). The redirect walk (review F09) took each next URL from `esp_http_client_get_url()`, which rebuilds it from host and path and leaves the query out, and a GitHub release asset redirects to a signed URL whose signature is the query, so the server refused the download. The walk now keeps the `Location` as sent and resolves a relative one itself (`ota_follow` in `main/ota_redirect.h`, now the same file as zhac-net-core's copy); a value with a space or control character, a path-relative one, or one that does not fit the 1,536-byte buffer is refused. Host test `sh test/host/ota_redirect/run.sh` (the net-core checks; the old header fails 8). Not run on hardware.
- **Sign-in: lockouts that hold, 429, JSON only, and the token off the boot log** (`auth`, review 2026-10-24 HS-05, HS-06, HS-07). A peer's lockout (five wrong tries in a minute) could be wiped by failing from nine other addresses, and an IPv6 peer was counted per address; a peer with a failure inside the minute is now never evicted from the table, and an IPv6 peer counts by its /64. Wrong passwords also count against a hub-wide budget of 20 a minute, so many addresses together cannot guess faster, and the password check stops tying up the web server. A locked-out peer gets `429 too_many_attempts` with `Retry-After: 60` (was 401); www-spa says to wait a minute. Login, set-up and password change take only `Content-Type: application/json` bodies (415 `json_required`): a page of another site cannot send that type without a CORS preflight the hub never grants. The serial console printed the full API token at every boot; with a password set it now prints the last four characters only, and the full token on the boot after a password lockout (enter a wrong password five times, then power-cycle the hub) or while no password exists. The first password set-up rotates the token, so the one the console showed before the claim stops working. Host test `sh test/host/auth/run.sh` (broken since HS-01, rebuilt with these checks).
- **One crash no longer leaves the hub without Zigbee until someone resets it** (`esp_zigbee_backend` boot guard, review 2026-10-24 ZR-05 / PB-03). Any panic or watchdog reset in the 30 s after radio start (a burst of reports after a power cut, Lua, the cloud link; mostly not the radio) made the next boot run radio-less, and nothing ever tried again. The guard now counts crashes in no-init RAM and is disarmed when the stack reports the network (`DEVICE_REBOOT` / `FORMATION`, or the PAN at the end of start-up) instead of after 30 s, so a decode crash is not counted; only three crashes in a row while the radio starts make a boot skip it. Whenever the radio is down for a boot (that, `radio_init_failed`, or the stack's mainloop ending in its first minute) the hub restarts by itself to try again after 10 min, then 1 h, then every 6 h, so a C6 without ot_rcp does not reboot all day; any restart tries the radio once. A `zb_storage_error` still keeps the radio down without retries. Rules in `esp_zb_boot_guard.h`, host test `test_boot_guard.cpp`.
- **More stack room for decoding** (`esp_zigbee_backend`, review 2026-10-24 ZR-04). Every frame is decoded inside the stack's APS callback on TaskZigbee, and decode → shadow → event bus → log came within a few hundred bytes of its 8 KB: a report burst could overflow it, a panic and a reboot. TaskZigbee now has 16 KB (`zhac::stack::kEspZigbee`; PSRAM on the S31, internal RAM on the P4, which has ~250 KB free after boot), the callback's two 522-byte device copies are one static record (its frame 1392 → 352 B with the P4 flags), and zhac-components passes only the IEEE down to the shadow (bridge frame ~1.2 KB → 0.2 KB). The task logs its stack high-water mark at each new low (once a minute at most, from the heartbeat). Decoding stays in the callback: moving it to a task would change the IAS-enroll and interview timing for nothing the above does not already fix. **Needs zhac-components with `kEspZigbee`.**
- **A device announcement alone no longer adds a device** (`esp_zigbee_backend`, review 2026-10-24 ZR-02). An announce is an unauthenticated broadcast any network member can send for any address, and every unknown IEEE in one (or in a frame the stack's address map resolved) became a pool entry with up to ten interview attempts and a flash record, until the pool and the NVS were full. An IEEE the pool does not have is now admitted only when the trust centre let it in a moment ago (`DEVICE_AUTHORIZED` success, or a `DEVICE_UPDATE` join or rejoin it accepted, within 10 min), or while permit-join is open and for 5 min after it closes; at most 32 new devices per 10 min. Refusals are logged, at most once a minute. A record is saved only once the interview read the device's identity. Known devices rejoining are unaffected. A device the hub forgot that does not rejoin (a mains router after a lost device store) is adopted while permit-join is open. Rules in `esp_zb_admit.h`, host test `test_admit_gate.cpp`.
- **Binds and IAS enrolment name the network's coordinator address, not the radio's** (`esp_zigbee_backend`, review 2026-10-24 ZR-01). `zigbee_mgr_coordinator_ieee()` returned the radio's factory EUI-64, while the address pin (`zb_coord/ieee`) runs the network under another one, so on a moved network (S31 to P4, a replaced C6) every bind, every IAS `IAS_CIE_Address` write and the Bind tab's default pointed at a node that does not exist: reports through those binds, and alarms from sensors that address the CIE, went nowhere. It now returns the address the stack runs under. A hub whose pin differs from its radio repairs itself once after the update: every matched device is configured again as it next talks (an unbind of the radio's address goes out first, not waited for), and IAS sensors get the right CIE address and an enroll response at their next frame (`ZAP_DEV_FIX_BINDS` / `ZAP_DEV_FIX_CIE`, zhac-components). The "repair done" mark is a device-store flag, so a rollback or a re-copy of the store repeats the repair instead of skipping it. Binds made by hand in the Bind tab to the old default are not repaired.
- **Storage errors never erase the Zigbee network** (`zb_init`, review 2026-10-24 PB-01). An init error on `zb_storage` (`NO_FREE_PAGES`, `NEW_VERSION_FOUND`) erased the partition, so autostart formed a new network with new keys and every paired device was orphaned. The radio now stays down with `radio_error: "zb_storage_error"` in `/api/status`, and the data is kept; the device list is still restored, as for the other radio-less boots. A device store that zap_store keeps shut (it no longer erases either) sets `storage_error`, and the OTA health check counts it when the store worked before the update (`sys_cfg/ota_store_ok`), so such an image rolls back; an update to a hub whose store was already shut is not held to it.
- **Web pages of other sites cannot reach the hub** (`auth`, `ws_server`, review 2026-10-24 HS-01). With sign-in off any page a LAN browser opened could open `/ws` or post to the API, up to `ota.update`, and DNS rebinding made a foreign page same-origin. While sign-in is off, every API route, `/api/status`, login and the WebSocket upgrade (refused before the handshake: `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`) now refuse a request whose `Origin` is not the hub itself, or whose `Host` is not an IP address, `<name>` or `<name>.local` (the configured name or the one mDNS gave it after a conflict): 403 `cross_site`. The first password set-up on a fresh hub applies both rules even with sign-in on, so a rebinding page cannot claim it (HS-05). With sign-in on, the token stays the gate and nothing else changes, so router DNS names and reverse proxies that rewrite `Host` keep working; with sign-in off they must use the IP address or the `.local` name, and the hub page now says so. Turning sign-in off closes the WebSocket clients that never signed in, and until they are gone they stay gated: the dispatcher follows each socket's own signed-in flag, and a socket that never signed in needs the real token even with sign-in off (one opened while sign-in is off starts signed in, so nothing changes for the hub page). Scripts that send no `Origin` are not affected. Rules in `main/req_filter.h`, host test `test_req_filter.cpp`.
- **`device.options.set` takes only paired devices** (`device_options`, review 2026-10-24 HS-02). Any IEEE used to get a shadow entry and an NVS record that every boot restored, from the web UI, REST or the cloud, until the shadow table and the 64 KB NVS were full and new devices went silent. Options for an address that is not a paired device are refused, and at boot the records of devices no longer in the pool are dropped (kept while the device store is unreadable or no device was restored; a device that only left keeps its options).

- **Two editors saving the same rule or script at once: one wins, the other is told `changed`** (`main/edit_lock.h`, review F22): `rule.update` and `script.write` with a `base` fingerprint compared the stored text and wrote it in two steps, and a save from another task (hub page, REST, cloud relay) could land in between and be overwritten silently. Every rule and script save (WS, REST, relay) now takes one lock, and the compare and the write happen under it. Host check: `sh test/host/rules/run.sh` (two editors with one base; `MUTANT=no_lock` shows it failing without the lock).

### Added

- **The owner can reset the Zigbee network** (`zigbee_force_recommission`, review 2026-10-24 PB-06): `zigbee.reset` (WebSocket, behind sign-in like every command) was refused because this backend did not implement it, so there was no way to change the network key or give a resold hub a new network. It now forgets every device (pool, device store, shadow state and options) and leaves a mark in NVS; the restart that follows erases `zb_storage` (PAN, keys, child table) and the coordinator address pin before the stack starts, and a new network with new keys is formed. Settings, rules, groups, per-device options and sign-in stay; devices must be paired again. Nothing is erased without the command. The mark is cleared before the erase, so a mark that cannot be cleared never erases the network at every boot (a power cut right then loses the reset, which is simply run again). It also works on a radio-less boot, which gives a hub with an unreadable `zb_storage` (`zb_storage_error`) a way back.
- **`esp_zigbee_backend_heartbeat_us()`** (`esp_zigbee_backend.h`, review 2026-10-24 PB-05): the `esp_timer_get_time()` of the last stamp taken on the Zigbee stack's own task, refreshed every second while its mainloop runs (a 1 s esp_timer posts the stamp to the stack's task queue, one at a time, never waiting), so a supervisor can see a stuck stack. 0 until the mainloop first runs, on boots without the radio, after the mainloop exits, and on builds without the backend.
- **A 1 MB `zhac_data` NVS partition for the device store and the shadow cache** (review 2026-09 WC-04: everything shared the 64 KB `nvs`). `partitions.csv` has it at 0xE40000 for new installs; a hub flashed with the earlier table gets the same region, unused there, registered at run time (`data_partition_register`), so a network update is enough. zhac-components moves the store over once, keeping the copy on `nvs` until the update has passed its trial; the OTA health check makes the move final when it marks the image valid (`zap_store_confirm_move`). Storage reset erases it too, first. **A downgrade to a release before this one shows no devices** (they are on `zhac_data`, which older builds do not read) until the hub is updated again.
- **Wi-Fi through an ESP-Hosted co-processor, a P4 and S31 test variant** (`CONFIG_ZHAC_WIFI_HOSTED`, off by default; `tools/build-p4-wifi-hosted.sh [rev3x|s31]`): an ESP32-C5 running ESP-Hosted's own co-processor image (built by the same script from the resolved `esp_hosted` 2.12.13, so both ends match; one C5 image serves both hosts) gives the hub a Wi-Fi station on SPI full duplex at 10 MHz, beside Ethernet, which stays the preferred route. Pins and the wiring tables: `sdkconfig.defaults.wifi-hosted` (P4 2/3/4/5/20/32/33, free on both the Guition and the Waveshare NANO headers and clear of the C6 radio), `sdkconfig.defaults.wifi-hosted.esp32s31` (S31-Function-CoreBoard-1 J2: GPIO20–25, the six "SDIO" header pins, plus 47 for the C5 reset) and `tools/c5-wifi-cp.defaults`. On the S31 the firmware talks to the C5 through `esp_wifi_remote_*` and never starts the S31's own Wi-Fi, which shares its radio with Zigbee; ESP-Hosted does not support a host with a radio of its own, so `wifi_hosted` supplies the four pieces it would otherwise take from the native driver (the `WIFI_EVENT`/`WIFI_REMOTE_EVENT` bases with a forwarder between them, `esp_wifi_stop`, `esp_wifi_internal_reg_rxcb`), which keeps the native driver out of the image (with it, IDF v6.1's XIP-from-PSRAM link fails, esp-idf#18791). ESP-Hosted's transport buffers (73.6 KB) and its four task stacks (20 KB) are in PSRAM (`ESP_HOSTED_MEMPOOL_PREFER_SPIRAM`, `ESP_HOSTED_DFLT_TASK_FROM_SPIRAM`); on the S31 so is `TaskWifi`'s stack, and the SPI master ISR stays out of IRAM, which leaves the variant 4.7 KB of static internal RAM above the default S31 image. The boot log adds an `int-heap after wifi` line. The web UI's existing WiFi card (scan, join, forget) shows beside the Ethernet card when `status` reports `wifi_hosted`; `wifi.status/scan/connect/disconnect` answer for real; the network is kept in the hub's NVS (`wifi_sta`), and a disconnect retries every 5 s. A hub with no cable can be set up over Wi-Fi alone: if neither Wi-Fi nor Ethernet has an address 30 s after Wi-Fi starts, an open setup access point `ZHAC-XXXX` (the last four hex digits of the hub's MAC) comes up at 192.168.4.1, a DNS responder sends every name there so phones open the web UI as a sign-in page, and the WiFi card joins the home network from it; the access point closes after the hub has held a network for 2 min and opens at most once per boot. The cloud link, mDNS and MQTT follow the Wi-Fi address on their own. A missing co-processor leaves Wi-Fi off and never stalls boot or restarts the hub (`ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE` off); when the C5 restarts (power loss, crash, reset) or turns up after boot, ESP-Hosted's boot-up event makes the hub set Wi-Fi up again from its own NVS copy, and the station rejoins within seconds. The code lives in `components/wifi_hosted`, pulled in only through a Kconfig rule in `main/idf_component.yml`; `tools/check_sku_invariants.sh` exempts that directory and fails if it, `esp_hosted` or `esp_wifi_remote` reaches a default build graph.

- **Quiet mains devices are pinged, and the cloud hears of it** (zigbee2mqtt availability; zhac-components 94fe443, pinned in `release-manifest.json`): the hub pings a device that keeps its receiver on and has sent nothing for 10 minutes (`CONFIG_ZHAC_PING_S`), so a light that never reports and is driven only by its own remote keeps a fresh last seen instead of showing "unreachable" after a day. When such a device answers (or otherwise ends a silence), `ws_bridge` pushes `attr.bulk [{ieee, last_seen, attrs:{}}]` to the hub page and the cloud, since the answer changes no state and would send no `attr.changed`. Once per silence per device; nothing without a set clock.
- **Log to cloud, the capture and the upload** (spec 2026-10-06 §4.2–§4.6): every log line is copied into a 64 KB PSRAM backlog when the hub's level lets it through (NVS `sys_cfg/log_cloud`, off by default; the switch itself comes in the next entry), and always into a 4 KB restart tail in no-init RAM. A low-priority task (`log_cloud`, stack in PSRAM on the S31) sends the backlog to the cloud as `log.batch` every 5 s, or sooner once 6 KB waits, only while the link is up and at least half its event queue is free. Once per run it sends `log.tail`: the reset reason (`power_on`, `panic`, watchdogs, `brownout`, `sw`), with `restart` when the hub restarted itself, `update` on a new image's first boot and `rollback` after the health check undid one (both taken from the OTA state and the rollback flag, not from the tail); a fresh core dump's summary (task, PC, cause, ELF id; reported once per dump, NVS `sys_cfg/cd_sent`); and the previous run's last lines the cloud never got. Those lines survive a restart of the same firmware only: the tail moves with each image, and its header carries the image id, so an update or a rollback starts without them. The capture only copies under a spinlock. The cloud link's own tags never enter the backlog, so the upload cannot feed itself. Cost: 4 KB internal RAM (plus the 6 KB task stack on the P4); the backlog, the batch buffer and (on the S31) the task stack are in PSRAM; no flash writes per line. Test builds only: `CONFIG_ZHAC_TEST_CRASH_CMD` adds a local `debug.crash` command.
- **Log to cloud, the switch** (spec 2026-10-06 §4.1): `settings.set {"log_to_cloud": "off" | "errors" | "warnings" | "everything"}`, kept in NVS `sys_cfg/log_cloud`. Any other value is refused ("bad settings"). A failed save refuses and leaves the running level unchanged. `status` reports `log_to_cloud`, `remote.status` adds `log_sent` / `log_dropped`, the caps gain `logs.v1`, and `remote.auth` and `hub.caps` carry `log_to_cloud` (the `hub.caps` buffer grows from 96 to 160 bytes; the new payload no longer fit). Turning it off empties the backlog at once. Only the hub page changes it: the cloud relay answers `local_only` (zhac-net-core, pinned in `release-manifest.json` at release).

- **Release images for ESP32-P4 silicon v3.x** (`-p4-rev3x-` files: hub merged + parts + `-ota.bin`, and the C6 radio installer): the same firmware built with `sdkconfig.defaults.p4rev3x` (v1.x gate off, minimum v3.1, 400 MHz) by `tools/build-p4-rev3x.sh`; `tools/check_resolved_config.sh <sdkconfig> rev3x` checks the family. The hub's Firmware page already picks the file by silicon revision, so a v3.x hub updates from its own page. The v0.x–v1.x `-p4-rev1x-` files are unchanged.

- **The coordinator keeps its Zigbee address across boards** (`esp_zigbee_backend`): the IEEE address a network first runs with is saved in NVS (`zb_coord/ieee`) and set again before every start, so the network survives a move to another board (S31 → P4) or a replaced C6 radio. Joined devices know the coordinator by this address (trust centre, report bindings), so a new one would leave them reporting to nobody. The boot log shows `coordinator ieee … (pinned)`. Hubs upgrading to this build pin the address they already use.

- **"No motion since" for every motion sensor** (zhac-components `device_shadow`, z2m option `no_occupancy_since` with one interval): `device.options.set {no_occupancy_since: N}` (0 = off, 0–65535 s). After a sensor reports no motion (its own report, or the hub's "no motion interval"), the hub publishes the device value `no_occupancy_since = N` once N seconds pass without motion, and `0` on the next motion, so a rule such as `ON hall#no_occupancy_since=300 DO light#state=0` fires once per quiet period, also for a sensor whose own hold tops out at 30–120 s (HOBEIAN ZG-204Z). `device.get` carries `no_occupancy_since`. Kept in the device options store and re-applied at boot; counting starts again at the next motion change after a restart. **Web UI** (www-spa): Device → Options "No motion since (s)".

- **Zigbee network map.** `net.map.scan` asks every router for its neighbour table (Mgmt_Lqi_req, 5 s and one retry per page, one router at a time) and `net.map.get` returns the last map (nodes, links with LQI and relationship, devices not seen). Manual only, nothing stored in flash; progress goes to the hub page only, not to the cloud. Needs www-spa with the Map tab.
- **"Allow script changes from the cloud"** (spec 2026-10-05 §3.1): a hub setting, off by default, kept in NVS `sys_cfg/remote_scripts` (a storage reset turns it off), changed only by `settings.set {"remote_scripts": true|false}` from the hub's own page; the cloud relay answers that key `local_only`. While it is on, the relay passes `script.write`, `script.run`, `script.reload` and `system.restart`; while it is off it answers them `scripts_off`. `status` / `status.get` / `GET /api/status` report `remote_scripts`; a change pushes `hub.caps {caps, remote_scripts}`; `remote.auth` carries `"caps": ["rules.v1", "scripts.v1"]` and the switch (needs zhac-net-core `remote_client` with `remote_hello_extra`). The status buffer grew to 3,072 bytes. If the save to NVS fails, `settings.set` answers `bad settings` (REST 400) instead of OK: off still applies at once and is pushed in `hub.caps`, on applies only once it is saved.

- **Rule ops for remote editing** (spec 2026-10-05 §3.3/§3.4): `rule.list {cursor}` answers pages `{"items":[…], "next_cursor":"<last id>"}` of at most 6,144 bytes, rows sorted by id (without a cursor: today's bare array); `rule.create` answers the new id; `rule.update {…, base}` answers `changed` when the stored text's SHA-256 is not `base`; new `rule.check {dsl}` answers `{ok, err}` without saving.

- **Script ops for remote editing** (spec 2026-10-05 §3.3–§3.6): `script.write {name, src | xfer+size+fp, base?}` over the WebSocket (base `""` = must be new → `exists`, 64 hex = must be unchanged → `changed`; the hub's own syntax check inside → `check:<line>:<message>`; `too_large`, `too_many`, `write_failed`); `script.part {xfer, part, parts, src}` stages a long text in PSRAM (nothing reaches flash before `script.write`); `script.read {name, offset}` answers pages of at most 6,144 encoded bytes with `size` and `fp`; `script.check` takes `xfer`; `script.list` adds `mtime` (2 KB reply); `script.reload` restarts the Lua engine without a reboot (`{loaded, total}`, or `{queued: true}` after 5 s). Events `script.added/updated {name, size, fp, mtime?}` (the REST save sends size and fp too) and `script.error {name, line, message}` (at most one per script per 10 s).

- **Test builds as pre-releases** (`.github/workflows/release.yml`): a tag with a suffix, like `v2026100301-rc1`, is published as a GitHub pre-release with a "Test build, not a release" note, never marked latest. The hub's Firmware page lists it with a "pre-release" label; the browser flasher keeps offering the last real release.

- **A raw `dp_<id>` row goes away once the device's definition decodes that datapoint** (zhac-components 7582b12, embedded-zhc 2f5655d): the hub saved unmapped Tuya datapoints as `dp_<id>`, and after a definition update the old raw value stayed on the States tab forever. It is now dropped (RAM at once, flash at the next save) the next time the device reports that datapoint; reload the device page to see it gone.

- **Cloud automations see rule status and can "Run now"** (zhac-net-core `remote_client` allow-list): ZHAC Cloud may now send `rules.status` and `rule.run` to the hub, so the cloud's Automate page shows each rule's last run and run count and can run one on demand. Automations saved in the cloud are ordinary hub rules, named `c:<id> <name>` on the hub's own Rules page; every privileged command stays closed to the cloud, and a direct `script.run` passes only while the hub's script switch is on (see "Allow script changes from the cloud" above).

- **"Restart hub" WS command** (`system.restart`, `main/ws_bridge.cpp`): a plain reboot, nothing erased. Replies OK, then a short-lived task delays ~500 ms and calls `esp_restart()` off the WS dispatcher, so the reply is on the wire before anything blocks (unlike the existing `zigbee.reset` / `system.storage_reset`, which restart inline because they are already tearing storage down). `esp_restart()` still runs the registered shutdown handlers (`zap_store_flush_now`, `device_shadow_flush_now`, `rule_store_flush_now`), so device states and last_seen are saved same as any other reboot. `/api/status` and `status.get` now report `restart: true` so the web UI can show the button only on firmware that supports it. **Web UI** (www-spa 90daafb): Settings → Misc gets a "Restart hub" button, confirms first, shows "Restarting…" until the socket actually drops and reconnects, then "Hub is back".

- **The hub stops a script boot loop** (zhac-main-core `lua_engine`): after two unexpected restarts in a row while scripts were starting (a load at boot or Apply, or the minute after it), the next boot does not start them (a rule's `script.run` action and Run are skipped too). `status` / `status.get` / `GET /api/status` then carry `scripts_held` (the script that was loading at the last crash, `""` when unknown), the Scripts page says so (www-spa), and `script.error` repeats it once a minute; Apply (`script.reload`) that completes, or a clean boot, ends it. Recovery no longer needs USB. While held, `script.run` (and REST `/run`, 500) answers "scripts are held: the hub restarted twice while scripts were starting; Apply starts them again" instead of ok, and every `status.tick` carries `scripts_held`, so the page drops its banner on the first tick without it (after an Apply from the cloud too).

- **Host checks of the central handlers** (`test/host/run.sh`): the switch's fail-safe save, `rule.list` paging and the `rule.*` pushes, `rule.update`'s base, and the script ops and REST handlers on real Lua 5.5, each the real code cut out of `main/` against stubs, with mutants to prove each can fail.

- **"No motion" interval for sensors that never report "no motion"** (embedded-zhc `PreparedDefinition::occupancy_timeout`, zhac-components device_shadow). The 24 definitions zigbee2mqtt gives the `occupancy_timeout` option (Aqara/Xiaomi PIRs, Tuya TS0202_1 and SM0202, Bitron, Konke, Hive, ORVIBO, …) get its default automatically: the hub reports `occupancy = 0` 90 s after the last motion (Aqara RTCGQ12/13/15LM 62 s, RTCGQ14LM 32 s), so change-only motion rules see motion stop. `device.get` carries `occupancy_timeout` (in force) and `occupancy_timeout_default` for those devices; `device.options.set {occupancy_timeout}` sets the user's own (0 = never; out of 0–65535 is now refused instead of wrapped). **Web UI** (www-spa 36c56f4): Device → Options "No motion interval (s)"; the motion recipe turns the light off N minutes after the motion stops.

### Changed

- **New installs get a 128 KB `zb_storage`, and CI checks the app's room** (`partitions.csv`, `tools/check_app_fits.sh`, review 2026-10-24 PB-07). `zb_storage` (the Zigbee network's child table, link keys, bindings and groups) grows from 16 KB to 128 KB in place at 0xE20000, and the core dump moves to 0xF40000; 704 KB at the end stay free. Hubs already installed keep their table (16 KB) until a USB reflash; a reflash of this table without an erase keeps the network, because NVS keeps its old pages and takes the core dump's old sectors as free ones. A build whose app image passes 90 % of its 6 MB OTA slot now fails (`build.yml`, `release.yml`, every hub image; today about 80 %), so a release that would no longer fit installed hubs is caught while there is room to act.

- **`ZHAC_REMOTE_ALLOW_PRIVILEGED` help no longer says it exposes Lua** (`main/Kconfig.projbuild`): `script.write`, `script.run`, `script.reload` and `system.restart` follow the script switch above; the option exposes exactly the relay's privileged list (`ota.s3`, `ota.p4`, `zigbee.reset`, `device.delete`, `settings.set`, `system.token.rotate`, `uplink.set`). `main/json_buf.h` now takes `utf8_seq_len` from zhac-net-core's shared `utf8_seq.h` (one shared validator, no behaviour change; the header moved from `remote_client` to `ws_server` in the final fix wave; either location builds).

- **Device support caught up with zigbee2mqtt 2.14.2** (embedded-zhc a23efb7, zigbee-herdsman-converters v26.105.0 → v26.115.1): 46 new devices and 99 upstream changes ported; deferrals and reasons in zhac-tools `parity/catchup_26105_26115/R8_WORKLIST.md`.
  - **Illuminance is now in lux.** The 69 definitions on the standard illuminance cluster, and the fallback for unknown devices, published the raw register (10000·log10(lux)+1) under the lux unit, so 1000 lx showed as 30001. Rules and dashboards that compare light levels need new numbers.
  - **Door locks: operation and programming events are no longer swapped** (ZCL command 0x20 is the operation event, 0x21 the programming event).
  - Develco SMSZB-120 / HESZB-120 bind and report on endpoints 35 / 38, as z2m does (was 1).
- **A decimal number in a rule trigger is in real units** (zhac-components `simple_rules`): `ON sensor#temperature>25.5 DO …` now means 25.5 °C. It used to be rounded to 26 and compared with the raw ×100 reading, so it fired at once and never again. Whole numbers keep their old raw meaning (`temperature>2500` is still 25.00 °C), so existing rules behave the same; a decimal against a whole-number reading now compares exactly (`level=2.5` no longer matches 3). Beyond ±21474836.47 a decimal is refused. zhac-docs `RULES_DSL.md`.
- **Browser-flasher links use `https://zhac.org/flash/`** (README, and the release notes the release workflow writes); the old github.io address only redirects there.
- **`timer <n> 0` stops timer n** (Tasmota's `RuleTimer<n> 0`; it used to fire in 1 ms), and **timer/cron rule runs log at DEBUG** (a `*/5`-second cron rule filled the log); device, MQTT and "Run now" runs stay at INFO (zhac-components simple_rules).
- **Rules fire when a device's value changes, not on every report** (zhac-components `simple_rules`). `ON door#contact=1 DO …` runs when the door opens and no longer each time the sensor repeats "open" (a Tuya contact sensor's 4-hourly heartbeat used to switch a socket on by itself); a bare `#attr` runs when the value differs. `action` / `click` / `event` / `scene` and the bare `ON <device>` wildcard still run on every report; time, event, timer, MQTT and boot triggers are unchanged. Rules start from the restored device state at boot and after every save, edit, enable or rename, so none of those runs a rule. Rules that relied on repeats (a motion timer re-armed by repeated `occupancy=1`) now run once per change — zhac-docs `RULES_DSL.md` "What changed".

### Added

- **Rule status and "Run now"** over WebSocket: `rules.status` → `[{id, last_fired, runs, last_skip, ago}]` (RAM, reset on reboot) and `rule.run {id}`, next to the `rule.*` commands. Separate on purpose: `rule.list`, `GET /api/rules` and the `rule.*` pushes are unchanged, so the cloud's rule mirror sees no volatile fields. Neither is on the cloud relay's allow-list (zhac-net-core `remote_allow.cpp`), so they are LAN-only for now. Every run also logs `rule '<name>' fired (<dev>#<attr>=<value>)` at INFO (a `Time#Cron` rule every 5 s logs a line every 5 s). **Web UI** (www-spa 1e3763d): the Rules page shows under each rule when it last ran, how often and the last skip reason, and a Run now button.

- **Timezone in Settings.** `GET /api/status` (and WS `status.get`) now report `timezone`, the POSIX TZ string the hub runs on (`""` = never set, UTC), and `local_time`, the hub's clock in that zone (`"2026-09-29 14:03 EEST"`, once the clock is set; also in the `status.tick` push). The web UI's Settings → Time uses them for a Timezone dropdown and a "Hub time now" line (www-spa). Cron rules and schedules, and the time the hub gives Tuya devices, follow the zone. `settings.set` / `POST /api/settings` now refuses a `timezone` that is not printable ASCII without spaces or quotes and under 64 bytes (it used to store anything); a stored value that fails that check is ignored at boot, as UTC.
- **Stream metrics to MQTT** (Settings → Misc; `metrics_mqtt_enabled`, `metrics_mqtt_interval_s` 1–60 s, default 60; kept in NVS `sys_cfg`). While it is on, Metrics is on and the broker is connected, the hub publishes every interval, QoS 0 and not retained, to `<root>/bridge/metrics` the figures the Info page's Resources card shows plus device count, Ethernet link and cloud state, e.g. `{"cpu_c0":4,"cpu_c1":2,"heap":7415724,"heap_min":7290112,"int_free":128412,"int_min":96220,"int_blk":65536,"psram_free":7287312,"psram_min":7161600,"psram_blk":7143424,"psram_total":8388608,"stack_hwm":368,"stack_hwm_task":"ha_bridge","uptime":86400,"device_count":17,"link_up":true,"remote_state":"READY"}` (same keys as `/api/status`). With Home Assistant discovery on, the hub's device in Home Assistant gets diagnostic sensors — Uptime, CPU core 0, CPU core 1, Internal RAM free, PSRAM free, Devices — that read this topic; they are removed again (empty retained configs) when the stream, Metrics or discovery goes off. The publisher is its own task with its stack in PSRAM, started the first time the stream is switched on (not `ha_bridge`'s task, which has a few hundred bytes of stack to spare). It replaces the compile-time `metrics/snapshot` exporter in `main/metrics_mqtt.cpp`, which no wired build enabled. Needs zhac-components `ha_bridge` with `build_bridge_metrics` (branch `feat/metrics-mqtt`).

- **About 126 KB more internal RAM on the S31** (and ~126 KB on the P4): the ~1,100 device definitions that were set up at boot and kept in internal RAM now sit in flash with all the others (embedded-zhc f4748fa). On the bench hub, free internal RAM at the end of boot went from 130 KB to 259 KB and the largest free block from 64 KB to 188 KB; the app image is 72 KB smaller. Device lists and Home Assistant discovery no longer search the whole definition registry for every device on every request: the answer per model/manufacturer is remembered (zhac-components 6776bde), so a repeat list of 17 devices goes from ~87,000 definition visits to none.
- **Web UI** (www-spa 4552319): the Info page shows three cards: the hub (with a new Cloud row), Resources (CPU, heap, internal RAM, PSRAM, stack), and Help. The device list has a filter box (name, IEEE, model or vendor). A renamed device shows its new name in the list straight away. Logs has a Copy button, and every Copy button now works on the hub's plain-HTTP address (they did nothing before).

- **`GET /api/status` reports the cloud link state** (`remote_state`, e.g. `READY`, `CONNECTING`, `BACKOFF`) when `remote_available` is true — the same state names the WS `remote.status` command already reports (`remote_state_name` in `main/api_remote.cpp`). Lets the web UI's Info page show a "Cloud" row without a second round trip.
- **Power and energy for Tuya TS011F plugs that never report them** (e.g. `_TZ3000_okaz9tjs` / Elivco LSPA9): the hub now reads the plug's voltage, current, power and energy every 60 s, as zigbee2mqtt does for such meters (zhac-components `zhc_adapter` meter polling + embedded-zhc `meter_poll`, set on the `_TZ3000_okaz9tjs` definition only; pinned in `release-manifest.json`). Verified on the S31 bench hub 2026-09-28: 227 V and a 5 W lamp read back. Interval: `CONFIG_ZHAC_METER_POLL_S` (menuconfig "ZHAC zhc_adapter", 0 = off). Mains-powered devices only; reads use the existing configure read transport, so no backend change.

- **C6 RCP installer** (`tools/c6-rcp-installer/`): a one-off ESP32-P4 app that installs `ot_rcp` onto the Guition JC-ESP32P4-M3-DEV's on-module ESP32-C6 over ESP-Hosted slave OTA (SDIO) — no JP1 wiring, no USB-serial adapter. Verified on hardware 2026-09-26: factory slave 2.0.10, OTA to 100%, `C6-INSTALL: SUCCESS`, then the normal firmware brought up the coordinator (PAN formed, spinel @460800) and Ethernet. It is one-way (the C6 no longer runs ESP-Hosted afterwards) and a no-op if the C6 already speaks spinel. Releases now also publish `zhac-c6-rcp-installer-p4-rev1x-<tag>.bin` (merged, flash at `0x0`) and its app-only `-ota.bin` (flash at `0x20000`, keeps NVS). README's "Zigbee radio (ESP32-C6)" section leads with this two-step flow (install the radio, then the hub); the JP1-wire route moves to an "Advanced" fallback, with pin labels corrected to the M3-DEV's own schematic (it previously borrowed the sibling JC4880P443C board's labels) and the Ethernet PHY reset pin (GPIO51) corrected from "power-enable" to "reset".

- **Weekly schedule for Saswell SEA801/SEA802 radiator valves** (and their white labels): the device page's States tab shows a Monday-to-Sunday editor, four periods a day (start time + °C), with "Copy Monday to Tue–Fri" and one Save for the changed days. The valve reports each day and takes a day per write (embedded-zhc codec; www-spa editor, pinned in `release-manifest.json`). Home Assistant gets the seven days as editable text entities. The valve runs the program on the clock the hub sends it, so set the hub's timezone.

### Fixed

- **Motion, contact and leak sensors that must enrol now report** (`esp_zigbee_backend`, review F04): an IAS Zone sensor that is not enrolled sends Zone Enroll Request and stays silent until it is answered; the wired hub never answered (the dual-chip hub's ZNP path does). It now writes the coordinator's address as IAS_CIE_Address and sends Zone Enroll Response (success, zone 0), as the ZNP path does. The log shows `ias_zone enroll: nwk=0x… ep=… responded`. Already-paired sensors that stayed silent may need one re-pair (or a button press that makes them ask again).

- **Interview and bind answers can no longer land on the wrong request, and a finished interview no longer overwrites newer device state** (`esp_zigbee_backend`, review F05–F07): the interview's descriptor requests and every bind share one result slot each, and an answer that arrived after its request timed out completed the next one (a Node Descriptor answer ending an Active Endpoints wait); concurrent binds from the configure worker, the web UI and the cloud could take each other's answers. Each request now carries a generation number and late answers are dropped (`esp_zb_req_gen.h`); binds run one at a time. A finished interview used to copy its minutes-old snapshot over the live record, undoing a rejoin's new address, a late identity, a removal, finished configure, last seen and link quality; it now merges only what it read (`esp_zb_interview_merge.h`) and saves the merged record. Host-tested.

- **An update download never leaves https://, and a redirect loop no longer hangs the updater** (`main/ota_update.cpp`, review F09, F33): on IDF 6.0 (the P4) the OTA client followed a redirect from https:// to http://, where the unsigned image could be swapped, and its connect loop never counted redirects, so a loop held the update (and the "update running" flag) forever. The hub now follows the redirects itself first: every hop must be https://, at most five (`main/ota_redirect.h`, host check `sh test/host/ota_redirect/run.sh`); the download then starts at the final URL, and an image whose download is redirected again is not taken. The error says why ("redirected to an insecure http:// address", "redirected too many times").

- **"Verified" only once the bootloader knows** (`main/ota_update.cpp`, review F32): after an update the health check set "verified" even when writing that to the boot metadata failed, so the next reboot could still roll back. It now stays "pending" and tries again until the write succeeds.

- **The Groups page's On, Off, Toggle and Identify buttons do what they say** (`main/api_groups.cpp`, review F34): the page sends a ZCL command (`{cluster, cmd}`), which the wired hub ignored; with no `val` it set every member's `state` to 0, so every button, On included, turned the group off. On / Off / Toggle now set the members' state to ON / OFF / TOGGLE and Identify sends `identify`, as on the dual-chip hub; a request with neither a command nor a usable `val` (missing, null, object, array) is refused instead of switching anything. REST rule ids are parsed strictly: `/api/rules/65537` no longer means rule 1, and signs, spaces or trailing characters are refused.

- **Group lists and replies are complete at every size the hub allows** (`main/api_groups.cpp`, `main/ws_bridge.cpp`, review F10): a group with seven members outgrew a 256-byte row buffer and the list came out as invalid JSON (`[,{…}]`); fourteen members outgrew the 512-byte replies; a long list returned a length past its buffer and REST sent two bytes beyond it. Buffers are now sized for the worst case (16 members, a fully escaped name: `GRP_JSON_MAX`, `GRP_LIST_JSON_MAX`, in PSRAM), the list is written with the overflow-safe writer, and anything that cannot be serialised is an error, never a partial reply. Host check: `sh test/host/groups/run.sh` (also the group commands) and `sh test/host/rule_id/run.sh`.

- **REST writes read the whole request body** (`main/http_body.h`, review F29): twelve handlers (settings, rules, devices, groups, cloud link) parsed whatever the first network read returned. A body split across TCP segments failed, and a complete-looking JSON prefix could be applied. They now read exactly `Content-Length` bytes (refusing a body larger than the handler's buffer before reading, and a client that stops sending), the way the sign-in and script handlers already did. Host check: `sh test/host/http_body/run.sh`.

- **Radio state follows what the stack reports** (`esp_zigbee_backend`, review F11, F12): the coordinator's own "left the network" signal was read as another device's leave, taking unrelated bytes for a device to remove; it now marks the network as gone. Network formation or a resume that failed counted as a network (the status was not read), and a radio task that died at once could still be reported as running; readiness, permit join and the post-update health check now see the truth.

- **Deleting a device cancels its queued interviews; a device that left and comes back is configured again** (`esp_zigbee_backend`, review F15, F16): a reinterview queued before a delete recreated and saved the deleted device without any new join. Queued requests are numbered and a delete drops those queued before it (`esp_zb_forget_log.h`, host-tested); a new join afterwards goes ahead. A device that left (usually factory-reset and paired again) kept "configured", so its bindings and reporting were never set up again; it is now configured on return. A plain power cycle, which does not leave, is not rebound.

- **Group-membership reads belong to the request that asked, and a truncated answer no longer erases the saved list** (`esp_zigbee_backend`, review F13, F14): queries from the web UI and the cloud shared one result slot and could take each other's answers, and a late answer could be accepted for another endpoint. Queries now run one at a time and an answer must match the device, endpoint, transaction number and direction. An answer that advertised more group ids than it carried returned "success" with fewer groups and replaced the hub's saved membership; it is now rejected and the saved list stays (`zhc_zcl::parse_group_membership`, host-tested).

- **Device options are stored under the device's full address, and an out-of-range option changes nothing** (`main/device_options.cpp`, review F19, F26): the options key was the address in hex cut to 15 characters (NVS's limit), so two devices differing only in the last digit shared one record, and a restore made up a third, non-existent device. Keys are now `o` + the address in 13 base-32 digits (`main/device_options_key.h`, host check `sh test/host/option_key/run.sh`); records under old keys are moved once at boot to the device they belong to, and dropped when two devices shared them or the device is gone. Debounce, flood protection and throttle accepted negative numbers (`-1` became 49 days of suppressed updates); every option is now range-checked (seconds 0–65535, milliseconds 0–3600000) before any is applied, and a save that did not reach flash is reported as a failure.

- **Wrong WebSocket tokens lock out only the browser that sent them** (`main/auth.cpp`, review F31): every WebSocket sign-in failure counted against one shared address, so five wrong guesses from anywhere refused every valid login for a minute, over and over. Failures now count against the connection's own peer, as on REST. Host check: `sh test/host/auth/run.sh`.

- **"Zigbee factory reset" and the channel / network-key settings say they are not available yet** (`main/ws_bridge.cpp`, review F17): the reset answered "done" and rebooted with the network untouched, and the settings were saved where nothing reads them. Both are refused with a message until they are implemented and checked on a board; nothing is changed or rebooted.

- **Changing the MQTT root topic takes effect for incoming messages too** (`main/mqtt_glue.cpp`, review F24): the hub published under the new root but stayed subscribed to `<old root>/#` until a reboot, so commands, Home Assistant and MQTT-triggered rules on the new root were never heard.

- **The time server's public fallback survives DHCP renewals** (`main/eth_common.cpp`, review F36): SNTP was configured once, at the first address. Every DHCP lease puts the router's server first and clears the rest, so after a renewal only the router's server was left, and a router without one meant the clock stopped being corrected. SNTP is now set up on every address, and every 5 minutes the fallback is put back if a renewal dropped it.

- **Smaller fixes** (review F25, F27, F35): a group whose index write failed is no longer reported as created (it was invisible and its id was handed out again); with Lua failed at boot, rules no longer send `script.run` to a scheduler that does not exist; a build with the radio turned off (`CONFIG_ZHAC_ESP_ZIGBEE=n`) links again (it lacked three group stubs).

- **Device, diagnostics and rule lists are complete, valid JSON** (`main/ws_bridge.cpp`, `api_devices.cpp`, `api_system.cpp`, `api_rules.cpp`, review F30): the WebSocket device list was written into a fixed 8 KB buffer and silently stopped after about 22 devices, and pasted the model and manufacturer strings the radio reports straight in, so one quote or control byte broke the whole list. It is now built as a document in PSRAM and sent in a buffer sized to it. The same went for a REST device row with many string attributes (1 KB), the 24-entry diagnostics list (1.5 KB), a rule whose escaped name and DSL passed 768 bytes, and rule parser errors pasted into JSON unescaped.

- **Native group membership is kept per endpoint** (`main/dgm_store`, review F18): refreshing one endpoint's ZCL groups replaced the whole device's list, losing the other endpoints' groups. Same change as zhac-net-core's (the two files stay identical): entries per device endpoint, the device list is their union, refresh replaces one endpoint, `groups.all` members carry `ep`, and the stored mirror moves once to the new layout.

- **Turning sign-in on signs out browsers that were let in without it** (`main/auth.cpp`, review F02): a WebSocket opened while sign-in was off kept full access (settings, devices, scripts, updates) after the owner turned sign-in on. Turning it on now signs every such socket out; the web UI shows the login. Saving "on" again changes nothing. Host check: `sh test/host/auth/run.sh`.

- **`System#Boot` rules and `zhac.on_boot` scripts run** (`main/main.cpp`, review F23): nothing on the wired hub sent the boot event, so neither ever fired. It is sent once per boot, after the event pump starts and after the scripts' load pass is queued (same Lua queue, so `on_boot` handlers register first). The boot log shows `boot event sent`.

- **A short manufacturer-specific frame is no longer read past its end** (`esp_zigbee_backend`, review F01): a 3-byte cluster command with the manufacturer bit had its TSN read from byte 4 by the retry filter. Every incoming-frame helper (retry filter, Default Response, genTime reply) now reads the header through one `zhc_zcl::parse_header()` that needs 5 bytes for a manufacturer frame; host-tested for every length 0–5.

- **Lua attribute handlers get the right value types** (zhac-main-core `lua_engine`, review F03): `zhac.on_attr_change` handlers received a number as `true`, `false` as an empty string (which Lua treats as true) and a text value as a number. They now get numbers, booleans and strings; a decimal value stays the raw ×100 integer, as in rules.

- **Saving one device option no longer forgets the others** (`main/device_options.cpp`): the web UI saves one option per call, and the store kept only the last call's JSON, so after a reboot only the last-saved option was re-applied from it (the shadow's own flash copy hid this for the older options). The call is now merged into the stored options.

- **HOBEIAN ZG-204Z keep_time / sensitivity can be set** (embedded-zhc): written as UINT8 like zigbee2mqtt (was ENUM8, which the sensor refused), with a picker of 30/60/120 s and low/medium/high instead of a text box; the same for the Fantem ZB003-X. A written text value such as keep_time "60" now shows at once (zhac-components `device_cmd`), since a battery PIR never reports it by itself. The sensor sleeps: the hub sends the write again as soon as it next wakes, so wave at it after pressing Set.

- **The hub page's Firmware (OTA) tab can list and install releases.** Two faults, both there since the page first offered releases (2026-09-20), so no S31 or P4 hub could update itself from GitHub:
  - The version list said "Could not reach GitHub from this browser (Failed to fetch)": the page's Content-Security-Policy (`main/spa_serve.cpp`) only let it connect to the hub, so the browser refused `https://api.github.com`. It is now allowed.
  - The download failed after GitHub's redirect: the asset URL redirects to a signed `release-assets.githubusercontent.com` URL of ~920 bytes, which did not fit esp_http_client's 512-byte request buffer ("Out of buffer"). `main/ota_update.cpp` now gives it 2048.
  - The first install of a release with this fix has to come over USB (zhac.org/flash, "erase" unticked); updates from the page work from then on.

- **Tuya ZY-N1 sound sensor (`_TZE204_r6kfl9ta`) no longer shows `dp_2` and `dp_12`** (embedded-zhc 61f3e0a): zigbee2mqtt leaves both datapoints out on purpose (DP2 sound frequency, always 0; DP12 a battery percentage on a USB powered device), and the hub showed them as raw rows. The hub now ignores them, and the old rows go away the next time the sensor reports them.
- **The hub's web page no longer loses its WebSocket after a command** (zhac-net-core 971ff87, `ws_server`): a reply and a broadcast could write to the same socket at once and corrupt the stream, so the page dropped and reconnected. Replies and broadcasts are now serialised per socket, a stalled send gives up after 3 s, and a socket whose send failed is closed once. Test build v2026100601-rc2 already carried it.
- **Switching a rule made on the hub on or off from the cloud dropped the cloud link** (I-1 of the remote-editing review): `rule.added` / `rule.updated` wrote the rule's name raw, and a name the hub page had cut inside a character (it takes names of any length; a Cyrillic name of 12 letters is enough) is invalid UTF-8, on which the cloud (Tomcat 1007) and every open hub-page tab closed the socket. The pushes now carry the row `rule.list` carries (escaped, UTF-8-safe, built in PSRAM, so a long rule full of quotes is no longer dropped by a 1 KB buffer either); zhac-components cuts names between characters and repairs stored ones on load; and zhac-net-core's send guard replaces any invalid byte that still reaches the hub page or the cloud with `?`.
- **A chunked REST upload blanked a script** (`curl -T -`, Transfer-Encoding without Content-Length): esp_http_server reports no length for it, so the empty body was saved over the script and answered ok. It now answers 411 and keeps the old text; `Content-Length: 0` still saves an empty script.
- **A script nested or recursing too deep no longer crashes the hub**: `components/lua_engine/CMakeLists.txt` includes zhac-main-core's `lua_limits.cmake` (`LUAI_MAXCCALLS=16`, pattern recursion 32; cjson nesting 16 with its depth setters and `cjson.new` removed), and `sdkconfig.defaults` sets TaskLua to 32 KB (PSRAM on the S31, internal RAM on the P4). A `script.check` of deeply nested text (the cloud could restart the hub with it while the script switch was off), deep `pcall` / `gsub` recursion, a long pattern or deep JSON now end in a Lua error. `tools/check_resolved_config.sh` expects the 32 KB, so an old local sdkconfig (8 KB) is caught: delete it, or run `idf.py set-target`, so the defaults apply.
- **Lua engine fixes picked up from zhac-main-core**: the task watchdog is fed between scripts at load and Apply; Apply restarts the `script.error` rate gate; the gate keys on the script being loaded or run (a forged `[string "…"]:` prefix no longer buys events) with a global budget of 17 events per 10 s; a CPU-budget kill reports "resume exceeded 50000 us budget" with the script's name and line (it was "invalid option '%l'"); the syntax check (`script.check`, the save check) allocates from PSRAM like the engine.
- **The hub page lost its WebSocket right after a command** (zhac-net-core `ws_server`, pinned in `release-manifest.json`): a reply and a broadcast could write to the same socket at once, so their frames interleaved and the browser closed the connection (seen as "WS client removed" right after `[zhc-send]`, then a reconnect). Replies and broadcasts now send under one lock. A client whose send fails is dropped while that lock is held, and its session is closed afterwards. A send to a stalled client gives up after 3 s instead of holding the web server for about 10 s.
- **`POST /api/device_state` (and `/api/device/attr/set`) answer 400 for a bad request** (`main/api_devices.cpp`): a malformed or black colour (`colour must be #rrggbb, not black`), a value of the wrong kind or a missing key or value now gets 400 Bad Request with that text instead of 500.

- **A P4 + C6 hub updating from its own Firmware page could install the C6 radio installer instead of the hub firmware** (`.github/workflows/release.yml`; the page side is www-spa `releases.js`): every release since v2026092601 published the installer's app-only image as `zhac-c6-rcp-installer-p4-rev1x-<tag>-ota.bin` beside the hub's `zhac-wired-p4-rev1x-<tag>-ota.bin`. The page offered any `-ota.bin` that fits the chip, GitHub lists the installer first, and Install took it, so the hub left the network until a power cycle rolled it back. The installer's app-only image is now published as `zhac-c6-rcp-installer-p4-rev1x-<tag>-app.bin`, so the Firmware pages already on hubs in the field cannot pick it. The merged `zhac-c6-rcp-installer-p4-rev1x-<tag>.bin` (what the browser flasher uses) keeps its name. S31 hubs were not affected.
- **A full-size (16,384-byte) script could not be read** over the WebSocket or REST (it answered "not found"), and the REST check read only 16,383 bytes; the WebSocket read sizes its reply to fit (a fixed buffer could cut escaped text into invalid JSON).
- **A REST save over 16,384 bytes now gets 413**; the hub used to store the first 16,383 bytes and say ok.
- **A REST script save or check whose upload stopped half way was taken as complete**: a receive timeout or a client that closed mid-upload ended the body there, and the cut text was saved over the stored script, announced as `script.updated` and answered `{"ok":true}` (`/check` judged it). Such a request now gets 408 (timeout) or 400, and nothing is written or pushed.
- **A rule error with a quote in it broke the reply**: the hub's error replies spliced the text into JSON unescaped, and the rule parser quotes what was typed (`invalid numeric literal 'x"y'`), so the Rules page and the cloud got no answer. Errors, and `rule.list` rows, are now escaped and UTF-8-safe (`json_buf.h`).
- **Two Tuya devices were the wrong kind of device** (embedded-zhc 7e0937c), the safety-relevant findings of the Tuya datapoint audit. **`_TZE200_vzekyi4c` is a smoke sensor** (zigbee2mqtt `TS0601_smoke_4` since 2022): the hub treated it as a motion sensor, so a fire would have shown up as "presence" with no smoke alarm. It now reports `smoke`, `battery_state` and `battery`. **`_TZE200_nw1r9hp6` is the Zemismart ZM85EL-2Z curtain motor** (zigbee2mqtt `TS0601_cover_3` since 2023): the hub treated it as a smoke detector, so moving the curtain raised `smoke`. It now works as a cover (open/stop/close, position, direction, limits, battery). If you own either, re-check rules that used the old keys.
- **LQI read ~10 for every device** (`esp_zigbee_backend`, new `esp_zb_lqi.h`): the LQI byte Espressif's 802.15.4 radio reports sits at 9–11 whatever the signal (esp-idf#17734), so a device next to the hub and one across the house both looked like dying links. The hub now derives LQI from the frame's RSSI, -100 dBm → 0 up to -36 dBm and stronger → 255, the 0–255 scale zigbee2mqtt users know (e.g. -47 dBm → 211, -94 dBm → 23). Applies to the S31 and to the P4 + C6 board; host test `test/host/test_lqi.cpp`.
- **Tuya Smart Air Housekeeper showed a raw `dp_20` row** (embedded-zhc c044372): datapoint 20 is formaldehyde and now shows as `formaldehyd` (µg/m³); temperature is in °C (was "C") and PM2.5 in µg/m³; PM2.5 readings above the sensor's 1000 µg/m³ range are dropped, as zigbee2mqtt does. The `dp_20` value saved before the update goes away with the next formaldehyde report (see Added).
- **Celsius shows as "°C" on every device** (embedded-zhc 1c2109a): 827 temperature units in 543 definitions (about half: Aqara/Xiaomi, EFEKTA, Sinopé, thermostat setpoints, …) were the bare "C", so the web UIs showed "25.4 C" and Home Assistant got "C" as the unit, which it does not accept for a temperature. Home Assistant may ask once to fix the long-term statistics of those sensors.
- **Tuya switches ignored "ON"/"OFF"** (embedded-zhc 0929e2b): the Tuya boolean datapoint encoder refused every string, so scenes made in the ZHAC mobile app (which store "ON"/"OFF") and MQTT clients sending words failed on Tuya switches with "no zhc converter". Boolean datapoints now take zigbee2mqtt's words (ON/OFF, LOCK/UNLOCK for child lock, or the datapoint's own labels) as well as true/false; TOGGLE is still refused, as in zigbee2mqtt. Nothing that worked before sends different bytes.
- **Aqara / Xiaomi devices, checked against zigbee2mqtt v26.105.0** (embedded-zhc 99df90b, zhac-components 9900845): on about 60 Aqara wall switches **"button lock" actually switched the relay to decoupled mode** (it wrote the decoupled register); button lock now exists only on the six plugs zigbee2mqtt offers it for, and the indicator flip writes the right attribute. The hub now answers Aqara's "reset?" and "leave" requests (61 models, QBKG11LM among them), decodes the newer 0x00F7 heartbeat (battery, device temperature, power-outage count, energy) on 111 definitions, keeps a legacy heartbeat that ends with a stray byte, no longer binds the Aqara cluster on the 11 models zigbee2mqtt doesn't, sets event mode at pairing on 25 switches and offers operation mode on all 52 that zigbee2mqtt does. WS-USC03, WS-USC04 and WS-EUK02 have their own definitions (they shared a sibling's and got the wrong operation-mode writes).
- **Sensors showed "last seen" tens of hours ago after a flash or a power cut** (zhac-components `zap_store` / `device_shadow`, branch `fix/last-seen-persist`). Last seen lived in RAM only; a reboot reloaded the value the device record had when it was last rewritten, usually 5 minutes after the previous boot. It is now saved every 10 minutes when it changed and on every restart and OTA, and a boot restores the newest saved value, so a hard reset loses at most 10 minutes. Attribute states are now also written on a restart or OTA (new `device_shadow_flush_now` shutdown handler, `main/main.cpp`) instead of losing up to 5 minutes of changes per device. The boot no longer rewrites every device record 5 minutes after start.
- **Tuya LCD sensors showed "connection lost" and no clock; many Tuya devices never got the time** (zhac-components fd85ae0, embedded-zhc b9e71bc): the hub never answered their gateway-status query, and answered time requests only for the 2 of 291 definitions that set a time format. It now answers the status query for every device and the time for all 327 devices z2m gives one. Verified on a `_TZE204_d7lpruvi` LCD sensor.
- **Colour lights now report `color_mode`** (embedded-zhc a1b56c5), as z2m does, for the ~600 lights on the shared colour converter (Tuya TS0505B among them).
- **Home Assistant bridge could run out of stack** (zhac-components 33145e4): 368 B were left of its 8 KB; now 12 KB, in PSRAM.
- **Device support checked against zigbee2mqtt v26.105.0 for the devices on the maintainer's own network, and what turned up along the way** (embedded-zhc 2e4a0a9, full list in its CHANGELOG): Aqara QBKG11LM now shows its on/off state (it was reported as `state_left`), power, energy, button action and a writable operation mode; Tuya switches and plugs that keep power-on behaviour on genOnOff 0x8002 showed `previous` as `toggle` and sent the wrong value for it; Moes BHT-002/BHT-006 thermostats reported `running_state` inverted, one ID was taken for a fan-coil unit, and room temperature was 10x low on two IDs; 33 Moes definitions were never matched (the registry count was hard-coded), among them the MS-104BZ and ZK-EU-2U, now ported in full; unrecognised Tuya TS0601 devices no longer show up as a "Lincukoo SZLR08" radar; Tuya TS0505B lights can be given a colour; Tuya TS0044 remotes list their 12 button actions and get the magic packet on pairing; Xiaomi JTYJ-GD-01LM/BW smoke detectors can run the self-test and set sensitivity; new definitions for the Tuya ZN231392 water/gas valve and the Tuya soil sensor `_TZE284_2nhqasjh`. Changes to what a device sends at pairing take effect after Configure.

- Tuya TS011F smart plugs showed no power monitoring: the definition decoded power, voltage, current and energy but never listed them, and scaled energy and power 10x too low. The Elivco LSPA9 (`_TZ3000_okaz9tjs`) now has its own definition, as in z2m: Tuya magic packet on configure, metering clusters bound, no reporting configured (that plug misbehaves with it), energy in kWh. Power-on behaviour uses the plug's three values (off / on / previous). Re-run Configure on an already paired plug (embedded-zhc 405920f).
- With more than roughly 25–35 devices, the device list stopped short without a word: `device.list` wrote every row into one 8 KB buffer and quit when it was full, so ZHAC Cloud never learned about the remaining devices (they could not be shown, used in automations or picked for a panel) and the local web UI's device table was cut off too. The web UI now gets the whole list in a buffer sized to the pool. ZHAC Cloud gets it in pages of at most 8 KB — `{"items":[…],"next_cursor":"0x…"}` in IEEE order, `next_cursor` left out on the last page — which the cloud's reconcile already follows; the IEEE cursor stays valid when devices join or leave between two pages (host test `main/test/host`).
- One `"` or `\` (or a control character) in a device's name, model or manufacturer made the whole `device.list` reply invalid JSON: the rows pasted the strings in unescaped, so the web UI's device table failed to load and ZHAC Cloud's reconcile stored no device at all. Row strings are now JSON-escaped (UTF-8 passes through unchanged); a name made of nothing but quotes or control characters is cut at a character boundary rather than overflowing the row.
- The hub rebooted every few hours: `ws_server_broadcast` (from zhac-net-core) asserted that only one task broadcasts, but here the event bus, the status tick and the log sink all do; two at once aborted (`assert failed: ws_server_broadcast … s_broadcast_task == nullptr`, read from the crash dump). The send loop is now serialized.
- Every device command the library encodes (switching, setpoints, Tuya writes) left this hub with ZCL transaction number 0: the encoder leaves a placeholder for the platform to fill, the ZNP bridge fills it, the esp-zigbee backend sent the frame as it came. Tuya devices take a frame carrying the number of the one before for a resend of it, and a Saswell valve given Monday–Friday in one Save echoed Tuesday–Friday with a different program than the one saved. Commands now take a number from the shared ZCL counter; replies built by the backend (genTime, default responses) keep the request's number.
- Configure or a setting change on a sleepy Tuya thermostat (Saswell SEA801) did nothing: the query or write waited ~7.7 s in the coordinator's indirect queue and expired before the valve polled (it checks in every ~20 min), so the schedule was never read and a new setpoint never arrived. Such frames are now held and resent when the device next transmits (shared `zhc_adapter` wake queue). The backend tells the adapter which devices sleep from the neighbour table (`rx_on_when_idle`), or from a battery power source for devices parented by a router. The log shows `[wake] … held for its next wake-up` and `[wake] … is awake -- resent …`.
- The v2026092205 release images were built against the previous `zhac-components` / `embedded-zhc` pins in `release-manifest.json`, so they lack the Tuya time-sync answer (0xEF00 cmd 0x24) that release lists. The pins now match the sources the bench build used; flash v2026092206 or later.
- The hub could not connect to ZHAC Cloud at all: the cloud client (`remote_client`, pulled from zhac-net-core) is switched by `CONFIG_ZHAC_REMOTE_CLIENT_ENABLE`, which only the net-core and mono Kconfig trees define, so every wired build compiled it out and the web UI hid the Remote card. The wired tree now defines the "ZHAC Remote (cloud link)" menu (on by default; the link stays idle until a URL and token are saved). With it on, three more faults showed: the client waited for a Wi-Fi got-IP edge that an Ethernet hub never produces after boot (fixed in net-core `remote_client`); every event reached the cloud wrapped twice (`{"event":..,"data":{"event":..}}`), so the cloud found no device in it; and events were mirrored only while a browser tab was open. Pushes now hand the relay the bare payload and go out whenever the relay is connected. Cloud commands run the same handlers as the local WebSocket, so the remote task gets the httpd worker's 12 KB stack (`CONFIG_ZHAC_REMOTE_TASK_STACK_KB`). Ported from net-core's `api_remote`, which the port had dropped: the link URL must be `wss://` (DS9: a `ws://` link would carry the token and device control in cleartext), URL/token/device id are length-checked (an over-long value used to save fine and then fail to load at every boot), and `remote.status` reports the state by name, so the Remote card shows "Connected" instead of a bare number.
- A sleepy Tuya thermostat (Saswell SEA801) showed only `local_temperature`: every bind, read and DATA_QUERY to it failed with `apsde_data_request … failed (1)` (the stack's buffer pool spent by frames still pending for the sleeping device), and the interview loop downgraded its late-path identity to unknown. Sends from a task now wait up to 4 s for buffers instead of failing at once; a Basic-read burst stops when the stack refuses to queue one; a device whose identity is already known is not read again; a device the decoder matches while the pool still says unknown is marked identified+matched on the spot (so the configure-while-awake kick fires); bind answers get 10 s (z2m's ZDO timeout) instead of 5 s.
- A re-paired battery device could stay without manufacturer/model: with several sleepy devices cycling through retries (each failed attempt is ~40 s of timeouts) the newcomer waited minutes for the single interview task and was asleep again by its turn. An announce now preempts the running attempt within 200 ms, so the device that just announced is interviewed while it is awake; the interrupted one goes back into the queue.
- A device that is joined but unknown to ZHAC (settings wiped, or it joined while the firmware was down) was never interviewed: joined devices do not announce again and this backend only created pool entries on an announce, so mains devices stayed "not in the pool" with no model. A frame from such a device now creates its entry and queues an interview, as the ZNP path does.
- Installing from the browser flasher wiped devices, rules and settings even without "erase": the merged release image pads the gap between partition table and OTA data with 0xFF, and that gap is the NVS partition. Releases now also publish the four parts (bootloader, partition table, OTA data, app); the flash page and the esptool instructions write only those regions.
- One press of a Tuya TS0044 remote arrived twice (`action = "1_single"` × 2, toggling a relay on and off): Tuya sleepy devices resend a command when no ZCL Default Response comes back and this backend answered nothing. Every unicast command that did not opt out is now acknowledged with a Default Response (the ZNP path's rule), and an identical resend within 1.5 s is dropped.
- A groupcast-only zone remote (MiBoxer FUT089Z, zones = groups 101–108) showed only battery and voltage: the coordinator was in no group, so its presses never arrived. The backend now registers endpoint 1 with Basic + Groups servers, joins groups 101–108 when the network is up (and every group a device is added to through ZHAC), reads its own membership back at boot (`coordinator endpoint 1 is in N group(s)`), and hands the groupcast's group id to the decoder so `zone` is synthesised. This is the "rank 1" path from `NATIVE_ZCL_GROUPS_DESIGN.md`; the TI ZNP path has no equivalent.
- MQTT published nothing after "connected" unless Home Assistant discovery was on: device updates only went through the HA bridge. Every update is now also published on `<root>/devices/<IEEE>/state` as `{"ieee","attrs":{key:value}}`, as the dual-chip S3 does.
- Saving a Lua script from the web UI failed with "Unsupported" (HTTP 405): the SPA and net-core save with `POST /api/scripts/<name>`, this port accepted only `PUT`. POST without `/run` or `/check` now saves.
- `groups_store` brought up to net-core's version: one recursive store mutex (created at boot via `grp_store_init()`), `grp_create()` allocates the id and saves under the lock (two concurrent creators could take the same slot), `group.list` holds the lock across its shared buffer. The port had carried the pre-lock copy.
- `zap_store_flush_now` is registered as a shutdown handler (as on the P4), so device-store writes still pending in the writeback cache survive a reboot from the UI or an update.
- A bind the device rejected (ZDP status other than success, e.g. binding table full) aborted the whole configure, so the steps after it never ran: a TS004F knob (ERS-10TZBVK-AA) never got its Tuya magic packet or the `operation_mode=event` write and stayed silent on this backend while it worked on the P4, whose ZNP path does not wait for bind answers at all. A rejected bind is now a warning (with the ZDP status) and configure carries on; a timed-out bind still fails and is retried when the device wakes.
- Configure reporting for 5–8 byte analog attributes (u40/u48/u56/u64, e.g. seMetering `currentSummDelivered` u48 on TS011F plugs) was rejected as an unsupported type, which failed the whole configure on every attempt. The pool's short address is also cross-checked against the stack's address map on every frame: a stale entry that still held an address a newcomer now uses made the newcomer's frames decode under the old device.
- A frame from a short address the pool did not know (a device that rejoined under a new address without an announce we saw) was dropped with only a diagnostics counter, so the device looked silent. The APS hook now resolves the IEEE through the stack's address map, refreshes the pool's short address and decodes the frame; genuinely unknown sources are logged (rate-limited).
- Configure (bind to the coordinator, reporting, Tuya magic / mode writes) of a sleepy end-device failed on every timed retry (1/5/30/120/600 s, then "giving up until rejoin"): each attempt had one 5 s window and the device was asleep. Any frame from a matched device whose configure is not DONE now re-queues configure while it is awake (rate-limited per device), and a rejoin announce re-queues it too, as the ZNP path's rejoin fast-path does.
- Rules were never stored: `main.cpp` never called `rule_store_init()` / `rule_store_flush_init()` (only the P4 main-core did), so the NVS namespace was never opened, every save failed silently and the UI still said "Rule saved" with nothing listed. Both calls added before `simple_rules_init()`, plus the shutdown flush.
- The coordinator answers `genTime` reads (attributes 0x0000/0x0007, UTC seconds since 2000 once NTP has run, UNSUPPORTED otherwise). Tuya remotes (FUT089Z, TS0044) and plugs read it right after joining and keep asking until they get a value; the remotes arm their button reporting on it. Same responder the P4 has had. ZDO answers (profile 0) no longer reach the ZCL decoder (`decode_frame failed cluster=0x8021` noise gone).
- Joining a sleepy Tuya remote (MiBoxer FUT089Z) never completed, and while its interview looped (10 × 30 s) no other device could join: the single interview task slept between attempts, so a Xiaomi sensor announcing meanwhile waited in the queue until it gave up and left. Now mirrors the ZNP path: a failed Active-Endpoints step assumes endpoint 1 and goes on to the Basic read (five back-to-back reads keep a frame queued for the sleepy child), any frame or rejoin from the device under interview ends the 30 s wait at once, and when another device announces the current one goes back into the queue and the newcomer is interviewed first.
- S31: internal DRAM exhausted ~10 s after boot (228 KB → 5 KB: Zigbee init 63 KB, Lua 57 KB, Ethernet 30 KB, httpd 22 KB, then task stacks) so `mqtt_client: Error create mqtt task` and any later task (OTA) failed. Task stacks + queues now live in PSRAM (`zhac_task.h`, TaskEventBus, TaskZigbee, TaskZbIv, httpd via `task_caps`), Lua small allocations go to PSRAM (`LUA_ENGINE_INTERNAL_SMALL_THRESHOLD=0`), mDNS task/memory, MQTT outbox/buffers and mbedTLS allocate from PSRAM. Boot log prints `int-heap after <step>` per init step.
- **`TaskEventBus` no longer burns a fifth of core 0 while idle**: the pump sleeps until a
  publish instead of polling every 20 ms (shared `event_bus_pump_run`).

- **String attributes showed the previous push's JSON text** (first seen on an Aqara
  WXKG01LM button: `action` read `{"event":"attr.changed",...`). The shadow's string field
  holds up to 48 bytes with no terminator; the WebSocket push and the device state built the
  JSON straight from it, so ArduinoJson read on into the stack. Every site copies into a
  terminated buffer now.

- **Boot loop on the first live boot of the DIY-pass firmware.** `ntp_cfg_init()` (the
  DHCP time-server switch) ran before `eth_start()`, i.e. before the TCP/IP thread existed,
  and `esp_sntp_servermode_dhcp()` asserted in `tcpip_callback` two seconds into every boot.
  It now runs right after `eth_start()`, still well before the first lease lands.

- **S31: the web UI had no live data — every WebSocket handshake failed.** IDF v6.1-beta1
  hashes `Sec-WebSocket-Accept` through PSA, its mbedtls port drops the software SHA-1 when
  the hardware SHA driver is on, and that driver cannot set up SHA-1 on the S31
  (`httpd_ws: Failed to setup SHA-1 operation` on every connect; `ws_clients` stayed 0, the
  Info page showed only its Help card). `sdkconfig.defaults.esp32s31` now sets
  `CONFIG_MBEDTLS_HARDWARE_SHA=n`; the P4 builds on IDF 6.0 keep both and are unaffected.

- **Status JSON carried stack garbage as the MQTT client id**, so the web page could not
  parse `/api/status` and showed the hub as unreachable. ArduinoJson keeps a `const char*` by
  reference; the status builder handed it a field of a `const` local that died before
  serialisation. It copies now. Broker URL, root topic and client id read from NVS are also
  checked to be printable ASCII (an empty client id falls back to the MAC-derived default).

### Changed

- **MQTT settings handling moved to the shared `mqtt_gw_cfg`** (zhac-components); same
  behaviour, one implementation with the single-chip build.

- **Home Assistant: thermostats, covers, locks, fans and buttons become their own entity
  types**, and battery devices turn unavailable after a day of silence (zhac-components
  `ha_bridge`). Soft-deleting a device now removes it from Home Assistant too.

- **Rule pushes come from the rule engine, not the transport.** `rule.added` / `rule.updated`
  / `rule.deleted` are built from the `RULE_CHANGED` event, so a rule created, edited, toggled
  or deleted over REST or by a backup restore now updates open Rules pages and the cloud relay;
  before, only WebSocket edits did.

- **Device rename, delete and permit join go through `device_cmd`** (zhac-components). Rename
  now reloads the rule engine's name table (before, a renamed device silently stopped matching
  its rules until reboot) and still tells Home Assistant. Delete has one contract: soft asks
  the device to leave and hides it (name kept for a rejoin); `hard` also wipes the pool slot,
  shadow, converter caches and stored row. Before, soft only dropped the pool entry, so the
  device stayed joined and came back. The join-window deadline moved out of `radio_state`
  into the shared service; `zigbee_leave_req` is now a real backend entry point.

- **Every attribute write goes through `device_cmd`** (zhac-components): REST, WebSocket,
  MQTT / Home Assistant commands and collection fan-out now share one implementation, so they
  accept the same value types, answer with the same words, and all mirror the command into the
  shadow (collection fan-out and REST did not before).

- **Storage faults no longer erase the owner's data.** When the NVS partition cannot be
  initialised at boot (no free pages, format version change) the hub used to erase it
  silently: devices, rules, names, passwords gone. It now boots locked and empty instead:
  sign-in forced on with a serial-only token, status `storage_error: true`, and Settings offers
  "Erase storage and restart" (`system.storage_reset`, WebSocket) so the erase happens only
  on the owner's word. Architecture review A3.

### Fixed

- **Architecture review (2026-09-20) quick fixes.** Release manifest pins the pushed
  `feat/diy-readiness` commits (the old pins lacked `ha_bridge`, so a tagged build could not
  configure). Sign-in fails CLOSED when its storage cannot be opened: token in RAM, printed on
  the serial console, password set-up refused (`503 storage_error`, status
  `auth_storage_error`) — it used to boot with sign-in off. `GET /api/devices` copies the pool
  under its lock and sends from the copy; the REST attribute setter releases the lock before
  the radio dispatch. The REST device list carries decimals (`VAL_FLOAT` ÷ 100). The
  post-update health check also requires the event dispatcher task and readable sign-in
  storage.

### Added

- Releases now ship the ESP32-S31 image (`zhac-wired-s31-<tag>.bin`, offset 0, plus the `-ota.bin`) built on IDF v6.1 next to the P4 image; CI builds the S31 on every push. The browser flasher at zhac.org/flash/ installs it. README rewritten around the S31 board: buy, flash from the browser, open zhac.local.
- **Status LED.** The board's addressable RGB LED (`CONFIG_ZHAC_STATUS_LED_GPIO`, 60 on the
  S31 dev board, off on boards without one) blinks green while the join window is open and
  flashes blue on Zigbee traffic (a report, a raw frame, a join).

- **`diag.tasks` + a Tasks card on the Diag page**: every task with its CPU share over the last
  five seconds, the core it is pinned to, priority and stack headroom, so "core 0 sits at 25 %"
  gets a name. `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID=y` supplies the core.

- **Time from the router.** When no time server is named, the hub asks the router for one
  (DHCP option 42) and uses it before `pool.ntp.org`; status reports it as `ntp_dhcp_server`
  and the Settings Time card says so. A hub on a network without internet access then keeps
  its clock across power cuts with no configuration. Rows of `device.list` carry `model_id` and `known`.

- **The first claim of a hub is bounded.** A hub without a password let the first visitor set
  one at any time, so an unclaimed or reset hub belonged to whoever found it weeks later.
  Set-up now answers only in the first ten minutes after power-on (`403 setup_closed` after,
  status `auth_setup_secs_left`); the web UI explains and asks for a power cycle. Shared
  helper `zap_setup_window.h` in zhac-components, so net-core behaves the same.

- **A time server you can choose** (Settings, Time; `settings.set {"ntp_server"}`). A hub
  without internet access can use one on its own network, so its clock returns after a power
  cut without anyone opening the web UI. Empty means the public default, and status reports
  the server as `ntp_server`.
- **`time.set {epoch}` for a hub without internet access.** No board has a battery-backed
  clock, so an offline hub had no time and its schedules never ran. The web UI now hands over
  the browser's clock when status says `clock_set: false`. The hub takes it only while its own
  clock is unset, so a browser never moves a clock that SNTP has set. WebSocket only.
- **Over-the-air updates.** WS `ota.update {url}` downloads a release's `-ota.bin` over
  HTTPS (server certificate verified) into the idle slot and reboots into it; the web UI's
  OTA page drives it and shows progress. With `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` a new
  image that dies within its first minute is rolled back.
- **The web UI is embedded in the app image** (`tools/pack_spa.py`, served gzip-encoded by
  `spa_serve.cpp`, with a Content-Security-Policy header and cache headers that make an
  update show at once). An OTA update now carries firmware and UI together.

- **MQTT works on this build, and Home Assistant discovery with it.** The build used to
  link mqtt_gw's HAP shim — publishes went nowhere and the status always said disconnected.
  It now links the real client (`ZHAC_MQTT_GW_LOCAL_CLIENT`), keeps the broker settings in
  NVS `mqtt_cfg` (they used to vanish on reboot), starts it on Ethernet link-up, feeds
  inbound messages to `Mqtt#` rules and Lua `zhac.on_mqtt`, and runs `ha_bridge` for Home
  Assistant (Settings → MQTT → Home Assistant discovery).
- **A missing or wrong radio firmware no longer boot-loops the hub.** With no `ot_rcp` on
  the C6 (a new Guition board ships Wi-Fi co-processor firmware), OpenThread's spinel
  driver aborts during radio start. A boot guard in no-init RAM now spots that the previous
  boot died within 30 s of starting the radio, skips the radio on the next boot, keeps the
  device pool and web UI up, and reports `radio_error: "radio_crashed"` in status. A reset
  retries.
- **ESP32-C6 radio image.** `tools/build-rcp.sh` builds Espressif's stock `ot_rcp` with
  `rcp/sdkconfig.defaults` (spinel UART on the module's former SDIO traces) into one file
  for offset 0x0; releases attach it as `zhac-rcp-c6-<tag>.bin`. README documents flashing
  it once through the C6's own header — the P4 cannot, as neither the C6's UART0 pins nor
  its BOOT pin reach the P4 on this board.
- **Release images.** Every `v*` tag builds the P4 firmware and attaches one merged
  `zhac-wired-p4-rev1x-<tag>.bin` (flash at offset 0x0) plus `SHA256SUMS` to the GitHub
  release, with flashing instructions in the notes. The browser flasher in `zhac-docs`
  picks the latest one up. The `rev1x` in the name is the P4 silicon family it boots on.

### Changed

- **A new firmware is kept because it works, not because a minute passed.** After an update the
  image was marked good on a 60 s timer, so a build whose web server or radio never came up
  stayed. It is now kept only once storage answers, the web server is up and the Zigbee radio
  is no worse than before the update (an unplugged cable is deliberately not a reason to go
  back); unmet after ten minutes it rolls back by itself, and the previous firmware then
  reports why in status (`ota_rollback_reason`) and on the OTA page. Status carries
  `ota_state` (`pending` / `verified`), and a second update is refused during the trial.
- **Releases are rebuildable from the tag alone.** CI and the release build used to check
  every sibling repository out at its moving default branch, so an image could only be
  reproduced as long as those branches had not moved. `release-manifest.json` now pins each
  sibling to a commit, both workflows check them out there, `tools/bump_siblings.sh` moves the
  pins, and each release ships the manifest plus a `sources-<tag>.txt`. The release also writes
  the tag into `version.txt`, so the firmware reports the tag as its version instead of a bare
  hash (which made the browser flasher offer every release as an update), and it fails when the
  web UI is missing from the image rather than shipping a hub that answers "web UI not built".
- **`CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT` moved to `sdkconfig.defaults.esp32s31`.** Only
  IDF v6.1 knows the symbol; on v6.0 it made CI's unknown-symbol check fail for the P4.

- **Partition table: two 6 MB OTA slots replace the single `factory` slot, and the 7 MB
  `spa` SPIFFS partition is gone.** Boards on the old layout need one full USB flash. The
  merged release image shrinks from 15.8 MB to about 4.5 MB.
- **The partition table moves from 0x8000 to 0xC000**, giving the bootloader 40 KB. With app
  rollback on, the P4 bootloader had 480 bytes to spare. `nvs` moves to 0xD000; the app
  slots stay where they were. Local builds: delete an old `sdkconfig` or run
  `idf.py reconfigure`, or the app will look for the table at the old address;
  `tools/check_resolved_config.sh` now catches that.

### Security

- **The REST and WebSocket APIs require sign-in, by default.** Ported from the dual-chip
  S3 (`auth.cpp`): a fresh hub asks the first visitor for the admin password
  (`/api/auth/setup`), the password is exchanged for the 32-hex API token
  (`/api/auth/login`), every REST route except `/api/status` and the login pair checks
  `X-Api-Key`, WebSocket clients must send a first `auth` message, and five failures a
  minute lock a peer out. Before this the whole API — Lua, rules, device control, reset —
  was open to anyone on the LAN (review 2026-09 tracked divergence). A stored "auth off"
  from Settings still wins; `CONFIG_ZHAC_API_AUTH_DEFAULT_ENABLED` sets the fresh default.

### Fixed

- **Decimal writes.** `device.attr.set`, `/api/device/state` and collection commands accept
  `21.5` (they answered "value must be bool / number / string"); the converter scales it, an
  integer-only converter refuses it as "no zhc converter", and the shadow mirrors it ×100.

- **CI and release builds failed on a clean runner.** `components/lua_engine` and
  `components/lua_cjson` compile `zhac-main-core`'s sources in place, and neither workflow
  checked that repo out, so CMake stopped at configure. Both workflows fetch it now, and the
  README lists it with the other siblings.
- **Status reports `clock_set`**, so the web UI can say when scheduled rules are waiting for
  the time (the rule engine now holds them until SNTP has set the clock).
- **A device's "last seen" always showed "—", and cron rules ran on a 1970 clock.** The
  board has no RTC and nothing ever set the time. The hub now starts SNTP (pool.ntp.org,
  as the dual-chip build does) on its first IP address, stores "last seen" as wall-clock
  time like the dual-chip build, and sends it with each attribute event so the web UI
  updates it live. Until the first sync it shows "—" as before.
- **The RCP UART pin prompts had the C6 side swapped.** The SDIO map puts C6 GPIO20 on
  P4 GPIO14 (the P4's RX), so the C6 transmits on 20, not 21. Values were unaffected; the
  help text now matches the image `tools/build-rcp.sh` builds. Unconfirmed on hardware.
- **The router listed the hub as `espressif`.** The DHCP request now carries the mDNS
  hostname (`zhac` by default), so the router's client list shows it — the fallback for
  phones that cannot resolve `zhac.local`.
- **The web UI showed raw IEEE addresses instead of device names.** `device.list` rows
  carried the name only as `friendly`; the shared UI reads `name`, as the dual-chip build
  sends. Both keys are sent now.
- **Temperature, humidity, power and every other decimal value never appeared.** Float
  attributes are stored ×100 and tagged `VAL_FLOAT`; `device.get` and the `attr.changed`
  push only handled int/bool/string, so they were dropped. They are divided back at the JSON
  boundary now, as the dual-chip encoder does.
- **Settings showed every toggle off and the MQTT fields blank.** WS `status.get` sent only
  diagnostics. It now shares one builder with REST `/api/status` and adds `sku: "wired"`, so
  the UI can also hide Wi-Fi and cloud-uplink controls this build does not have.
- **A device name containing a quote blanked the Devices page** (the list is built with
  `snprintf`, not a JSON writer). `device.rename` now rejects quotes, backslashes and control
  characters.
- **`GET /api/rules` overflowed the HTTP worker stack by 11×.** `handle_get_rules`
  kept `RuleSlot slots[ZAP_MAX_RULES]` — 256 × 536 B = 137 KB — as a local on
  the 12 KB httpd worker, on the unauthenticated REST surface; the frame
  overflowed on entry. The slots now come from PSRAM (internal heap as the
  fallback), the same allocation `cmd_rule_list` in `ws_bridge.cpp` already used.
  Same fix in zhac-mono-core, which carries the identical copy. (Review 2026-09,
  WC-02.)
- **The esp-zigbee SDK lock was never taken.** The lib makes
  `esp_zigbee_lock_acquire()` mandatory around every SDK call made outside a
  stack callback; this backend had zero call sites while issuing APS sends, ZDO
  requests, bind/unbind, permit-join and formation from httpd, the interview
  task, the configure worker, the event-bus task and the main task against the
  running mainloop. New `esp_zb_lock.h` wraps the lock in an RAII guard that is
  a no-op on the stack task (callbacks already hold it), re-entrant per task,
  and bounded (2 s — a wedged stack surfaces as a failed request, not a wedged
  httpd worker). Applied at the APS send funnel (`esp_zb_af_send`), the three
  ZDO interview requests, bind/unbind, Mgmt_Leave, open/close network, the PAN
  probe and the explicit formation/initialisation kicks. Locks are released
  before every wait on a step/bind semaphore, since the callbacks that post
  them need the lock to run. (Review 2026-09, WC-01.)

Initial firmware. The `esp32s31` target runs on hardware (network formation, pairing
and decode of a real device, ZCL groups, permit-join, live web UI); the `esp32p4`
target builds but has not run on hardware yet.

### Changed (docs)

- **README rewritten for first-time users**: per-target status that matches reality,
  a board matrix, a silicon-revision check to run before flashing a P4, and a first-boot
  section (`http://zhac.local`, permit join). The old text still described Phase 0
  ("no radio, nothing verified").

### Changed

- **Device library brought current with zigbee-herdsman-converters v26.101.0.**
  `embedded-zhc` is resolved by sibling path (`EMBEDDED_ZHC_PATH`), not pinned, so this
  is a rebuild rather than a code change here — but it is worth recording what the
  firmware now carries, because two of the changes alter decode behaviour for devices
  this board already talks to:
  - **A Tuya on/off datapoint wire-typed as ENUM now decodes.** The datapoint decoder
    previously required the raw value to be exactly `Bool` and silently dropped anything
    else; Tuya firmwares ship the same logical datapoint as BOOL on one batch and ENUM on
    another. Nine definitions covering TRV601 / TRV602 / TS0601_thermostat_1 were affected.
  - **`action_duration` is no longer suffixed by endpoint** on multi-endpoint devices, so
    it arrives under the name the definition and z2m both use.
  - Two Mazda TRV definitions were reading one element past the end of their datapoint
    table on every lookup miss.
  - 42 new device definitions across the v26.99.0 and v26.101.0 windows; the library is
    now 5847 definitions over 387 vendors.

  Both targets rebuilt clean against it — `esp32s31` (IDF v6.1-beta1) at 0x37e1c0 bytes,
  42% of the app partition free, and `esp32p4` (IDF v6.0). Not yet re-run on hardware.

### Added

- **Repo skeleton targeting `esp32p4`** — 16 MB flash, single `factory` app slot, no
  `phy_init` partition (it holds Wi-Fi PHY calibration data, meaningless in a build with no
  radio on the host). PSRAM mandatory, with `SPIRAM_RODATA` and external BSS placement.
- **Chip configuration taken wholesale from `zhac-main-core`** — the config validated on
  ZHAC P4 hardware. All eight chip-critical settings now resolve identically: revision
  family, `SPIRAM_MODE_HEX` @ 200 MHz, 360 MHz CPU (IDF would default to 400), QIO flash
  @ 40 MHz (IDF would default to DIO @ 80 MHz), 16 MB.
  - **`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y` + `CONFIG_ESP32P4_REV_MIN_0=y`.** P4 has two
    incompatible revision families — v0.x–v1.x and v3.x — and that first symbol picks
    which one the binary targets. A binary built for one will not boot on the other.
    Accepted range is v0.0–v1.99, covering both ZHAC P4 boards (Guition
    JC-ESP32P4-M3-DEV v1.x, confirmed 2026-08-14; WT0132P4-A1 bench rig v1.3), so one
    build serves both. Neither is targetable by the v3.x family at all.
  - Setting `REV_MIN_0` **without** the gate is silently useless: kconfgen knows the
    symbol but cannot select it, so it drops to the default `_301` with **no warning at
    all**, not even "unknown kconfig symbol". Verified by experiment.
- **`tools/check_resolved_config.sh`** — asserts what the config *resolved to*, not what
  was requested. There are two ways a `sdkconfig.defaults` line can do nothing and only
  the first is noisy: an unknown symbol (warns) versus a known-but-unselectable one
  (silent). Grepping build output catches only the former. Verified both directions.
- **Wired Ethernet (`eth.cpp`)** — internal EMAC plus an external IP101 PHY over RMII, with
  `esp_netif` and the DHCP client. Exposes `eth_start()`, `eth_link_up()` and
  `eth_get_status(NetStatus*)`.
  - The PHY power-enable GPIO is driven high and allowed to settle *before* the PHY is
    probed. Skipping this makes SMI reads return all-ones and PHY detection fail with a
    misleading "no PHY found".
  - `REF_CLK` is sourced from the PHY (`EMAC_CLK_EXT_IN`). It must stay that way: with PSRAM
    enabled the EMAC and PSRAM share the MPLL, and at 80 MHz PSRAM speed no integer divisor
    produces 50 MHz within tolerance, so `EMAC_CLK_OUT` fails EMAC init outright.
  - `NetStatus` carries link, IP, netmask, gateway, MAC, speed and duplex — and
    deliberately no SSID or RSSI field, so Wi-Fi assumptions cannot survive in callers.
- **Board pins as Kconfig** (`Kconfig.projbuild`) for the Guition JC-ESP32P4-M3-DEV. The
  Phase-1 radio pins are declared now, unused, so the board wiring lives in one place.

- **mDNS discovery** (`net_discovery.cpp`) — `<hostname>.local` plus an `_http._tcp`
  service record. Hostname is `CONFIG_ZHAC_MDNS_HOSTNAME` (default `zhac`); two units on
  one LAN collide and mDNS renames one, so the boot log is authoritative, not the config.
  A failed service record degrades to name-resolution-only rather than aborting.
- **The mono-core control surface**, ported: REST (`/api/devices`, `/api/rules`,
  `/api/scripts`, `/api/system`, `/api/groups`, `/api/remote`, `/api/status`), the WS
  bridge, the SPA catchall, `sys_state`, `log_ring`, `device_options`, `groups_store`,
  MQTT and the metrics exporter — plus the `hap_master`/`hap_slave`/`mono_bridge` shims
  that turn the dual-chip SPI link into direct calls.
- **`components/zigbee_pool`** — compiles just `zigbee_pool.cpp` and
  `zigbee_diagnostics.cpp` out of the sibling `zigbee_mgr`, giving a real device pool and
  diagnostics ring with no ZNP in the binary. `zigbee_mgr` itself REQUIREs `znp_driver`
  and makes ~41 direct `znp_*()` calls, so it cannot be pulled in whole; those two files
  have zero.
- **`/api/net/status`** — wired-native link, speed, duplex, IP, gateway, MAC, hostname —
  alongside a `/api/wifi/*` compatibility shim so the shared `www-spa` runs unmodified.
  The shim reports `mode="eth"` with an empty SSID and `rssi=0`, `scan` returns an empty
  list, and the write routes answer **501** (not 404: 404 reads as "wrong route", 501 as
  "this build cannot do that"). Mirrored on WS as `net.status` plus `wifi.*` aliases.
- **`radio_state.{h,cpp}`** — `radio_present()` / `radio_ok()` derived from the
  `device_backend` registry, replacing mono's direct `zigbee_mgr_crashed()` calls. Both
  are false in Phase 0 and start reporting the real backend in Phase 1 with no change at
  the call sites.
- **`tools/check_sku_invariants.sh`** — makes the three deliberate omissions
  build-breaking. Matches on usage (`#include`, symbol calls, `CONFIG_` symbols) and
  strips comment lines first, so the comments documenting each absence do not trip the
  guard explaining them. Verified in both directions: passes clean, and catches a planted
  `#include "esp_wifi.h"` / `znp_driver_init()`.
- **CI** — sibling checkouts laid out side by side, the guard, an `esp32p4` build, and a
  job that fails on `unknown kconfig symbol` (see below).

- **Shaped for a second SoC**, ahead of an ESP32-S31-solo SKU (its own 802.15.4 radio
  replacing the C6, RGMII instead of RMII). Pure refactor of the P4 build — the resolved
  `sdkconfig` is **byte-identical** to before it, and the only binary delta is +290 bytes
  of `.text` from splitting a translation unit, with **no DRAM or PSRAM change**.
  - `sdkconfig.defaults` split into a target-neutral base plus
    `sdkconfig.defaults.esp32p4`, which ESP-IDF applies automatically afterwards
    (`tools/cmake/kconfig.cmake:182`). The base file must exist even if empty — per the
    IDF docs the per-target file loads *"if and only if"* it does.
  - Ethernet split into target-neutral plumbing (`eth_common.cpp`: netif, DHCP, events,
    status) and one board implementation behind `board_eth_new()` (`board_eth.h`), picked
    by `IDF_TARGET` in `main/CMakeLists.txt`. Selecting by file rather than by `#if` means
    a build for one target cannot compile the other's code. An unrecognised target fails
    at CMake time with a message naming what to add.
  - `eth_get_status()` now reports gigabit link speed rather than collapsing anything
    non-100M to 10 — the S31 has a gigabit MAC.
  - CI is a target matrix with the IDF version pinned **per row**; the S31 row is present
    but commented, with the two toolchain blockers recorded.

### Notes

- **No radio in this phase, by decision.** The Zigbee stack arrives in Phase 1 as
  `esp_zigbee_backend` (`esp-zigbee-lib` on the P4 in `ESP_ZIGBEE_RADIO_MODE_UART_RCP`,
  driving a C6 running stock `ot_rcp`). Building the legacy CC2652/ZNP path here would mean
  debugging and then discarding a radio this SKU will never ship.
- **No Wi-Fi, ever, in this repo** — `esp_wifi` is absent from every `REQUIRES` list.
- Supersedes the 2026-05-27 Path-A decision in `extra/docs/ZNP_API_SURFACE_C6_PORT.md`
  **for this SKU only**; that record still governs the flagship line.
