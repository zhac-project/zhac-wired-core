#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of tools/api_contract.py (R5), the scanner that writes api/api.json from the firmware sources: REST routes
# (carried-over uri/method, tables, wrapper, /ws), WS commands (the dispatch_envelope chain and its guard), pushes
# (emitters, ternaries, file-scoped emitters, the one raw frame), build conditions (#if/#ifdef/#ifndef/#elif/#else,
# #elifdef/#elifndef, a name in both branches, || in a joined condition), and every shape it must refuse (a call after an
# operator, any use of cmd in the dispatch chain but strcmp(cmd, literal), an unknown #el directive); --check (a stale or
# missing api.json, the schema integrity), --compat (the rules, the baseline tag through a real git repository, a shallow
# clone refused): each runs on a small fixture tree in a temp directory, so the real sources are not needed. Then the real
# --check: the committed api/api.json is current and api/schemas.json covers its scope (needs zhac-components next to this
# repo, as the build does). Python 3.10+ standard library only; the tests need git.
#   sh run.sh        run the cases; exit code = non-zero when one fails
set -e
H=$(cd "$(dirname "$0")" && pwd)
python3 -B "$H/test_api_contract.py"
python3 -B "$H/../../../tools/api_contract.py" --check
