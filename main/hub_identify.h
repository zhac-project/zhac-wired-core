// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// hub_identify — "find my hub" (WS hub.identify, R7): the speaker plays its triple beep for 8 s and the status LED
// blinks white for 10 s, on a board that has either. Callable from any task.
#pragma once

#include <cstddef>

// The board has a speaker or a status LED (what status reports as `identify`).
bool hub_identify_available();
// Start it. *sound / *led say what is now beeping and blinking. nullptr when something worked; else `why` (required,
// cut to cap) holds the reason, e.g. "muted" or "no speaker or status LED on this board". A second call restarts the 8 s.
const char* hub_identify(bool* sound, bool* led, char* why, size_t cap);
