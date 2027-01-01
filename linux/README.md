# ZHAC on Linux

The hub as a Linux program: the same code, web page, rules and API as on the boards. The Zigbee radio is a USB stick
with TI's Z-Stack 3 coordinator firmware: 3.x.0 (CC2652P, CC2652R, CC1352P) or 3.0.x (CC2538). Work in progress, not released.

## Build and start

```sh
( cd ../../www-spa && npm ci && npm run build )
. ~/.espressif/v6.0/esp-idf/export.sh
idf.py --preview build
ZHAC_HTTP_PORT=8080 ZHAC_RADIO=/dev/serial/by-id/usb-... build/zhacd.elf ~/zhac-data
```

The argument is the folder for the hub's data (made when missing). The page is at `http://<this computer>:8080/`
(`http://localhost:8080/` on the computer itself, where the hub's name may not work), and the hub tells the network its name: `http://zhac.local:8080/`, or `zhac-2.local` when there is a `zhac` already. The name can be
changed in Settings.

| Variable | |
|---|---|
| `ZHAC_HTTP_PORT` | the port of the page; 80 when not set |
| `ZHAC_RADIO` | the stick's port; the hub opens no other. `auto`: the port in `/dev/serial/by-id` whose name says it is a Zigbee stick, else the only port there is. Not set: the hub runs without Zigbee |
| `ZHAC_WIFI` | `auto` or an interface such as `wlan0`: the hub manages this computer's Wi-Fi, see below. Not set: it leaves the network alone |
| `ZHAC_RADIO_TRACE` | any value: every message to and from the stick in the log (without stored items, one of which is the network key) |

"Restart hub" ends the program with code 75, and so does a port that another program uses; whatever started it has to start it
again.

## In Docker

`./docker.sh` builds the image `zhac:dev` (Debian). `./docker.sh arm64` builds `zhac:dev-arm64` for 64-bit ARM boards on an
ordinary PC. Start it:

```sh
docker run -d --name zhac --restart unless-stopped --network host -v zhac-data:/data \
  -v /dev:/dev:ro --device-cgroup-rule 'c 166:* rw' --device-cgroup-rule 'c 188:* rw' \
  -e ZHAC_RADIO=/dev/serial/by-id/usb-... zhac:dev
```

The page is at port 8080. The two rules open USB serial ports and no other device; the whole `/dev` is there so that the
hub finds its stick again after it was plugged out and in. The hub runs as user 1000 with group 20 (`dialout` on Debian
and Ubuntu); where the port belongs to another group, add `--user 1000:<its number>`. A folder in place of the volume has
to belong to user 1000.

Neighbour hubs (Settings) find this hub on any port, and take its address as `192.168.1.21:8080`. Boards with v2026123101 or
older know port 80 only: they need an update to be in a group with a hub on another port. The package below uses port 80.

## As a package

`./docker.sh [arm64]`, then `./package.sh [amd64|arm64]` make `zhac_<version>_<arch>.deb` for Debian 12, Ubuntu 22.04 and what
is made of them (Armbian, 64-bit Raspberry Pi OS), or newer:

```sh
sudo apt install ./zhac_*.deb       # starts now and with the computer; the page is at port 80
sudoedit /etc/default/zhac          # the stick, the port of the page
sudo systemctl restart zhac
journalctl -u zhac                  # its log; the first start prints the API token, so do not share it as it is
```

It runs as the user `zhac`, which may open serial ports and port 80 and nothing else. The data are in `/var/lib/zhac` and stay
there also after `apt purge`, because the network of every paired device goes with them.

A lost password: enter a wrong one five times, restart the hub (`systemctl restart zhac`), and its log has the API token, which
signs in too.

## Wi-Fi

With `ZHAC_WIFI` the hub does through NetworkManager (`nmcli`) what it does with the Wi-Fi chip on the boards: Settings > WiFi
finds and joins networks. A new hub without a network for 30 seconds after its start (one that had a network before: 15 minutes)
becomes the open access point `ZHAC-XXXX` with the page at `http://192.168.4.1/`, for half an hour at most. It closes when a
network is there, and while the hub tries to join one. Meant for a computer that is only a hub. The user the hub runs as needs NetworkManager's
permission (polkit). While the hub joins a network, whoever is signed in to this computer can see the Wi-Fi password in the
list of processes. Not tried on a real access point yet.

## What a power cut does

What was saved stays: every change is written to a journal first, and the next start finishes what was cut off. Only a script
may be the one before the last change when the power goes within seconds after it, never half of one. A full disk does not
stop the saving; when the disk refuses it (read-only, worn out), the page says that changes are not being saved. A hub that
starts from a folder it cannot write works with what was saved last, and every change is gone after the next start; it refuses
to make a new Zigbee network, to take one over from another hub, to reset the network and to erase the storage.
To put back a copy of the data, stop the hub and replace the whole folder.

For the day the card dies: Settings > Backup makes the full backup, everything the hub keeps in one encrypted file. A new
hub takes it there too; with the same stick the devices go on without pairing. A backup of a board is refused, and a board
refuses this one: a board has the network in its own storage.

A part of the hub that hangs ends the hub after three minutes, and it starts again, with the reason in its log. A script that
makes it hang at every start is held back from the third start on, with all the others; the page says so, and names it if it
hung while it was loaded. Change or delete it, then press Apply.

Most small boards have no battery for their clock: without internet they start with the time they saved last, hours behind.
The hub does not go by that. Its schedules wait until the system has the time from the network, or until a browser opens
the page and lends its own. A time that somebody set by hand (`date -s`) counts as unknown too: open the page once.

`test/powercut.mjs` makes the storage as it would be after a power cut at any moment and starts the hub on it.

## The network is on the stick

Keys, children and counters are in the stick's memory; the hub keeps only which network is its own. So:

- An empty stick gets a new network.
- A stick with a network the hub did not make is left alone, whoever made it. The page says so. "Factory reset Zigbee"
  in Settings erases it and makes a new one.
- When the hub's own network is gone from the stick, as after an update of the stick's firmware, the hub does not make
  another by itself: every device would have to be paired again. The same button does it.
- After a stick was plugged in or changed the hub starts again by itself. With a fixed name in `ZHAC_RADIO` only if the new one
  appears under the same name.
- The user the hub runs as needs access to the port (usually the group `dialout`). Stop every other program that uses
  the stick.

Not there yet: updates of device firmware, install codes, another channel or key for a
running network, the noise scan, taking over a network from Zigbee2MQTT or ZHA.

## Tests

```sh
node test/smoke.mjs build/zhacd.elf                      # the hub without a radio
node test/clock.mjs build/zhacd.elf                      # a computer without a battery for its clock, after a power cut
node test/radio.mjs build/zhacd.elf                      # with a made-up stick and one device (test/fake_stick.py)
node test/mqtt.mjs build/zhacd.elf                       # with a made-up broker: Home Assistant, commands, rules
node test/wifi.mjs build/zhacd.elf                       # with a made-up nmcli (test/fake_nmcli.mjs)
node test/hubs.mjs build/zhacd.elf                       # two hubs in one group, each on its own port
node test/backup.mjs build/zhacd.elf                     # the full backup of one hub on another
node test/powercut.mjs build/zhacd.elf 40                # 40 power cuts, and a disk that refuses a page now and then
node test/readonly.mjs build/zhacd.elf                   # a data folder that cannot be written (not as root)
node test/hang.mjs build/zhacd.elf                       # a part or a script that hangs, a paused hub: four minutes
components/freertos/test/run.sh                          # tasks, queues, locks on Linux threads
components/espressif__esp-zigbee-lib/test/run.sh         # the stick's protocol
```

Two more look for input that brings the hub down: `test/frames.mjs` sends frames no sane device sends, from sixteen
models whose formats are the most involved, and `test/nonsense.mjs` calls every command and route of the API with
wrong values (run it without a network: some of them call out). They say most about a program built with
`SANITIZE=address,undefined` in the environment, which stops at the first bad memory access and reports undefined
behaviour. `SANITIZE=thread` reports what two tasks use at once (start it with `setarch -R`); single flags and
pointers set once at the start are in there too, as on the boards. Keep such builds in folders of their own.
