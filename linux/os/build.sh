#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# zhac-os for a board: linux/os/build.sh <folder with github.com/armbian/build> [board] [public ssh key, for test images]
# Needs what Armbian's build needs (Docker or root, about 50 GB of disk) and downloads a lot. First: ../docker.sh arm64
# and ../package.sh arm64.
set -eu
here=$(cd "$(dirname "$0")" && pwd) armbian=${1:?the folder with Armbian\'s build} board=${2:-orangepizero2w} key=${3:-}
deb=$(ls -t "$here"/../build.arm64/zhac_*_arm64.deb | head -n 1)
patches=$armbian/userpatches
rm -rf "$patches/overlay"
mkdir -p "$patches/overlay"
cp -r "$here/overlay/." "$deb" "$patches/overlay/"
[ -z "$key" ] || cp "$key" "$patches/overlay/ssh.pub"
install -m755 "$here/customize-image.sh" "$patches/customize-image.sh"
cd "$armbian"
exec ./compile.sh BOARD="$board" BRANCH=current RELEASE=trixie BUILD_MINIMAL=yes BUILD_DESKTOP=no KERNEL_CONFIGURE=no \
    VENDOR=ZHAC COMPRESS_OUTPUTIMAGE=sha,xz
