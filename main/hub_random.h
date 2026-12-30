// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The noise source behind esp_random(). The bootloader switches it off before the app starts, and on the S31 the
// register esp_random() reads then stands still, radio on or not: every token, salt, TLS key and Zigbee network key was
// one constant mixed with a timer. hub_random.cpp switches it on before PSA crypto seeds itself; it stays on.
#pragma once

// False, with an error in the log, if the register stands still.
bool hub_random_ok();

// Before the first ADC unit is opened: on the P4 the source holds the ADC.
void hub_random_free_adc();
