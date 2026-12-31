// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// cmd_zigbee_settings_set() cut out of ws_bridge.cpp: what starts a new key or channel, and what is refused.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "ArduinoJson.h"
#include "zb_import_stage.h"

static std::string g_reply;
static bool g_open = false, g_random = true;
static const char* g_start = nullptr;
static int g_keys = 0, g_channel = 0;

static void send_err(int, uint32_t, const char* e) { g_reply = e; }
static void reply_ok_or_err(int, uint32_t, bool ok, const char* e) { g_reply = ok ? "ok" : e; }
static void device_cmd_permit_join_status(bool* open, int* left) { *open = g_open; *left = 0; }
static bool hub_random_ok() { return g_random; }
static void esp_fill_random(void* p, size_t n) { memset(p, 0x5A, n); }
static const char* esp_zb_change_key(const uint8_t k[16]) { g_keys += k[0] == 0x5A && k[15] == 0x5A; return g_start; }
static const char* esp_zb_change_channel(uint8_t c) { g_channel = c; return c < 11 || c > 26 ? "bad_channel" : g_start; }

static const char* esp_zb_scan_noise() { return g_start; }

#include "slice.inc"

static int g_fails = 0;
static void expect(const char* what, const char* args, const char* reply, int keys, int channel) {
    g_reply.clear();
    g_keys = g_channel = 0;
    JsonDocument d;
    deserializeJson(d, std::string("{\"args\":") + args + "}");
    cmd_zigbee_settings_set(1, 1, d);
    const bool ok = g_reply == reply && g_keys == keys && g_channel == channel;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { std::printf("     got '%s' keys %d channel %d\n", g_reply.c_str(), g_keys, g_channel); g_fails++; }
}

int main() {
    const char* usage = "new_key: true, or channel 11-26";
    expect("a new key", R"({"new_key":true})", "ok", 1, 0);
    expect("another channel", R"({"channel":25})", "ok", 0, 25);
    expect("channel 27", R"({"channel":27})", "bad_channel", 0, 27);
    expect("nothing asked", "{}", usage, 0, 0);
    expect("both at once", R"({"new_key":true,"channel":25})", usage, 0, 0);
    expect("new_key false", R"({"new_key":false})", usage, 0, 0);
    expect("a key sent by the caller", R"({"new_key":"000102030405060708090a0b0c0d0e0f"})", usage, 0, 0);
    expect("a channel that is a text", R"({"channel":"25"})", usage, 0, 0);
    expect("a channel over one byte", R"({"channel":281})", usage, 0, 0);
    g_open = true;
    expect("refused while pairing is open", R"({"new_key":true})", "pairing is open: close it first", 0, 0);
    cmd_zigbee_channel_scan(1, 1);
    if (g_reply != "pairing is open: close it first") { std::printf("FAIL a noise scan too: '%s'\n", g_reply.c_str()); g_fails++; }
    g_open = false;
    g_random = false;
    expect("no key without random numbers", R"({"new_key":true})", "no good random numbers: on an ESP32-P4 before v3 remove the ADC pins and restart the hub", 0, 0);
    expect("  a channel does not need them", R"({"channel":15})", "ok", 0, 15);
    g_random = true;
    g_start = "busy";
    expect("one change at a time", R"({"new_key":true})", "busy", 1, 0);
    return g_fails;
}
