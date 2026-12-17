# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# tools/api_contract.py on small fixture trees (R5, ruling D2): what it attributes, and what it must refuse.
import contextlib
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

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

    def test_calls_after_an_operator_or_keyword_are_calls(self):
        uri = '    u.uri = "/a"; u.method = HTTP_GET;\n'
        for kw in ("and", "or", "not", "xor", "throw", "new", "delete", "sizeof", "co_return", "co_await", "co_yield"):
            with self.subTest(kw):
                doc = self.scan({"main/a.cpp": reg(uri + f"    {kw} auth_register_uri(hd, &u);")})
                self.assertEqual(doc["rest"], [route("GET", "/a"), WS_ROUTE])
        for name, stmt in {
                "bitwise and": "ok = ok & auth_register_uri(hd, &u);",
                "x and": "bool k = x and auth_register_uri(hd, &u);",
                "if (not": "if (not auth_register_uri(hd, &u)) { return false; }",
                "not in a condition": "if (x && not auth_register_uri(hd, &u)) { return false; }"}.items():
            with self.subTest(name):
                doc = self.scan({"main/a.cpp": reg(uri + "    " + stmt)})
                self.assertEqual(doc["rest"], [route("GET", "/a"), WS_ROUTE])

    def test_a_bodyless_declaration_is_not_a_call(self):
        # a prototype with a default string argument, and a definition: neither registers or pushes anything
        files = {"main/a.cpp": 'static void push_event(const char* event, const char* tag = "x");\n'
                               'esp_err_t auth_register_uri(httpd_handle_t hd, const httpd_uri_t* u);\n'
                               'Foo& ws_push(const char* e, JsonDocument& d);\n'}
        doc = self.scan(files)
        self.assertEqual((doc["rest"], doc["pushes"]), ([WS_ROUTE], []))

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

    def test_or_is_parenthesized_when_joined(self):
        src = """\
bool f(httpd_handle_t hd) {
    httpd_uri_t u{};
    u.method = HTTP_GET;
    static const Route kRoutes[] = {
#ifdef C
        {"/d", HTTP_GET, h},
#endif
    };
#if A || B
#ifdef C
    u.uri = "/a"; auth_register_uri(hd, &u);
#endif
#else
#ifdef C
    u.uri = "/b"; auth_register_uri(hd, &u);
#endif
#endif
#if X
    u.uri = "/c"; auth_register_uri(hd, &u);
#elif A || B
    u.uri = "/e"; auth_register_uri(hd, &u);
#endif
#if A || B
    for (const auto& r : kRoutes) { u.uri = r.uri; u.method = r.method; auth_register_uri(hd, &u); }
#endif
#if (A || B) && Y
    u.method = HTTP_GET;
#ifdef C
    u.uri = "/f"; auth_register_uri(hd, &u);
#endif
#endif
    return true;
}
"""
        self.assertEqual(self.scan({"main/a.cpp": src})["rest"], [
            route("GET", "/a", cond="(A || B) && C"), route("GET", "/b", cond="!(A || B) && C"), route("GET", "/c", cond="X"),
            route("GET", "/d", cond="(A || B) && C"), route("GET", "/e", cond="!X && (A || B)"),
            route("GET", "/f", cond="(A || B) && Y && C"), WS_ROUTE])

    def test_elifdef_and_elifndef(self):
        src = """\
bool f(httpd_handle_t hd) {
    httpd_uri_t u{};
    u.method = HTTP_GET;
#if A
    u.uri = "/a"; auth_register_uri(hd, &u);
#elifdef B
    u.uri = "/b"; auth_register_uri(hd, &u);
#elifndef C
    u.uri = "/c"; auth_register_uri(hd, &u);
#else
    u.uri = "/d"; auth_register_uri(hd, &u);
#endif
    return true;
}
"""
        self.assertEqual(self.scan({"main/a.cpp": src})["rest"], [
            route("GET", "/a", cond="A"), route("GET", "/b", cond="!A && B"), route("GET", "/c", cond="!A && !B && !C"),
            route("GET", "/d", cond="!A && !B && C"), WS_ROUTE])
        src = "#ifdef B\n    int x;\n#elifndef B\n    int y;\n#endif\n"      # B and !B: nothing to record, but it must parse
        self.scan({"main/b.cpp": src})

    def test_an_unknown_el_directive_fails(self):
        for directive in ("#elseif B", "#elsif B", "#elifx B", "#elifdef", "#elifndef", "#elif"):
            with self.subTest(directive):
                text = f"#if A\nint x;\n{directive}\nint y;\n#endif\n"
                self.fails({"main/a.cpp": text}, "main/a.cpp", directive)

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

    def test_every_use_of_cmd_in_the_chain_is_attributed(self):
        cases = {
            "the literal first": (dispatch(PING, '    if (std::strcmp("x.y", cmd) == 0) { x(); return; }'), '"x.y", cmd'),
            "strncmp": (dispatch(PING, '    if (std::strncmp(cmd, "sub.", 4) == 0) { x(); return; }'), "strncmp(cmd"),
            "strcasecmp": (dispatch(PING, '    if (strcasecmp(cmd, "x.y") == 0) { x(); return; }'), "strcasecmp(cmd"),
            "an alias": (dispatch(PING, "    const char* c = cmd;", '    if (std::strcmp(c, "x.y") == 0) { x(); return; }'),
                         "c = cmd;"),
            "a string_view of it": (dispatch(PING, "    std::string_view sv(cmd);", "    if (sv == \"x.y\") { x(); return; }"),
                                    "sv(cmd)"),
            "a helper that gets it": (dispatch(PING, "    if (handle_other(fd, cmd)) return;"), "handle_other"),
            "a compare of three arguments": (dispatch(PING, '    if (std::strcmp(cmd, "a", cmd) == 0) { return; }'), '"a", cmd'),
        }
        for name, (text, needle) in cases.items():
            with self.subTest(name):
                self.fails({"main/ws_bridge.cpp": text}, "main/ws_bridge.cpp", needle)

    def test_the_known_uses_of_cmd_stay_fine(self):
        # a null check, the declaration, and strcmp(cmd, literal), also in a function other than dispatch_envelope
        chain = dispatch("    if (!cmd) { send_err(fd, id, \"missing cmd\"); return; }", PING) + \
            'static void other(const char* cmd) { if (std::strncmp(cmd, "z.", 2) == 0) { alias(cmd); } }\n'
        self.assertEqual(self.scan({"main/ws_bridge.cpp": chain})["ws_commands"], [{"name": "ping"}])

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
        self.assertEqual(err.getvalue().rstrip("\n").split("\n")[-1],
                         'see docs/API_CONTRACT.md, section 6 ("When the generator fails")')   # the last line, after the errors
        self.assertEqual(err.getvalue().count("see docs/API_CONTRACT.md"), 2)                      # one per failed run
        self.assertFalse((root / "api").exists())


def run(*argv):
    """ac.main(argv) -> (exit code, stdout, stderr)."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = ac.main(list(argv))
    return rc, out.getvalue(), err.getvalue()


def git(root, *args):
    subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                    "-c", "commit.gpgsign=false", *args], check=True, capture_output=True)


class Check(Base):
    PING_SCHEMAS = json.dumps({"commands": {"ping": {"params": {"type": "object"}}}, "pushes": {}})

    def written(self, schemas=PING_SCHEMAS):
        """A tree with its api/api.json written and a matching api/schemas.json; the argv that names it."""
        root, comps = self.tree()
        self.assertEqual(run("--root", str(root), "--components", str(comps), "--write")[0], 0)
        if schemas is not None:
            (root / "api" / "schemas.json").write_text(schemas, encoding="utf-8")
        patch = mock.patch.multiple(ac, SCOPE_COMMANDS=frozenset({"ping"}), SCOPE_PUSHES=frozenset())
        patch.start()
        self.addCleanup(patch.stop)
        return root, ["--root", str(root), "--components", str(comps)]

    def test_check_fresh_and_stale(self):
        root, argv = self.written()
        rc, out, err = run(*argv, "--check")
        self.assertEqual((rc, err), (0, ""))
        self.assertEqual(out, "api/api.json is current: REST routes 1 (URI handlers 1 of 64), WS commands 1, pushes 0\n"
                              "api/schemas.json: 1 commands, 0 pushes\n")
        path = root / "api" / "api.json"
        lines = path.read_text(encoding="utf-8").split("\n")
        path.write_text("\n".join(lines[:5] + lines[6:]), encoding="utf-8")        # one line gone
        rc, out, err = run(*argv, "--check")
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("api/api.json (committed)", err)
        self.assertIn("api/api.json (from the code)", err)
        self.assertIn("api/api.json is out of date: run python3 tools/api_contract.py --write and commit it", err)
        path.unlink()
        rc, out, err = run(*argv, "--check")
        self.assertEqual(rc, 1)
        self.assertIn("run python3 tools/api_contract.py --write", err)

    def test_check_schemas_file(self):
        root, argv = self.written(schemas=None)
        rc, out, err = run(*argv, "--check")                                       # missing: an error
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("api/schemas.json", err)
        for text, needle in (("{", "not valid JSON"), (json.dumps({"commands": {}, "pushes": {}}), "ping")):
            with self.subTest(text):
                (root / "api" / "schemas.json").write_text(text, encoding="utf-8")
                rc, out, err = run(*argv, "--check")
                self.assertEqual((rc, out), (1, ""))
                self.assertIn(needle, err)

    def test_schema_integrity(self):
        doc = {"ws_commands": [{"name": "ping"}], "pushes": [{"name": "p", "reach": "both"}]}
        ping = {"params": {"type": "object"}}

        def check(text):
            return ac.check_schemas(doc, text if isinstance(text, str) else json.dumps(text), commands={"ping"}, pushes={"p"})
        good = {"commands": {"ping": ping}, "pushes": {"p": {"data": {}}}}
        self.assertEqual(check(good), [])
        self.assertEqual(check({**good, "commands": {"ping": {**ping, "data": {}, "$comment": "x"}}}), [])
        errs = check("{")
        self.assertEqual(len(errs), 1)
        self.assertTrue(errs[0].startswith("api/schemas.json is not valid JSON"), errs)
        errs = check({"commands": {"ping": ping, "gone": {}}, "pushes": good["pushes"]})
        self.assertEqual(len(errs), 1)
        self.assertIn("gone", errs[0])
        errs = check({"commands": good["commands"], "pushes": {}})
        self.assertEqual(len(errs), 1)
        self.assertIn('"p"', errs[0])
        errs = check({"commands": {"ping": {"args": {}}}, "pushes": good["pushes"]})
        self.assertEqual(len(errs), 1)
        self.assertIn("args", errs[0])
        errs = check({"commands": good["commands"], "pushes": {"p": {"params": {}, "data": {}}}})    # a push takes no params
        self.assertEqual(len(errs), 1)
        self.assertIn("params", errs[0])
        for bad in ({"pushes": good["pushes"]}, {"commands": [], "pushes": good["pushes"]}, {"commands": good["commands"]},
                    {"commands": good["commands"], "pushes": "x"}, [], 7):
            with self.subTest(bad):
                self.assertTrue(check(bad))
        self.assertEqual(check({**good, "commands": {"ping": ping, "x": ping}}), [f'api/schemas.json: "commands" names "x", '
                                                                                  "which is not a WS command in api/api.json"])
        # the scope the real file has to cover is read at call time, so a test can patch it
        with mock.patch.object(ac, "SCOPE_COMMANDS", frozenset({"ping"})), mock.patch.object(ac, "SCOPE_PUSHES", frozenset({"p"})):
            self.assertEqual(ac.check_schemas(doc, json.dumps(good)), [])
            self.assertTrue(ac.check_schemas(doc, json.dumps({"commands": good["commands"], "pushes": {}})))

    def test_the_real_scope_is_the_rulings(self):
        self.assertEqual((len(ac.SCOPE_COMMANDS), len(ac.SCOPE_PUSHES)), (27, 4))


def api(version="1.0", rest=(("GET", "/a", "public"), ("GET", "/b", "token")), cmds=("x",), pushes=(("p", "both"),)):
    return {"api_version": version, "rest": [{"method": m, "path": p, "auth": a} for m, p, a in rest],
            "ws_commands": [{"name": n} for n in cmds], "pushes": [{"name": n, "reach": r} for n, r in pushes]}


class Compat(Base):
    def test_compat_rules(self):
        base = api()
        cases = [
            ("no change", api(), []),
            ("GET /b gone at 1.1", api("1.1", rest=(("GET", "/a", "public"),)), ["removed without a major bump: REST GET /b"]),
            ("GET /b gone at 2.0", api("2.0", rest=(("GET", "/a", "public"),)), []),
            ("GET /a replaced by POST /a at 1.1", api("1.1", rest=(("POST", "/a", "public"), ("GET", "/b", "token"))),
             ["removed without a major bump: REST GET /a"]),
            ("GET /a token at 1.1", api("1.1", rest=(("GET", "/a", "token"), ("GET", "/b", "token"))),
             ["public to token without a major bump: REST GET /a"]),
            ("GET /a token at 2.0", api("2.0", rest=(("GET", "/a", "token"), ("GET", "/b", "token"))), []),
            ("x gone at 1.1", api("1.1", cmds=()), ["removed without a major bump: WS command x"]),
            ("x gone at 2.0", api("2.0", cmds=()), []),
            ("p gone at 1.1", api("1.1", pushes=()), ["removed without a major bump: push p"]),
            ("p local at 1.1", api("1.1", pushes=(("p", "local"),)),
             ["reach narrowed without a major bump: push p (both -> local)"]),
            ("p cloud at 1.1", api("1.1", pushes=(("p", "cloud"),)),
             ["reach narrowed without a major bump: push p (both -> cloud)"]),
            ("p local at 2.0", api("2.0", pushes=(("p", "local"),)), []),
            ("POST /c added at 1.0", api(rest=(("GET", "/a", "public"), ("GET", "/b", "token"), ("POST", "/c", "token"))),
             ["added without a version bump: REST POST /c"]),
            ("POST /c added at 1.1", api("1.1", rest=(("GET", "/a", "public"), ("GET", "/b", "token"), ("POST", "/c", "token"))), []),
            ("y added at 1.0", api(cmds=("x", "y")), ["added without a version bump: WS command y"]),
            ("q added at 1.0", api(pushes=(("p", "both"), ("q", "local"))), ["added without a version bump: push q"]),
            ("q added at 1.1", api("1.1", pushes=(("p", "both"), ("q", "local"))), []),
            ("GET /b public at 1.0", api(rest=(("GET", "/a", "public"), ("GET", "/b", "public"))), []),
            ("p widened", api(pushes=(("p", "both"),)), []),
            ("an if added", {**api(), "rest": [{"method": "GET", "path": "/a", "auth": "public", "if": "CONFIG_X"},
                                              {"method": "GET", "path": "/b", "auth": "token"}]}, []),
            ("a lower major than the baseline's", api("0.9", cmds=()), ["removed without a major bump: WS command x"]),
            ("everything at once, in a stable order", api(rest=(("GET", "/a", "token"),), cmds=(), pushes=()),
             ["public to token without a major bump: REST GET /a", "removed without a major bump: REST GET /b",
              "removed without a major bump: WS command x", "removed without a major bump: push p"]),
        ]
        for name, cur, want in cases:
            with self.subTest(name):
                got = ac.compat_errors(base, cur)
                self.assertEqual(got, want)
        with self.subTest("a push narrowed from cloud to local"):
            self.assertEqual(ac.compat_errors(api(pushes=(("p", "cloud"),)), api("1.1", pushes=(("p", "local"),))),
                             ["reach narrowed without a major bump: push p (cloud -> local)"])
        with self.subTest("minor numbers compare as integers"):
            self.assertEqual(ac.compat_errors(api("1.9"), api("1.10", cmds=("x", "y"))), [])
            self.assertEqual(ac.compat_errors(api("1.10"), api("1.9", cmds=("x", "y"))), ["added without a version bump: WS command y"])

    def test_a_malformed_document_is_an_error_not_a_pass(self):
        for bad in ({}, {"api_version": "x", "rest": [], "ws_commands": [], "pushes": []}, {**api(), "rest": [1]}):
            with self.subTest(bad), self.assertRaises(ac.ContractError):
                ac.compat_errors(bad, api())


class Baseline(Base):
    def test_baseline_from_git(self):
        root, comps = self.tree()
        argv = ["--root", str(root), "--components", str(comps)]
        git(root, "init", "-q")
        git(root, "add", ".")
        git(root, "commit", "-q", "-m", "one")
        self.assertEqual(ac.baseline(root), (None, None))
        rc, out, err = run(*argv, "--compat")
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("api contract: no release tag; compatibility not checked", out)

        git(root, "tag", "v2026121601")                                             # a release from before api.json
        self.assertEqual(ac.baseline(root), ("v2026121601", None))
        rc, out, err = run(*argv, "--compat")
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("api contract: v2026121601 has no api/api.json; compatibility not checked", out)

        # the next release has an api.json: this tree's own, with one more route
        cur = ac.scan(root, comps)
        old = {**cur, "rest": cur["rest"] + [{"method": "GET", "path": "/old", "auth": "token"}]}
        (root / "api").mkdir()
        (root / "api" / "api.json").write_text(ac.render(old), encoding="utf-8")
        git(root, "add", "api/api.json")
        git(root, "commit", "-q", "-m", "two")
        git(root, "tag", "v2026121701")
        (root / "main" / "note.txt").write_text("x", encoding="utf-8")
        git(root, "add", "main/note.txt")
        git(root, "commit", "-q", "-m", "three")
        git(root, "tag", "v2026121801-rc1")                                         # newer, but a pre-release
        tag, doc = ac.baseline(root)
        self.assertEqual((tag, doc), ("v2026121701", old))
        rc, out, err = run(*argv, "--compat")
        self.assertEqual(rc, 1)
        self.assertIn("removed without a major bump: REST GET /old", err)
        self.assertIn("api contract: not compatible with v2026121701 (API 1.0 -> 1.0); see docs/API_CONTRACT.md", err)
        self.assertEqual(out, "")

        (root / "main" / "api_version.h").write_text("#define ZHAC_API_VERSION_MAJOR 2\n#define ZHAC_API_VERSION_MINOR 0\n",
                                                     encoding="utf-8")
        rc, out, err = run(*argv, "--compat")
        self.assertEqual((rc, err), (0, ""))
        self.assertEqual(out, "api contract: compatible with v2026121701 (API 1.0 -> 2.0)\n")

    def test_check_comes_first_and_stops_compat(self):
        root, comps = self.tree()
        git(root, "init", "-q")
        git(root, "add", ".")
        git(root, "commit", "-q", "-m", "one")
        git(root, "tag", "v2026121601")
        rc, out, err = run("--root", str(root), "--components", str(comps), "--check", "--compat")   # no api.json
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("out of date", err)
        self.assertNotIn("api contract", err)

    def test_a_baseline_that_is_not_json_is_an_error(self):
        root, comps = self.tree()
        git(root, "init", "-q")
        (root / "api").mkdir()
        (root / "api" / "api.json").write_text("{", encoding="utf-8")
        git(root, "add", ".")
        git(root, "commit", "-q", "-m", "one")
        git(root, "tag", "v2026121601")
        with self.assertRaises(ac.ContractError):
            ac.baseline(root)
        rc, out, err = run("--root", str(root), "--components", str(comps), "--compat")
        self.assertEqual(rc, 1)
        self.assertIn("v2026121601", err)

    def test_a_shallow_clone_is_an_error_not_a_pass(self):
        root, comps = self.tree()
        git(root, "init", "-q")
        git(root, "add", ".")
        git(root, "commit", "-q", "-m", "one")
        git(root, "tag", "v2026121601")
        (root / "main" / "note.txt").write_text("x", encoding="utf-8")
        git(root, "add", "main/note.txt")
        git(root, "commit", "-q", "-m", "two")
        clone = root.parent / "shallow"
        subprocess.run(["git", "clone", "-q", "--depth", "1", f"file://{root}", str(clone)], check=True, capture_output=True)
        with self.assertRaises(ac.ContractError) as cm:
            ac.baseline(clone)
        self.assertIn("shallow clone: fetch tags (fetch-depth 0) to check compatibility", str(cm.exception))
        rc, out, err = run("--root", str(clone), "--components", str(comps), "--compat")
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("shallow clone: fetch tags (fetch-depth 0) to check compatibility", err)
        self.assertEqual(ac.baseline(root)[0], "v2026121601")                      # the full repository it came from is fine

    def test_no_git_repo_means_no_tag(self):
        root, comps = self.tree()
        self.assertEqual(ac.baseline(root), (None, None))


if __name__ == "__main__":
    unittest.main(verbosity=2)
