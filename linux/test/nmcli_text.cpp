// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// g++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined test/nmcli_text.cpp -o /tmp/t && /tmp/t
#include "../main/nmcli_text.h"
#undef NDEBUG
#include <cassert>
#include <cstdio>

int main() {
    using V = std::vector<std::string>;
    assert((nmcli::fields("a:b") == V{"a", "b"}));
    assert((nmcli::fields("") == V{""}));
    assert((nmcli::fields(":5:") == V{"", "5", ""}));
    assert((nmcli::fields(R"(my\:net\\:x)") == V{R"(my:net\)", "x"}));
    assert((nmcli::fields("x\\") == V{"x\\"}));   // cut off
    assert(nmcli::lines("a\n\nb").size() == 2 && nmcli::lines("").empty());

    const auto n = nmcli::networks(" :90:WPA2:home\n*:67:WPA2:home\n :50::caf\\:e\n :40:WPA2:\n :30:WPA1 WPA2:home\nnonsense\n"
                                   " :20:WPA2:012345678901234567890123456789012\n");
    assert(n.size() == 2);
    assert(n[0].ssid == "home" && n[0].in_use && n[0].rssi == -53 && !n[0].open);   // the one in use, not the strongest
    assert(n[1].ssid == "caf:e" && n[1].open && !n[1].in_use && n[1].rssi == -70);
    std::puts("ok");
}
