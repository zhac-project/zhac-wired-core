// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import core (R2): see zb_import_core.h. Pure C++ over ArduinoJson, host check test/host/zb_import/.
#include "zb_import_core.h"

#include <ArduinoJson.h>
#include <cstring>
#include <ctime>

#include "backup_format.h"
#include "json_buf.h"   // utf8_safe_copy, JsonWriter
#include "zb_import_stage.h"

namespace zbimport {

namespace {

// Exactly `digits` (at most 16) hex digits, either case, most significant first.
bool hex_str(const char* s, size_t digits, uint64_t* out) {
    if (strlen(s) != digits) return false;
    uint64_t r = 0;
    for (size_t i = 0; i < digits; i++) {
        const char c = s[i];
        const int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (x < 0) return false;
        r = r << 4 | (uint64_t)x;
    }
    *out = r;
    return true;
}

bool hex_num(JsonVariantConst v, size_t digits, uint64_t* out) {
    return v.is<const char*>() && hex_str(v.as<const char*>(), digits, out);
}

// An IEEE address: 16 hex digits, and not 0 or all FF. The hub reads 0 as "no device" (a record with it can be stored
// but never removed), and a coordinator IEEE becomes the radio's EUI64.
bool hex_ieee(JsonVariantConst v, uint64_t* out) {
    return hex_num(v, 16, out) && *out != 0 && *out != UINT64_MAX;
}

// 32 hex digits into 16 bytes. Its stack copies of the key are wiped on the way out.
bool hex_key(JsonVariantConst v, uint8_t* out) {
    if (!v.is<const char*>()) return false;
    const char* s = v.as<const char*>();
    char half[17] = {};
    uint64_t hi = 0, lo = 0;
    bool ok = strlen(s) == 32;
    if (ok) {
        memcpy(half, s, 16);
        ok = hex_str(half, 16, &hi) && hex_str(s + 16, 16, &lo);
    }
    if (ok)
        for (int i = 0; i < 8; i++) { out[i] = (uint8_t)(hi >> (56 - 8 * i)); out[8 + i] = (uint8_t)(lo >> (56 - 8 * i)); }
    zbstage::wipe(half, sizeof half);
    zbstage::wipe(&hi, sizeof hi);
    zbstage::wipe(&lo, sizeof lo);
    return ok;
}

// A number in 0..max; absent = `dflt` when optional.
bool num(JsonVariantConst v, uint32_t max, uint32_t* out, bool optional, uint32_t dflt = 0) {
    if (v.isNull()) { *out = dflt; return optional; }
    if (!v.is<uint32_t>() || v.as<uint32_t>() > max) return false;
    *out = v.as<uint32_t>();
    return true;
}

// Absent = empty; otherwise a string, cut to n - 1 bytes on a UTF-8 boundary (the cut is a warning).
bool text(JsonVariantConst v, char* dst, size_t n, uint16_t* warn) {
    dst[0] = 0;
    if (v.isNull()) return true;
    if (!v.is<const char*>()) return false;
    const char* s = v.as<const char*>();
    utf8_safe_copy(dst, n, s);
    if (strlen(dst) != strlen(s)) *warn |= kWarnNamesCut;
    return true;
}

bool clusters(JsonVariantConst v, uint16_t* dst, uint8_t* n, uint16_t* warn) {
    *n = 0;
    if (v.isNull()) return true;
    if (!v.is<JsonArrayConst>()) return false;
    for (JsonVariantConst c : v.as<JsonArrayConst>()) {
        uint32_t id;
        if (!num(c, 0xFFFF, &id, false)) return false;
        if (*n == ZAP_CLUSTERS_PER_EP) { *warn |= kWarnClustersCut; continue; }
        dst[(*n)++] = (uint16_t)id;
    }
    return true;
}

bool streq(JsonVariantConst v, const char* s) { return v.is<const char*>() && strcmp(v.as<const char*>(), s) == 0; }

Err parse_endpoints(JsonVariantConst v, Device* d, uint16_t* warn) {
    if (v.isNull()) return Err::None;
    if (!v.is<JsonArrayConst>()) return Err::Format;
    JsonArrayConst arr = v.as<JsonArrayConst>();
    if (arr.size() > kMaxEp) return Err::TooMany;
    for (JsonVariantConst e : arr) {
        Endpoint& x = d->eps[d->n_ep];
        uint32_t ep, profile, id;
        if (!e.is<JsonObjectConst>() || !num(e["ep"], 240, &ep, false) || ep == 0 || !num(e["profile"], 0xFFFF, &profile, true) ||
            !num(e["device_id"], 0xFFFF, &id, true) || !clusters(e["in"], x.in, &x.n_in, warn) || !clusters(e["out"], x.out, &x.n_out, warn))
            return Err::Format;
        x.ep = (uint8_t)ep;
        x.profile = (uint16_t)profile;
        x.device_id = (uint16_t)id;
        d->n_ep++;
    }
    return Err::None;
}

Err parse_device(JsonVariantConst v, const Plan& p, const Device* before, size_t n_before, Device* d, uint16_t* warn) {
    *d = Device{};
    if (!v.is<JsonObjectConst>()) return Err::Format;
    uint64_t ieee, nwk;
    if (!hex_ieee(v["ieee"], &ieee) || !hex_num(v["nwk"], 4, &nwk)) return Err::Hex;
    if (ieee == p.net.coordinator_ieee) return Err::CoordAsDevice;
    for (size_t i = 0; i < n_before; i++)
        if (before[i].ieee == ieee) return Err::DupDevice;
    if (nwk < 0x0001 || nwk > 0xFFF7) return Err::Nwk;
    d->ieee = ieee;
    d->nwk = (uint16_t)nwk;
    if (streq(v["type"], "router")) d->router = true;
    else if (!streq(v["type"], "end_device")) return Err::Format;
    JsonVariantConst ps = v["power_source"];
    if (streq(ps, "mains")) d->power = 1;
    else if (streq(ps, "battery")) d->power = 2;
    else if (!ps.isNull() && !streq(ps, "unknown")) return Err::Format;
    uint32_t mc;
    if (!text(v["name"], d->name, sizeof d->name, warn) || !text(v["manufacturer"], d->manufacturer, sizeof d->manufacturer, warn) ||
        !text(v["model"], d->model, sizeof d->model, warn) || !num(v["manufacturer_code"], 0xFFFF, &mc, true))
        return Err::Format;
    d->manufacturer_code = (uint16_t)mc;
    const Err e = parse_endpoints(v["endpoints"], d, warn);
    if (e != Err::None) return e;
    if (d->n_ep == 0) *warn |= kWarnNoEndpoints;
    return Err::None;
}

Err parse_root(JsonVariantConst root, Plan* p, Device* storage, size_t cap) {
    if (!root.is<JsonObjectConst>() || !streq(root["format"], "zhac-network-import")) return Err::Format;
    if (!root["version"].is<uint32_t>() || root["version"].as<uint32_t>() != 1) return Err::Version;
    const char* src = nullptr;
    for (const char* s : {"zigbee2mqtt", "zha", "zhac"})
        if (streq(root["source"], s)) src = s;
    if (!src) return Err::Format;
    memcpy(p->source, src, strlen(src) + 1);

    Network& n = p->net;
    JsonVariantConst jn = root["network"];
    if (!jn.is<JsonObjectConst>() || !num(root["created"], UINT32_MAX, &n.created, true)) return Err::Format;
    uint64_t v;
    uint32_t u;
    if (!hex_ieee(jn["coordinator_ieee"], &n.coordinator_ieee) || !hex_num(jn["pan_id"], 4, &v)) return Err::Hex;
    n.pan_id = (uint16_t)v;
    if (n.pan_id == 0x0000 || n.pan_id == 0xFFFF) return Err::Pan;
    if (!hex_num(jn["extended_pan_id"], 16, &n.ext_pan)) return Err::Hex;
    if (n.ext_pan == 0 || n.ext_pan == UINT64_MAX) return Err::ExtPan;
    if (!num(jn["channel"], 26, &u, false) || u < 11) return Err::Channel;
    n.channel = (uint8_t)u;
    if (!num(jn["nwk_update_id"], 255, &u, true)) return Err::Format;
    n.update_id = (uint8_t)u;
    if (!hex_key(jn["network_key"], n.key)) return Err::Key;
    if (!num(jn["network_key_seq"], 255, &u, true)) return Err::Format;
    if (u) return Err::KeySeq;
    if (!num(jn["nwk_frame_counter"], UINT32_MAX, &n.nwk_fc, true)) return Err::Format;   // absent = 0 = unknown

    JsonVariantConst jd = root["devices"];
    if (!jd.is<JsonArrayConst>()) return Err::Format;
    if (jd.size() > cap) return Err::TooMany;
    for (JsonVariantConst d : jd.as<JsonArrayConst>()) {
        const Err e = parse_device(d, *p, storage, p->n_devices, &storage[p->n_devices], &p->warnings);
        if (e != Err::None) return e;
        p->n_devices++;
    }
    return Err::None;
}

// The import file alone, or (apply) inside {"confirm":"IMPORT","import":...}. On any error `*out` is an empty plan:
// no key, no devices left behind.
Err parse_into(const char* json, size_t len, Plan* out, Device* storage, size_t cap, ArduinoJson::Allocator* pool, bool apply) {
    *out = Plan{};
    out->devices = storage;
    Err e = Err::Json;
    if (json && len > (apply ? kMaxApply : kMaxJson)) {
        e = Err::TooLarge;
    } else if (json) {
        JsonDocument doc = pool ? JsonDocument(pool) : JsonDocument();
        const DeserializationError de = deserializeJson(doc, json, len);
        if (de == DeserializationError::NoMemory) {
            e = Err::NoMemory;   // the hub's memory, not the file
        } else if (!de) {
            JsonVariantConst root = doc.as<JsonVariantConst>();
            if (apply && !streq(root["confirm"], "IMPORT")) e = Err::Confirm;
            else e = parse_root(apply ? root["import"] : root, out, storage, cap);
        }
    }
    if (e != Err::None) { *out = Plan{}; out->devices = storage; }
    return e;
}

}  // namespace

Err parse(const char* json, size_t len, Plan* out, Device* storage, size_t cap, ArduinoJson::Allocator* pool) {
    return parse_into(json, len, out, storage, cap, pool, false);
}

Err parse_apply(const char* body, size_t len, Plan* out, Device* storage, size_t cap, ArduinoJson::Allocator* pool) {
    return parse_into(body, len, out, storage, cap, pool, true);
}

const char* err_text(Err e) {
    switch (e) {
        case Err::None:          return "ok";
        case Err::Json:          return "The file is not valid JSON.";
        case Err::Format:        return "The file is not a ZHAC network import, or a field has the wrong type.";
        case Err::Version:       return "This import file version is not supported.";
        case Err::Hex:           return "An address is not hexadecimal of the right length, or an IEEE address is all 00 or all ff.";
        case Err::Channel:       return "The channel must be 11 to 26.";
        case Err::Pan:           return "The PAN id is reserved (0000 or ffff).";
        case Err::ExtPan:        return "The extended PAN id is reserved (all 00 or all ff).";
        case Err::Key:           return "The network key must be exactly 32 hex digits.";
        case Err::DupDevice:     return "The same device is listed twice.";
        case Err::CoordAsDevice: return "The coordinator is listed as a device.";
        case Err::Nwk:           return "A device's network address is out of range (0001 to fff7).";
        case Err::TooMany:       return "Too many devices for this hub, or a device with more than 8 endpoints.";
        case Err::TooLarge:      return "The file is larger than 256 KiB.";   // kMaxJson (static_assert below)
        case Err::Confirm:       return "The import was not confirmed.";
        case Err::KeySeq:        return "key_seq_unsupported";
        case Err::NoMemory:      return "no_memory";
    }
    return "Unknown error.";
}
static_assert(kMaxJson == 256 * 1024, "err_text(Err::TooLarge) names the limit");

size_t error_json(Err e, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    JsonWriter w(out, cap - 1);   // room for the NUL
    w.raw("{\"error\":\"").raw(err_text(e)).raw("\"}");   // err_text: fixed English, nothing to escape
    const size_t len = w.finish();
    out[len] = 0;   // len is 0 on overflow: an empty string
    return len;
}

size_t preview_json(const Plan& p, size_t current_devices, uint16_t current_pan, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    unsigned routers = 0, with_ep = 0;
    for (size_t i = 0; i < p.n_devices; i++) {
        routers += p.devices[i].router;
        with_ep += p.devices[i].n_ep > 0;
    }
    const Network& n = p.net;
    JsonWriter w(out, cap - 1);   // room for the NUL
    w.raw("{\"source\":\"").str(p.source, sizeof p.source).raw("\",\"network\":{");
    w.fmt("\"coordinator_ieee\":\"%016llx\",\"pan_id\":\"%04x\",\"extended_pan_id\":\"%016llx\",\"channel\":%u,\"key_seq\":%u},",
          (unsigned long long)n.coordinator_ieee, n.pan_id, (unsigned long long)n.ext_pan, n.channel, n.key_seq);
    w.fmt("\"devices\":%zu,\"routers\":%u,\"end_devices\":%zu,\"with_endpoints\":%u,\"warnings\":[", p.n_devices, routers,
          p.n_devices - routers, with_ep);
    const struct { uint16_t bit; const char* code; } kWarn[] = {{kWarnClustersCut, "clusters_cut"}, {kWarnNamesCut, "names_cut"},
                                                                 {kWarnNoEndpoints, "no_endpoints"}};
    bool first = true;
    for (const auto& k : kWarn) {
        if (!(p.warnings & k.bit)) continue;
        w.fmt("%s\"%s\"", first ? "" : ",", k.code);
        first = false;
    }
    w.fmt("],\"replaces\":{\"devices\":%zu,\"pan_id\":\"%04x\"}}", current_devices, current_pan);
    const size_t len = w.finish();
    out[len] = 0;   // len is 0 on overflow: an empty string
    return len;
}

void to_record(const Device& d, ZapDevice* out) {
    memset(out, 0, sizeof *out);
    out->ieee_addr = d.ieee;
    out->nwk_addr = d.nwk;
    out->protocol = PROTO_ZIGBEE;
    out->device_type = d.router ? 1 : 2;   // the node descriptor's logical type: router, end device
    out->manufacturer_code = d.manufacturer_code;
    memcpy(out->model_id, d.model, strnlen(d.model, sizeof out->model_id - 1));
    memcpy(out->manufacturer_name, d.manufacturer, strnlen(d.manufacturer, sizeof out->manufacturer_name - 1));
    memcpy(out->friendly_name, d.name, strnlen(d.name, sizeof out->friendly_name - 1));
    out->power_source = d.power == 1 ? 1 : d.power == 2 ? 3 : 0;   // ZCL Basic powerSource: 1 mains, 3 battery
    const uint8_t n_ep = d.n_ep < kMaxEp ? d.n_ep : (uint8_t)kMaxEp;
    out->endpoint_count = n_ep;
    for (uint8_t i = 0; i < n_ep; i++) {
        const Endpoint& e = d.eps[i];
        out->endpoints[i] = e.ep;
        for (uint8_t j = 0; j < e.n_in && j < ZAP_CLUSTERS_PER_EP; j++) out->clusters[i][j] = e.in[j];
        for (uint8_t j = 0; j < e.n_out && j < ZAP_CLUSTERS_PER_EP; j++) out->clusters_out[i][j] = e.out[j];
    }
    // READY means "model + manufacturer known" and is not interviewed again on rejoin: only with endpoints and an identity.
    const bool identity = d.model[0] || d.manufacturer[0];
    out->interview_state = (uint8_t)(n_ep && identity ? InterviewState::IDENTITY_READY : InterviewState::NONE);
    out->support_state = (uint8_t)SupportState::UNKNOWN;
    out->configure_state = (uint8_t)ConfigureState::PENDING;
}

size_t open_backup_json(const Network& n, const ExportRow* rows, size_t n_rows, const char* fw, uint32_t now, char* out, size_t cap) {
    if (!out || cap == 0 || (!rows && n_rows)) return 0;
    JsonWriter w(out, cap - 1);   // room for the NUL
    w.raw("{\"metadata\":{\"format\":\"zigpy/open-coordinator-backup\",\"version\":1,\"source\":\"zhac@");
    if (fw) w.str(fw, strlen(fw));
    w.raw("\",\"internal\":{");
    const time_t t = now;
    struct tm tm;
    if (now && gmtime_r(&t, &tm))   // "+00:00", not "Z": Python's datetime.fromisoformat (zigpy) reads the former before 3.11
        w.fmt("\"date\":\"%04d-%02d-%02dT%02d:%02d:%02d+00:00\"", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    w.fmt("}},\"coordinator_ieee\":\"%016llx\",\"pan_id\":\"%04x\",\"extended_pan_id\":\"%016llx\",", (unsigned long long)n.coordinator_ieee,
          n.pan_id, (unsigned long long)n.ext_pan);
    w.fmt("\"nwk_update_id\":%u,\"security_level\":5,\"channel\":%u,\"channel_mask\":[%u],\"network_key\":{\"key\":\"",
          n.update_id, n.channel, n.channel);
    for (uint8_t b : n.key) w.fmt("%02x", b);   // straight into the reply: no second copy of the key on the stack
    w.fmt("\",\"sequence_number\":%u,\"frame_counter\":%u},\"devices\":[", n.key_seq, (unsigned)n.nwk_fc);
    for (size_t i = 0; i < n_rows && w.ok(); i++)
        w.fmt("%s{\"nwk_address\":\"%04x\",\"ieee_address\":\"%016llx\",\"is_child\":false}", i ? "," : "", rows[i].nwk,
              (unsigned long long)rows[i].ieee);
    w.raw("]}");
    const size_t len = w.finish();
    if (!len) memset(out, 0, w.len() + 1);   // overflow: no half-written key left in the caller's buffer, an empty string
    else out[len] = 0;
    return len;
}

uint32_t frame_counter_target(const Network& n, uint32_t now, uint32_t fc_now) {
    // Unknown: from 1 (fc_target returns 0 for 0; one frame more is lost in its rounding to 1024) over its unknown span
    // (created 0: 90 days), as the file's date says nothing about a counter it does not have.
    return n.nwk_fc ? backup::fc_target(n.nwk_fc, n.created, now, fc_now) : backup::fc_target(1, 0, now, fc_now);
}

uint32_t clock_s(int64_t t) {
    return t >= 1700000000 && t <= UINT32_MAX ? (uint32_t)t : 0;   // backup.cpp's kClockSet
}

bool backup_fresh(int64_t at_s, int64_t now_s) {
    return at_s >= 0 && now_s >= at_s && now_s - at_s <= kBackupFreshS;
}

bool ota_settled(const char* ota_state) {
    return ota_state && strcmp(ota_state, "verified") == 0;   // anything else, unknown included, is not
}

const char* refusal(const char* ota_state, bool restarting, bool zigbee_up) {
    return !ota_settled(ota_state) ? "on_trial" : restarting ? "restarting" : !zigbee_up ? "zigbee_not_running" : nullptr;
}

Stop apply(const Plan& p, uint32_t min_fc, uint32_t now, ApplyIo& io) {
    io.forget_all();
    for (size_t i = 0; i < p.n_devices; i++) {
        ZapDevice rec;
        to_record(p.devices[i], &rec);
        // Heard by the old coordinator until now: counted from the import (the cloud's offline alerts skip a device
        // never seen with a set clock), not "never".
        rec.last_seen = now;
        if (!io.add(rec)) return Stop::Records;
        if ((i + 1) % 16 == 0) io.breathe();
    }
    // The records persist before the stage and the mark: a cut leaves the import's records and the old network,
    // which the import (again) or the full backup the gate asked for repairs.
    if (!io.flush()) return Stop::Records;
    zbstage::Stage st{};
    st.coordinator_ieee = p.net.coordinator_ieee;
    st.pan_id = p.net.pan_id;
    st.ext_pan = p.net.ext_pan;
    st.channel = p.net.channel;
    st.update_id = p.net.update_id;
    memcpy(st.key, p.net.key, sizeof st.key);
    st.min_fc = min_fc;
    uint8_t blob[zbstage::kStageLen];
    const size_t n = zbstage::encode_stage(st, blob, sizeof blob);
    const bool staged = n && io.put_stage(blob, n);
    zbstage::wipe(&st, sizeof st);
    zbstage::wipe(blob, sizeof blob);
    // The mark last: only now does the next boot act. A failed stage or mark write leaves no key at rest (best effort).
    const Stop stop = !staged ? Stop::Stage : io.put_mark() ? Stop::Done : Stop::Mark;
    if (stop != Stop::Done) io.drop_stage();
    return stop;
}

bool export_row(const ZapDevice& d, uint64_t coordinator_ieee, ExportRow* out) {
    if (d.protocol != PROTO_ZIGBEE || zap_dev_is_removed(&d) || d.ieee_addr == coordinator_ieee || d.ieee_addr == 0 ||
        d.ieee_addr == UINT64_MAX || d.nwk_addr < 0x0001 || d.nwk_addr > 0xFFF7)
        return false;
    *out = ExportRow{d.ieee_addr, d.nwk_addr};
    return true;
}

uint32_t export_frame_counter(uint32_t live) {
    constexpr uint32_t kMargin = 100000;   // backup::fc_target's
    return live > UINT32_MAX - kMargin ? UINT32_MAX : live + kMargin;
}

}  // namespace zbimport
