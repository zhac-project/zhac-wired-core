#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of tools/api_contract.py (R5), the scanner that writes api/api.json from the firmware sources: REST routes
# (carried-over uri/method, tables, wrapper, /ws), WS commands (the dispatch_envelope chain and its guard), pushes
# (emitters, ternaries, file-scoped emitters, the one raw frame), build conditions (#if/#ifdef/#ifndef/#elif/#else, a
# name in both branches), and every shape it must refuse: each runs on a small fixture tree in a temp directory, so the
# real sources are not needed. Python 3.10+ standard library only.
#   sh run.sh        run the cases; exit code = non-zero when one fails
set -e
H=$(cd "$(dirname "$0")" && pwd)
python3 -B "$H/test_api_contract.py"
