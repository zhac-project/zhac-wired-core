<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# The hub's API contract

The hub offers three things to outside clients: REST routes, WebSocket (WS) commands, and pushes (events the hub sends
without being asked). This page says how the hub names its API version, what `api/api.json` and `api/schemas.json`
list, when to change the version, and what CI checks. The contract covers the hub's HTTP and WebSocket API. It does not
cover MQTT.

## 1. The version

The version is a string `"MAJOR.MINOR"`, defined once in `main/api_version.h` (`ZHAC_API_VERSION_MAJOR`,
`ZHAC_API_VERSION_MINOR`). It starts at `"1.0"`.

The hub sends it as `api_version`:

- in `GET /api/status` and in the WS `status` reply, for a signed-in caller only (the public status stays minimal);
- in the `data` of the WS `auth` reply: `{"id":…,"ok":true,"data":{"api_version":"1.0"}}`.

A client that gets no version is talking to a hub from before the contract (v2026121601 or older). It should assume 1.0.

## 2. `api/api.json`

The file is generated from the firmware sources by `tools/api_contract.py` and is committed. It lists:

- **REST routes:** `method`, `path` and `auth`. `auth` is `token` for a route registered through `auth_register_uri` (the
  sign-in gate) and `public` for one registered with a raw `httpd_register_uri_handler`. `/ws` is `public`: it signs in
  with its first frame (`auth`).
- **WS commands:** the `name` of every command `dispatch_envelope` (`main/ws_bridge.cpp`) answers.
- **Pushes:** the `name` of every event, and its `reach`:
  - `local`: the browsers on the hub's WebSocket;
  - `cloud`: only the hub's remote link (`remote_client`);
  - `both`.

  `reach` is the emitter's audience. It is decided before the remote link's own event allow-list
  (`kRemoteAllowedEvents` in zhac-components, `remote_allow.cpp`) and before `push_event`'s run-time `to_cloud` flag, so
  `both` does not promise that the remote link receives the event.

An entry may carry `if`: the text of the build condition around it (`CONFIG_ZHAC_WIFI_HOSTED`, `!CONFIG_X`, `A && B`).
It is recorded, not evaluated: one file describes every build. Nested conditions are joined with `&&`, and a part that
has an `||` of its own gets parentheses (`(A || B) && C`). `#ifdef X` is `X`, `#ifndef X` is `!X`, and `#elifdef` and
`#elifndef` read the same way.

It does not list:

- payload shapes (see `api/schemas.json`);
- the legacy `{"type":"log"}` frame, a raw broadcast that carries no event name;
- conditions that CMake sets: the scanner reads every `.c` and `.cpp` file under `main/` and `components/` of this repo
  and in zhac-components, whether or not a build compiles it. Only `#if` conditions in the source become an `if`.

## 3. When to change the version

| Change | Version |
|---|---|
| a route, command or push is added | minor |
| a new optional field in a reply or push | minor (not checked) |
| a route, command or push is removed (an alias included) | major |
| a public route now needs the token | major |
| a push no longer reaches local clients or the remote link | major |

Compatibility is checked against the last release (section 5): the current major must be higher than the release's
for a removal, and the current version must be higher for an addition. Going from token to public, or changing an
`if`, is not checked.

Payload changes are not checked. Removing a field from a reply or a push is a major change too: review it as one.

## 4. How to regenerate

```sh
python3 tools/api_contract.py --write
```

It needs zhac-components next to this repo, at the commit `release-manifest.json` pins (or `--components DIR`, the
`components` directory of that checkout). Commit the file with the change that made it stale. When `api/api.json` has a
merge conflict, do not edit it by hand: finish the merge of the sources, then rerun `--write`.

## 5. What CI checks

The build workflow has a step, "API contract", on both boards: `python3 tools/api_contract.py --check --compat`.

- `--check`: `api/api.json` equals what the code says (a diff is printed when it does not), and `api/schemas.json` covers
  its scope and names only real commands and pushes (section 7).
- `--compat`: the code, not the committed file, against `api/api.json` at the newest tag without a `-` in its name
  (`git describe --tags --abbrev=0 --exclude '*-*'`; a release candidate is never the baseline). The rules are those of
  section 3. When there is no such tag, or that tag has no `api/api.json`, the check is skipped with a notice. It runs
  after `--check` and is not reached when `--check` fails. In a shallow clone there are no tags to find, so the check
  stops with an error ("shallow clone: fetch tags (fetch-depth 0) to check compatibility") instead of passing.

The host suite `test/host/api_contract` tests the tool on fixture trees and runs the real `--check`.

The release workflow does not run it: its checkout is shallow, so a tag made from a commit that never passed the build
workflow goes unchecked.

## 6. When the generator fails

The tool fails closed: a registration, a push or a command it meets and cannot attribute is an error that names
`file:line`, and the error output ends with a line that points here. It can only meet what it reads, and it does not
read everything:

- only `.c` and `.cpp` files outside `test/` directories are read, so a registration or a push in a header is not seen;
- an emitter that is reached through a function pointer is not found by its name: the wrapper that callers use needs an
  entry in `FILE_EMITTERS` (the network map's `emit` is one).

The styles it reads:

- **REST:** an `httpd_uri_t` variable whose `uri` and `method` are string and `HTTP_*` literals (the last value assigned
  before the call counts, until the end of the variable's block), or are read from the row of a route table
  (`{"/path", HTTP_GET, handler}`) in a `for (auto& r : table)` loop; and the designated initializer of `/ws`. The call
  is `auth_register_uri(hd, &u)` or `httpd_register_uri_handler(hd, &u)`.
- **Commands:** `strcmp(cmd, "name")` lines in `dispatch_envelope`, and the one `for (const char* z : kZigbeeOnly)` guard
  (every name in it must be dispatched). Inside `dispatch_envelope`, `cmd` may appear only there, as `!cmd` and in its own
  declaration: `strcmp("x", cmd)`, `strncmp(cmd, ...)`, a copy of `cmd` or a call that gets it is an error.
- **Pushes:** the first argument of an emitter: a string literal, or a ternary of two.

To teach it a new style, change the tables at the top of `tools/api_contract.py` (and add a case to
`test/host/api_contract/test_api_contract.py`); do not loosen a rule:

| Table | What it holds |
|---|---|
| `REGISTER` | functions that register a handler, and the `auth` they give |
| `WRAPPERS` | registering functions whose own body is not a route |
| `EMITTERS` | functions that send a push, and who hears it (`local`, `cloud`, `both`) |
| `FILE_EMITTERS` | an emitter that exists in one file only (a local wrapper) |
| `RAW_FRAMES` | raw broadcasts allowed outside an emitter, per file |

The scanner also fails when more routes are registered than `WS_SERVER_MAX_URI_HANDLERS` allows (the httpd handler
slots), so a new route that does not fit shows up here and not at run time.

The hub is at **64 of 64** URI handlers with `GET /api/system/coredump`. The next REST route needs
`WS_SERVER_MAX_URI_HANDLERS` raised in zhac-components (`ws_server/include/ws_server.h`) first; the scanner fails until it is.

## 7. `api/schemas.json`, v1

It holds a JSON Schema (2020-12) for the `params` (the frame's `args`) and the reply's `data` of 32 commands, and for the
`data` of 5 pushes. It is written by hand. The scope is in `tools/api_contract.py` (`SCOPE_COMMANDS`, `SCOPE_PUSHES`):

- the commands and pushes that Home Assistant uses: `auth`, `ping`, `status`, `net.status`, `device.list`,
  `device.get`, `device.attr.set`, `zigbee.permit_join`, `hub.identify`; `attr.changed`, `attr.bulk`, `device.added`, `device.removed`,
  `device.renamed`;
- the commands the remote link sends that this hub implements: `group.list`, `rule.*`, `rules.status`, `script.*` and
  `system.restart`.

A schema lists the required fields and their types; unknown fields stay allowed, so a new field is not a breaking
change. Fields a client may meet or not are properties outside `required`: `device.get`'s `link` (link statistics of a Zigbee
device the hub holds some for, with `weak`, the names of the weak-link flags that are set), `weak` on a `device.list`
row (only when something is weak) and `status`'s `link_thresholds` (the limits for those flags, signed in).
The WS command `net.map.passive` (the network drawn from what the hub already knows, nothing sent) is in `api/api.json`
and outside the schemas: like `net.map.get` it is not relayed from the cloud link.

`system.crash.get` has a schema although it is outside the scope: the stored core dump as `{present}`,
or with `id`, `size`, `fresh` and the summary's `task`, `pc`, `cause`, `elf`. Its companions are not in the schemas:
`system.crash.clear` (answers `{id, ok}`, erases the dump) and the download `GET /api/system/coredump` (REST, token; the
dump as `application/octet-stream`, named `zhac-coredump-<id>.bin`, 404 `{"error":"no_dump"}` when none is stored).
None of the three is relayed from the remote link.

`device.get` carries an `ota` object for a Zigbee device (not a hub-local one), and four WS commands work on it. They have
schemas although they are outside the scope; none is relayed from the remote link, and no REST route was added (still
**64 of 64**):

- `device.get`'s `ota`: `current` (what the device runs, from its own request for an update: `manuf`, `image_type`,
  `file_version`, `seen_s`; `null` before it has asked), `available` (an update from a maker's list: `file_version`, `size`,
  `source`; `null` when none), `check` (`state` idle, checking, ok or failed, with `reason` and `age_s`) and `policy`
  (`manual`, or `auto` with `start` and `end` as `HH:MM` in the hub's time zone), and `update_start` (`queued`: the update
  worker still has the start; `reason`: the code it was refused or failed with, else `null`). The remote link may read it
  (`device.get` is relayed at view level); changing anything is LAN only.
- `device.ota.get {ieee}` answers that object and `session`, the hub's one running or last update (the fields of
  `GET /api/device/ota`, whichever device it is for; `null` while idle).
- `device.ota.check {ieee}` and `device.ota.start {ieee}` answer ok when the job is queued. Errors: `no_source`, `busy`,
  `clock_not_set`, `hub_busy`, `radio_down`; for start also `no_update` and `too_many` (the hub runs one update at a time).
  A check that ends badly says why in `check.reason`: `no_identity`, `no_source`, `no_memory`, `index_too_large`,
  `index_bad`, `unreachable`.
- `device.ota.policy.set {ieee, policy, start?, end?}`; errors `bad_policy`, `bad_window`. The same keys reach the hub as
  `ota_policy`, `ota_start` and `ota_end` (minutes) in `device.options.set`, which the remote link refuses with `local_only`;
  so does `settings.set` with `ota_extra_feeds` (the setting that switches on IKEA's and LEDVANCE's lists; the signed-in
  `status` reports it).

A command whose reply never carries `data` has no `data` key and a `$comment` that says what it answers.

`--check` verifies that the file is valid JSON, that every key names a command or push in `api/api.json`, that every name
in the scope has a schema, and that an entry holds nothing but `params`, `data` and `$comment` (a push takes no
`params`).

**There is no validation yet.** The schemas are checked for coverage, not against real payloads: Python's standard
library has no validator, and no dependency is added for it. They can drift from the payloads until one exists; a
client that needs the guarantee should add one.

## 8. Pairing (REST)

Two public REST routes let a client (the Home Assistant setup card) get the API token by holding the hub's button
instead of copying it. They are in `api/api.json` (`auth: public`) and outside `api/schemas.json`: their answers are
fixed strings, and `status` carries `pair_button` (true when the board has the button) so a client can tell first.

Both answer only the hub's own page (a foreign `Origin` or a Host that is not the hub's gets 403 `cross_site`), count
toward the same per-peer lockout as sign-in (429 `too_many_attempts`, `Retry-After: 60`), and are LAN only: the remote
link does not relay them. The hub logs the request and the approval with the peer's address; it never logs the token or
the request id. Every answer carries `Cache-Control: no-store`.

| Call | Answer |
|---|---|
| `POST /api/auth/pair`, `Content-Type: application/json`, body `{}` | `200 {"request_id":"<32 hex>","expires_in":60}`: a request is open for 60 s. `200 {"ok":true,"auth":false}`: sign-in is off, nothing to pair. `501 {"error":"no_button"}`: this board has no pairing button. `409 {"error":"pair_busy"}`: a request (or an approval nobody collected yet) is open, for this client or any other; this counts as a failure toward the lockout. `500 {"error":"button_failed"}`: the button's pin or timer would not start; no request is left open. |
| `GET /api/auth/pair/<request_id>` | `200 {"status":"pending"}` until the owner holds the button; `200 {"status":"expired"}` after 60 s without a hold; `200 {"status":"approved","token":"<API token>"}` once, to the address that asked, after the owner held the button 3 to 10 seconds inside the minute. Then, and for any other id or address, `404 {"error":"unknown_request"}` (a failure toward the lockout). An approval nobody collects within 60 s lapses (`expired`). |

The hold must start after the request and be released inside the window; a button already down when the request
arrives, or held longer than 10 seconds, approves nothing until it is released and pressed again. One request at a time.
Changing the password, rotating the API token (`token.rotate`, `POST /api/token/rotate`) or turning sign-in off drops an open request.
