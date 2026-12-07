// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Device timers: the slot table. Spec: extra/docs/superpowers/specs/2026-12-03-device-timers-design.md.
#include "device_timer_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "zap_clock.h"

namespace dtimer {
namespace {

bool same(const Gang& a, const Gang& b) { return a.ieee == b.ieee && std::strncmp(a.key, b.key, ATTR_KEY_MAX) == 0; }

// One slot in the NVS blob [u8 version][u8 count][Rec x count]. The mono deadline is not kept:
// it means nothing after a reboot, restore() rebuilds it from the wall deadline.
struct __attribute__((packed)) Rec {
    uint64_t ieee;
    char     key[kTimerKeyMax];   // 28 whatever ATTR_KEY_MAX is: the layout on flash
    uint8_t  act, confirming;
    uint32_t due_wall;   // 0 = unknown when set
};
static_assert(sizeof(Rec) == 42, "blob layout");
constexpr uint8_t kVersion = 1;

}  // namespace

bool parse_write_key(const char* key, Kind* kind, char gang_key[ATTR_KEY_MAX]) {
    static const struct { const char* prefix; Kind kind; } kKeys[] = {
        {"on_for", Kind::OnFor}, {"on_in", Kind::OnIn}, {"off_in", Kind::OffIn}};
    for (const auto& e : kKeys) {
        const size_t n = std::strlen(e.prefix);
        if (std::strncmp(key, e.prefix, n) != 0) continue;
        const char* rest = key + n;   // "" or "_<label>"
        if (*rest && (rest[0] != '_' || !rest[1])) continue;
        if (std::snprintf(gang_key, kTimerKeyMax, "state%s", rest) >= static_cast<int>(kTimerKeyMax)) return false;
        *kind = e.kind;
        return true;
    }
    return false;
}

void read_key(const char* prefix, const char* gang_key, char out[ATTR_KEY_MAX]) {
    const char* suffix = std::strncmp(gang_key, "state", 5) == 0 ? gang_key + 5 : "";   // "" or "_<label>"
    std::snprintf(out, ATTR_KEY_MAX, "%s%s", prefix, suffix);
}

bool minutes_from(const DevCmdValue& v, uint32_t* minutes) {
    double d;
    switch (v.kind) {
        case DEVCMD_INT:   d = static_cast<double>(v.i); break;
        case DEVCMD_FLOAT: d = v.f; break;
        case DEVCMD_STR: {
            if (!v.s) return false;
            char* end;
            d = std::strtod(v.s, &end);
            if (end == v.s || *end) return false;
            break;
        }
        default: return false;
    }
    if (!(d >= 0 && d <= Core::kMaxMin) || d != std::floor(d)) return false;   // NaN fails the first test
    *minutes = static_cast<uint32_t>(d);
    return true;
}

void fmt_iso_utc(uint32_t wall_s, char out[21]) {
    const time_t t = wall_s;
    std::tm tm{};
    gmtime_r(&t, &tm);
    std::strftime(out, 21, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

// ---- Core: helpers ----

uint32_t Core::next(const Slot& s) { return s.confirming ? s.due_mono + kResendS[s.confirming - 1] : s.due_mono; }

Core::Slot* Core::find(const Gang& g, Act a) {
    for (Slot& s : slots_) if (s.used && s.act == a && same(s.gang, g)) return &s;
    return nullptr;
}
const Core::Slot* Core::find(const Gang& g, Act a) const { return const_cast<Core*>(this)->find(g, a); }

Core::Slot* Core::pending(const Gang& g, Act a) {
    Slot* s = find(g, a);
    return s && !s->confirming ? s : nullptr;
}

Core::Slot* Core::first(const Gang& g) {
    for (Slot& s : slots_) if (s.used && same(s.gang, g)) return &s;
    return nullptr;
}

void Core::set_gang(const Gang& g, bool last_on, uint32_t grace_until) {
    for (Slot& s : slots_)
        if (s.used && same(s.gang, g)) { s.last_on = last_on; s.grace_until = grace_until; }
}

void Core::drop(Slot& s) { s.used = false; dirty_ = true; }

void Core::end_confirming(const Gang& g) {
    for (Slot& s : slots_) if (s.used && s.confirming && same(s.gang, g)) drop(s);
}

// The device was turned off while running: its pending off goes. While a start is still to come the
// off belongs to that run and stays.
void Core::cancel_running_off(const Gang& g) {
    Slot* off = pending(g, Act::Off);
    if (!off || pending(g, Act::On)) return;
    drop(*off);
    mark_changed(g);
    // An ON still being resent would turn the device back on with no off left. Dead since R16 (M1.9): both
    // callers have ended the gang's confirming On already (end_confirming, on_report). Kept as the guard.
    if (Slot* on = find(g, Act::On)) drop(*on);
}

void Core::mark_changed(const Gang& g) {
    for (size_t i = 0; i < n_changed_; ++i) if (same(changed_[i], g)) return;
    // ponytail: a full list drops the republish (a stale on_at/off_at); the glue takes it every
    // tick, so 32 distinct gangs changing between two takes is not expected. Grow it if that changes.
    if (n_changed_ < kSlots) changed_[n_changed_++] = g;
}

// ---- Core: API ----

Err Core::set(const Gang& g, Kind k, uint32_t minutes, Clock now, bool cur_on) {
    if (minutes > kMaxMin) return Err::Range;
    if (minutes == 0) {   // cancel: pending timers only, a confirming one finishes its resends
        bool any = false;
        if (k != Kind::OffIn) if (Slot* on = pending(g, Act::On)) { drop(*on); any = true; }
        if (k != Kind::OnIn) if (Slot* off = pending(g, Act::Off)) { drop(*off); any = true; }
        if (any) mark_changed(g);
        return Err::Ok;
    }
    const uint32_t due = now.mono_s + minutes * 60;
    // A slot loaded from flash has no mono deadline until restore(), which re-checks the order.
    const Slot* on_p = pending(g, Act::On);
    const Slot* off_p = pending(g, Act::Off);
    if (k == Kind::OnIn && off_p && !off_p->from_flash && off_p->due_mono <= due) return Err::Order;
    if (k == Kind::OffIn && on_p && !on_p->from_flash && on_p->due_mono >= due) return Err::Order;

    const Act a = k == Kind::OnIn ? Act::On : Act::Off;
    Slot* freed = k == Kind::OnFor ? find(g, Act::On) : nullptr;   // on_for clears the on
    Slot* s = find(g, a);                                          // one slot per gang and act
    if (!s) s = freed;
    for (Slot& f : slots_) if (!s && !f.used) s = &f;
    if (!s) return Err::Full;

    bool last_on = cur_on;
    uint32_t grace = 0;
    if (const Slot* o = first(g)) { last_on |= o->last_on; grace = o->grace_until; }
    if (freed && freed != s) drop(*freed);
    *s = Slot{g, a, true, false, 0, due, now.wall_s ? now.wall_s + minutes * 60 : 0, false, 0};
    if (k == Kind::OnFor) { last_on = true; grace = now.mono_s + kGraceS; }   // the glue sends the ON
    set_gang(g, last_on, grace);
    mark_changed(g);
    dirty_ = true;
    return Err::Ok;
}

void Core::on_report(const Gang& g, bool on, Clock now) {
    // The state a confirm asked for ends it. An OFF confirm ignores an ON report (ruling R15): it may be
    // stale or periodic, sent before the hub's frame landed or after it was lost.
    if (Slot* c = find(g, on ? Act::On : Act::Off); c && c->confirming) drop(*c);
    const Slot* o = first(g);
    if (!o) return;
    const bool was_on = o->last_on;
    const uint32_t grace = o->grace_until;
    if (!on && now.mono_s < grace) return;   // may be a frame sent before the hub's ON landed
    // R16: past the grace an OFF report ends an ON confirm; the hub never fights a user to keep a device on.
    if (Slot* c = find(g, Act::On); !on && c && c->confirming) drop(*c);
    if (!on && was_on) cancel_running_off(g);   // ON -> OFF; a repeated OFF cancels nothing
    set_gang(g, on, grace);
}

void Core::on_other_write(const Gang& g, bool on, Clock now) {
    end_confirming(g);
    // Relays that never report still cancel when switched off through the hub; but not inside the grace after a
    // hub ON (I2): on_for sends its ON after set() returns, so this OFF may reach the radio first and leave the
    // device on. Keeping the off costs at most a redundant OFF.
    const Slot* o = first(g);
    if (!on && !(o && now.mono_s < o->grace_until)) cancel_running_off(g);
    o = first(g);
    // Any hub ON, not only the timer's own, opens the grace: a stale OFF after it must not cancel the off.
    if (o) set_gang(g, on, on ? now.mono_s + kGraceS : o->grace_until);
}

size_t Core::tick(Clock now, Out* out, size_t max) {
    if (now.wall_s)   // the clock is known now: give the timers set before it their wall deadline
        for (Slot& s : slots_)
            if (s.used && !s.from_flash && !s.due_wall) {
                s.due_wall = now.wall_s + static_cast<int32_t>(s.due_mono - now.mono_s);
                if (!s.confirming) mark_changed(s.gang);
                dirty_ = true;
            }
    size_t n = 0;
    // Pass 0 fires the ons, pass 1 the offs, pass 2 resends. An on whose off is due as well is dropped,
    // and an off that fires ends its gang's confirming on first, so no ON outlives its OFF.
    for (int pass = 0; pass < 3; ++pass)
        for (Slot& s : slots_) {
            if (!s.used || s.from_flash || n == max) continue;
            if (pass < 2 ? (s.confirming || s.act != (pass ? Act::Off : Act::On)) : !s.confirming) continue;
            if (now.mono_s < next(s)) continue;
            if (pass == 0) {
                const Slot* off = pending(s.gang, Act::Off);
                if (off && !off->from_flash && now.mono_s >= off->due_mono) { drop(s); mark_changed(s.gang); continue; }
            }
            out[n++] = Out{s.gang, s.act, s.confirming == 3};
            if (pass == 2) {
                // ++confirming is not dirty on purpose (M1.8): a stale count after a reboot only repeats a few
                // resends (still bounded by the schedule), against an NVS write per resend.
                if (s.confirming == 3) drop(s); else ++s.confirming;
                continue;
            }
            Slot* other = find(s.gang, s.act == Act::On ? Act::Off : Act::On);
            if (other && other->confirming) drop(*other);
            s.confirming = 1;
            s.due_mono = now.mono_s;
            s.due_wall = now.wall_s;
            set_gang(s.gang, s.act == Act::On, s.act == Act::On ? now.mono_s + kGraceS : s.grace_until);
            mark_changed(s.gang);
            dirty_ = true;
        }
    return n;
}

void Core::on_send_failed_permanent(const Gang& g, Act a) {
    Slot* s = find(g, a);
    if (s && s->confirming) drop(*s);
}

// The boot table (spec "After a reboot or OTA", amended): a late off is always better than a device
// stuck on, and an unexpected late start is worse than a missed one.
void Core::restore(Clock now) {
    const uint32_t wall = zap_clock_is_set(now.wall_s) ? now.wall_s : 0;   // before 2020: never set
    // A deadline further ahead than the longest timer (plus the resends) proves a clock wrong: the
    // slot counts as set with the clock unknown, so its off goes at once and its on is dropped.
    auto known = [&](const Slot& s) {
        return wall && s.due_wall && (s.due_wall <= wall || s.due_wall - wall <= kMaxMin * 60 + kResendS[2]);
    };
    auto ahead = [&](const Slot& s) { return known(s) && s.due_wall > wall; };
    auto rearm = [&](const Slot& s) { return now.mono_s + (s.due_wall - wall); };
    // next(s) == now (mod 2^32), and the later resends keep their spacing.
    auto resend_now = [&](Slot& s) { s.due_mono = now.mono_s - kResendS[s.confirming - 1]; };
    auto touched = [&](const Gang& g) {
        for (const Slot& o : slots_) if (o.used && o.from_flash && same(o.gang, g)) return true;
        return false;
    };
    // Offs first: ahead re-arms; passed, or the clock unknown, sends at once; confirming resends.
    for (Slot& s : slots_)
        if (s.used && s.from_flash && s.act == Act::Off) {
            if (s.confirming) resend_now(s);
            else s.due_mono = ahead(s) ? rearm(s) : now.mono_s;
        }
    // Ons of the restored gangs, also one set while restore() waited for the clock: with a pending off
    // an on stays only while it comes first; alone, only ahead (or a confirm inside its resend window).
    // A clock unknown now or when set drops it.
    for (Slot& s : slots_) {
        if (!s.used || s.act != Act::On || !touched(s.gang)) continue;
        uint32_t due = next(s);
        bool alone_ok = true;
        if (s.from_flash && s.confirming) { due = now.mono_s; alone_ok = wall < s.due_wall + kResendS[2]; }
        else if (s.from_flash) { due = ahead(s) ? rearm(s) : now.mono_s; alone_ok = ahead(s); }
        const bool clock_ok = !s.from_flash || known(s);
        const Slot* off = pending(s.gang, Act::Off);
        if (!clock_ok || !(off ? due < off->due_mono : alone_ok)) { drop(s); mark_changed(s.gang); continue; }
        if (s.from_flash) { if (s.confirming) resend_now(s); else s.due_mono = due; }
    }
    for (Slot& s : slots_)
        if (s.used && s.from_flash) { s.from_flash = false; mark_changed(s.gang); dirty_ = true; }
}

void Core::forget(uint64_t ieee) {
    for (Slot& s : slots_) if (s.used && s.gang.ieee == ieee) drop(s);
}

void Core::forget_ons(uint64_t ieee) {
    for (Slot& s : slots_)
        if (s.used && s.gang.ieee == ieee && s.act == Act::On) { drop(s); mark_changed(s.gang); }
}

bool Core::when(const Gang& g, Act a, uint32_t* wall_s) const {
    const Slot* s = find(g, a);
    if (!s || s->confirming) return false;
    *wall_s = s->due_wall;
    return true;
}

size_t Core::take_changed(Gang* out, size_t max) {
    const size_t n = std::min(n_changed_, max);
    std::copy(changed_, changed_ + n, out);
    std::copy(changed_ + n, changed_ + n_changed_, changed_);
    n_changed_ -= n;
    return n;
}

bool Core::take_dirty() {
    const bool d = dirty_;
    dirty_ = false;
    return d;
}

size_t Core::save(uint8_t* buf, size_t cap) const {
    size_t count = 0;
    for (const Slot& s : slots_) count += s.used;
    const size_t len = 2 + count * sizeof(Rec);
    if (cap < len) return 0;
    buf[0] = kVersion;
    buf[1] = static_cast<uint8_t>(count);
    uint8_t* p = buf + 2;
    for (const Slot& s : slots_) {
        if (!s.used) continue;
        Rec r{};
        r.ieee = s.gang.ieee;
        std::memcpy(r.key, s.gang.key, kTimerKeyMax);   // a set() gang: parse_write_key kept it shorter
        r.act = static_cast<uint8_t>(s.act);
        r.confirming = s.confirming;
        r.due_wall = s.due_wall;
        std::memcpy(p, &r, sizeof(r));
        p += sizeof(r);
    }
    return len;
}

bool Core::load(const uint8_t* buf, size_t len) {
    for (Slot& s : slots_) s.used = false;
    if (len < 2 || buf[0] != kVersion || buf[1] > kSlots || len != 2 + buf[1] * sizeof(Rec)) return false;
    for (size_t i = 0; i < buf[1]; ++i) {
        Rec r;
        std::memcpy(&r, buf + 2 + i * sizeof(r), sizeof(r));
        if (r.act > 1 || r.confirming > 3 || !std::memchr(r.key, 0, kTimerKeyMax)) {
            for (Slot& s : slots_) s.used = false;
            return false;
        }
        Slot& s = slots_[i];
        s = Slot{};
        s.gang.ieee = r.ieee;
        std::memcpy(s.gang.key, r.key, kTimerKeyMax);   // the rest of the key stays zero (Slot{})
        s.act = static_cast<Act>(r.act);
        s.used = s.from_flash = true;
        s.confirming = r.confirming;
        s.due_wall = r.due_wall;
    }
    return true;
}

}  // namespace dtimer
