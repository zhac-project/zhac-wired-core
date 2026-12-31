// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Home modes: what PUT /api/modes accepts and refuses, and which values an entry takes.
#include "home_modes_config.h"

#include <cstdio>
#include <cstring>
#include <string>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static HomeModes g;

static bool parse(const std::string& json, std::string* err = nullptr) {
    char e[128] = "";
    const bool ok = home_modes_from_json(json.data(), json.size(), &g, e, sizeof(e));
    if (err) *err = e;
    return ok;
}
static bool refuses(const std::string& rows, const char* want) {
    std::string err;
    const bool ok = !parse("{\"modes\":[" + rows + "]}", &err) && err.find(want) != std::string::npos &&
                    err.find('"') == std::string::npos;
    if (!ok) std::printf("  %s -> '%s', wanted '%s'\n", rows.c_str(), err.c_str(), want);
    return ok;
}
static std::string json_of(const HomeModes& c) {
    JsonDocument d;
    home_modes_to_json(c, d["modes"].to<JsonArray>());
    std::string s;
    serializeJson(d, s);
    return s;
}
static bool takes(const char* name, const char* text) {
    ZclAttribute a{};
    const HomeMode* m = home_modes_find(g, name);
    return m && home_mode_value(g, *m, text, &a) && std::strcmp(a.key, name) == 0;
}

int main() {
    const std::string rows = R"({"modes":[{"name":"mode","type":"list","options":["home","away","night"]},)"
                             R"({"name":"guests","type":"switch"},{"name":"target","type":"number","min":-5,"max":30}]})";
    CHECK(parse(rows) && g.count == 3 && json_of(g) == rows, "a list, a switch and a number, and back to the same JSON");
    ZclAttribute a{};
    CHECK(home_mode_value(g, g.mode[0], "away", &a) && a.val_type == VAL_STR && !std::strcmp(a.str_val, "away"), "an option is a text value");
    CHECK(home_mode_value(g, g.mode[1], "on", &a) && a.val_type == VAL_BOOL && a.int_val == 1, "on is 1");
    CHECK(home_mode_value(g, g.mode[2], "-5", &a) && a.val_type == VAL_INT && a.int_val == -5, "a number is an integer");
    CHECK(!takes("mode", "Away") && !takes("mode", "") && !takes("mode", "hom") && !takes("mode", "1"), "a word that is no option is refused");
    CHECK(takes("guests", "0") && takes("guests", "OFF") && !takes("guests", "maybe"), "a switch takes on/off words and 0/1");
    CHECK(takes("target", "30") && takes("target", "21.0") && !takes("target", "31") && !takes("target", "-6") && !takes("target", "2.5") &&
          !takes("target", "x") && !takes("target", "") && !takes("target", "3x") && !takes("target", "nan") && !takes("target", "1e30"),
          "a number takes whole numbers in its range");
    CHECK(!home_modes_find(g, "nope"), "an unknown name is not found");
    home_mode_first(g, g.mode[0], &a);
    CHECK(a.val_type == VAL_STR && !std::strcmp(a.str_val, "home"), "a list starts with its first option");
    home_mode_first(g, g.mode[1], &a);
    CHECK(a.val_type == VAL_BOOL && a.int_val == 0, "a switch starts off");
    home_mode_first(g, g.mode[2], &a);
    CHECK(a.val_type == VAL_INT && a.int_val == -5, "a number starts at its minimum");
    CHECK(home_mode_keeps(g, g.mode[0], VAL_STR, 0, "night") && !home_mode_keeps(g, g.mode[0], VAL_STR, 0, "gone") &&
          !home_mode_keeps(g, g.mode[0], VAL_BOOL, 1, "") && home_mode_keeps(g, g.mode[1], VAL_BOOL, 1, "") &&
          !home_mode_keeps(g, g.mode[1], VAL_STR, 0, "on") && home_mode_keeps(g, g.mode[2], VAL_INT, 30, "") &&
          !home_mode_keeps(g, g.mode[2], VAL_INT, 31, "") && !home_mode_keeps(g, g.mode[2], VAL_BOOL, 1, ""),
          "a kept value counts only if the entry still takes it");

    CHECK(parse("{\"modes\":[]}") && g.count == 0, "none at all is a valid setup");
    std::string err;
    CHECK(!parse("nope", &err) && !parse("{}", &err) && !parse("{\"modes\":3}", &err), "a body that is no list is refused");
    CHECK(refuses(R"(3)", "row 1") && refuses(R"({"type":"switch"})", "name") && refuses(R"({"name":"Mode","type":"switch"})", "name") &&
          refuses(R"({"name":"1st","type":"switch"})", "name") && refuses(R"({"name":"a b","type":"switch"})", "name") &&
          refuses(R"({"name":"aaaaaaaaaaaaaaaaaaaaaaaa","type":"switch"})", "name"), "names are a letter, then a-z 0-9 _, up to 23");
    CHECK(refuses(R"({"name":"scene","type":"switch"})", "scene") && refuses(R"({"name":"action","type":"switch"})", "action") &&
          refuses(R"({"name":"action_code","type":"switch"})", "action_code") && refuses(R"({"name":"on_for","type":"switch"})", "on_for") &&
          refuses(R"({"name":"last_seen","type":"switch"})", "last_seen"), "names that mean something else on a device are refused");
    CHECK(refuses(R"({"name":"a","type":"switch"},{"name":"a","type":"switch"})", "row 2: a is used twice"), "a name twice is refused");
    CHECK(refuses(R"({"name":"a","type":"text"})", "type") && refuses(R"({"name":"a"})", "type"), "an unknown type is refused");
    CHECK(refuses(R"({"name":"a","type":"list","options":["x"]})", "2 to 12") && refuses(R"({"name":"a","type":"list"})", "2 to 12") &&
          refuses(R"({"name":"a","type":"list","options":["a","b","c","d","e","f","g","h","i","j","k","l","m"]})", "2 to 12"), "a list has 2 to 12 options");
    CHECK(refuses(R"({"name":"a","type":"list","options":["x","x"]})", "twice") && refuses(R"({"name":"a","type":"list","options":["x","two words"]})", "one word") &&
          refuses(R"({"name":"a","type":"list","options":["x",3]})", "one word") && refuses(R"({"name":"a","type":"list","options":["x","1"]})", "one word") &&
          refuses(R"({"name":"a","type":"list","options":["x","a\"b"]})", "one word") && refuses(R"({"name":"a","type":"list","options":["x",""]})", "one word") &&
          refuses(R"({"name":"a","type":"list","options":["x","aaaaaaaaaaaaaaaaaaaaaaaa"]})", "one word"), "an option is one word that starts with a letter");
    CHECK(parse(R"({"modes":[{"name":"a","type":"list","options":["Eco-Plus_2","aaaaaaaaaaaaaaaaaaaaaaa"]}]})"), "capitals, digits, - and _ are fine, 23 characters too");
    CHECK(refuses(R"({"name":"a","type":"number"})", "min and max") && refuses(R"({"name":"a","type":"number","min":5,"max":5})", "min and max") &&
          refuses(R"({"name":"a","type":"number","min":0,"max":1000001})", "min and max") && refuses(R"({"name":"a","type":"number","min":0.5,"max":3})", "min and max"),
          "a number needs a range");
    std::string many, big;
    for (int i = 0; i < 17; i++) many += (i ? "," : "") + std::string(R"({"name":"m)") + std::to_string(i) + R"(","type":"switch"})";
    CHECK(refuses(many, "16"), "17 entries are refused");
    for (int i = 0; i < 16; i++) {
        big += (i ? "," : "") + std::string(R"({"name":"m)") + std::to_string(i) + R"(","type":"list","options":[)";
        for (int k = 0; k < 12; k++) big += (k ? ",\"" : "\"") + std::string("option_number_") + std::to_string(k) + "\"";
        big += "]}";
    }
    CHECK(refuses(big, "too long"), "options that do not fit are refused, not cut");

    std::printf(g_fail ? "%d check(s) failed\n" : "home modes config: all checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
