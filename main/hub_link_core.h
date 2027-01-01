// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Events between ZHAC hubs in one local network (spec 2026-12-30): the group, the neighbours, the signed messages and
// the events that wait to go out. Pure, so several hubs can be run against each other on the host
// (test/host/hub_link/); hub_link.cpp gives it NVS, HTTP, mDNS and a task.
//
//   - Every hub of a group holds the same 128-bit key. A message is JSON over plain HTTP with an HMAC-SHA256 over its
//     fields: it can be read in the network, not made or changed. The key allows raising events and nothing else.
//   - hello: "who is at this address?" with a fresh nonce; the signed answer has that hub's identity and name, its
//     session (random, soon replaced) and the number of the last event it took from the asker.
//   - event: goes to one hub, for one session, with the next number. A hub raises it only when the number is higher
//     than the last one; the same number again (the answer got lost) is answered and not raised. One for an old session
//     is refused: an event that was held up somewhere does not happen later.
//   - A neighbour is stored, moved or renamed only from the answer to this hub's own hello. What a hello from outside
//     says only makes this hub ask back, so a recorded one that is sent again moves nothing. This is also why its `port`
//     (a hub whose page is not on port 80 sends it) may stand outside the HMAC, where an older firmware does not look.
//     Somebody who passes messages on while they are sent can stand between two hubs: they can hold events back then, not
//     make or change one.
//
// Not thread-safe: hub_link.cpp holds a mutex around every call. No call waits for anything.
#pragma once

#include <cstddef>
#include <cstdint>

namespace hublink {

constexpr size_t   kNameMax     = 15;      // a hub's name: a-z 0-9 _ -, a letter first
constexpr size_t   kEventMax    = 47;      // "<hub>/<event>" fits a rule's Event# trigger
constexpr size_t   kPeersMax    = 15;
constexpr size_t   kOutMax      = 64;      // events waiting, one for each hub they go to
constexpr uint8_t  kHopsMax     = 8;       // simple_rules' MAX_EVENT_HOPS
constexpr int64_t  kEventLifeMs = 10000;   // an event not delivered by then is dropped: late is worse than never
constexpr int64_t  kSessionMs   = 10000;   // a hello gets a new session when this one is older; events count for twice as long
constexpr int64_t  kRetryMs     = 1000;
constexpr int64_t  kSearchGapMs = 5000;    // between searches a silent neighbour causes
constexpr size_t   kMsgMax      = 512;     // any message or answer, with its NUL
constexpr size_t   kCodeMax     = 44;      // "zhac-group-", 32 hex digits, NUL
constexpr size_t   kStateMax    = 2560;    // state_json: 15 neighbours

struct Id {
    uint8_t b[6];
    bool operator==(const Id&) const = default;
};

struct Addr {
    uint32_t ip;     // network byte order
    uint16_t port;   // of the hub's page: 80 on a board
    bool operator==(const Addr&) const = default;
};

// What flash keeps, one NVS blob. ver 0: this hub is in no group.
struct Stored {
    uint8_t ver;
    uint8_t n;
    uint8_t key[16];
    Id      id;
    char    name[kNameMax + 1];
    struct Hub {
        Id       id;
        char     name[kNameMax + 1];
        uint8_t  ip[4];
    } hub[kPeersMax];
    uint16_t port[kPeersMax];   // of hub[i]; 0 = 80
};
constexpr uint8_t kStoredVer = 1;
// What goes to flash: without `port` while every neighbour is on port 80, as a firmware before it reads it.
size_t stored_size(const Stored& s);
constexpr size_t kStoredShort = offsetof(Stored, port);
static_assert(kStoredShort == 430);

enum class Err : uint8_t {
    NONE, NO_GROUP, IN_GROUP, BAD_NAME, BAD_CODE, BAD_IP, UNKNOWN_HUB, NAME_TAKEN, FULL, NO_ANSWER, OTHER_GROUP, NOT_A_HUB, SELF
};
const char* err_word(Err e);   // "name_taken": what the page's API says

struct Hooks {
    void (*random)(void* out, size_t n);
    void (*raise)(const char* name, uint8_t hop);     // "<hub>/<event>" on this hub
    void (*log)(bool warning, const char* text);
};

// The next thing for the task to do, outside the lock; then done() or found() with the result.
struct Job {
    enum Kind : uint8_t { WAIT, HELLO, EVENT, SEARCH } kind;
    int64_t  wait_ms;          // WAIT: look again after this long at the latest
    Addr     at;               // HELLO, EVENT: POST `body` to /api/hub-link there
    char     body[kMsgMax];
    // for done()
    bool     known;            // HELLO: `to` is a neighbour, not only an address
    Id       to;
    char     nonce[33];
    uint32_t no;               // EVENT: the waiting event
    uint32_t group;            // which of the groups this hub has been in: an answer for an old one is dropped
};

struct Found { Id id; Addr at; };   // one hub that mDNS showed

class Core {
public:
    // s.ver other than kStoredVer: in no group. `port`: of this hub's page.
    void begin(const Hooks& h, const Stored& s, uint16_t port);

    bool in_group() const { return s_ver_ != 0; }
    // True when what flash should hold changed since the last call.
    bool take_changed(Stored* out);

    // ── the owner's side (the page) ──
    Err    create(const char* name);
    Err    join(const char* code, const char* name);
    void   leave();
    Err    rename(const char* name);
    Err    remove(const char* name);
    Err    add(const char* addr);                  // "ip" or "ip:port"; says hello there; the outcome is in state_json
    Err    search();                               // looks on the network, says hello to every neighbour; also at start
    Err    code(char out[kCodeMax]) const;
    size_t state_json(char* out, size_t cap, int64_t now) const;

    // ── the rules' side ──
    // `hub`: a neighbour's name or "*". False: `why` says what is wrong.
    bool   check(const char* hub, char* why, size_t cap) const;
    bool   send(const char* hub, const char* event, uint8_t hop, int64_t now, char* why, size_t cap);

    // ── the network's side ──
    // A POST to /api/hub-link from `from_ip` (0 when unknown): the HTTP status, and the JSON answer in `out`.
    int    handle(const char* body, size_t n, uint32_t from_ip, int64_t now, char* out, size_t cap);
    void   next(int64_t now, Job* job);
    void   done(const Job& job, int status, const char* answer, size_t n, int64_t now);   // status 0: no answer
    void   found(const Found* f, size_t n);
    // What the mDNS record says: this hub's identity and the group's tag, both as hex. The tag comes from the key by
    // HMAC and tells nothing about it.
    void   advert(char id[13], char group[9]) const;

private:
    enum class Seen : uint8_t { NEVER, UP, DOWN };
    struct Peer {
        Id       id;
        char     name[kNameMax + 1];
        Addr     at;
        Seen     seen;         // since this hub started
        Err      err;          // why it is DOWN, or refuses
        bool     greet;        // a hello is due
        int64_t  ok_ms;        // the last contact
        uint32_t lost;         // events it did not get
        uint64_t session;      // the neighbour's; 0 = say hello before the next event
        uint32_t sent;         // the last number used with it
        uint32_t taken;        // the last number taken from it, since this hub started
    };
    struct Out {
        uint32_t no;
        Id       to;
        char     event[kEventMax + 1];
        uint8_t  hop;
        bool     asked_hello;  // it was answered "say hello" once: from now on wait between tries
        uint32_t seq;          // 0 = no number yet
        int64_t  born, due;
    };

    Peer*  by_id(const Id& id);
    int    by_name(const char* name) const;
    bool   name_free(const char* name, const Id& owner) const;
    bool   session_ok(int64_t now, int64_t max) const;
    void   start_group(const uint8_t key[16], const char* name);
    void   ask(Addr at);
    void   drop(size_t i);
    void   logf(bool warning, const char* fmt, ...) const __attribute__((format(printf, 3, 4)));
    bool   mac(const char* text, char out[65]) const;
    bool   mac_ok(const char* text, const char* got) const;
    void   hello(Addr at, Job* job);
    bool   next_event(bool down, int64_t now, Job* job);
    bool   next_hello(int64_t now, Job* job);
    void   met(const Job& job, const Id& id, const char* name, uint64_t session, uint32_t seq, int64_t now);
    void   failed(Peer& p, Err e, int64_t now);
    int    on_hello(const char* from, const char* name, const char* nonce, const char* m, Addr at, int64_t now, char* out, size_t cap);

    Hooks    hooks_{};
    uint16_t port_ = 80;
    uint8_t  s_ver_ = 0;
    uint8_t  key_[16]{};
    Id       id_{};
    char     name_[kNameMax + 1]{};
    uint64_t session_ = 0;            // 0: none, the next hello makes one
    int64_t  session_ms_ = 0;
    size_t   n_ = 0;
    Peer     peer_[kPeersMax]{};
    size_t   n_out_ = 0;
    Out      out_[kOutMax]{};
    uint32_t no_ = 0;
    uint32_t group_ = 0;
    Addr     ask_[kPeersMax + 1]{};   // addresses to say hello to: added by hand, from mDNS, from a hello
    size_t   n_ask_ = 0;
    bool     search_ = false;         // wanted
    bool     busy_ = false;           // the task is searching
    int64_t  search_due_ = 0;
    Addr     note_at_{};              // the last address that did not become a neighbour, and why
    Err      note_ = Err::NONE;
    bool     changed_ = false;
};

bool parse_id(const char* hex, Id* out);   // advert()'s form

// The parts below are for the tests.
bool hmac_sha256(const uint8_t* key, size_t key_len, const char* text, size_t n, uint8_t out[32]);
bool name_ok(const char* s);
bool parse_addr(const char* s, Addr* at);

}  // namespace hublink
