#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The Linux hub as a Debian package, from the program docker.sh built: linux/package.sh [amd64|arm64]
# For Debian 12, Ubuntu 22.04 and what is made of them (Armbian, Raspberry Pi OS), or newer.
set -eu
here=$(cd "$(dirname "$0")" && pwd) arch=${1:-amd64}
case $arch in amd64) build=build.docker ;; arm64) build=build.arm64 ;; *) echo "$0 [amd64|arm64]" >&2; exit 2 ;; esac
program=$here/$build/image/zhacd
# v2026123101-35-g8d4138d is no Debian version; 2026123101+35.g8d4138d is, and is newer than 2026123101.
version=$(git -C "$here" describe --tags --always --dirty | sed 's/^v//; s/-/+/; s/-/./g')
case $version in [0-9]*) ;; *) version=0+$version ;; esac
glibc=$(objdump -T "$program" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -n 1 | cut -d_ -f2)
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
install -D "$program" "$dir/usr/bin/zhacd"
install -Dm644 "$here/package/zhac.service" "$dir/usr/lib/systemd/system/zhac.service"
install -Dm644 "$here/package/sysusers.conf" "$dir/usr/lib/sysusers.d/zhac.conf"
install -Dm644 "$here/package/default" "$dir/etc/default/zhac"
install -Dm644 "$here/../LICENSE" "$dir/usr/share/doc/zhac/copyright"
install -d "$dir/DEBIAN"
install -m755 "$here/package/postinst" "$here/package/prerm" "$here/package/postrm" "$dir/DEBIAN/"
echo /etc/default/zhac > "$dir/DEBIAN/conffiles"
cat > "$dir/DEBIAN/control" <<END
Package: zhac
Version: $version
Architecture: $arch
Maintainer: ZHAC project <zhac.project@gmail.com>
Homepage: https://zhac.org
Section: misc
Priority: optional
Installed-Size: $(du -sk --exclude=DEBIAN "$dir" | cut -f1)
Depends: libc6 (>= $glibc), systemd
Recommends: systemd-timesyncd | time-daemon
Description: Zigbee hub with rules, a web page, MQTT and Home Assistant
 Runs Zigbee devices through a USB stick with TI's Z-Stack 3 firmware, without
 a cloud. The page is at port 80 of this computer.
END
out=$here/$build/zhac_${version}_$arch.deb
dpkg-deb --root-owner-group -Zxz -b "$dir" "$out"
