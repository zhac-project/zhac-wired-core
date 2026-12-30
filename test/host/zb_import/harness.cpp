// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of the network import core (main/zb_import_core.cpp, R2): parsing and validating the import JSON v1, the
// preview reply, the device records, the frame counter target, the open backup export; the apply request, its order
// (records, stage, mark: the stage and the mark through the fake NVS of ../nvs_fake), the stage codec
// (components/esp_zigbee_backend/include/zb_import_stage.h) and the export rows. The network key is a secret: only
// the fake key below.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <malloc.h>   // malloc_usable_size: the test allocators' shrink, as heap_caps_get_allocated_size on the hub
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "backup_format.h"
#include "nvs.h"
#include "zb_import_core.h"
#include "zb_import_stage.h"

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("  FAIL: %s\n", m); } else printf("  ok:   %s\n", m); } while (0)

using namespace zbimport;

static const char* const kKeyHex = "000102030405060708090a0b0c0d0e0f";

static const std::string kNet =
    R"("network":{"coordinator_ieee":"00124b0012345678","pan_id":"1a62","extended_pan_id":"dddddddddddddddd",)"
    R"("channel":11,"network_key":"000102030405060708090a0b0c0d0e0f","network_key_seq":0,"nwk_frame_counter":123456})";
static const std::string kDev1 =
    R"({"ieee":"00158d0001234567","nwk":"c9e8","name":"Kitchen door","type":"end_device","manufacturer":"LUMI",)"
    R"("manufacturer_code":4447,"model":"lumi.sensor_magnet.aq2","power_source":"battery",)"
    R"("endpoints":[{"ep":1,"profile":260,"device_id":24321,"in":[0,3,6],"out":[0,4]}]})";

static std::string mk(const std::string& devs, const std::string& net = kNet, const std::string& created = "1765900000") {
    return R"({"format":"zhac-network-import","version":1,"source":"zigbee2mqtt","created":)" + created + "," + net +
           R"(,"devices":[)" + devs + "]}";
}
static std::string sample() { return mk(kDev1); }

// The first `from` in `s` becomes `to`; a sample that lacks it is a broken test.
static std::string rep(std::string s, const std::string& from, const std::string& to) {
    const size_t at = s.find(from);
    if (at == std::string::npos) { s_fail++; printf("  FAIL: test bug, \"%s\" is not in the sample\n", from.c_str()); return s; }
    return s.replace(at, from.size(), to);
}

// A router (even i) or end device (odd i) with an endpoint, ieee 00158d00000000NN.
static std::string dev(int i, const char* endpoints = R"([{"ep":1,"in":[0],"out":[]}])") {
    char b[400];
    snprintf(b, sizeof b, R"({"ieee":"00158d00000000%02x","nwk":"%04x","name":"d%d","type":"%s","endpoints":%s})", i, 0x1000 + i, i,
             i % 2 ? "end_device" : "router", endpoints);
    return b;
}

// Storage is poisoned: a field the parser leaves alone shows up as garbage.
struct Run {
    std::vector<Device> st;
    Plan plan;
    Err err;
    explicit Run(const std::string& j, size_t cap = 8) : st(cap) {
        if (cap) memset(st.data(), 0xAA, st.size() * sizeof(Device));
        memset(&plan, 0xAA, sizeof plan);
        err = parse(j.data(), j.size(), &plan, st.data(), cap);
    }
};

static bool contains(const char* hay, size_t n, const void* needle, size_t m) { return memmem(hay, n, needle, m) != nullptr; }

static void test_parse() {
    printf("parse\n");
    Run r(sample());
    CHECK(r.err == Err::None, "the sample parses");
    CHECK(strcmp(r.plan.source, "zigbee2mqtt") == 0, "source");
    const Network& n = r.plan.net;
    CHECK(n.coordinator_ieee == 0x00124b0012345678ull, "coordinator ieee, most significant first");
    CHECK(n.pan_id == 0x1a62 && n.ext_pan == 0xddddddddddddddddull && n.channel == 11, "pan id, extended pan id, channel");
    uint8_t key[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)i;
    CHECK(memcmp(n.key, key, 16) == 0, "the key bytes equal the fake key");
    CHECK(n.key_seq == 0 && n.nwk_fc == 123456 && n.created == 1765900000, "key seq, frame counter, created");
    CHECK(n.update_id == 0, "no update id in the file: 0");
    Run u(rep(sample(), "\"nwk_frame_counter\":123456", "\"nwk_frame_counter\":123456,\"nwk_update_id\":3"));
    CHECK(u.err == Err::None && u.plan.net.update_id == 3, "the old network's update id: its devices refuse a channel change with a lower one");
    Run big(rep(sample(), "\"nwk_frame_counter\":123456", "\"nwk_frame_counter\":123456,\"nwk_update_id\":256"));
    CHECK(big.err == Err::Format, "an update id over one byte: refused");
    CHECK(r.plan.n_devices == 1 && r.plan.devices == r.st.data() && r.plan.warnings == 0, "one device in the caller's storage, no warnings");
    const Device& d = r.plan.devices[0];
    CHECK(d.ieee == 0x00158d0001234567ull && d.nwk == 0xc9e8, "device ieee and nwk");
    CHECK(strcmp(d.name, "Kitchen door") == 0 && strcmp(d.manufacturer, "LUMI") == 0 && strcmp(d.model, "lumi.sensor_magnet.aq2") == 0 &&
          d.manufacturer_code == 4447, "name, manufacturer, model, manufacturer code");
    CHECK(!d.router && d.power == 2, "end device on battery");
    CHECK(d.n_ep == 1 && d.eps[0].ep == 1 && d.eps[0].profile == 260 && d.eps[0].device_id == 24321, "endpoint");
    CHECK(d.eps[0].n_in == 3 && d.eps[0].in[0] == 0 && d.eps[0].in[1] == 3 && d.eps[0].in[2] == 6 &&
          d.eps[0].n_out == 2 && d.eps[0].out[0] == 0 && d.eps[0].out[1] == 4, "in and out clusters");

    Run up(rep(rep(sample(), "00124b0012345678", "00124B0012345678"), "1a62", "1A62"));
    CHECK(up.err == Err::None && up.plan.net.coordinator_ieee == 0x00124b0012345678ull && up.plan.net.pan_id == 0x1a62, "upper-case hex is read");

    const std::string s = sample() + "{{{ garbage past the length";
    Run cut(s.substr(0, sample().size()));
    std::vector<Device> st(2);
    Plan p;
    CHECK(parse(s.data(), sample().size(), &p, st.data(), 2) == Err::None, "the length is honoured, no NUL needed");

    Run pw(rep(rep(sample(), "\"type\":\"end_device\"", "\"type\":\"router\""), "\"battery\"", "\"mains\""));
    CHECK(pw.err == Err::None && pw.plan.devices[0].router && pw.plan.devices[0].power == 1, "router on mains");
    Run unk(rep(sample(), ",\"power_source\":\"battery\"", ""));
    CHECK(unk.err == Err::None && unk.plan.devices[0].power == 0, "no power source = unknown");
    Run opt(mk(R"({"ieee":"00158d0001234567","nwk":"c9e8","type":"router"})"));
    CHECK(opt.err == Err::None && opt.plan.devices[0].name[0] == 0 && opt.plan.devices[0].model[0] == 0 &&
          opt.plan.devices[0].manufacturer[0] == 0 && opt.plan.devices[0].manufacturer_code == 0 && opt.plan.devices[0].power == 0,
          "name, manufacturer, model, power source are optional");
}

static void test_refusals() {
    printf("refusals\n");
    CHECK(Run("not json at all").err == Err::Json, "not JSON");
    CHECK(Run("").err == Err::Json, "empty input");
    CHECK(Run("[1,2]").err == Err::Format, "JSON that is not an object");
    CHECK(Run(rep(sample(), "zhac-network-import", "something-else")).err == Err::Format, "another format");
    CHECK(Run(rep(sample(), "\"version\":1", "\"version\":2")).err == Err::Version, "version 2");
    CHECK(Run(rep(sample(), "\"version\":1,", "")).err == Err::Version, "no version");
    CHECK(Run(rep(sample(), "\"zigbee2mqtt\"", "\"deconz\"")).err == Err::Format, "an unknown source");
    CHECK(Run(rep(sample(), "\"nwk_frame_counter\":123456", "\"nwk_frame_counter\":-1")).err == Err::Format, "a negative frame counter");
    CHECK(Run(rep(sample(), "\"devices\":[", "\"devs\":[")).err == Err::Format, "no devices array");
    CHECK(Run(rep(sample(), "\"network\":", "\"net\":")).err == Err::Format, "no network object");
    CHECK(Run(rep(sample(), "\"end_device\"", "\"coordinator\"")).err == Err::Format, "a device type that is no router or end device");
    CHECK(Run(rep(sample(), "\"battery\"", "\"solar\"")).err == Err::Format, "an unknown power source");
    CHECK(Run(rep(sample(), "\"ep\":1", "\"ep\":0")).err == Err::Format, "endpoint 0");
    CHECK(Run(rep(sample(), "[0,3,6]", "[0,70000]")).err == Err::Format, "a cluster above 16 bits");

    CHECK(Run(rep(sample(), "\"00124b0012345678\"", "\"00124b001234567g\"")).err == Err::Hex, "coordinator ieee: not hex");
    CHECK(Run(rep(sample(), "\"00158d0001234567\"", "\"00158d000123456\"")).err == Err::Hex, "device ieee: 15 digits");
    CHECK(Run(rep(sample(), "\"1a62\"", "\"1a6\"")).err == Err::Hex, "pan id: 3 digits");
    CHECK(Run(rep(sample(), "\"1a62\"", "\"1a620\"")).err == Err::Hex, "pan id: 5 digits");
    CHECK(Run(rep(sample(), "\"dddddddddddddddd\"", "\"dddddddddddddddx\"")).err == Err::Hex, "extended pan id: not hex");
    CHECK(Run(rep(sample(), "\"c9e8\"", "\"zzzz\"")).err == Err::Hex, "nwk: not hex");
    CHECK(Run(rep(sample(), "\"c9e8\"", "51688")).err == Err::Hex, "nwk: a number, not a string");
    CHECK(Run(rep(sample(), "\"00124b0012345678\"", "\"0000000000000000\"")).err == Err::Hex, "coordinator ieee all 00");
    CHECK(Run(rep(sample(), "\"00124b0012345678\"", "\"ffffffffffffffff\"")).err == Err::Hex, "coordinator ieee all ff");
    CHECK(Run(rep(sample(), "\"00124b0012345678\"", "\"FFFFFFFFFFFFFFFF\"")).err == Err::Hex, "coordinator ieee all FF, upper case");
    CHECK(Run(rep(sample(), "\"00158d0001234567\"", "\"0000000000000000\"")).err == Err::Hex, "device ieee all 00");
    CHECK(Run(rep(sample(), "\"00158d0001234567\"", "\"ffffffffffffffff\"")).err == Err::Hex, "device ieee all ff");
    CHECK(Run(mk(kDev1 + "," + rep(kDev1, "00158d0001234567", "0000000000000000"))).err == Err::Hex, "a second device with ieee 00");
    CHECK(Run(rep(sample(), "\"00158d0001234567\"", "\"0000000000000001\"")).err == Err::None &&
          Run(rep(sample(), "\"00158d0001234567\"", "\"fffffffffffffffe\"")).err == Err::None, "ieee 1 and ffff...fe are fine");

    CHECK(Run(rep(sample(), "\"channel\":11", "\"channel\":10")).err == Err::Channel, "channel 10");
    CHECK(Run(rep(sample(), "\"channel\":11", "\"channel\":27")).err == Err::Channel, "channel 27");
    CHECK(Run(rep(sample(), "\"channel\":11", "\"channel\":26")).err == Err::None, "channel 26 is fine");
    CHECK(Run(rep(sample(), "\"channel\":11", "\"channel\":\"11\"")).err == Err::Channel, "channel as text");

    CHECK(Run(rep(sample(), "\"1a62\"", "\"0000\"")).err == Err::Pan, "pan id 0000");
    CHECK(Run(rep(sample(), "\"1a62\"", "\"ffff\"")).err == Err::Pan, "pan id ffff");
    CHECK(Run(rep(sample(), "\"1a62\"", "\"FFFF\"")).err == Err::Pan, "pan id FFFF");
    CHECK(Run(rep(sample(), "\"dddddddddddddddd\"", "\"0000000000000000\"")).err == Err::ExtPan, "extended pan all 00");
    CHECK(Run(rep(sample(), "\"dddddddddddddddd\"", "\"ffffffffffffffff\"")).err == Err::ExtPan, "extended pan all FF");

    CHECK(Run(rep(sample(), kKeyHex, "000102030405060708090a0b0c0d0e0")).err == Err::Key, "key: 31 digits");
    CHECK(Run(rep(sample(), kKeyHex, "000102030405060708090a0b0c0d0e0f00")).err == Err::Key, "key: 34 digits");
    CHECK(Run(rep(sample(), kKeyHex, "000102030405060708090a0b0c0d0e0g")).err == Err::Key, "key: not hex");
    CHECK(Run(rep(sample(), "\"network_key\":\"000102030405060708090a0b0c0d0e0f\",", "")).err == Err::Key, "no key");

    // A key rotated before (sequence number not 0): the stack would form the network with sequence 0, which the devices
    // do not take. Refused until ezb_secur_switch_network_key is bench-tested.
    CHECK(Run(rep(sample(), "\"network_key_seq\":0", "\"network_key_seq\":1")).err == Err::KeySeq &&
          Run(rep(sample(), "\"network_key_seq\":0", "\"network_key_seq\":255")).err == Err::KeySeq, "key sequence 1 or 255: refused");
    CHECK(Run(rep(sample(), ",\"network_key_seq\":0", "")).err == Err::None, "no key sequence = 0: fine");
    char ks[64];
    CHECK(error_json(Err::KeySeq, ks, sizeof ks) && strcmp(ks, "{\"error\":\"key_seq_unsupported\"}") == 0,
          "its 400 reply is {\"error\":\"key_seq_unsupported\"}, a code the browser words");
    Run ksr(rep(sample(), "\"network_key_seq\":0", "\"network_key_seq\":3"));
    bool ks_wiped = ksr.plan.n_devices == 0;
    for (int i = 0; i < 16; i++) ks_wiped = ks_wiped && ksr.plan.net.key[i] == 0;
    CHECK(ksr.err == Err::KeySeq && ks_wiped, "refused after the key was read: the plan keeps no key");

    CHECK(Run(mk(kDev1 + "," + kDev1)).err == Err::DupDevice, "the same device twice");
    CHECK(Run(mk(kDev1 + "," + rep(kDev1, "00158d0001234567", "00158D0001234567"))).err == Err::DupDevice, "the same device twice, other case");
    CHECK(Run(rep(sample(), "\"00158d0001234567\"", "\"00124b0012345678\"")).err == Err::CoordAsDevice, "the coordinator among the devices");

    CHECK(Run(rep(sample(), "\"c9e8\"", "\"0000\"")).err == Err::Nwk, "nwk 0000");
    CHECK(Run(rep(sample(), "\"c9e8\"", "\"fff8\"")).err == Err::Nwk, "nwk fff8");
    CHECK(Run(rep(sample(), "\"c9e8\"", "\"0001\"")).err == Err::None, "nwk 0001 is fine");
    CHECK(Run(rep(sample(), "\"c9e8\"", "\"fff7\"")).err == Err::None, "nwk fff7 is fine");

    std::string big = sample();
    big.insert(big.size() - 2, std::string(kMaxJson, ' '));
    CHECK(Run(big).err == Err::TooLarge, "more than kMaxJson");
    CHECK(Run(big.substr(0, kMaxJson)).err != Err::TooLarge, "exactly kMaxJson is not too large");

    Run bad(rep(sample(), "\"channel\":11", "\"channel\":10"));
    bool wiped = bad.plan.n_devices == 0 && bad.plan.net.pan_id == 0;
    for (int i = 0; i < 16; i++) wiped = wiped && bad.plan.net.key[i] == 0;
    CHECK(wiped, "a refused file leaves an empty plan, no key behind");
}

static void test_limits() {
    printf("limits\n");
    Run r3(mk(dev(2) + "," + dev(3) + "," + dev(4)), 2);
    CHECK(r3.err == Err::TooMany && r3.plan.n_devices == 0, "3 devices into a pool of 2: refused, nothing imported");
    Run r2(mk(dev(2) + "," + dev(3)), 2);
    CHECK(r2.err == Err::None && r2.plan.n_devices == 2, "2 devices into a pool of 2");
    Run r0(mk(""), 0);
    CHECK(r0.err == Err::None && r0.plan.n_devices == 0, "no devices, no storage");

    std::string eps;
    for (int i = 1; i <= 9; i++) eps += std::string(i > 1 ? "," : "") + "{\"ep\":" + std::to_string(i) + "}";
    Run e9(mk(dev(2, ("[" + eps + "]").c_str())));
    CHECK(e9.err == Err::TooMany, "9 endpoints on a device");
    eps = eps.substr(0, eps.rfind(','));
    Run e8(mk(dev(2, ("[" + eps + "]").c_str())));
    CHECK(e8.err == Err::None && e8.plan.devices[0].n_ep == 8 && e8.plan.devices[0].eps[7].ep == 8, "8 endpoints");

    Run c(rep(sample(), "[0,3,6]", "[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14]"));
    CHECK(c.err == Err::None && c.plan.devices[0].eps[0].n_in == ZAP_CLUSTERS_PER_EP && c.plan.devices[0].eps[0].in[11] == 11 &&
          (c.plan.warnings & kWarnClustersCut), "in clusters past 12 are cut with a warning");
    Run o(rep(sample(), "[0,4]", "[0,1,2,3,4,5,6,7,8,9,10,11,12]"));
    CHECK(o.err == Err::None && o.plan.devices[0].eps[0].n_out == ZAP_CLUSTERS_PER_EP && (o.plan.warnings & kWarnClustersCut),
          "out clusters past 12 are cut with a warning");
    Run f(rep(sample(), "[0,3,6]", "[0,1,2,3,4,5,6,7,8,9,10,11]"));
    CHECK(f.err == Err::None && f.plan.devices[0].eps[0].n_in == 12 && !(f.plan.warnings & kWarnClustersCut), "exactly 12 is no cut");
}

static void test_names() {
    printf("names\n");
    std::string name;
    for (int i = 0; i < 20; i++) name += "ж";                      // 40 bytes
    Run r(rep(sample(), "Kitchen door", name));
    const char* got = r.plan.devices[0].name;
    CHECK(r.err == Err::None && strlen(got) <= 29 && strlen(got) == 28 && memcmp(got, name.data(), 28) == 0,
          "40 bytes of Cyrillic: cut to 14 whole letters, 28 bytes");
    CHECK((r.plan.warnings & kWarnNamesCut) != 0, "the cut is a warning");
    CHECK(((unsigned char)got[27] & 0xC0) == 0x80 && ((unsigned char)got[26] & 0xC0) == 0xC0, "it ends on a full code point");

    std::string fit;
    for (int i = 0; i < 14; i++) fit += "ж";
    fit += "x";                                                     // 29 bytes
    Run f(rep(sample(), "Kitchen door", fit));
    CHECK(f.err == Err::None && strcmp(f.plan.devices[0].name, fit.c_str()) == 0 && !(f.plan.warnings & kWarnNamesCut),
          "29 bytes fit, no warning");
    Run a(rep(sample(), "Kitchen door", std::string(40, 'a')));
    CHECK(a.err == Err::None && strlen(a.plan.devices[0].name) == 29 && (a.plan.warnings & kWarnNamesCut), "40 ASCII bytes: cut at 29");
    Run m(rep(sample(), "lumi.sensor_magnet.aq2", std::string(40, 'm')));
    CHECK(m.err == Err::None && strlen(m.plan.devices[0].model) == 33 && (m.plan.warnings & kWarnNamesCut), "a model past 33 bytes is cut with the same warning");
}

static void test_no_endpoints() {
    printf("no endpoints\n");
    Run none(mk(R"({"ieee":"00158d0001234567","nwk":"c9e8","type":"router","model":"X"})"));
    CHECK(none.err == Err::None && none.plan.devices[0].n_ep == 0 && (none.plan.warnings & kWarnNoEndpoints), "no endpoints member: warning");
    Run empty(rep(sample(), R"([{"ep":1,"profile":260,"device_id":24321,"in":[0,3,6],"out":[0,4]}])", "[]"));
    CHECK(empty.err == Err::None && empty.plan.devices[0].n_ep == 0 && (empty.plan.warnings & kWarnNoEndpoints), "empty endpoints: warning");
    ZapDevice z;
    to_record(empty.plan.devices[0], &z);
    CHECK(z.endpoint_count == 0 && z.interview_state == (uint8_t)InterviewState::NONE && z.configure_state == (uint8_t)ConfigureState::PENDING,
          "such a device is recorded as not interviewed, configure pending");
    Run noep_id(mk(R"({"ieee":"00158d0001234567","nwk":"c9e8","type":"router","manufacturer":"LUMI","model":"X"})"));
    to_record(noep_id.plan.devices[0], &z);
    CHECK(z.endpoint_count == 0 && z.interview_state == (uint8_t)InterviewState::NONE, "no endpoints: not interviewed, identity or not");
    Run with(sample());
    CHECK(!(with.plan.warnings & kWarnNoEndpoints), "a device with endpoints: no warning");
}

// A record is READY only with endpoints and a model or manufacturer (the hub's READY = "model+mfg known", and a READY
// device is not interviewed again on rejoin).
static void test_identity() {
    printf("endpoints without identity\n");
    const std::string eps = R"("endpoints":[{"ep":1,"in":[0,6],"out":[]}])";
    const auto rec = [&](const std::string& ident, ZapDevice* z) {
        Run r(mk(R"({"ieee":"00158d0001234567","nwk":"c9e8","type":"router",)" + ident + eps + "}"));
        if (r.err != Err::None) { s_fail++; printf("  FAIL: test bug, the device does not parse\n"); memset(z, 0, sizeof *z); return; }
        to_record(r.plan.devices[0], z);
    };
    ZapDevice z;
    rec("", &z);
    CHECK(z.endpoint_count == 1 && z.endpoints[0] == 1 && z.clusters[0][1] == 6, "no model, no manufacturer: the endpoints are recorded");
    CHECK(z.interview_state == (uint8_t)InterviewState::NONE && z.configure_state == (uint8_t)ConfigureState::PENDING,
          "... but interview pending, configure pending");
    rec(R"("model":"","manufacturer":"",)", &z);
    CHECK(z.interview_state == (uint8_t)InterviewState::NONE, "empty model and manufacturer strings: interview pending");
    rec(R"("model":"lumi.sensor_magnet.aq2",)", &z);
    CHECK(z.interview_state == (uint8_t)InterviewState::IDENTITY_READY, "a model alone: interview complete");
    rec(R"("manufacturer":"LUMI",)", &z);
    CHECK(z.interview_state == (uint8_t)InterviewState::IDENTITY_READY, "a manufacturer alone: interview complete");
    rec(R"("manufacturer_code":4447,"name":"Lamp",)", &z);
    CHECK(z.interview_state == (uint8_t)InterviewState::NONE, "a name and a manufacturer code are no identity");
}

static void test_preview() {
    printf("preview\n");
    // 3 devices: 2 routers (even), 1 end device; 2 with endpoints.
    Run r(mk(dev(2) + "," + dev(3) + "," + dev(4, "[]")));
    CHECK(r.err == Err::None && (r.plan.warnings & kWarnNoEndpoints), "an empty device warns");
    char buf[1024];
    const size_t n = preview_json(r.plan, 7, 0xbeef, buf, sizeof buf);
    CHECK(n > 0 && n < sizeof buf && buf[n] == 0 && n == strlen(buf), "the reply is NUL-terminated");
    JsonDocument d;
    CHECK(!deserializeJson(d, buf, n), "the reply is JSON");
    CHECK(strcmp(d["source"] | "", "zigbee2mqtt") == 0, "source");
    CHECK(strcmp(d["network"]["coordinator_ieee"] | "", "00124b0012345678") == 0 && strcmp(d["network"]["pan_id"] | "", "1a62") == 0 &&
          strcmp(d["network"]["extended_pan_id"] | "", "dddddddddddddddd") == 0 && d["network"]["channel"] == 11 &&
          d["network"]["key_seq"] == 0, "network");
    CHECK(d["devices"] == 3 && d["routers"] == 2 && d["end_devices"] == 1 && d["with_endpoints"] == 2, "counts");
    JsonArray w = d["warnings"];
    bool noep = false;
    for (JsonVariant v : w) noep = noep || strcmp(v | "", "no_endpoints") == 0;
    CHECK(w.size() == 1 && noep, "warnings: the one code");
    CHECK(d["replaces"]["devices"] == 7 && strcmp(d["replaces"]["pan_id"] | "", "beef") == 0, "what the import replaces");

    Run clean(sample());
    char b2[1024];
    const size_t n2 = preview_json(clean.plan, 0, 0, b2, sizeof b2);
    JsonDocument d2;
    CHECK(!deserializeJson(d2, b2, n2) && d2["warnings"].is<JsonArray>() && d2["warnings"].size() == 0 &&
          strcmp(d2["replaces"]["pan_id"] | "", "0000") == 0, "no warnings = an empty array; an unset pan id is 0000");

    char tiny[40];
    CHECK(preview_json(r.plan, 7, 0xbeef, tiny, sizeof tiny) == 0, "a buffer that is too small: 0, never cut JSON");
    CHECK(preview_json(r.plan, 7, 0xbeef, buf, 0) == 0, "no buffer: 0");
    // The longest reply: all three warnings, device count 3 digits.
    Run all(mk(rep(dev(2, R"([{"ep":1,"in":[0,1,2,3,4,5,6,7,8,9,10,11,12,13],"out":[]}])"), "\"d2\"", "\"" + std::string(40, 'n') + "\"") +
               "," + dev(4, "[]")));
    char big[512];
    CHECK(all.err == Err::None && all.plan.warnings == (kWarnClustersCut | kWarnNamesCut | kWarnNoEndpoints) &&
          preview_json(all.plan, 200, 0xffff, big, sizeof big) > 0 && strlen(big) < 400, "a full reply fits 512 bytes");
}

static void test_no_key_leak() {
    printf("the key stays secret\n");
    Run r(mk(dev(2) + "," + dev(3)));
    char buf[1024];
    const size_t n = preview_json(r.plan, 3, 0x1a62, buf, sizeof buf);
    const uint8_t key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    CHECK(r.err == Err::None && n > 0 && !contains(buf, n, kKeyHex, 32) && !contains(buf, n, key, 16), "the preview has neither the key's hex nor its bytes");
    CHECK(!contains(buf, n, "0001020304", 10) && !contains(buf, n, "network_key", 11), "nor a piece of it, nor its name");

    // Whatever is wrong in a file, the error text names no input.
    const std::string marker = "MARKER-d3adb33f";
    const std::vector<std::string> inputs = {
        rep(sample(), "zhac-network-import", marker), rep(sample(), "\"zigbee2mqtt\"", "\"" + marker + "\""),
        rep(sample(), kKeyHex, marker + kKeyHex), rep(sample(), "\"1a62\"", "\"" + marker + "\""),
        rep(sample(), "\"c9e8\"", "\"" + marker + "\""), rep(sample(), "Kitchen door", marker) + "garbage" + kKeyHex,
        marker + kKeyHex, rep(sample(), "\"end_device\"", "\"" + marker + "\""),
        rep(rep(sample(), "Kitchen door", marker), "\"network_key_seq\":0", "\"network_key_seq\":7")};
    bool clean = true;
    for (const std::string& in : inputs) {
        Run x(in);
        const char* t = err_text(x.err);
        clean = clean && t && *t && !strstr(t, "MARKER") && !strstr(t, kKeyHex) && !strstr(t, "d3adb33f");
    }
    CHECK(clean, "err_text names no input byte, for each kind of bad file");
    bool texts = true;
    for (int e = 0; e <= (int)Err::NoMemory; e++) {
        const char* t = err_text((Err)e);
        texts = texts && t && *t && strlen(t) < 120 && !strstr(t, kKeyHex) && strcmp(t, "Unknown error.") != 0;
        for (int f = 0; f < e; f++) texts = texts && strcmp(t, err_text((Err)f)) != 0;
    }
    CHECK(texts, "every error has its own short text");
}

static void test_record() {
    printf("device records\n");
    Run r(sample());
    ZapDevice z;
    memset(&z, 0x5A, sizeof z);
    to_record(r.plan.devices[0], &z);
    CHECK(z.ieee_addr == 0x00158d0001234567ull && z.nwk_addr == 0xc9e8, "ieee, nwk");
    CHECK(strcmp(z.model_id, "lumi.sensor_magnet.aq2") == 0 && strcmp(z.manufacturer_name, "LUMI") == 0 && strcmp(z.friendly_name, "Kitchen door") == 0 &&
          z.manufacturer_code == 4447, "model, manufacturer, name, manufacturer code");
    CHECK(z.power_source == 3, "battery = ZCL power source 3");
    CHECK(z.endpoint_count == 1 && z.endpoints[0] == 1 && z.endpoints[1] == 0, "endpoint");
    CHECK(z.clusters[0][0] == 0 && z.clusters[0][1] == 3 && z.clusters[0][2] == 6 && z.clusters[0][3] == 0 &&
          z.clusters_out[0][0] == 0 && z.clusters_out[0][1] == 4 && z.clusters_out[0][2] == 0 && z.clusters[1][0] == 0, "clusters in and out");
    CHECK(z.interview_state == (uint8_t)InterviewState::IDENTITY_READY, "interview complete: endpoints and an identity");
    CHECK(z.configure_state == (uint8_t)ConfigureState::PENDING && z.configure_attempts == 0 &&
          z.support_state == (uint8_t)SupportState::UNKNOWN, "configure pending, not matched yet");
    CHECK(z.device_type == 2 && z.protocol == PROTO_ZIGBEE && z.flags == 0 && z.last_seen == 0 && z.link_quality == 0 &&
          z.battery_pct == 0 && z.crc32 == 0, "the rest is zero; an end device is logical type 2");

    Run rt(rep(rep(sample(), "\"end_device\"", "\"router\""), "\"battery\"", "\"mains\""));
    to_record(rt.plan.devices[0], &z);
    CHECK(z.device_type == 1 && z.power_source == 1, "a router on mains: logical type 1, ZCL power source 1");
    Run un(rep(sample(), ",\"power_source\":\"battery\"", ""));
    to_record(un.plan.devices[0], &z);
    CHECK(z.power_source == 0, "unknown power source stays 0");

    std::string name;
    for (int i = 0; i < 20; i++) name += "ж";
    Run cut(rep(sample(), "Kitchen door", name));
    to_record(cut.plan.devices[0], &z);
    CHECK(strlen(z.friendly_name) == 28 && z.friendly_name[29] == 0, "the cut name is a NUL-terminated record field");
}

static void test_frame_counter() {
    printf("frame counter\n");
    Run r(sample());
    const uint32_t now = 1765900000 + 3600, fc_now = 50;
    CHECK(frame_counter_target(r.plan.net, now, fc_now) == backup::fc_target(123456, 1765900000, now, fc_now), "= backup::fc_target with the file's date");
    Run z(mk(kDev1, kNet, "0"));
    CHECK(z.err == Err::None && z.plan.net.created == 0, "created 0 is accepted");
    const uint32_t t0 = frame_counter_target(z.plan.net, now, fc_now);
    CHECK(t0 == backup::fc_target(123456, 0, now, fc_now), "created 0: as fc_target with created 0");
    CHECK(t0 > frame_counter_target(r.plan.net, now, fc_now) + 1000000, "created 0 assumes 90 days gone, not an hour");
    Run nc(rep(sample(), ",\"created\":1765900000", ""));
    CHECK(nc.err == Err::None && nc.plan.net.created == 0, "no created member = 0");

    // A counter of 0 is unknown, as is none: 90 days at 20 frames a second from 0 (fc_target's span when it cannot tell
    // the time), + 100000, rounded up to 1024 -- whatever the file's date (an hour old here). Never "no raise".
    Run f0(rep(sample(), "\"nwk_frame_counter\":123456", "\"nwk_frame_counter\":0"));
    Run fm(rep(sample(), ",\"nwk_frame_counter\":123456", ""));
    CHECK(f0.err == Err::None && fm.err == Err::None && f0.plan.net.nwk_fc == 0 && fm.plan.net.nwk_fc == 0,
          "a frame counter of 0, or none: accepted, both 0 = unknown");
    const uint32_t tz = frame_counter_target(f0.plan.net, now, fc_now);
    CHECK(tz == frame_counter_target(fm.plan.net, now, fc_now) && tz == 155620352u,
          "0 in a file gives the same target as no counter: 90 days of frames from 0, the file's date aside");
    CHECK(frame_counter_target(f0.plan.net, now, 200000000) == 200100864u, "... never below the hub's own counter + 100000");
}

// The open backup export. The network is the sample's, the key the fake one; rows have a-f digits to show the case.
static Network ex_net() {
    Network n{};
    n.coordinator_ieee = 0x00124b00abcdef12ull;
    n.pan_id = 0x1a6b;
    n.ext_pan = 0xdddddddd0000beefull;
    n.channel = 15;
    n.update_id = 2;
    for (int i = 0; i < 16; i++) n.key[i] = (uint8_t)i;
    n.nwk_fc = 123456;
    return n;
}
static const ExportRow kRows[] = {{0x00158d0001234567ull, 0xc9e8}, {0x00124b00deadbeefull, 0x0001}};
static const time_t kNow = 1765965030;   // 2025-12-17T09:50:30Z

static std::string export_str(const Network& n, const ExportRow* rows, size_t nr, const char* fw, uint32_t now, size_t cap = 4096) {
    std::vector<char> b(cap);
    const size_t len = open_backup_json(n, rows, nr, fw, now, b.data(), cap);
    if (len && (len >= cap || b[len] != 0 || strlen(b.data()) != len)) { s_fail++; printf("  FAIL: test bug, the export is not NUL-terminated at its length\n"); }
    return std::string(b.data(), len);
}

static void test_export() {
    printf("open backup export\n");
    const std::string j = export_str(ex_net(), kRows, 2, "v2026121601", (uint32_t)kNow);
    JsonDocument d;
    CHECK(!j.empty() && !deserializeJson(d, j), "the export is JSON");
    JsonObject m = d["metadata"];
    CHECK(strcmp(m["format"] | "", "zigpy/open-coordinator-backup") == 0 && m["version"] == 1 && strcmp(m["source"] | "", "zhac@v2026121601") == 0,
          "metadata: format, version 1, source zhac@<fw>");
    struct tm t{};
    const char* date = m["internal"]["date"] | "";
    const char* end = strptime(date, "%Y-%m-%dT%H:%M:%S+00:00", &t);
    CHECK(end && !*end && timegm(&t) == kNow, "internal.date parses back to the clock, as UTC");
    CHECK(strcmp(date, "2025-12-17T09:50:30+00:00") == 0, "internal.date reads 2025-12-17T09:50:30+00:00");
    CHECK(strcmp(d["coordinator_ieee"] | "", "00124b00abcdef12") == 0 && strcmp(d["pan_id"] | "", "1a6b") == 0 &&
          strcmp(d["extended_pan_id"] | "", "dddddddd0000beef") == 0, "coordinator ieee and extended pan 16 digits, pan id 4, lower case");
    CHECK(d["nwk_update_id"] == 2 && d["security_level"] == 5 && d["channel"] == 15 && d["channel_mask"].is<JsonArray>() &&
          d["channel_mask"].size() == 1 && d["channel_mask"][0] == 15, "nwk_update_id, security level 5, channel, channel_mask [channel]");
    JsonObject k = d["network_key"];
    CHECK(strcmp(k["key"] | "", kKeyHex) == 0 && k["sequence_number"] == 0 && k["frame_counter"] == 123456, "network key in byte order, sequence 0, frame counter");
    {   // a network whose key was changed: the number goes along, or the import would run the key under the wrong one
        Network r = ex_net();
        r.key_seq = 3;
        JsonDocument dr;
        CHECK(!deserializeJson(dr, export_str(r, kRows, 2, "v", (uint32_t)kNow)) && dr["network_key"]["sequence_number"] == 3,
              "the key's sequence number is written");
    }
    JsonArray dv = d["devices"];
    CHECK(dv.size() == 2 && strcmp(dv[0]["ieee_address"] | "", "00158d0001234567") == 0 && strcmp(dv[0]["nwk_address"] | "", "c9e8") == 0 &&
          strcmp(dv[1]["ieee_address"] | "", "00124b00deadbeef") == 0 && strcmp(dv[1]["nwk_address"] | "", "0001") == 0, "devices in order, 16 and 4 digits");
    CHECK(dv[0]["is_child"].is<bool>() && dv[0]["is_child"] == false && dv[1]["is_child"] == false, "is_child is false");
    CHECK(!dv[0].as<JsonObject>()["link_key"] && !d["devices"][1]["link_key"].is<JsonObject>() && j.find("link_key") == std::string::npos, "no link keys");
    size_t keys = 0;
    for (const char* at = j.c_str(); (at = strstr(at, kKeyHex)); at += 32) keys++;
    CHECK(keys == 1, "the key appears once");

    const Network hi = [] { Network n = ex_net(); n.nwk_fc = UINT32_MAX; n.channel = 26; return n; }();
    JsonDocument dh;
    CHECK(!deserializeJson(dh, export_str(hi, nullptr, 0, "x", 1)) && dh["network_key"]["frame_counter"] == UINT32_MAX && dh["channel"] == 26 &&
          dh["devices"].is<JsonArray>() && dh["devices"].size() == 0, "frame counter 2^32-1, channel 26, no devices = []");
    JsonDocument de;
    CHECK(!deserializeJson(de, export_str(ex_net(), kRows, 2, "a\"b\\c\n\xd0\x96", 1)) && strcmp(de["metadata"]["source"] | "", "zhac@a\"b\\c\n\xd0\x96") == 0,
          "a firmware text with quotes, backslash, newline, Cyrillic is escaped, the JSON stays valid");
    JsonDocument dn;
    CHECK(!deserializeJson(dn, export_str(ex_net(), nullptr, 0, nullptr, 1)) && strcmp(dn["metadata"]["source"] | "", "zhac@") == 0, "no firmware text: zhac@");
}

static void test_export_clock() {
    printf("open backup export, clock\n");
    JsonDocument d;
    const std::string j = export_str(ex_net(), kRows, 2, "v1", 0);
    CHECK(!deserializeJson(d, j), "an unset clock: still JSON");
    CHECK(d["metadata"]["internal"].is<JsonObject>() && !d["metadata"]["internal"].as<JsonObject>()["date"] && j.find("\"date\"") == std::string::npos,
          "an unset clock: no date, internal stays an object");
    CHECK(d["devices"].size() == 2 && strcmp(d["network_key"]["key"] | "", kKeyHex) == 0, "an unset clock: the rest is whole");
    JsonDocument e;
    CHECK(!deserializeJson(e, export_str(ex_net(), kRows, 2, "v1", 1)) && strcmp(e["metadata"]["internal"]["date"] | "", "1970-01-01T00:00:01+00:00") == 0,
          "one second past the epoch is a date");
    JsonDocument f;
    CHECK(!deserializeJson(f, export_str(ex_net(), kRows, 2, "v1", UINT32_MAX)) && strcmp(f["metadata"]["internal"]["date"] | "", "2106-02-07T06:28:15+00:00") == 0,
          "2^32-1 is 2106-02-07T06:28:15+00:00");
}

// The export's network part, wrapped as import JSON v1, parses back to the same network.
static void test_export_roundtrip() {
    printf("open backup export, round trip\n");
    const Network n = ex_net();
    const std::string j = export_str(n, kRows, 2, "v2026121601", (uint32_t)kNow);
    JsonDocument d;
    if (deserializeJson(d, j)) { s_fail++; printf("  FAIL: test bug, the export is not JSON\n"); return; }
    struct tm t{};
    strptime(d["metadata"]["internal"]["date"] | "", "%Y-%m-%dT%H:%M:%S+00:00", &t);
    JsonDocument w;
    w["format"] = "zhac-network-import";
    w["version"] = 1;
    w["source"] = "zhac";
    w["created"] = (uint32_t)timegm(&t);
    JsonObject jn = w["network"].to<JsonObject>();
    jn["coordinator_ieee"] = d["coordinator_ieee"];
    jn["pan_id"] = d["pan_id"];
    jn["extended_pan_id"] = d["extended_pan_id"];
    jn["channel"] = d["channel"];
    jn["nwk_update_id"] = d["nwk_update_id"];
    jn["network_key"] = d["network_key"]["key"];
    jn["network_key_seq"] = d["network_key"]["sequence_number"];
    jn["nwk_frame_counter"] = d["network_key"]["frame_counter"];
    JsonArray jd = w["devices"].to<JsonArray>();
    for (JsonObject e : d["devices"].as<JsonArray>()) {
        JsonObject x = jd.add<JsonObject>();
        x["ieee"] = e["ieee_address"];
        x["nwk"] = e["nwk_address"];
        x["type"] = "end_device";
    }
    std::string imp;
    serializeJson(w, imp);
    Run r(imp);
    CHECK(r.err == Err::None && strcmp(r.plan.source, "zhac") == 0, "the wrapped export is a valid import");
    const Network& g = r.plan.net;
    CHECK(g.coordinator_ieee == n.coordinator_ieee && g.pan_id == n.pan_id && g.ext_pan == n.ext_pan && g.channel == n.channel && g.update_id == n.update_id &&
          memcmp(g.key, n.key, 16) == 0 && g.key_seq == n.key_seq && g.nwk_fc == n.nwk_fc && g.created == (uint32_t)kNow,
          "the same network back: addresses, channel, key, key seq, frame counter, date");
    CHECK(r.plan.n_devices == 2 && r.plan.devices[0].ieee == kRows[0].ieee && r.plan.devices[0].nwk == kRows[0].nwk &&
          r.plan.devices[1].ieee == kRows[1].ieee && r.plan.devices[1].nwk == kRows[1].nwk, "the same devices back");
    ZapDevice z;
    to_record(r.plan.devices[0], &z);
    CHECK(z.interview_state == (uint8_t)InterviewState::NONE && z.configure_state == (uint8_t)ConfigureState::PENDING,
          "an exported device has no details: it is interviewed again");
}

static void test_export_buffer() {
    printf("open backup export, buffer\n");
    const std::string full = export_str(ex_net(), kRows, 2, "v2026121601", (uint32_t)kNow);
    const size_t len = full.size();
    CHECK(len > 0 && len < 600, "the full export fits well under 600 bytes for two devices");
    // Heap buffers of exactly `cap` bytes: ASan catches any write past them.
    bool zero = true, whole = true, wiped = true;
    for (size_t cap = 0; cap <= len + 1; cap++) {
        std::vector<char> b(cap ? cap : 1, 0x55);
        const size_t got = open_backup_json(ex_net(), kRows, 2, "v2026121601", (uint32_t)kNow, cap ? b.data() : nullptr, cap);
        if (cap < len + 1) {
            zero = zero && got == 0;
            if (cap) wiped = wiped && b[0] == 0 && !contains(b.data(), cap, "0001020304", 10);   // no half-written key behind
        } else {
            whole = whole && got == len && memcmp(b.data(), full.data(), len) == 0 && b[len] == 0;
        }
    }
    CHECK(zero, "every buffer smaller than the export + NUL: 0, never cut JSON");
    CHECK(wiped, "a failed export leaves an empty string and no piece of the key");
    CHECK(whole, "a buffer of exactly length + 1 holds the whole export");
    char one[8];
    CHECK(open_backup_json(ex_net(), nullptr, 1, "v1", 0, one, sizeof one) == 0 && open_backup_json(ex_net(), kRows, 2, "v1", 0, nullptr, 100) == 0,
          "rows missing for n_rows > 0, or no buffer: 0");

    // The size bound the caller allocates by: the widest values, 32 characters of firmware text.
    Network n = ex_net();
    n.nwk_fc = UINT32_MAX;
    n.channel = 26;
    const char* fw32 = "0123456789abcdef0123456789abcdef";
    ExportRow many[200];
    for (size_t i = 0; i < 200; i++) many[i] = {0xfffffffffffffffeull - i, (uint16_t)(0xfff7 - i)};
    bool bound = true;
    for (size_t nr : {(size_t)0, (size_t)1, (size_t)200}) {
        const size_t l = export_str(n, many, nr, fw32, UINT32_MAX, 32768).size();
        bound = bound && l > 0 && l + 1 <= kExportBase + nr * kExportPerDevice;
        printf("        %zu devices: %zu bytes (bound %zu)\n", nr, l, kExportBase + nr * kExportPerDevice);
    }
    CHECK(bound, "kExportBase + n * kExportPerDevice bounds the widest export");
}

// ── The stage the apply leaves for the next boot (zb_import_stage.h) ─────────────────────────────────────────────

static zbstage::Stage st_sample() {
    zbstage::Stage s{};
    s.coordinator_ieee = 0x00124b0012345678ull;
    s.pan_id = 0x1a62;
    s.ext_pan = 0xdddddddd0000beefull;
    s.channel = 15;
    s.update_id = 9;
    for (int i = 0; i < 16; i++) s.key[i] = (uint8_t)i;
    s.min_fc = 0x12345400;
    return s;
}

static bool st_eq(const zbstage::Stage& a, const zbstage::Stage& b) {
    return a.coordinator_ieee == b.coordinator_ieee && a.pan_id == b.pan_id && a.ext_pan == b.ext_pan && a.channel == b.channel && a.update_id == b.update_id &&
           memcmp(a.key, b.key, 16) == 0 && a.min_fc == b.min_fc;
}

static void test_eui64_le() {
    printf("EUI-64 byte order\n");
    uint8_t b[8];
    zbstage::eui64_to_le(0x00124b0012345678ull, b);
    const uint8_t le[8] = {0x78, 0x56, 0x34, 0x12, 0x00, 0x4b, 0x12, 0x00};
    CHECK(memcmp(b, le, 8) == 0, "00124b0012345678 (as the files write it) is 78 56 34 12 00 4b 12 00 in the stack");
    CHECK(zbstage::eui64_from_le(le) == 0x00124b0012345678ull, "and back");
    zbstage::eui64_to_le(0xdddddddd0000beefull, b);
    CHECK(b[0] == 0xef && b[1] == 0xbe && b[2] == 0 && b[7] == 0xdd && zbstage::eui64_from_le(b) == 0xdddddddd0000beefull,
          "an extended PAN id the same way");
    union { uint8_t u8[8]; uint64_t u64; } u;   // the shape of the stack's ezb_eui64_s
    zbstage::eui64_to_le(0x00158d0001234567ull, u.u8);
    CHECK(u.u64 == 0x00158d0001234567ull, "on a little-endian CPU (the ESP32s, this host) its u64 member reads the same number");
}

static void test_stage_roundtrip() {
    printf("stage roundtrip\n");
    const zbstage::Stage s = st_sample();
    uint8_t b[zbstage::kStageLen + 8];
    const size_t n = zbstage::encode_stage(s, b, sizeof b);
    CHECK(n == zbstage::kStageLen && memcmp(b, "ZHACIM02", 8) == 0, "kStageLen bytes, magic and version first");
    zbstage::Stage d;
    memset(&d, 0xAA, sizeof d);
    CHECK(zbstage::decode_stage(b, n, &d) && st_eq(s, d), "it decodes to the same network: addresses, PAN, channel, key, frame counter");
    bool edges = true;
    for (uint8_t ch : {11, 26}) {
        zbstage::Stage e = s;
        e.channel = ch;
        e.min_fc = UINT32_MAX;
        e.coordinator_ieee = 0xfffffffffffffffeull;
        zbstage::Stage g{};
        edges = edges && zbstage::encode_stage(e, b, sizeof b) == zbstage::kStageLen && zbstage::decode_stage(b, zbstage::kStageLen, &g) && st_eq(e, g);
    }
    CHECK(edges, "channels 11 and 26, frame counter 2^32-1, the widest address");
    CHECK(zbstage::encode_stage(s, b, zbstage::kStageLen - 1) == 0 && zbstage::encode_stage(s, nullptr, 100) == 0, "no room, or no buffer: 0");
    CHECK(zbstage::crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u, "the CRC is CRC-32 (IEEE 802.3, check value)");
}

static void test_stage_bad_crc() {
    printf("stage refused when damaged\n");
    const zbstage::Stage s = st_sample();
    uint8_t b[zbstage::kStageLen + 1] = {};
    zbstage::encode_stage(s, b, zbstage::kStageLen);
    bool flips = true;
    for (size_t i = 0; i < zbstage::kStageLen; i++)
        for (int bit = 0; bit < 8; bit++) {
            uint8_t x[zbstage::kStageLen];
            memcpy(x, b, sizeof x);
            x[i] ^= (uint8_t)(1 << bit);
            zbstage::Stage d = st_sample();
            d.min_fc = 7;   // a refused blob leaves the output alone
            flips = flips && !zbstage::decode_stage(x, sizeof x, &d) && d.min_fc == 7;
        }
    CHECK(flips, "any one bit flipped, anywhere: refused, the output untouched");
    zbstage::Stage d{};
    CHECK(!zbstage::decode_stage(b, zbstage::kStageLen - 1, &d) && !zbstage::decode_stage(b, zbstage::kStageLen + 1, &d) &&
          !zbstage::decode_stage(nullptr, zbstage::kStageLen, &d), "a blob of another length, or none: refused");

    // Whole and CRC-valid, but not this version, or a channel no stack takes: refused (the channel becomes a shift).
    const auto reseal = [](uint8_t* x) {
        const uint32_t c = zbstage::crc32(x, zbstage::kStageLen - 4);
        for (int i = 0; i < 4; i++) x[zbstage::kStageLen - 4 + i] = (uint8_t)(c >> (8 * i));
    };
    uint8_t v2[zbstage::kStageLen];
    memcpy(v2, b, sizeof v2);
    v2[7] = '1';
    reseal(v2);
    CHECK(!zbstage::decode_stage(v2, sizeof v2, &d), "version 01: refused");
    bool chans = true;
    for (uint8_t ch : {0, 10, 27, 255}) {
        zbstage::Stage c = s;
        c.channel = ch;
        uint8_t x[zbstage::kStageLen];
        chans = chans && zbstage::encode_stage(c, x, sizeof x) == zbstage::kStageLen && !zbstage::decode_stage(x, sizeof x, &d);
    }
    CHECK(chans, "channel 0, 10, 27, 255 in a sealed blob: refused");
}

// ── The apply (zbimport::apply): records, then the stage, then the mark ──────────────────────────────────────────

// The hub side, faked: the records in a list, the stage and the mark in the fake NVS, where fake_nvs_cut(n) fails
// every write after the next n (a power cut); stage_ok / mark_ok = false refuse that one write (the cut goes on).
struct FakeIo : ApplyIo {
    std::string log;             // f forget, a add, b breathe, F flush, s stage, m mark, d drop the stage
    std::vector<ZapDevice> recs;
    int adds_ok = -1;            // adds that succeed before one fails; -1 = all
    bool flush_ok = true, stage_ok = true, mark_ok = true;
    void forget_all() override { log += 'f'; recs.clear(); }
    void breathe() override { log += 'b'; }
    bool add(const ZapDevice& r) override {
        if (adds_ok == 0) return false;
        if (adds_ok > 0) adds_ok--;
        log += 'a';
        recs.push_back(r);
        return true;
    }
    bool flush() override { log += 'F'; return flush_ok; }
    bool put_stage(const uint8_t* b, size_t n) override {
        log += 's';
        nvs_handle_t h;
        return stage_ok && nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK && nvs_set_blob(h, zbstage::kStageKey, b, n) == ESP_OK;
    }
    bool put_mark() override {
        log += 'm';
        nvs_handle_t h;
        return mark_ok && nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK && nvs_set_u8(h, zbstage::kMarkKey, 1) == ESP_OK;
    }
    void drop_stage() override {
        log += 'd';
        nvs_handle_t h;
        if (nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK) nvs_erase_key(h, zbstage::kStageKey);
    }
};

static bool stage_at_rest() {
    nvs_handle_t h;
    size_t n = 0;
    return nvs_open(zbstage::kNs, NVS_READONLY, &h) == ESP_OK && nvs_get_blob(h, zbstage::kStageKey, nullptr, &n) == ESP_OK;
}

// The next boot (esp_zigbee_backend.cpp network_import_if_marked) over the fake NVS: zbstage::boot_step on the mark and
// the stage. A mark forms a stage that decodes (or is a broken import); a stage without its mark is dropped.
enum class Boot { Nothing, Forms, Broken, Dropped };
static Boot boot_sees(zbstage::Stage* st) {
    nvs_handle_t h;
    nvs_open(zbstage::kNs, NVS_READWRITE, &h);
    uint8_t mark = 0;
    size_t len = 0;
    const bool has_mark = nvs_get_u8(h, zbstage::kMarkKey, &mark) == ESP_OK && mark;
    const bool has_stage = nvs_get_blob(h, zbstage::kStageKey, nullptr, &len) == ESP_OK;
    switch (zbstage::boot_step(has_mark, has_stage)) {
    case zbstage::BootStep::Nothing: return Boot::Nothing;
    case zbstage::BootStep::DropStage: nvs_erase_key(h, zbstage::kStageKey); return Boot::Dropped;
    case zbstage::BootStep::Import: break;
    }
    uint8_t b[zbstage::kStageLen + 1];
    size_t n = sizeof b;
    return nvs_get_blob(h, zbstage::kStageKey, b, &n) == ESP_OK && zbstage::decode_stage(b, n, st) ? Boot::Forms : Boot::Broken;
}

static void test_apply_order() {
    printf("apply order: records, then the stage, then the mark\n");
    Run r(mk(dev(2) + "," + dev(3) + "," + kDev1));
    const uint32_t kMinFc = 0x12345400, kStamp = 1765900000;
    fake_nvs_clear();
    FakeIo io;
    CHECK(r.err == Err::None && apply(r.plan, kMinFc, kStamp, io) == Stop::Done && io.log == "faaaFsm",
          "forget, add each device, flush, stage, mark: in that order");
    zbstage::Stage st{};
    CHECK(boot_sees(&st) == Boot::Forms, "the next boot finds the mark and a whole stage");
    const Network& n = r.plan.net;
    CHECK(st.coordinator_ieee == n.coordinator_ieee && st.pan_id == n.pan_id && st.ext_pan == n.ext_pan && st.channel == n.channel &&
          memcmp(st.key, n.key, 16) == 0 && st.min_fc == kMinFc, "the stage is the import's network with the frame counter target");
    bool recs = io.recs.size() == 3;
    for (size_t i = 0; recs && i < 3; i++) {
        ZapDevice z;
        to_record(r.plan.devices[i], &z);
        z.last_seen = kStamp;
        recs = memcmp(&z, &io.recs[i], sizeof z) == 0;
    }
    CHECK(recs, "the records are to_record's, in order, last_seen stamped with the clock");
    fake_nvs_clear();
    FakeIo unset;
    CHECK(apply(r.plan, kMinFc, 0, unset) == Stop::Done && unset.recs.size() == 3 && unset.recs[0].last_seen == 0 && unset.recs[2].last_seen == 0,
          "the clock not set: last_seen stays 0");
    Run none(mk(""));
    fake_nvs_clear();
    FakeIo empty;
    CHECK(apply(none.plan, kMinFc, kStamp, empty) == Stop::Done && empty.log == "fFsm" && boot_sees(&st) == Boot::Forms,
          "no devices: the network alone");

    // A cut after each step: either no mark (the old network stays, the import can run again) or the mark with a whole
    // stage. A failed step stops the apply there; a failed stage or mark write also tries to drop the stage.
    struct Cut { int adds_ok; bool flush_ok; int nvs_writes; Stop want; const char* log; };
    const Cut cuts[] = {
        {0, true, -1, Stop::Records, "f"},        {1, true, -1, Stop::Records, "fa"},     {2, true, -1, Stop::Records, "faa"},
        {-1, false, -1, Stop::Records, "faaaF"},  {-1, true, 0, Stop::Stage, "faaaFsd"},  {-1, true, 1, Stop::Mark, "faaaFsmd"},
    };
    bool stops = true, safe = true, no_key = true;
    for (const Cut& c : cuts) {
        fake_nvs_clear();
        FakeIo x;
        x.adds_ok = c.adds_ok;
        x.flush_ok = c.flush_ok;
        fake_nvs_cut(c.nvs_writes);
        const Stop s = apply(r.plan, kMinFc, kStamp, x);
        fake_nvs_cut(-1);
        stops = stops && s == c.want && x.log == c.log;
        const Boot b = boot_sees(&st);
        safe = safe && (b == Boot::Nothing || b == Boot::Dropped);
        no_key = no_key && !stage_at_rest();
    }
    CHECK(stops, "each failure stops the apply at that step: nothing after it runs");
    CHECK(safe, "a cut after any step before the mark: no mark, the next boot forms nothing");
    CHECK(no_key, "... and after that boot no stage (no key) is left at rest");

    // The stage or the mark write refused (no power cut): the apply drops its stage itself.
    fake_nvs_clear();
    FakeIo refused;
    refused.mark_ok = false;
    CHECK(apply(r.plan, kMinFc, kStamp, refused) == Stop::Mark && refused.log == "faaaFsmd" && !stage_at_rest() && boot_sees(&st) == Boot::Nothing,
          "the mark write refused: the stage is dropped at once, the next boot finds nothing");
    fake_nvs_clear();
    FakeIo seed;   // a stage an earlier cut left behind
    fake_nvs_cut(1);
    apply(r.plan, kMinFc, kStamp, seed);
    fake_nvs_cut(-1);
    const bool seeded = stage_at_rest();
    FakeIo nostage;
    nostage.stage_ok = false;
    CHECK(seeded && apply(r.plan, kMinFc, kStamp, nostage) == Stop::Stage && nostage.log == "faaaFsd" && !stage_at_rest(),
          "the stage write refused: an older stage left by a cut is dropped too");
    fake_nvs_clear();
    FakeIo cut_mark;
    fake_nvs_cut(1);   // the stage goes in, then the power fails: neither the mark nor the drop
    apply(r.plan, kMinFc, kStamp, cut_mark);
    fake_nvs_cut(-1);
    CHECK(stage_at_rest() && boot_sees(&st) == Boot::Dropped && !stage_at_rest(),
          "a power cut between the stage and the mark: the next boot drops the stage it finds without a mark");

    // A stage left by a cut (before any boot) is replaced by the next apply, and only that one is formed.
    fake_nvs_clear();
    FakeIo cut;
    fake_nvs_cut(1);
    apply(r.plan, kMinFc, kStamp, cut);
    fake_nvs_cut(-1);
    Run other(rep(sample(), "\"1a62\"", "\"2b73\""));
    FakeIo again;
    CHECK(apply(other.plan, 1024, kStamp, again) == Stop::Done && boot_sees(&st) == Boot::Forms && st.pan_id == 0x2b73 && st.min_fc == 1024,
          "after a cut, the import runs again over its stage");

    // Up to 200 records are seconds of flash writes on the web server's task: a tick off the CPU every 16 (the task
    // watchdog; backup.cpp's restore does the same).
    std::string forty;
    for (int i = 1; i <= 40; i++) forty += std::string(i > 1 ? "," : "") + dev(i);
    Run r40(mk(forty), 40);
    fake_nvs_clear();
    FakeIo b40;
    const std::string a16(16, 'a');
    CHECK(r40.err == Err::None && apply(r40.plan, kMinFc, kStamp, b40) == Stop::Done &&
          b40.log == "f" + a16 + "b" + a16 + "b" + std::string(8, 'a') + "Fsm", "40 records: a breath after the 16th and the 32nd");
}

// The apply request: {"confirm":"IMPORT","import":<import JSON v1>}.
static std::string apply_body(const std::string& imp, const std::string& confirm = "\"IMPORT\"") {
    return "{\"confirm\":" + confirm + ",\"import\":" + imp + "}";
}

static Err parse_body(const std::string& b, Plan* p, std::vector<Device>* st) {
    st->assign(8, Device{});
    memset(p, 0xAA, sizeof *p);
    return parse_apply(b.data(), b.size(), p, st->data(), st->size());
}

static void test_apply_request() {
    printf("apply request\n");
    std::vector<Device> st;
    Plan p;
    Run ref(sample());
    const Network& a = p.net;
    const Network& b = ref.plan.net;
    CHECK(parse_body(apply_body(sample()), &p, &st) == Err::None && p.n_devices == 1 && p.devices[0].ieee == 0x00158d0001234567ull &&
          a.coordinator_ieee == b.coordinator_ieee && a.pan_id == b.pan_id && a.ext_pan == b.ext_pan && a.channel == b.channel &&
          memcmp(a.key, b.key, 16) == 0 && a.key_seq == b.key_seq && a.nwk_fc == b.nwk_fc && a.created == b.created &&
          strcmp(p.source, "zigbee2mqtt") == 0, "the import inside the envelope parses as parse() reads it alone");
    CHECK(parse_body(apply_body(sample(), "\"import\""), &p, &st) == Err::Confirm && parse_body(apply_body(sample(), "true"), &p, &st) == Err::Confirm &&
          parse_body("{\"import\":" + sample() + "}", &p, &st) == Err::Confirm, "confirm not \"IMPORT\" (another case, true, missing): refused");
    CHECK(parse_body(sample(), &p, &st) == Err::Confirm, "the bare import file, no envelope: refused as not confirmed");
    CHECK(parse_body(apply_body("[1]"), &p, &st) == Err::Format && parse_body("{\"confirm\":\"IMPORT\"}", &p, &st) == Err::Format,
          "an import that is no object, or none: not an import");
    CHECK(parse_body(apply_body(rep(sample(), "\"channel\":11", "\"channel\":27")), &p, &st) == Err::Channel &&
          parse_body(apply_body(mk(kDev1 + "," + kDev1)), &p, &st) == Err::DupDevice, "the import inside is validated as parse() does");
    CHECK(parse_body("{\"confirm\":\"IMPORT\",", &p, &st) == Err::Json, "not JSON");
    CHECK(parse_body(apply_body(rep(sample(), "\"network_key_seq\":0", "\"network_key_seq\":2")), &p, &st) == Err::KeySeq,
          "a rotated key: refused at apply too");

    std::string big = apply_body(sample());
    big.insert(big.size() - 3, std::string(kMaxApply + 1 - big.size(), ' '));
    CHECK(big.size() == kMaxApply + 1 && parse_body(big, &p, &st) == Err::TooLarge, "a body past kMaxApply: too large");
    big.erase(big.size() - 4, 1);
    CHECK(big.size() == kMaxApply && parse_body(big, &p, &st) == Err::None, "a body of exactly kMaxApply (the largest import and its envelope)");

    // Both parsers take the document's memory from the allocator they are given (PSRAM on the hub).
    struct Counting : ArduinoJson::Allocator {
        size_t n = 0;
        void* allocate(size_t s) override { n++; return malloc(s); }
        void deallocate(void* q) override { free(q); }
        void* reallocate(void* q, size_t s) override { n++; return realloc(q, s); }
    } ca, cb;
    const std::string s = sample(), ab = apply_body(sample());
    st.assign(8, Device{});
    CHECK(parse(s.data(), s.size(), &p, st.data(), 8, &ca) == Err::None && ca.n > 0 &&
          parse_apply(ab.data(), ab.size(), &p, st.data(), 8, &cb) == Err::None && cb.n > 0, "parse and parse_apply use the given allocator");

    // The document's memory runs out (a hub short of PSRAM): the hub's no_memory, not "not valid JSON". As the hub's
    // WipingPsram, a shrink stays in place and never fails (ArduinoJson 7.4.3 uses its result unchecked: a failed one is
    // a null dereference); only new blocks and growth run dry.
    struct Dry : ArduinoJson::Allocator {
        int left;   // allocations and growths that still succeed
        explicit Dry(int n) : left(n) {}
        void* allocate(size_t s) override { return left-- > 0 ? malloc(s) : nullptr; }
        void deallocate(void* q) override { free(q); }
        void* reallocate(void* q, size_t s) override {
            if (q && s <= malloc_usable_size(q)) return q;
            return left-- > 0 ? realloc(q, s) : nullptr;
        }
    } none(0), none2(0), mid(2), mid2(2);
    const auto empty = [&] {
        bool z = p.n_devices == 0;
        for (int i = 0; i < 16; i++) z = z && p.net.key[i] == 0;
        return z;
    };
    CHECK(parse(s.data(), s.size(), &p, st.data(), 8, &none) == Err::NoMemory && empty() &&
          parse_apply(ab.data(), ab.size(), &p, st.data(), 8, &none2) == Err::NoMemory && empty(),
          "no memory at all: Err::NoMemory from both parsers, an empty plan");
    CHECK(parse(s.data(), s.size(), &p, st.data(), 8, &mid) == Err::NoMemory && empty() &&
          parse_apply(ab.data(), ab.size(), &p, st.data(), 8, &mid2) == Err::NoMemory && empty(),
          "memory running out halfway through the document: the same");
    char nm[64];
    CHECK(error_json(Err::NoMemory, nm, sizeof nm) && strcmp(nm, "{\"error\":\"no_memory\"}") == 0,
          "its reply body is the hub's {\"error\":\"no_memory\"} (503 on the hub)");
}

// apply_error_text_has_no_key: every way an apply request is refused, each body holding the fake key. The reply
// carries err_text only: no input byte, no key, and the plan keeps no key either.
static void test_apply_error_no_key() {
    printf("apply errors name no key\n");
    std::string big = apply_body(sample());
    big.insert(big.size() - 3, std::string(kMaxApply, ' '));
    const std::string whole = apply_body(sample());
    const std::string cut = whole.substr(0, whole.find(kKeyHex) + 40);   // the key in it, the JSON unfinished
    const std::vector<std::string> bodies = {
        apply_body(sample(), "\"no\""), "{\"import\":" + sample() + "}", sample(), cut,
        apply_body(rep(sample(), "\"channel\":11", "\"channel\":10")), apply_body(rep(sample(), kKeyHex, std::string(kKeyHex) + "0")),
        apply_body(rep(sample(), "\"1a62\"", "\"ffff\"")), apply_body(mk(kDev1 + "," + kDev1)), apply_body(rep(sample(), "\"version\":1", "\"version\":2")),
        apply_body(rep(sample(), "\"dddddddddddddddd\"", "\"0000000000000000\"")), apply_body(rep(sample(), "\"c9e8\"", "\"fff8\"")),
        apply_body(mk(kDev1 + "," + rep(kDev1, "00158d0001234567", "00124b0012345678"))), apply_body("[\"" + std::string(kKeyHex) + "\"]"), big,
        apply_body(rep(sample(), "Kitchen door", kKeyHex), std::string("\"") + kKeyHex + "\""),
        apply_body(rep(sample(), "\"network_key_seq\":0", "\"network_key_seq\":4")),
    };
    const uint8_t key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    bool refused = true, clean = true, json = true, wiped = true;
    for (const std::string& b : bodies) {
        std::vector<Device> st;
        Plan p;
        const Err e = parse_body(b, &p, &st);
        char reply[200];
        const size_t n = error_json(e, reply, sizeof reply);
        refused = refused && e != Err::None;
        clean = clean && n > 0 && !strstr(reply, kKeyHex) && !strstr(reply, "0001020304") && !contains(reply, n, key, 16) &&
                !strstr(reply, "00124b0012345678");
        JsonDocument d;
        json = json && !deserializeJson(d, reply, n) && strcmp(d["error"] | "", err_text(e)) == 0 && d.size() == 1;
        for (int i = 0; i < 16; i++) wiped = wiped && p.net.key[i] == 0;
    }
    CHECK(refused, "every one of these requests is refused");
    CHECK(clean, "the 400 reply has neither the key's hex nor its bytes nor an address from the file");
    CHECK(json, "the reply is {\"error\":<err_text>}, nothing else");
    CHECK(wiped, "a refused request leaves no key in the plan");
    char tiny[8];
    CHECK(error_json(Err::Json, tiny, sizeof tiny) == 0 && tiny[0] == 0, "a reply buffer too small: 0 and an empty string");
}

// ── The export: which pool records go out, at what frame counter ─────────────────────────────────────────────────

static void test_export_rows() {
    printf("export rows from the pool\n");
    const uint64_t coord = 0x00124b00abcdef12ull;
    ZapDevice d{};
    d.ieee_addr = 0x00158d0001234567ull;
    d.nwk_addr = 0xc9e8;
    d.protocol = PROTO_ZIGBEE;
    ExportRow r{};
    CHECK(export_row(d, coord, &r) && r.ieee == d.ieee_addr && r.nwk == 0xc9e8, "a Zigbee device on the network: its IEEE and NWK");
    const auto out = [&](void (*f)(ZapDevice&)) {   // the row is left out, and the output not written
        ZapDevice x = d;
        f(x);
        ExportRow y{7, 7};
        return !export_row(x, coord, &y) && y.ieee == 7 && y.nwk == 7;
    };
    CHECK(out([](ZapDevice& x) { x.ieee_addr = 0x00124b00abcdef12ull; }), "the coordinator itself: left out");
    CHECK(out([](ZapDevice& x) { x.ieee_addr = 0; }) && out([](ZapDevice& x) { x.ieee_addr = UINT64_MAX; }), "IEEE 0 or all FF: left out");
    CHECK(out([](ZapDevice& x) { x.nwk_addr = 0; }) && out([](ZapDevice& x) { x.nwk_addr = 0xfff8; }) &&
          out([](ZapDevice& x) { x.nwk_addr = 0xffff; }), "NWK 0000, fff8, ffff: left out");
    CHECK(!out([](ZapDevice& x) { x.nwk_addr = 0x0001; }) && !out([](ZapDevice& x) { x.nwk_addr = 0xfff7; }), "NWK 0001 and fff7: in");
    CHECK(out([](ZapDevice& x) { x.protocol = PROTO_LOCAL; }), "the hub's own devices (Hub I/O, alarm, sound): left out");
    CHECK(out([](ZapDevice& x) { x.flags = ZAP_DEV_REMOVED; }) && !out([](ZapDevice& x) { x.flags = ZAP_DEV_FIX_BINDS; }),
          "a removed device: left out; other flags do not matter");

    // Every row it passes goes back through parse() (as the export -> import round trip writes them).
    const ExportRow rows[] = {{0x0000000000000001ull, 0x0001}, {0xfffffffffffffffeull, 0xfff7}};
    bool back = true;
    for (const ExportRow& x : rows) {
        ZapDevice z = d;
        z.ieee_addr = x.ieee;
        z.nwk_addr = x.nwk;
        ExportRow y{};
        back = back && export_row(z, coord, &y);
        char ieee[17], nwk[5];
        snprintf(ieee, sizeof ieee, "%016llx", (unsigned long long)y.ieee);
        snprintf(nwk, sizeof nwk, "%04x", y.nwk);
        Run rr(mk(std::string("{\"ieee\":\"") + ieee + "\",\"nwk\":\"" + nwk + "\",\"type\":\"router\"}"));
        back = back && rr.err == Err::None && rr.plan.devices[0].ieee == x.ieee && rr.plan.devices[0].nwk == x.nwk;
    }
    CHECK(back, "the edge rows it passes are rows the import takes");
}

// The boot's decision on what it finds under zb_import (zbstage::boot_step, esp_zigbee_backend.cpp).
static void test_boot_step() {
    printf("boot step\n");
    using zbstage::BootStep;
    CHECK(zbstage::boot_step(false, false) == BootStep::Nothing, "no mark, no stage: nothing");
    CHECK(zbstage::boot_step(true, true) == BootStep::Import, "the mark and a stage: the import");
    CHECK(zbstage::boot_step(true, false) == BootStep::Import, "a mark without a stage: the import path, which reports it missing");
    CHECK(zbstage::boot_step(false, true) == BootStep::DropStage, "a stage without its mark (an apply cut short): dropped");
}

static void test_ota_settled() {
    printf("firmware on trial\n");
    CHECK(ota_settled("verified"), "a kept image: the import may restart into it");
    CHECK(!ota_settled("pending") && !ota_settled("rolling_back"), "on trial, or rolling back: refused (a restart may boot the old image)");
    CHECK(!ota_settled("") && !ota_settled(nullptr) && !ota_settled("verifiedx") && !ota_settled("Verified"), "anything else: refused");
}

static bool is(const char* got, const char* want) { return got && strcmp(got, want) == 0; }

static void test_refusal() {
    printf("preview and apply refused now (409)\n");
    CHECK(refusal("verified", false, true) == nullptr, "a kept image, no import staged, Zigbee up: go on");
    CHECK(is(refusal("pending", false, true), "on_trial") && is(refusal(nullptr, false, true), "on_trial"), "a firmware on trial, or no state: on_trial");
    CHECK(is(refusal("verified", true, true), "restarting"), "an import staged, the restart on its way: restarting");
    CHECK(is(refusal("verified", false, false), "zigbee_not_running"), "no network running: zigbee_not_running, as the export");
    CHECK(is(refusal("pending", true, false), "on_trial") && is(refusal("verified", true, false), "restarting"),
          "on_trial before restarting before zigbee_not_running");
}

// The largest real file: 200 devices, each with 8 endpoints of 12 in and 12 out clusters, names and identities.
static void test_big_file() {
    printf("a 200-device file\n");
    std::string eps;
    for (int e = 1; e <= 8; e++)
        eps += (e > 1 ? "," : "") + std::string("{\"ep\":") + std::to_string(e) + ",\"profile\":260,\"device_id\":266,"
               "\"in\":[0,3,4,5,6,8,768,1280,2820,2821,64513,64529],\"out\":[0,3,4,5,6,8,25,768,1280,4096,64513,64529]}";
    std::string devs;
    for (int i = 0; i < 200; i++) {
        char b[256];
        snprintf(b, sizeof b, R"({"ieee":"00158d00000000%02x","nwk":"%04x","name":"Living room lamp %d","type":"router",)"
                              R"("manufacturer":"_TZ3000_abcdefgh","manufacturer_code":4417,"model":"TS0505B","power_source":"mains",)", i,
                 0x1000 + i, i);
        devs += (i ? "," : "") + std::string(b) + "\"endpoints\":[" + eps + "]}";
    }
    const std::string j = mk(devs);
    Run r(j, 200);
    printf("        %zu bytes\n", j.size());
    CHECK(j.size() > 192 * 1024 && j.size() <= kMaxJson && r.err == Err::None && r.plan.n_devices == 200 &&
          r.plan.devices[199].n_ep == 8 && r.plan.devices[199].eps[7].n_out == 12, "about 200 KB of devices parses whole");
    CHECK(strstr(err_text(Err::TooLarge), "256 KiB") != nullptr, "the refusal past the limit says 256 KiB");
}

static void test_small_rules() {
    printf("gate, clock, export frame counter\n");
    CHECK(!backup_fresh(-1, 100) && backup_fresh(100, 100) && backup_fresh(100, 1900) && !backup_fresh(100, 1901) && !backup_fresh(100, 99),
          "a full backup counts for 1800 s from when it was sent, not before it, and not when there was none");
    CHECK(clock_s(0) == 0 && clock_s(1699999999) == 0 && clock_s(-5) == 0 && clock_s(1700000000) == 1700000000u && clock_s(1765900000) == 1765900000u,
          "the clock counts from 2023-11 (backup's kClockSet), else 0");
    CHECK(export_frame_counter(123456) == 223456u && export_frame_counter(0) == 100000u && export_frame_counter(UINT32_MAX - 99999) == UINT32_MAX &&
          export_frame_counter(UINT32_MAX) == UINT32_MAX, "the export's frame counter: the live one + 100000, never wrapping");
}

int main() {
    test_parse();
    test_refusals();
    test_limits();
    test_names();
    test_no_endpoints();
    test_identity();
    test_preview();
    test_no_key_leak();
    test_record();
    test_frame_counter();
    test_export();
    test_export_clock();
    test_export_roundtrip();
    test_export_buffer();
    test_eui64_le();
    test_stage_roundtrip();
    test_stage_bad_crc();
    test_apply_order();
    test_apply_request();
    test_apply_error_no_key();
    test_export_rows();
    test_small_rules();
    test_boot_step();
    test_ota_settled();
    test_refusal();
    test_big_file();
    printf("%s (%d failed)\n", s_fail ? "FAILED" : "all ok", s_fail);
    return s_fail;
}
