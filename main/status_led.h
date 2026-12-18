// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// status_led — one addressable RGB LED (WS2812) as the hub's face:
//   white blink  while the hub asks for attention (a pairing request waits for the button; "find my hub")
//   green blink  while the join window is open
//   blue flash   on Zigbee traffic (a report, a raw frame, a join)
//   off          otherwise
// GPIO from CONFIG_ZHAC_STATUS_LED_GPIO; -1 builds it out entirely.
#pragma once

#include <cstdint>

// After event_bus_init(): subscribes to the traffic events and starts a
// 100 ms timer that paints the LED. Safe to call on a board without one.
void status_led_start(void);
// True when this board has the LED and it started (so a caller can tell "no LED" from "blinking").
bool status_led_present(void);
// Who asks for the white blink. Each keeps its own deadline, so one ending (or cancelling) never cuts the other's.
enum class StatusLedAttn : uint8_t { PAIRING, IDENTIFY };
// Blink white (250 ms on, 250 ms off) for `ms`, over the traffic flash and the join blink, for as long as either
// asker's time runs; 0 cancels only `which`. A stub without an LED. Callable from any task.
void status_led_attention(StatusLedAttn which, uint32_t ms);
