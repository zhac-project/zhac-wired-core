// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The last 24 hours of the devices' numbers: which 10 minutes a value lands in, what leaves the day, what a full table does.
#include "history_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

using namespace history;
static Store g;
static int g_room = 1 << 20;   // how many series the memory still holds
static Series* make() { return g_room-- > 0 ? static_cast<Series*>(std::calloc(1, sizeof(Series))) : nullptr; }

static constexpr uint32_t kDay = kStepS * kPoints;
static int filled(const Series& s) { int n = 0; for (uint16_t a = 0; a < kPoints; a++) n += s.at(a) != nullptr; return n; }

int main() {
    // one bucket
    CHECK(g.add(1, "power", 5.0f, 30, make) && g.add(1, "power", 9.0f, 40, make) && g.add(1, "power", 7.0f, 599, make), "taken");
    Series* s = g.find(1, "power", 599);
    const Point* p = s ? s->at(0) : nullptr;
    CHECK(p && p->lo == 5.0f && p->hi == 9.0f && p->last == 7.0f && filled(*s) == 1, "lowest, highest and last of ten minutes");
    CHECK(s && !s->has_before, "nothing is known from before the first report");
    CHECK(!g.find(2, "power", 599) && !g.find(1, "powe", 599), "another device, another key");

    // the next ones
    g.add(1, "power", 1.0f, 600, make);
    g.add(1, "power", 2.0f, 3000, make);   // three empty ones between
    s = g.find(1, "power", 3000);
    CHECK(s->at(0)->last == 2.0f && !s->at(1) && !s->at(3) && s->at(4)->last == 1.0f && s->at(5)->last == 7.0f && filled(*s) == 3, "each in its own ten minutes");

    // asked later, without a report: the points move back
    s = g.find(1, "power", 3000 + 2 * kStepS);
    CHECK(!s->at(0) && s->at(2)->last == 2.0f && filled(*s) == 3, "a question moves the points back too");

    // the end of the day: the oldest leave, the last of them is remembered
    s = g.find(1, "power", kDay + 700);
    CHECK(filled(*s) == 1 && s->at(kPoints - 4)->last == 2.0f && s->has_before && s->before == 1.0f, "what left the day is the value before it");
    s = g.find(1, "power", 40 * kDay);
    CHECK(filled(*s) == 0 && s->has_before && s->before == 2.0f, "long silent: no points, the last value is kept");
    g.add(1, "power", 3.0f, 40 * kDay + 5, make);
    CHECK(filled(*g.find(1, "power", 40 * kDay + 5)) == 1, "and it goes on");

    // every ring position, twice round
    for (uint32_t b = 0; b < 2 * kPoints + 5; b++) g.add(3, "t", static_cast<float>(b), b * kStepS, make);
    s = g.find(3, "t", (2 * kPoints + 4) * kStepS);
    bool order = filled(*s) == kPoints && s->before == static_cast<float>(kPoints + 4);
    for (uint16_t a = 0; a < kPoints; a++) order = order && s->at(a) && s->at(a)->last == static_cast<float>(2 * kPoints + 4 - a);
    CHECK(order, "a full day in order");
    CHECK(!s->at(kPoints), "no further back than a day");

    // a report from an older ten minutes than the newest (two tasks, one waited): kept in the newest
    g.add(3, "t", 500.0f, (2 * kPoints + 3) * kStepS, make);
    CHECK(g.find(3, "t", (2 * kPoints + 4) * kStepS)->at(0)->hi == 500.0f, "a late one does not turn the ring back");

    // the values in effect through the day, for a panel's chart
    g.clear(std::free);
    g.add(4, "t", 1.0f, 10 * kStepS, make);
    g.add(4, "t", 2.0f, 12 * kStepS, make);
    float d[kPoints];
    day(*g.find(4, "t", 13 * kStepS), d);
    CHECK(std::isnan(d[0]) && std::isnan(d[kPoints - 5]) && d[kPoints - 4] == 1.0f && d[kPoints - 3] == 1.0f && d[kPoints - 2] == 2.0f && d[kPoints - 1] == 2.0f,
          "ten minutes without a report have the value before them, none before the first");
    day(*g.find(4, "t", 10 * kStepS + kDay), d);
    CHECK(d[0] == 1.0f && d[1] == 2.0f && d[kPoints - 1] == 2.0f, "and what has left the day still counts at its start");

    // full
    g.clear(std::free);
    CHECK(!g.find(1, "power", 0), "empty after clear");
    for (uint32_t i = 0; i < kSeries; i++) g.add(i + 1, "v", 1.0f, i < 3 ? 10 : 5 * kStepS, make);
    CHECK(!g.add(9999, "v", 1.0f, kDay, make), "full of a day's values: a new one is refused");
    CHECK(g.add(9999, "v", 1.0f, kDay + kStepS, make) && g.find(9999, "v", kDay + kStepS), "a value silent for a day makes room");
    int left = 0;
    for (uint32_t i = 0; i < 3; i++) left += g.find(i + 1, "v", kDay + kStepS) != nullptr;
    CHECK(left == 2 && g.find(kSeries, "v", kDay + kStepS), "one of the silent ones went, no other");
    s = g.find(9999, "v", kDay + kStepS);
    CHECK(filled(*s) == 1 && !s->has_before, "nothing of the old one is left in it");

    // no memory
    g.clear(std::free);
    g_room = 1;
    CHECK(g.add(1, "a", 1.0f, 0, make) && !g.add(1, "b", 1.0f, 0, make) && g.add(1, "a", 2.0f, 0, make), "no memory: refused, the others go on");

    // a key of the longest length
    char longest[ATTR_KEY_MAX + 1];
    std::memset(longest, 'k', ATTR_KEY_MAX); longest[ATTR_KEY_MAX] = 0;   // the event's key need not end in a zero
    g_room = 1;
    CHECK(g.add(7, longest, 1.0f, 0, make) && g.find(7, longest, 0) && std::strlen(g.find(7, longest, 0)->key) == ATTR_KEY_MAX - 1, "a long key is cut the same way both times");
    g.clear(std::free);

    std::printf(g_fail ? "%d check(s) failed\n" : "history core: all checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
