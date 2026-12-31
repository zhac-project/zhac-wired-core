// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What `nmcli -t` prints: fields with ':' between them, and '\' before a ':' or '\' that belongs to one.
#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace nmcli {

inline std::vector<std::string> fields(std::string_view line) {
    std::vector<std::string> out(1);
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '\\' && i + 1 < line.size()) out.back() += line[++i];
        else if (line[i] == ':') out.emplace_back();
        else out.back() += line[i];
    }
    return out;
}

inline std::vector<std::string_view> lines(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        if (end) out.push_back(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
}

struct Net {
    bool        in_use;
    int         rssi;   // dBm
    bool        open;
    std::string ssid;
};

// `-f IN-USE,SIGNAL,SECURITY,SSID device wifi list`: one line per access point; here one per network, the strongest (or
// the one in use), as nmcli sorts them. Hidden networks are left out.
inline std::vector<Net> networks(std::string_view text) {
    std::vector<Net> out;
    for (const std::string_view line : lines(text)) {
        const std::vector<std::string> f = fields(line);
        if (f.size() != 4 || f[3].empty() || f[3].size() > 32) continue;
        // NetworkManager makes percent of dBm: 120 + dBm, within 0..100.
        const Net n{f[0] == "*", std::atoi(f[1].c_str()) - 120, f[2].empty(), f[3]};
        const auto same = std::find_if(out.begin(), out.end(), [&](const Net& o) { return o.ssid == n.ssid; });
        if (same == out.end()) out.push_back(n);
        else if (n.in_use) *same = n;
    }
    return out;
}

}  // namespace nmcli
