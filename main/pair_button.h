// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// pair_button — the hub's pairing button (CONFIG_ZHAC_PAIR_BUTTON_GPIO, active low; the S31's BOOT button).
// It is read only while a pairing request waits (auth.cpp, R7): a 50 ms timer feeds auth_pair_tick, and the
// status LED blinks white. Idle cost is zero: no timer, no polling. -1 builds it out.
#pragma once

bool pair_button_present();        // the board has a pairing button
// on: start sampling and blink, false when the pin or the timer would not start; off (or when the request ends): stop.
bool pair_button_watch(bool on);
