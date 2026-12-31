#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The Linux hub as the image zhac:dev, built in Espressif's container: a program built on a newer system than Debian's
# would not start there. The repos lie side by side, with the page built (www-spa: npm run build).
#   linux/docker.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd) root=$(cd "$here/../.." && pwd) build=build.docker
# A worktree keeps its git data in the main checkout: seen too, for the version.
git=$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)
docker run --rm --cpus "${CPUS:-3}" --memory 7g -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$git:$git:ro" -v "$root:$root" -w "$here" espressif/idf:v6.0 sh -c "
  git config --global --add safe.directory '*'
  [ -f $build/build.ninja ] || idf.py --preview -B $build -DSDKCONFIG=$build/sdkconfig reconfigure
  ninja -C $build -j${CPUS:-3}
  mkdir -p $build/image/data && strip -o $build/image/zhacd $build/zhacd.elf"
docker build -q -t zhac:dev -f "$here/Dockerfile" "$here/$build/image"
