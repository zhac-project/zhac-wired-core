// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Device timers ("On for", "Turn on in", "Turn off in"): the slot table, one pending on and one
// pending off per gang. Pure (no IDF, no heap), host-tested in test/host/test_device_timer_core.cpp.
// The glue -- the device_cmd hook, the 1 s task, NVS and the shadow -- sends what tick() returns.
// Spec: extra/docs/superpowers/specs/2026-12-03-device-timers-design.md (its plan-time amendments win).
//
// A slot is pending until its deadline, then "confirming": tick() resends the same action at +15 s,
// +60 s and +5 min from the fire, until a report of its target state or another client's write for
// the gang ends it. A confirming On also ends on an OFF report past the 10 s grace (R16: the hub never
// fights a user to keep a device on). After the +5 min resend (Out::last) the slot gives up.
// The rules all lean one way: a late off is better than a device stuck on, and a missed start is
// better than an unexpected one.
#pragma once
#include <cstddef>
#include <cstdint>

#include "device_cmd.h"      // DevCmdValue
#include "zcl_attribute.h"   // ATTR_KEY_MAX

namespace dtimer {

struct Clock { uint32_t mono_s; uint32_t wall_s; };   // wall_s 0 = unknown
enum class Act : uint8_t { Off = 0, On = 1 };
enum class Err : uint8_t { Ok, Range, Order, Full };
enum class Kind : uint8_t { OnFor, OnIn, OffIn };
struct Gang { uint64_t ieee; char key[ATTR_KEY_MAX]; };   // key = "state" or "state_<label>"
// The longest gang key a timer takes, NUL included: the 28 bytes ATTR_KEY_MAX was before the z2m-parity
// widening, so the saved slot (Rec, device_timer_core.cpp) keeps its layout and a hub's timer store keeps
// loading. Gang keys are "state" / "state_<label>", far shorter.
inline constexpr size_t kTimerKeyMax = 28;
struct Out  { Gang gang; Act act; bool last; };   // last: the +5 min resend, after which the slot gives up

// "off_in_l1" -> OffIn, "state_l1"; "on_for" -> OnFor, "state". False for any other key, and for a gang key
// of kTimerKeyMax characters or more.
bool parse_write_key(const char* key, Kind* kind, char gang_key[ATTR_KEY_MAX]);
// ("off_at", "state_l2") -> "off_at_l2"; ("on_at", "state") -> "on_at".
void read_key(const char* prefix /*"on_at"|"off_at"*/, const char* gang_key, char out[ATTR_KEY_MAX]);
// False when the value is not a whole number in 0..1440 (a bool, text that is no number, a fraction).
bool minutes_from(const DevCmdValue& v, uint32_t* minutes);
void fmt_iso_utc(uint32_t wall_s, char out[21]);   // "2026-12-03T14:32:00Z"

class Core {
 public:
    static constexpr size_t   kSlots = 32;
    static constexpr uint32_t kMaxMin = 1440, kGraceS = 10;
    static constexpr uint32_t kResendS[3] = {15, 60, 300};

    // OnFor N: clears the on, the off at now + N (the glue sends the ON). OnFor 0 cancels both;
    // OnIn / OffIn 0 cancel that one. An off at or before a pending on, or an on at or after a
    // pending off, is Order and changes nothing. cur_on true seeds the gang's last-known state.
    Err  set(const Gang& g, Kind k, uint32_t minutes, Clock now, bool cur_on);
    void on_report(const Gang& g, bool on, Clock now);       // device-reported state (ZCL_ATTR)
    void on_other_write(const Gang& g, bool on, Clock now);  // hub write from another client, auto endpoint
    size_t tick(Clock now, Out* out, size_t max);            // due actions and resends
    void on_send_failed_permanent(const Gang& g, Act a);     // NOT_FOUND / NO_CONVERTER at fire time
    void restore(Clock now);                                 // boot table; acts only on slots loaded from flash
    void forget(uint64_t ieee);                              // hard remove: every slot of the device
    // R19: a leave (also leave-with-rejoin) drops only the device's Ons, pending and confirming, and
    // lists their gangs (on_at goes); its Offs stay and fire -- no ON outlives its OFF.
    void forget_ons(uint64_t ieee);
    bool when(const Gang& g, Act a, uint32_t* wall_s) const; // false = none pending; *wall_s 0 = unknown
    void touch(const Gang& g) { mark_changed(g); }           // list it for take_changed (a rejoin re-shows it)
    size_t take_changed(Gang* out, size_t max);              // gangs whose on_at/off_at must be republished
    bool   take_dirty();                                     // true once after any change that must reach NVS
    size_t save(uint8_t* buf, size_t cap) const;             // versioned blob; 0 when cap is too small
    bool   load(const uint8_t* buf, size_t len);             // false (and empty) on bad version/length

 private:
    struct Slot {
        Gang     gang;
        Act      act;
        bool     used, from_flash;   // from_flash: loaded and not yet restore()d; its due_mono means nothing
        uint8_t  confirming;         // 0 pending; k = fired, kResendS[k-1] is the next resend
        uint32_t due_mono;           // the deadline; once fired, the fire time
        uint32_t due_wall;           // the same in wall time, 0 = unknown
        bool     last_on;            // the gang's last-known state, the same in each of its slots
        uint32_t grace_until;        // the gang's: OFF reports before this follow a hub ON and are ignored
    };
    Slot   slots_[kSlots] = {};
    Gang   changed_[kSlots] = {};
    size_t n_changed_ = 0;
    bool   dirty_ = false;

    static uint32_t next(const Slot& s);   // when tick() acts on it next
    Slot* find(const Gang& g, Act a);
    const Slot* find(const Gang& g, Act a) const;
    Slot* pending(const Gang& g, Act a);   // not confirming
    Slot* first(const Gang& g);            // any slot of the gang, for its last-known state
    void  set_gang(const Gang& g, bool last_on, uint32_t grace_until);
    void  drop(Slot& s);                   // frees it, marks dirty
    void  end_confirming(const Gang& g);
    void  cancel_running_off(const Gang& g);
    void  mark_changed(const Gang& g);
};

}  // namespace dtimer
