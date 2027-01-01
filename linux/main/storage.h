// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
void storage_open();   // in the data folder, before the first use of NVS; ends the program when it cannot be read
bool storage_save();   // what NVS has now is on the disk, all of it; false: it could not be written
const char* storage_save_error();   // why the last save failed, nullptr when it did not
