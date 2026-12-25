// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// PROVENANCE: copied verbatim from zhac-net-core/main/. Both apps need the same
// per-device group mirror and there is no shared component for it yet. Keep the
// two in sync, or promote this to zhac-components -- do NOT let them drift, the
// SPA talks the same protocol to both.
//
//
// dgm_store — per-device ZCL group-membership MIRROR (increment 2 of the
// native-groups design). ZHAC tracks, per device and endpoint, the ZCL groups
// it has provisioned the device into (device.groups.add/remove), so the UI can
// show a membership list without querying every device. This is a gateway-side
// cache; the authoritative source is the device's own group table (a "refresh
// from device" via ZCL Get Group Membership reconciles one endpoint via dgm_set).
//
// Group membership is per endpoint on the device, so the mirror is too: keyed
// by IEEE alone, refreshing endpoint 2 replaced the whole device's list and
// lost endpoint 1's groups (review F18). A device's list is the union over its
// endpoints; the by-gid view names the endpoint of each member.
#pragma once
#include <cstdint>
#include <cstddef>

static constexpr uint8_t DGM_MAX_GIDS = 16;   // groups one device endpoint is tracked in
static constexpr uint8_t DGM_MAX_DEVS = 64;   // device endpoints tracked

struct DgmEntry { uint64_t ieee; uint8_t ep; uint8_t count; uint16_t gids[DGM_MAX_GIDS]; };
struct DgmTable { uint8_t n; DgmEntry devs[DGM_MAX_DEVS]; };

// The layout before endpoints (NVS key "map"), read once to migrate.
struct DgmEntryV1 { uint64_t ieee; uint8_t count; uint16_t gids[DGM_MAX_GIDS]; };
struct DgmTableV1 { uint8_t n; DgmEntryV1 devs[DGM_MAX_DEVS]; };

// ── Pure table operations (no NVS, unit-tested) ──────────────────────────────
// Add gid to (ieee, ep)'s list (creating the entry if new). Deduplicates; caps
// at DGM_MAX_GIDS; drops the add if the table is full. Returns true iff the
// table changed.
bool dgm_tbl_add(DgmTable& t, uint64_t ieee, uint8_t ep, uint16_t gid);
// Remove gid from (ieee, ep)'s list; if that empties it, drop the entry.
// Returns true iff the table changed.
bool dgm_tbl_remove(DgmTable& t, uint64_t ieee, uint8_t ep, uint16_t gid);
// Copy ieee's gids over all its endpoints, each once, into out (at most max).
// Returns the number written.
uint8_t dgm_tbl_list(const DgmTable& t, uint64_t ieee, uint16_t* out, uint8_t max);
// Replace (ieee, ep)'s list (reconcile from a device readback); the device's
// other endpoints keep theirs. count 0 drops the entry. Deduplicates + caps.
// Returns true iff the table changed.
bool dgm_tbl_set(DgmTable& t, uint64_t ieee, uint8_t ep, const uint16_t* gids, uint8_t count);
// Drop a device entirely, every endpoint (on device delete). Returns true iff present.
bool dgm_tbl_forget(DgmTable& t, uint64_t ieee);
// Drop every row of a device `paired` says the hub no longer has (hard-removed
// before a delete cleared its rows, review PB-08). Returns how many rows went.
uint8_t dgm_tbl_prune(DgmTable& t, bool (*paired)(uint64_t ieee));
// The pre-endpoint table, every entry on endpoint 1 (what the UI defaulted to).
void dgm_tbl_from_v1(const DgmTableV1& old, DgmTable& out);
// The group whose members are exactly these n device endpoints, none more and
// none fewer: a collection one groupcast can switch (research 2026-11-18 B5).
// 0 = no such group.
uint16_t dgm_tbl_group_of(const DgmTable& t, const uint64_t* ieee, const uint8_t* ep, uint8_t n);

// ── NVS-backed store ("zhac_gm" namespace) — thin load / op / save wrappers ──
void    dgm_store_init();
bool    dgm_add(uint64_t ieee, uint8_t ep, uint16_t gid);
bool    dgm_remove(uint64_t ieee, uint8_t ep, uint16_t gid);
uint8_t dgm_list(uint64_t ieee, uint16_t* out, uint8_t max);
bool    dgm_set(uint64_t ieee, uint8_t ep, const uint16_t* gids, uint8_t count);
bool    dgm_forget(uint64_t ieee);
// Boot: dgm_tbl_prune on the stored mirror, saved when a row went. Returns how many.
uint8_t dgm_prune(bool (*paired)(uint64_t ieee));
// dgm_tbl_group_of on the stored mirror.
uint16_t dgm_group_of(const uint64_t* ieee, const uint8_t* ep, uint8_t n);

// ── Global by-gid view (increment 3: the SPA "Groups" tab) ───────────────────
// Max distinct group ids the global view enumerates in one response.
static constexpr uint16_t DGM_MAX_GROUPS = 128;
// Serialize the whole table inverted by gid (ascending), one member per
// device endpoint:
//   {"groups":[{"gid":101,"members":[{"ieee":"0x...","ep":1},...]},...]}
// Pure (no NVS) so it is host-tested against a hand-built DgmTable.
// A full mirror fits DGM_ALL_JSON_MAX: 39 bytes a member, 27 a group.
static constexpr size_t DGM_ALL_JSON_MAX = 39u * DGM_MAX_DEVS * DGM_MAX_GIDS + 27u * DGM_MAX_GROUPS + 16;
size_t dgm_all_json(const DgmTable& t, char* buf, size_t cap);
// Load the mirror from NVS, then dgm_all_json. Runtime path for groups.all.
size_t dgm_all_json_live(char* buf, size_t cap);
