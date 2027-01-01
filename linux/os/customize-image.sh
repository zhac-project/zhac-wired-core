#!/bin/bash
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Makes an Armbian image (Debian, minimal) into a hub. Armbian's build runs it inside the new system as root, with
# os/overlay and the package at /tmp/overlay: https://docs.armbian.com/build-framework/user-configurations/
set -eu
export DEBIAN_FRONTEND=noninteractive
overlay=${ZHAC_OVERLAY:-/tmp/overlay}

# dnsmasq-base gives out addresses on the set-up network, polkitd lets the hub (not root) use NetworkManager. The hub's
# schedules wait until somebody has set the clock.
apt-get update
apt-get install -y --no-install-recommends network-manager dnsmasq-base polkitd systemd-timesyncd unattended-upgrades
rm -f /etc/netplan/*.yaml
cp -r "$overlay/etc/." /etc/
chmod 600 /etc/netplan/*.yaml   # netplan complains otherwise
for unit in systemd-networkd.service systemd-networkd.socket systemd-networkd-wait-online.service; do systemctl disable $unit || true; done
systemctl enable NetworkManager.service

dpkg -i "$overlay"/zhac_*.deb
printf '\n# This computer is only a hub: it manages the Wi-Fi too.\nZHAC_WIFI=auto\n' >> /etc/default/zhac

echo zhac > /etc/hostname
printf '127.0.0.1\tlocalhost\n127.0.1.1\tzhac\n::1\tlocalhost ip6-localhost ip6-loopback\n' > /etc/hosts

# Armbian starts with the root password 1234 and a set-up wizard on the console. Nobody logs in to a hub: no password,
# no wizard, and SSH only with the key the builder gave (build.sh).
rm -f /root/.not_logged_in_yet
rm -f /etc/systemd/system/getty@.service.d/override.conf /etc/systemd/system/serial-getty@.service.d/override.conf
passwd -l root
chage -d -1 root   # a password marked as expired would be asked for after a login with the key too
if [ -s "$overlay/ssh.pub" ]; then
    install -Dm600 "$overlay/ssh.pub" /root/.ssh/authorized_keys
    printf 'PasswordAuthentication no\nPermitRootLogin prohibit-password\n' > /etc/ssh/sshd_config.d/00-zhac.conf
else
    for unit in ssh.service ssh.socket; do systemctl disable $unit || true; done   # one by one: an unknown name stops the others
fi

# What must be true of an image that people put on their network.
fail() { echo "customize-image: $1" >&2; exit 1; }
[ "$(passwd -S root | cut -d' ' -f2)" = L ] || fail "root has a password"
[ -s "$overlay/ssh.pub" ] || ! systemctl is-enabled ssh.service ssh.socket 2>/dev/null | grep -qx enabled || fail "SSH is on"
systemctl is-enabled -q zhac.service || fail "the hub does not start"
systemctl is-enabled -q NetworkManager.service || fail "NetworkManager does not start"
systemctl is-enabled -q systemd-timesyncd.service || fail "nobody sets the clock"
! systemctl is-enabled -q systemd-networkd.service || fail "two programs would manage the network"
