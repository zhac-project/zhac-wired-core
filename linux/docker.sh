#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The Linux hub as a Docker image, built in Espressif's container. The repos lie side by side, with the page built
# (www-spa: npm run build).
#   linux/docker.sh          zhac:dev for a PC
#   linux/docker.sh arm64    zhac:dev-arm64 for boards; no emulator needed
set -eu
here=$(cd "$(dirname "$0")" && pwd) root=$(cd "$here/../.." && pwd) arch=${1:-amd64}
case $arch in
    amd64) from=espressif/idf:v6.0 build=build.docker tag=zhac:dev tools='' strip=strip ;;
    arm64) from=zhac-build-arm64 build=build.arm64 tag=zhac:dev-arm64 strip=aarch64-linux-gnu-strip
           tools='CC=aarch64-linux-gnu-gcc-13 CXX=aarch64-linux-gnu-g++-13 ASM=aarch64-linux-gnu-gcc-13'
           docker build -q -t $from - <<END
FROM espressif/idf:v6.0
RUN apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -yq --no-install-recommends g++-13-aarch64-linux-gnu qemu-user-static && rm -rf /var/lib/apt/lists/*
END
           ;;
    *) echo "$0 [amd64|arm64]" >&2; exit 2 ;;
esac
# A worktree keeps its git data in the main checkout: seen too, for the version.
git=$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)
docker run --rm --cpus "${CPUS:-3}" --memory 7g -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$git:$git:ro" -v "$root:$root" -e CCACHE_DIR="$here/$build/ccache" -w "$here" $from sh -ec "
  git config --global --add safe.directory '*'
  export $tools
  if [ sdkconfig.defaults -nt $build/sdkconfig ]; then rm -f $build/sdkconfig $build/build.ninja; fi   # read only when there is none
  [ -f $build/build.ninja ] || idf.py --preview -B $build -DSDKCONFIG=$build/sdkconfig reconfigure
  ninja -C $build -j${CPUS:-3}
  mkdir -p $build/image/data && $strip -o $build/image/zhacd $build/zhacd.elf
  # It has to start on Debian 12 and Ubuntu 22.04 (shim/old_glibc.h): glibc 2.35 and no other library.
  if objdump -p $build/image/zhacd | grep NEEDED | grep -vE 'lib[cm][.]so[.]6|ld-linux' ||
     objdump -T $build/image/zhacd | grep -E 'GLIBC_2[.](3[6-9]|[4-9][0-9])'; then echo 'asks for more than old systems have' >&2; exit 1; fi
  if grep -qa '[.]gcda' $build/image/zhacd; then echo 'built to count its own lines (--coverage)' >&2; exit 1; fi"
docker build -q --platform linux/$arch -t $tag -f "$here/Dockerfile" "$here/$build/image"
