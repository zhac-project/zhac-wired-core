# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# tools/api_contract.py on small fixture trees (R5, ruling D2): what it attributes, and what it must refuse.
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import api_contract as ac  # noqa: E402

WS_CPP = """\
static const httpd_uri_t s_ws_uri = {
    .uri                      = "/ws",
    .method                   = HTTP_GET,
    .handler                  = ws_handler,
    .user_ctx                 = nullptr,
    .is_websocket             = true,
    .handle_ws_control_frames = true,
};

void ws_server_start() {
    httpd_register_uri_handler(s_server, &s_ws_uri);
}
"""
PING = '    if (std::strcmp(cmd, "ping") == 0) { cmd_ping(fd, id); return; }'
WS_H = "static constexpr size_t WS_SERVER_MAX_URI_HANDLERS = %d;\n"
COMP = "zhac-components/components/"
WRAPPER = """\
esp_err_t auth_register_uri(httpd_handle_t hd, const httpd_uri_t* u) {
    httpd_uri_t g = *u;
    g.user_ctx = reinterpret_cast<void*>(u->handler);
    g.handler  = gated;
    return httpd_register_uri_handler(hd, &g);
}
"""


def dispatch(*lines):
    return ("static void dispatch_envelope(int fd, JsonDocument& doc) {\n    const char* cmd = doc[\"cmd\"] | (const char*)nullptr;\n"
            + "\n".join(lines or (PING,)) + "\n    send_err(fd, id, \"unknown cmd\");\n}\n")


def reg(body, pre="httpd_uri_t u{};"):
    return "bool api_x_register(httpd_handle_t hd) {\n    " + pre + "\n" + body + "\n    return true;\n}\n"


def route(method, path, auth="token", cond=None):
    r = {"method": method, "path": path, "auth": auth}
    if cond:
        r["if"] = cond
    return r


WS_ROUTE = route("GET", "/ws", "public")


class Base(unittest.TestCase):
    def tree(self, files=None, major=1, minor=0, limit=64):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root, comps = Path(tmp.name) / "zhac-wired-core", Path(tmp.name) / "zhac-components" / "components"
        base = {
            "main/api_version.h": f"#define ZHAC_API_VERSION_MAJOR {major}\n#define ZHAC_API_VERSION_MINOR {minor}\n",
            COMP + "ws_server/include/ws_server.h": WS_H % limit,
            COMP + "ws_server/ws_server.cpp": WS_CPP,
            "main/ws_bridge.cpp": dispatch(),
        }
        base.update(files or {})
        for rel, text in base.items():
            p = comps / rel[len(COMP):] if rel.startswith(COMP) else root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding="utf-8")
        return root, comps

    def scan(self, files=None, **kw):
        return ac.scan(*self.tree(files, **kw))

    def fails(self, files, file, needle, nth=1, **kw):
        """scan() raises a ContractError that names <file>:<line of the nth line holding needle>:"""
        with self.assertRaises(ac.ContractError) as cm:
            self.scan(files, **kw)
        lines = [i + 1 for i, text in enumerate(files[file].split("\n")) if needle in text]
        self.assertIn(f"{file}:{lines[nth - 1]}:", str(cm.exception))


class Rest(Base):
    def test_carried_over_uri_and_method(self):
        doc = self.scan({"main/api_io.cpp": reg(
            '    u.uri = "/api/io"; u.method = HTTP_GET;\n    auth_register_uri(hd, &u);\n'
            '    u.method = HTTP_PUT;\n    auth_register_uri(hd, &u);\n'
            '    u.uri = "/api/io/x";\n    auth_register_uri(hd, &u);')})
        self.assertEqual(doc["rest"], [route("GET", "/api/io"), route("PUT", "/api/io"), route("PUT", "/api/io/x"), WS_ROUTE])

    def test_a_fresh_declaration_forgets_the_carried_values(self):
        with self.assertRaises(ac.ContractError):
            self.scan({"main/a.cpp": reg('    u.uri = "/a"; u.method = HTTP_GET;\n    auth_register_uri(hd, &u);') + reg(
                "    auth_register_uri(hd, &u);")})

    def test_carry_over_across_if_branches_fails(self):
        cases = {
            "uri in both branches of an #if": (
                '    u.method = HTTP_GET;\n#ifdef X\n    u.uri = "/a";\n#else\n    u.uri = "/b";\n#endif\n'
                '    auth_register_uri(hd, &u);'),
            "method changed under an #if": (
                '    u.uri = "/a"; u.method = HTTP_GET;\n#if CONFIG_Z\n    u.method = HTTP_PUT;\n#endif\n'
                '    auth_register_uri(hd, &u);'),
            "set under an #if that only the call also holds, nested differently": (
                '    u.method = HTTP_GET;\n#if B\n    u.uri = "/x";\n#endif\n#if A\n#if B\n    auth_register_uri(hd, &u);\n#endif\n#endif'),
        }
        for name, body in cases.items():
            with self.subTest(name):
                self.fails({"main/a.cpp": reg(body)}, "main/a.cpp", "auth_register_uri(hd, &u)")

    def test_assignments_under_the_calls_own_condition_are_fine(self):
        body = ('    u.method = HTTP_GET;\n#ifdef X\n    u.uri = "/a"; auth_register_uri(hd, &u);\n#else\n'
                '    u.uri = "/b"; auth_register_uri(hd, &u);\n#endif\n#if CONFIG_Z\n    u.method = HTTP_PUT;\n#endif\n'
                '    u.method = HTTP_DELETE; u.uri = "/c"; auth_register_uri(hd, &u);\n'
                '#if A\n    u.method = HTTP_GET; u.uri = "/d";\n#if B\n    auth_register_uri(hd, &u);\n#endif\n#endif')
        self.assertEqual(self.scan({"main/a.cpp": reg(body)})["rest"], [
            route("GET", "/a", cond="X"), route("GET", "/b", cond="!X"), route("DELETE", "/c"),
            route("GET", "/d", cond="A && B"), WS_ROUTE])

    def test_helper_with_uri_parameter_fails(self):
        files = {"main/a.cpp": reg('    u.uri = "/a"; u.method = HTTP_GET;\n    auth_register_uri(hd, &u);') + """\
static esp_err_t add(httpd_handle_t hd, httpd_uri_t& u) { return auth_register_uri(hd, &u); }
bool reg2(httpd_handle_t hd) {
    httpd_uri_t q{};
    q.uri = "/real"; q.method = HTTP_POST;
    add(hd, q);
    return true;
}
"""}
        self.fails(files, "main/a.cpp", "return auth_register_uri(hd, &u)")

    def test_a_declaration_ends_with_its_block(self):
        files = {"main/a.cpp": 'bool f(httpd_handle_t hd) {\n    {\n        httpd_uri_t u{};\n'
                               '        u.uri = "/a"; u.method = HTTP_GET;\n    }\n    auth_register_uri(hd, &u);\n}\n'}
        self.fails(files, "main/a.cpp", "auth_register_uri(hd, &u)")
        inner = reg('    u.uri = "/o"; u.method = HTTP_GET;\n    {\n        httpd_uri_t u{};\n'
                    '        u.uri = "/i"; u.method = HTTP_PUT;\n        auth_register_uri(hd, &u);\n    }\n'
                    '    auth_register_uri(hd, &u);')
        self.assertEqual(self.scan({"main/a.cpp": inner})["rest"], [route("PUT", "/i"), route("GET", "/o"), WS_ROUTE])

    def test_one_line_statements_and_the_wrapper(self):
        doc = self.scan({"main/auth.cpp": WRAPPER + "\nvoid auth_register(httpd_handle_t hd) {\n    httpd_uri_t u{};\n"
                         "    u.method = HTTP_POST;\n"
                         '    u.uri = "/api/auth/login"; u.handler = a; httpd_register_uri_handler(hd, &u);\n'
                         '    u.uri = "/api/auth/password"; u.handler = b; auth_register_uri(hd, &u);\n}\n'})
        self.assertEqual(doc["rest"], [route("POST", "/api/auth/login", "public"),
                                       route("POST", "/api/auth/password"), WS_ROUTE])

    def test_logical_and_before_a_call_is_a_call(self):
        doc = self.scan({"main/a.cpp": reg('    u.uri = "/a"; u.method = HTTP_GET;\n    bool k = ok && auth_register_uri(hd, &u);')})
        self.assertEqual(doc["rest"], [route("GET", "/a"), WS_ROUTE])

    def test_tables(self):
        groups = """\
bool api_groups_register(httpd_handle_t hd) {
    httpd_uri_t u{};
    struct { const char* uri; httpd_method_t m; esp_err_t (*h)(httpd_req_t*); } routes[] = {
        { "/api/groups",       HTTP_GET,  h_group_list   },
        { "/api/groups",       HTTP_POST, h_group_create },
        { "/api/group/get",    HTTP_POST, h_group_get    },
    };
    for (auto& r : routes) {
        u.uri = r.uri; u.method = r.m; u.handler = r.h;
        auth_register_uri(hd, &u);
    }
    return true;
}
"""
        net = """\
namespace {
struct Route {
    const char* uri;
    httpd_method_t method;
    esp_err_t (*handler)(httpd_req_t*);
};
}  // namespace

bool api_net_register(httpd_handle_t hd) {
    static const Route kRoutes[] = {
        {"/api/net/status",      HTTP_GET,  handle_net_status},
        {"/api/wifi",            HTTP_GET,  handle_wifi_status_compat},
#ifdef CONFIG_T
        {"/api/wifi",            HTTP_POST, handle_wifi_write_unsupported},
#endif
    };
    for (const auto& r : kRoutes) {
        httpd_uri_t u{};
        u.uri     = r.uri;
        u.method  = r.method;
        u.handler = r.handler;
        if (auth_register_uri(hd, &u) != ESP_OK) {
            return false;
        }
    }
    return true;
}
"""
        doc = self.scan({"main/api_groups.cpp": groups, "main/api_net.cpp": net})
        self.assertEqual(doc["rest"], [
            route("POST", "/api/group/get"),
            route("GET", "/api/groups"), route("POST", "/api/groups"),
            route("GET", "/api/net/status"), route("GET", "/api/wifi"), route("POST", "/api/wifi", cond="CONFIG_T"),
            WS_ROUTE])

    def test_a_table_value_outside_its_loop_is_unknown(self):
        files = {"main/a.cpp": """\
bool f(httpd_handle_t hd) {
    httpd_uri_t u{};
    static const Route kRoutes[] = {{"/a", HTTP_GET, h}};
    for (const auto& r : kRoutes) { u.uri = r.uri; u.method = r.method; auth_register_uri(hd, &u); }
    auth_register_uri(hd, &u);
}
"""}
        self.fails(files, "main/a.cpp", "    auth_register_uri(hd, &u);")

    def test_ws_initializer_and_other_structs(self):
        doc = self.scan({COMP + "x/x.cpp": "void f() {\n    esp_http_client_config_t cfg{};\n    cfg.uri = s_url;\n"
                         "    cfg.method = HTTP_METHOD_POST;\n}\n"})
        self.assertEqual(doc["rest"], [WS_ROUTE])

    def test_unknown_styles_fail(self):
        route_ok = '    u.uri = "/api/x"; u.method = HTTP_GET;\n'
        cases = {
            "pointer argument": ({"main/a.cpp": reg("    auth_register_uri(hd, uptr);")}, "main/a.cpp", "uptr"),
            "uri from a call": ({"main/a.cpp": reg("    u.uri = make_uri(); u.method = HTTP_GET;\n    auth_register_uri(hd, &u);")},
                                "main/a.cpp", "auth_register_uri(hd, &u)"),
            "no uri": ({"main/a.cpp": reg("    u.method = HTTP_POST;\n    auth_register_uri(hd, &u);")},
                       "main/a.cpp", "auth_register_uri(hd, &u)"),
            "a new wrapper": ({"main/a.cpp": "esp_err_t reg2(httpd_handle_t hd, const httpd_uri_t* p) { httpd_uri_t g = *p; "
                               "return auth_register_uri(hd, &g); }\n"}, "main/a.cpp", "return auth_register_uri"),
            "a table row of another shape": ({"main/a.cpp": """\
bool f(httpd_handle_t hd) {
    httpd_uri_t u{};
    static const Route kRoutes[] = {
        {"/api/x", HTTP_GET, h, 1},
    };
    for (const auto& r : kRoutes) { u.uri = r.uri; u.method = r.method; auth_register_uri(hd, &u); }
}
"""}, "main/a.cpp", '"/api/x"'),
            "a table that is not there": ({"main/a.cpp": "bool f(httpd_handle_t hd) {\n    httpd_uri_t u{};\n"
                                           "    for (const auto& r : kNone) { u.uri = r.uri; u.method = r.method; auth_register_uri(hd, &u); }\n}\n"},
                                          "main/a.cpp", "auth_register_uri(hd, &u)"),
            "a push named by a variable": ({"main/a.cpp": "void f(JsonDocument& d) {\n    ws_push(kName, d);\n}\n"},
                                           "main/a.cpp", "ws_push(kName, d)"),
            "a push named by a call": ({"main/a.cpp": "void f() {\n    push_event(make_name(), p, n);\n}\n"},
                                       "main/a.cpp", "push_event(make_name()"),
            "a command that is not a literal": ({"main/ws_bridge.cpp": dispatch(PING, "    if (std::strcmp(cmd, name) == 0) { x(); return; }")},
                                                "main/ws_bridge.cpp", "strcmp(cmd, name)"),
            "a guard name that is not dispatched": ({"main/ws_bridge.cpp": dispatch(
                '    static constexpr const char* kOnly[] = {"a.b"};', "    for (const char* z : kOnly) {",
                "        if (std::strcmp(cmd, z) == 0) { return; }", "    }", PING) +
                'static void other(const char* cmd) { if (std::strcmp(cmd, "a.b") == 0) {} }\n'},
                "main/ws_bridge.cpp", "strcmp(cmd, z)"),
            "a raw broadcast": ({"main/other.cpp": "void f() {\n    ws_server_broadcast(frame, n);\n}\n"},
                                "main/other.cpp", "ws_server_broadcast"),
            "a second raw frame": ({"main/log_ring.cpp": "void f() {\n    ws_server_broadcast(frame, n);\n    ws_server_broadcast(frame, n);\n}\n"},
                                   "main/log_ring.cpp", "ws_server_broadcast", 2),
            "a raw string literal": ({"main/a.cpp": 'void f() {\n    const char* s = R"(x)";\n}\n'}, "main/a.cpp", 'R"(x)"'),
            "auth disagrees": ({"main/a.cpp": reg(route_ok + "#ifdef CONFIG_X\n    auth_register_uri(hd, &u);\n#else\n"
                                                  "    httpd_register_uri_handler(hd, &u);\n#endif")},
                               "main/a.cpp", "httpd_register_uri_handler(hd, &u)"),
        }
        for name, (files, file, needle, *nth) in cases.items():
            with self.subTest(name):
                self.fails(files, file, needle, *nth)
        with self.subTest("no dispatch_envelope"):
            with self.assertRaises(ac.ContractError) as cm:
                self.scan({"main/ws_bridge.cpp": "static void other() {}\n"})
            self.assertIn("main/ws_bridge.cpp: ", str(cm.exception))

    def test_conditions(self):
        def r(path, cond=None):
            return route("GET", path, cond=cond)
        src = """\
bool f(httpd_handle_t hd) {
    httpd_uri_t u{};
    u.method = HTTP_GET;
#if CONFIG_A  // the A part
    u.uri = "/a"; auth_register_uri(hd, &u);
#endif
#ifdef CONFIG_B
    u.uri = "/b"; auth_register_uri(hd, &u);
#else  // stub
    u.uri = "/c"; auth_register_uri(hd, &u);
#endif
#if CONFIG_D
    u.uri = "/d"; auth_register_uri(hd, &u);
#elif CONFIG_E
    u.uri = "/e"; auth_register_uri(hd, &u);
#else
    u.uri = "/f"; auth_register_uri(hd, &u);
#endif
#if CONFIG_A
#ifndef CONFIG_C
    u.uri = "/g"; auth_register_uri(hd, &u);
#endif
#endif
#  if defined(X)  &&  Y
    u.uri = "/h"; auth_register_uri(hd, &u);
#  endif
#if A || B
    u.uri = "/i"; auth_register_uri(hd, &u);
#else
    u.uri = "/j"; auth_register_uri(hd, &u);
#endif
    return true;
}
"""
        self.assertEqual(self.scan({"main/a.cpp": src})["rest"], [
            r("/a", "CONFIG_A"), r("/b", "CONFIG_B"), r("/c", "!CONFIG_B"), r("/d", "CONFIG_D"),
            r("/e", "!CONFIG_D && CONFIG_E"), r("/f", "!CONFIG_D && !CONFIG_E"), r("/g", "CONFIG_A && !CONFIG_C"),
            r("/h", "defined(X) && Y"), r("/i", "A || B"), r("/j", "!(A || B)"), WS_ROUTE])

    def test_unbalanced_conditionals_fail(self):
        for name, text in {"#endif alone": "#endif\n", "#else alone": "#else\n", "never closed": "#if A\nint x;\n",
                           "continued": "#if A && \\\n B\n#endif\n"}.items():
            with self.subTest(name), self.assertRaises(ac.ContractError):
                self.scan({"main/a.cpp": text})

    def test_route_slot_limit(self):
        files = {"main/a.cpp": reg('    u.method = HTTP_GET;\n    u.uri = "/a"; auth_register_uri(hd, &u);\n#if CONFIG_X\n'
                                   '    u.uri = "/b"; auth_register_uri(hd, &u);\n#endif')}
        with self.assertRaises(ac.ContractError) as cm:
            self.scan(files, limit=2)
        for word in ("3", "2", "WS_SERVER_MAX_URI_HANDLERS"):
            self.assertIn(word, str(cm.exception))
        self.assertEqual(len(self.scan(files, limit=3)["rest"]), 3)
        with self.assertRaises(ac.ContractError):
            self.scan({COMP + "ws_server/include/ws_server.h": "// no limit here\n"})

    def test_api_version_from_header(self):
        self.assertEqual(self.scan(major=2, minor=5)["api_version"], "2.5")
        with self.assertRaises(ac.ContractError) as cm:
            self.scan({"main/api_version.h": "#define ZHAC_API_VERSION_MAJOR 1\n"})
        self.assertIn("ZHAC_API_VERSION_MINOR", str(cm.exception))


class Commands(Base):
    def test_commands(self):
        top = """\
static void dispatch_envelope(int fd, JsonDocument& doc) {
    uint32_t    id  = doc["id"]  | (uint32_t)0;
    const char* cmd = doc["cmd"] | (const char*)nullptr;
    if (!cmd) { send_err(fd, id, "missing cmd"); return; }
    if (fd >= 0 && !ws_server_fd_is_authed(fd)) {
        const bool is_auth = std::strcmp(cmd, "auth") == 0;
        if (is_auth && auth_check_token(doc["args"]["token"] | "", fd)) {
            reply_auth_ok(fd, id);
        } else {
            send_err(fd, id, is_auth ? "auth failed" : "auth required");
        }
        return;
    }
    if (std::strcmp(cmd, "auth")               == 0) { reply_auth_ok(fd, id); return; }
    static constexpr const char* kZigbeeOnly[] = {"device.bind"};
    for (const char* z : kZigbeeOnly) {
        if (std::strcmp(cmd, z) == 0 && local_dev_is(parse_ieee(doc["args"]["ieee"] | ""))) {
            send_err(fd, id, "a device on the hub itself: not a Zigbee device");
            return;
        }
    }
    if (std::strcmp(cmd, "ping")               == 0) { cmd_ping(fd, id);   return; }
    if (std::strcmp(cmd, "device.bind")        == 0) { cmd_device_bind(fd, id, doc); return; }
    send_err(fd, id, "unknown cmd");
}
static void other(const char* cmd) { if (std::strcmp(cmd, "not.a.command") == 0) {} }
"""
        self.assertEqual(self.scan({"main/ws_bridge.cpp": top})["ws_commands"],
                         [{"name": "auth"}, {"name": "device.bind"}, {"name": "ping"}])

    def test_no_command_in_the_chain_fails(self):
        with self.assertRaises(ac.ContractError):
            self.scan({"main/ws_bridge.cpp": "static void dispatch_envelope(int fd, JsonDocument& doc) {\n}\n"})

    def test_name_in_both_branches_has_no_condition(self):
        chain = dispatch(
            "#ifdef CONFIG_W", '    if (std::strcmp(cmd, "wifi.connect") == 0) { a(); return; }', "#else",
            '    if (std::strcmp(cmd, "wifi.connect") == 0) { b(); return; }', "#endif",
            "#ifdef CONFIG_T", '    if (std::strcmp(cmd, "debug.crash") == 0) { c(); return; }', "#endif", PING)
        files = {"main/ws_bridge.cpp": chain,
                 "main/p1.cpp": '#if CONFIG_P\nvoid a() { ws_push("p.one", d); ws_push("p.two", d); }\n#endif\n',
                 "main/p2.cpp": 'void b() { ws_push("p.one", d); }\n#if CONFIG_Q\nvoid c() { ws_push("p.two", d); }\n#endif\n'}
        doc = self.scan(files)
        self.assertEqual(doc["ws_commands"], [{"name": "debug.crash", "if": "CONFIG_T"}, {"name": "ping"}, {"name": "wifi.connect"}])
        self.assertEqual(doc["pushes"], [{"name": "p.one", "reach": "both"}, {"name": "p.two", "reach": "both", "if": "CONFIG_P || CONFIG_Q"}])


class Pushes(Base):
    def test_pushes(self):
        files = {
            "main/ws_bridge.cpp": dispatch() + """\
static void push_event(const char* event, const char* payload, size_t len, bool to_cloud = true) {
    ws_server_broadcast(env, n);
    remote_client_publish_event(event, payload, len);
}
void ws_push(const char* event, JsonDocument& data) {
    push_event(event, buf, n);
}
static void on_netmap_event(const char* event, const char* data, size_t len) {
    ws_server_broadcast(env, n);
}
void g() { push_event(added ? "rule.added" : "rule.updated", row, n); }
void f() { ws_push("group.added", d); }
""",
            "main/ota_update.cpp": 'void event(const char* name, bool ok) { JsonDocument d; ws_push(name, d); }\n'
                                   'void run() { event("ota.start", false); }\n',
            "components/esp_zigbee_backend/esp_zb_netmap.cpp": 'void emit(const char* event, const JsonDocument& doc) { s_listener(event, buf, n); }\n'
                                                               'void a() { emit("net.map.done", doc); emit("mixed", doc); }\n',
            "main/alarm.cpp": 'void a() {\n    remote_client_publish_event("alert", buf, n);\n'
                              '    remote_client_publish_event("mixed", buf, n);\n    ws_push("alarm.changed", d);\n}\n',
            "main/other.cpp": 'void f() { event("x", 1); }\n',
        }
        pushes = self.scan(files)["pushes"]
        self.assertEqual([(p["name"], p["reach"]) for p in pushes], [
            ("alarm.changed", "both"), ("alert", "cloud"), ("group.added", "both"), ("mixed", "both"),
            ("net.map.done", "local"), ("ota.start", "both"), ("rule.added", "both"), ("rule.updated", "both")])
        self.assertFalse(any("if" in p for p in pushes))

    def test_a_label_before_a_call_is_a_call(self):
        doc = self.scan({"main/c.cpp": 'void f(int k) {\n    switch (k) {\n    case 1: ws_push("a.b", d); break;\n'
                                       '    default: ws_push("c.d", d);\n    }\n}\n'})
        self.assertEqual([p["name"] for p in doc["pushes"]], ["a.b", "c.d"])

    def test_raw_frame_comments_and_strings(self):
        doc = self.scan({"main/log_ring.cpp": "void f() {\n    ws_server_broadcast(frame, (size_t)w);\n}\n",
                         "main/c.cpp": '// auth_register_uri(hd, &u);\n/* ws_push("x.y", d); */\n'
                                       'void f() { ESP_LOGI(TAG, "auth_register_uri(hd, &u) failed: ws_push(\\"q\\")"); }\n'})
        self.assertEqual((doc["rest"], doc["pushes"]), ([WS_ROUTE], []))


class Text(unittest.TestCase):
    def test_strip_keeps_length_and_lines(self):
        src = ('a = "x//y"; /* c "q"\n */ b = \'"\'; c = 1\'000; d = "it\'s \\" ok"; // tail \\\nmore\nz = u8\'k\';\n')
        code, bare = ac.strip(src)
        self.assertEqual((len(code), len(bare)), (len(src), len(src)))
        self.assertEqual([i for i, ch in enumerate(src) if ch == "\n"], [i for i, ch in enumerate(code) if ch == "\n"])
        self.assertEqual([i for i, ch in enumerate(src) if ch == "\n"], [i for i, ch in enumerate(bare) if ch == "\n"])
        self.assertIn('"x//y"', code)                  # a // inside a string is not a comment
        self.assertNotIn("x//y", bare)                 # a literal's contents are blank in bare, its quotes stay
        self.assertNotIn('"q"', code)                  # a /* comment */ is blank in both
        self.assertIn("1'000", bare)                   # a digit separator is not a char literal
        self.assertIn('"it\'s \\" ok"', code)          # an escaped quote does not end the string
        self.assertNotIn("more", code)                 # a // comment continues over a backslash line break
        self.assertIn("z = u8' ';", bare)

    def test_strip_refuses_what_it_cannot_read(self):
        for text in ('const char* s = R"(x)";', 'const char* s = u8R"x(y)x";', '/* never closed', 'const char* s = "never closed;\n'):
            with self.subTest(text), self.assertRaises(ac._Bad):
                ac.strip(text)


class Output(Base):
    DEFAULT = '{\n  "api_version": "1.0",\n  "rest": [\n    {"method": "GET", "path": "/ws", "auth": "public"}\n  ],\n' \
              '  "ws_commands": [\n    {"name": "ping"}\n  ],\n  "pushes": [\n  ]\n}\n'

    def test_render_and_write(self):
        root, comps = self.tree()
        self.assertEqual(ac.render(ac.scan(root, comps)), self.DEFAULT)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(ac.main(["--root", str(root), "--components", str(comps), "--write"]), 0)
        self.assertEqual((root / "api" / "api.json").read_text(encoding="utf-8"), self.DEFAULT)
        self.assertEqual(out.getvalue(), "api/api.json: REST routes 1 (URI handlers 1 of 64), WS commands 1, pushes 0\n")
        self.assertEqual(json.loads(self.DEFAULT)["pushes"], [])

    def test_render_one_entry_per_line_with_conditions(self):
        text = ac.render({"api_version": "1.0", "rest": [{"method": "GET", "path": "/ä", "auth": "token", "if": "A"}],
                          "ws_commands": [], "pushes": [{"name": "x", "reach": "local"}]})
        self.assertEqual(text, '{\n  "api_version": "1.0",\n  "rest": [\n    {"method": "GET", "path": "/ä", "auth": "token", "if": "A"}\n'
                               '  ],\n  "ws_commands": [\n  ],\n  "pushes": [\n    {"name": "x", "reach": "local"}\n  ]\n}\n')

    def test_cli(self):
        root, comps = self.tree()
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(ac.main(["--root", str(root), "--components", str(comps)]), 2)
            self.assertEqual(ac.main(["--root", str(root), "--components", str(comps.parent / "nowhere"), "--write"]), 1)
            (root / "main" / "a.cpp").write_text("void f() { ws_push(kName, d); }\n")
            self.assertEqual(ac.main(["--root", str(root), "--components", str(comps), "--write"]), 1)
        self.assertIn("nowhere", err.getvalue())
        self.assertIn("main/a.cpp:1:", err.getvalue())
        self.assertFalse((root / "api").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
