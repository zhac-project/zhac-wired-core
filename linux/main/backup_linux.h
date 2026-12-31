// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// The full backup (main/backup.cpp) where there is no flash: the scripts are files, and a restore waits in one.
#pragma once
#include "backup_core.h"
#include "storage.h"
backup::Flash* backup_scripts();            // the scripts folder as one block
backup::Flash* backup_stage(bool fresh);    // restore.bin, a new one or the one that waits; nullptr: none
void           backup_stage_drop();         // and it is gone
