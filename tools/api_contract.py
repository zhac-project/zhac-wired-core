#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The hub's API contract (R5, ruling D2): read the firmware sources as they are and write api/api.json.

    python3 tools/api_contract.py --write       regenerate api/api.json (prints one summary line)
    python3 tools/api_contract.py --check       CI: api/api.json is current and api/schemas.json covers its scope
    python3 tools/api_contract.py --compat      CI: nothing the newest release tag offered is gone without a major bump
                                                (with --check: freshness first, and compatibility only when it passes;
                                                a shallow clone is an error: it has no tags)

The file lists the REST routes (method, path, auth), the WS commands and the pushes (name, reach), each with the
build condition it depends on. Python standard library only. The scanner FAILS CLOSED: every registration call,
emitter call and use of `cmd` in the dispatch chain that it meets is either attributed or a ContractError that names
file:line. It reads .c and .cpp files outside test/ directories only. When a new registration style makes it fail,
teach it that style here (and in test/host/api_contract/), never loosen a rule.

How a route's uri and method are read: an `httpd_uri_t` variable keeps the last value assigned in the text before the
registration call (carried over), and lives to the end of the block it is declared in. Two accepted limits: the text
order is flow-insensitive, so a runtime `if (cfg) { u.method = HTTP_PUT; }` counts as always executed; and a variable
or parameter that comes from another function is not in scope here (the call is an error). A preprocessor #if is not
flow-insensitive: if the last assignment of the uri or the method sits under an #if that the call is not under, which
value the call gets depends on the build, and that is an error.
"""
from __future__ import annotations

import argparse
import bisect
import difflib
import json
import re
import subprocess
import sys
from pathlib import Path

# ---- What the scanner knows: extend these when the firmware gains a new way to register or emit ----------------------
# Functions that register an httpd URI handler, and the auth the route gets: auth_register_uri wraps the handler in the
# sign-in gate (token); a raw httpd_register_uri_handler is open (public; /ws signs in with its first frame).
REGISTER = {"auth_register_uri": "token", "httpd_register_uri_handler": "public"}
WRAPPERS = {"auth_register_uri"}             # its body registers on the caller's behalf: not a route
# Functions whose first argument is a push's name, and who hears it: the browsers on the hub (local), the hub's remote
# link (cloud), or both. ws_server_broadcast sends a ready frame to the browsers: it names no push.
EMITTERS = {"push_event": "both", "ws_push": "both", "ws_push_device": "both", "remote_client_publish_event": "cloud",
            "on_netmap_event": "local", "ws_server_broadcast": "local"}
# An emitter that exists in one file only (a local wrapper that forwards to a shared one), keyed by the file's name.
FILE_EMITTERS = {"main/ota_update.cpp": {"event": "both"},                          # forwards to ws_push
                 "components/esp_zigbee_backend/esp_zb_netmap.cpp": {"emit": "local"}}  # to on_netmap_event
# Raw ws_server_broadcast calls allowed outside an emitter, per file: the legacy {"type":"log"} frame is not an event.
RAW_FRAMES = {"main/log_ring.cpp": 1}
DISPATCH = ("main/ws_bridge.cpp", "dispatch_envelope")   # the WS command chain: file, function
ROW_URI, ROW_METHOD = {"uri"}, {"m", "method"}           # the fields of a route table's row struct that hold them
COMPONENTS_NAME = "zhac-components/components/"           # how a file under --components is named
LIMIT_HEADER = "ws_server/include/ws_server.h"            # under --components: WS_SERVER_MAX_URI_HANDLERS = <n>
VERSION_HEADER = "main/api_version.h"                     # under --root

# What api/schemas.json must cover (D5): the commands and pushes zhac-ha uses, and the commands the remote link sends that this
# hub implements. Commands some clients send that it does not (sync.manifest, *.get_many, deploy.apply, deploy.etag) are not here.
SCOPE_COMMANDS = frozenset({"auth", "ping", "status", "net.status", "device.list", "device.get", "device.attr.set",
                            "zigbee.permit_join", "group.list", "rule.list", "rule.create", "rule.update", "rule.enable",
                            "rule.delete", "rule.run", "rule.check", "rules.status", "script.list", "script.read",
                            "script.part", "script.write", "script.check", "script.delete", "script.run", "script.reload",
                            "system.restart", "hub.identify"})
SCOPE_PUSHES = frozenset({"attr.changed", "attr.bulk", "device.added", "device.removed", "device.renamed"})
SCHEMA_KEYS = {"commands": ("params", "data", "$comment"), "pushes": ("data", "$comment")}   # a push takes no params

HTTP = r"HTTP_(GET|POST|PUT|DELETE|PATCH)"
LIT = re.compile(r'"([^"\\]*)"')
IDENT = re.compile(r"[A-Za-z_]\w*")
DIRECTIVE = re.compile(r"\s*#\s*(ifdef|ifndef|if|elifdef|elifndef|elif|else|endif|el\w*)\b(.*)")   # el\w*: an unknown one
# the text before NAME( on its line: "static void ", "esp_err_t ", "Foo& " -- a definition or declaration, not a call.
# A single "&" only: "ok && NAME(" and a label "case X: NAME(" are calls; so is a word that is an operator or a statement
# keyword ("x and NAME(", "not NAME(", "throw NAME(").
DEF_BEFORE = re.compile(r"(?:^|[\s(,])(?!(?:return|else|case|do|and|or|not|xor|bitand|bitor|compl|throw|new|delete|sizeof|"
                        r"co_return|co_await|co_yield)\b)[A-Za-z_](?:\w|::|[<>])*(?:[\s*]+|[\s*]*&[\s*]*)$")
DEFAULT_ARG = re.compile(r"(?<![=!<>])=(?!=)")      # "const char* tag = "x"": a default value, in a declaration
FIX_HINT = 'see docs/API_CONTRACT.md, section 6 ("When the generator fails")'     # the last line of a scan error
KINDS = {"if", "ifdef", "ifndef", "elif", "elifdef", "elifndef", "else", "endif"}
BRACKET = re.compile(r"[()\[\]{},]")
PAIR = {"(": ")", "[": "]", "{": "}"}
RAW_PREFIX = re.compile(r"(?<!\w)(?:u8|u|U|L)?R$")
OPENER = re.compile(r'//|/\*|"|\'')
STRING = re.compile(r'"(?:[^"\\\n]|\\[\s\S])*"')
CHAR = re.compile(r"'(?:[^'\\\n]|\\[\s\S])*'")
STRCMP = re.compile(r"(?<!\w)strcmp\s*(\()\s*(cmd)\b")               # strcmp(cmd, ...): its "(" and the cmd
CMD = re.compile(r"(?<![\w.])cmd\b")                                  # the variable dispatch_envelope reads the command into


class ContractError(Exception):
    """The sources hold something the scanner cannot attribute: one line per problem, sorted, "<file>:<line>: <what>"
    (or "<file>: <what>" for a whole-file problem)."""


class _Bad(Exception):
    """Inside one file: (line, what). The caller adds the file's name."""

    def __init__(self, line: int, what: str):
        super().__init__(what)
        self.line, self.what = line, what


# ---- Text -----------------------------------------------------------------------------------------------------------
def _blank(seg: str) -> str:
    return re.sub(r"[^\n]", " ", seg)


def strip(text: str) -> tuple[str, str]:
    """(code, bare), both as long as text and with its line breaks. Comments become spaces in both; the contents of
    string and char literals become spaces in bare only (the quotes stay). A raw string literal is an error."""
    code: list[str] = []
    bare: list[str] = []
    i = 0
    while True:
        m = OPENER.search(text, i)
        if not m:
            code.append(text[i:])
            bare.append(text[i:])
            break
        code.append(text[i:m.start()])
        bare.append(text[i:m.start()])
        s, kind = m.start(), m.group()
        line = text.count("\n", 0, s) + 1
        if kind == "//":
            j = m.end()
            while True:                                   # a backslash before the line break continues the comment
                k = text.find("\n", j)
                if k < 0:
                    k = len(text)
                elif text[k - 1] == "\\":
                    j = k + 1
                    continue
                break
            end = k
            code.append(_blank(text[s:end]))
            bare.append(_blank(text[s:end]))
        elif kind == "/*":
            k = text.find("*/", m.end())
            if k < 0:
                raise _Bad(line, "a /* comment is never closed")
            end = k + 2
            code.append(_blank(text[s:end]))
            bare.append(_blank(text[s:end]))
        else:
            if kind == '"' and RAW_PREFIX.search(text[max(0, s - 3):s]):
                raise _Bad(line, "a raw string literal (R\"...\"): the scanner does not read those")
            if kind == "'":
                k = s
                while k > 0 and (text[k - 1].isalnum() or text[k - 1] in "_'"):
                    k -= 1
                if text[k:s][:1].isdigit():               # a digit separator (1'000), not a char literal
                    code.append("'")
                    bare.append("'")
                    i = m.end()
                    continue
            lit = (STRING if kind == '"' else CHAR).match(text, s)
            if not lit:
                raise _Bad(line, "a string or char literal is not closed on its line")
            end = lit.end()
            code.append(lit.group())
            bare.append(kind + _blank(lit.group()[1:-1]) + kind)
        i = end
    return "".join(code), "".join(bare)


def neg(c: str) -> str:
    """The condition of the opposite branch."""
    if re.fullmatch(r"!\w+", c):
        return c[1:]
    if re.fullmatch(r"\w+", c):
        return "!" + c
    return "!(" + c + ")"


def _top_or(c: str) -> bool:
    """c has a || outside every parenthesis: it binds weaker than && and needs its own parentheses in a conjunction."""
    depth = 0
    for m in re.finditer(r"[()]|\|\|", c):
        depth += {"(": 1, ")": -1}.get(m.group(), 0)
        if m.group() == "||" and depth == 0:
            return True
    return False


def join(parts) -> str | None:
    """The conjuncts of a line as the text api.json shows: "A && B"; "(A || B) && C" when a part has a top-level ||."""
    parts = list(parts)
    if len(parts) > 1:
        parts = [f"({p})" if _top_or(p) else p for p in parts]
    return " && ".join(parts) or None


def conditions(code: str) -> list[tuple[str, ...]]:
    """parts[line] (1-based) = the preprocessor conditions the line sits under, outer to inner: its conjuncts."""
    stack: list[tuple[list[str], str | None]] = []   # per open #if: (conditions of its earlier branches, this branch's)
    out: list[tuple[str, ...]] = [()]
    for no, text in enumerate(code.split("\n"), 1):
        m = DIRECTIVE.fullmatch(text)
        if not m:
            parts = [x for earlier, cur in stack for x in [neg(e) for e in earlier] + ([cur] if cur is not None else [])]
            out.append(tuple(parts))
            continue
        out.append(())
        kind, arg = m.group(1), " ".join(m.group(2).split())
        if kind not in KINDS:
            raise _Bad(no, f"#{kind}: a preprocessor directive the scanner does not know")
        if kind not in ("else", "endif") and (not arg or arg.endswith("\\")):
            raise _Bad(no, f"#{kind} with no condition, or one continued on the next line")
        branch = neg(arg) if kind.endswith("ndef") else arg    # #ifdef X is X, #ifndef X is !X (the same text as #if X)
        if kind in ("if", "ifdef", "ifndef"):
            stack.append(([], branch))
        elif not stack:
            raise _Bad(no, f"#{kind} without an #if")
        elif kind == "endif":
            stack.pop()
        else:                                           # elif* / else: the branch just left joins the earlier ones
            earlier, cur = stack[-1]
            if cur is None:
                raise _Bad(no, f"#{kind} after #else")
            stack[-1] = (earlier + [cur], None if kind == "else" else branch)
    if stack:
        raise _Bad(len(out) - 1, "an #if is never closed")
    return out


class Src:
    """One source file: code and bare (see strip), and the condition of each line."""

    def __init__(self, name: str, text: str):
        self.name = name
        self.code, self.bare = strip(text)
        self.parts = conditions(self.code)
        self.cond = [join(p) for p in self.parts]   # cond[line]: the text api.json shows, or None
        self.nl = [m.start() for m in re.finditer("\n", self.code)]

    def line(self, off: int) -> int:
        return bisect.bisect_left(self.nl, off) + 1

    def walk(self, i: int) -> tuple[int, list[int]]:
        """bare[i] opens a bracket: (the index of its closing bracket, the indices of its commas at depth 1)."""
        stack: list[str] = []
        commas: list[int] = []
        for m in BRACKET.finditer(self.bare, i):
            c = m.group()
            if c in PAIR:
                stack.append(PAIR[c])
            elif c == ",":
                if len(stack) == 1:
                    commas.append(m.start())
            elif not stack or stack.pop() != c:
                raise _Bad(self.line(m.start()), "brackets do not match here (a branch of an #if that changes them?)")
            elif not stack:
                return m.start(), commas
        raise _Bad(self.line(i), "a bracket is never closed")

    def args(self, i: int) -> tuple[list[str], int]:
        """The arguments of the call whose "(" is at bare[i], as stripped code text; and the index of its ")"."""
        close, commas = self.walk(i)
        edges = [i] + commas + [close]
        return [self.code[a + 1:b].strip() for a, b in zip(edges, edges[1:])], close

    def stmt_end(self, i: int) -> int:
        """The ";" that ends the statement running through bare[i:] (brackets balanced), or the end of the text."""
        depth = 0
        for m in re.finditer(r"[;()\[\]{}]", self.bare[i:]):
            c = m.group()
            if c == ";" and depth == 0:
                return i + m.start()
            depth += 1 if c in PAIR else -1
            if depth < 0:
                return i + m.start()
        return len(self.bare)


class Occ:
    """One NAME( in a file: where, and whether it defines (or declares) NAME or calls it."""

    def __init__(self, src: Src, m: re.Match):
        self.name, self.off, self.open = m.group(1), m.start(1), m.end() - 1
        before = src.bare[src.bare.rfind("\n", 0, self.off) + 1:self.off]
        self.is_def = bool(DEF_BEFORE.search(before))
        self.args, close = src.args(self.open)
        self.body: tuple[int, int] | None = None
        if self.is_def:
            tail = re.compile(r"\s*(?:(?:const|noexcept|override|final)\b\s*)*").match(src.bare, close + 1)
            if tail and src.bare.startswith("{", tail.end()):
                self.body = (tail.end(), src.walk(tail.end())[0])
            elif any(a.startswith("&") or ('"' in a and not DEFAULT_ARG.search(a)) for a in self.args):
                self.is_def = False             # "ok = ok & NAME(hd, &u)": no parameter starts with & or is a literal

    def inside(self, bodies: list[tuple[int, int]]) -> bool:
        return any(a < self.off < b for a, b in bodies)


# ---- One file -------------------------------------------------------------------------------------------------------
def _cond_and(*conds: tuple[str, ...]) -> str | None:
    """The conditions (conjuncts, see Src.parts) of two places, as one condition."""
    seen: list[str] = []
    for c in conds:
        seen += [x for x in c if x not in seen]
    return join(seen)


def _value(kind: str, text: str, loop) -> tuple | None:
    """A uri or method value: ("lit", s), ("row", table, end of the loop) or None (unknown)."""
    if kind == "uri":
        m = LIT.fullmatch(text)
    else:
        m = re.fullmatch(HTTP, text)
    if m:
        return ("lit", m.group(1))
    m = re.fullmatch(r"(\w+)\.(\w+)", text)
    if m and loop and m.group(1) == loop[0] and m.group(2) in (ROW_URI if kind == "uri" else ROW_METHOD):
        return ("row", loop[1], loop[2])
    return None


def _table(src: Src, name: str, call: Occ, bad: list) -> list[tuple[str, str, int]] | None:
    """The rows (method, path, line) of `name[] = { {"/path", HTTP_X, handler}, ... }`; every { must be such a row."""
    m = re.search(r"(?<!\w)" + re.escape(name) + r"\s*\[\s*\]\s*=\s*\{", src.bare)
    if not m:
        bad.append((src.line(call.off), f"{call.name}: the route table {name} is not in this file"))
        return None
    end = src.walk(m.end() - 1)[0]
    rows, i = [], m.end()
    while i < end:
        c = src.bare[i]
        if c.isspace() or c == ",":
            i += 1
        elif c == "#":                                  # #if lines between rows: each row has its own line's condition
            nl = src.bare.find("\n", i)
            i = nl if nl >= 0 else end
        elif c == "{":
            j = src.walk(i)[0]
            row = re.fullmatch(r'\{\s*"([^"\\]*)"\s*,\s*' + HTTP + r'\s*,\s*[\w:&]+\s*\}', src.code[i:j + 1])
            if not row:
                bad.append((src.line(i), f"a row of {name} is not {{\"<path>\", HTTP_<METHOD>, <handler>}}"))
                return None
            rows.append((row.group(2), row.group(1), src.line(i)))
            i = j + 1
        else:
            bad.append((src.line(i), f"{name} holds something other than rows"))
            return None
    return rows


def scan_rest(src: Src, calls: list[Occ], wrappers: list[tuple[int, int]], bad: list) -> list[dict]:
    events: list[tuple[int, str, object]] = []
    for m in re.finditer(r"(?<!\w)httpd_uri_t\s+(\w+)\s*(?=[{=;])", src.bare):
        events.append((m.start(), "decl", m))
    for m in re.finditer(r"(?<![\w.])(\w+)\.(uri|method)\s*=(?!=)", src.bare):
        events.append((m.start(), "set", m))
    for m in re.finditer(r"(?<!\w)for\s*\(([^;()]*?)(\w+)\s*:\s*(\w+)\s*\)", src.bare):
        events.append((m.start(), "for", m))
    for c in calls:
        if c.name in REGISTER and not c.is_def and not c.inside(wrappers):
            events.append((c.off, "call", c))
    events.sort(key=lambda e: e[0])
    declared: dict[str, list[dict]] = {}          # name -> its declarations, the innermost last
    loop = None
    routes: list[dict] = []

    def live(name: str, at: int) -> dict | None:
        """The declaration of `name` whose block still holds offset `at` (file-scope ones live to the end)."""
        return next((d for d in reversed(declared.get(name, [])) if d["end"] > at), None)

    for off, kind, x in events:
        if kind == "for":
            after = re.compile(r"\s*").match(src.bare, x.end()).end()
            end = src.walk(after)[0] if src.bare.startswith("{", after) else src.stmt_end(after)
            loop = (x.group(2), x.group(3), end)
        elif kind == "decl":
            line = src.line(off)
            unknown = (None, src.parts[line], line)
            v = {"uri": unknown, "method": unknown, "end": _block_end(src, x.end())}
            declared.setdefault(x.group(1), []).append(v)
            init = re.compile(r"\s*=\s*\{").match(src.bare, x.end())
            if init:                                    # {.uri = "/ws", .method = HTTP_GET, ...}
                for text in src.args(init.end() - 1)[0]:
                    d = re.fullmatch(r"\.(uri|method)\s*=\s*([\s\S]+)", text)
                    if d:
                        v[d.group(1)] = (_value(d.group(1), d.group(2).strip(), None), src.parts[line], line)
        elif kind == "set":
            v = live(x.group(1), off)
            if v:
                line = src.line(off)
                text = src.code[x.end():src.stmt_end(x.end())].strip()
                v[x.group(2)] = (_value(x.group(2), text, loop), src.parts[line], line)
        else:
            arg = re.fullmatch(r"&\s*(\w+)", x.args[1]) if len(x.args) == 2 else None
            routes += _register(src, x, arg and arg.group(1), arg and live(arg.group(1), off), bad)
    return routes


def _block_end(src: Src, i: int) -> int:
    """Where the block holding bare[i] ends: its closing "}", or the end of the text for a file-scope declaration."""
    depth = 0
    for m in re.finditer(r"[{}]", src.bare[i:]):
        depth += 1 if m.group() == "{" else -1
        if depth < 0:
            return i + m.start()
    return len(src.bare)


def _register(src: Src, call: Occ, name: str | None, v: dict | None, bad: list) -> list[dict]:
    """The routes of one registration call of &name, whose declaration is v (None: no such variable in scope)."""
    line = src.line(call.off)
    if not name:
        bad.append((line, f"{call.name}: the second argument is not &<an httpd_uri_t variable>"))
        return []
    if not v:
        bad.append((line, f"{call.name}: {name} is not an httpd_uri_t declared in the block of this call"))
        return []
    auth, cond = REGISTER[call.name], src.cond[line]
    for field in ("uri", "method"):
        value, parts, at = v[field]
        if value is None:
            bad.append((line, f"{call.name}: the {field} of {name} is not a literal, an HTTP_ constant or a table row"))
            return []
        if src.parts[line][:len(parts)] != parts:       # the last assignment sits under an #if this call is not under
            bad.append((line, f"{call.name}: the {field} of {name} is set under `{' && '.join(parts)}` at line {at}, which "
                              "does not hold for every path to this call"))
            return []
    got = {field: v[field][0] for field in ("uri", "method")}
    if got["uri"][0] == "lit" and got["method"][0] == "lit":
        return [dict(method=got["method"][1], path=got["uri"][1], auth=auth, cond=cond, file=src.name, line=line)]
    if got["uri"][0] == "row" and got["method"][0] == "row" and got["uri"][1:] == got["method"][1:] and call.off < got["uri"][2]:
        rows = _table(src, got["uri"][1], call, bad)
        return [dict(method=m, path=p, auth=auth, cond=_cond_and(src.parts[line], src.parts[ln]), file=src.name, line=line)
                for m, p, ln in rows or []]
    bad.append((line, f"{call.name}: the uri and method of {name} are not both literals or both from one table loop"))
    return []


def scan_pushes(src: Src, calls: list[Occ], bodies: list[tuple[int, int]], bad: list) -> list[dict]:
    reach = {**EMITTERS, **FILE_EMITTERS.get(src.name, {})}
    pushes: list[dict] = []
    raw: list[Occ] = []
    for c in calls:
        if c.name not in reach or c.is_def:
            continue
        line = src.line(c.off)
        first = c.args[0]
        if c.name == "ws_server_broadcast":             # a ready frame: it names no push
            if not c.inside(bodies):
                raw.append(c)
            continue
        names = [first[1:-1]] if LIT.fullmatch(first) else None
        t = re.fullmatch(r'[^"?]+\?\s*"([^"\\]*)"\s*:\s*"([^"\\]*)"', first)
        if t:
            names = [t.group(1), t.group(2)]
        if names is None:
            if not c.inside(bodies):
                bad.append((line, f"{c.name}: the name of the push is not a string literal (nor a ternary of two)"))
            continue
        pushes += [dict(name=n, reach=reach[c.name], cond=src.cond[line], file=src.name, line=line) for n in names]
    for c in raw[RAW_FRAMES.get(src.name, 0):][:1]:
        bad.append((src.line(c.off), "ws_server_broadcast outside an emitter: a raw frame the contract does not name "
                                     f"(RAW_FRAMES allows {RAW_FRAMES.get(src.name, 0)} in this file)"))
    return pushes


def scan_commands(src: Src, bodies: list[tuple[int, int]], bad: list) -> list[dict]:
    cmds: list[dict] = []
    guards: list[tuple[int, str, tuple[int, int]]] = []
    for body in bodies:
        attributed: set[int] = set()                     # where a `cmd` is the first argument of a strcmp that is read below
        for m in STRCMP.finditer(src.bare, body[0], body[1]):
            args, _ = src.args(m.start(1))
            if len(args) != 2 or args[0] != "cmd":
                continue
            attributed.add(m.start(2))
            line = src.line(m.start())
            if LIT.fullmatch(args[1]):
                cmds.append(dict(name=args[1][1:-1], cond=src.cond[line], file=src.name, line=line))
            elif IDENT.fullmatch(args[1]):
                guards.append((line, args[1], body))
            else:
                bad.append((line, "strcmp(cmd, ...) with something other than a string literal or a guard variable"))
        for m in CMD.finditer(src.bare, body[0], body[1]):   # any other use could be a comparison the scan does not see
            before, after = src.bare[max(0, m.start() - 8):m.start()].rstrip(), src.bare[m.end():m.end() + 8].lstrip()
            if m.start() not in attributed and not before.endswith("!") and not re.match(r"=(?!=)", after):
                bad.append((src.line(m.start()), "`cmd` is used here other than as strcmp(cmd, ...), as `!cmd` or in its own "
                                                 "declaration: an alias, strncmp or a helper hides a command from the scan"))
    names = {c["name"] for c in cmds}
    for line, var, body in guards:
        text = src.bare[body[0]:body[1]]
        loop = re.search(r"for\s*\(\s*const\s+char\s*\*\s*" + var + r"\s*:\s*(\w+)\s*\)", text)
        arr = loop and re.search(r"(?<!\w)" + loop.group(1) + r"\s*\[\s*\]\s*=\s*\{", text)
        if not arr:
            bad.append((line, f"strcmp(cmd, {var}): {var} is not the loop variable of a `for (const char* {var} : <array>)` over an array"))
            continue
        items = src.args(body[0] + arr.end() - 1)[0]
        for item in [i for i in items if i]:
            if not LIT.fullmatch(item):
                bad.append((line, f"the guard {loop.group(1)} holds something other than string literals"))
            elif item[1:-1] not in names:
                bad.append((line, f"the guard {loop.group(1)} names {item}, which {DISPATCH[1]} does not dispatch"))
    return cmds


def scan_file(src: Src, bad: list) -> tuple[list[dict], list[dict], list[dict]]:
    watched = set(REGISTER) | set(EMITTERS) | set(FILE_EMITTERS.get(src.name, {}))
    if src.name == DISPATCH[0]:
        watched.add(DISPATCH[1])
    pattern = re.compile(r"(?<!\w)(" + "|".join(sorted(watched)) + r")\s*\(")
    occs = [Occ(src, m) for m in pattern.finditer(src.bare)]

    def defs(names):
        return [o.body for o in occs if o.is_def and o.body and o.name in names]

    emitters = set(EMITTERS) | set(FILE_EMITTERS.get(src.name, {}))
    rest = scan_rest(src, occs, defs(WRAPPERS), bad)
    pushes = scan_pushes(src, occs, defs(emitters), bad)
    cmds: list[dict] = []
    if src.name == DISPATCH[0]:
        bodies = defs({DISPATCH[1]})
        if not bodies:
            bad.append((0, f"no definition of {DISPATCH[1]}"))
        else:
            cmds = scan_commands(src, bodies, bad)
            if not cmds:
                bad.append((0, f"no strcmp(cmd, \"...\") command in {DISPATCH[1]}"))
    return rest, cmds, pushes


# ---- The tree -------------------------------------------------------------------------------------------------------
def _sources(root: Path, components: Path) -> list[tuple[str, Path]]:
    out = []
    for base, prefix, names in ((root, "", ("main", "components")), (components, COMPONENTS_NAME, (".",))):
        for sub in names:
            for p in (base / sub).rglob("*") if (base / sub).is_dir() else []:
                rel = p.relative_to(base)
                if p.suffix in (".c", ".cpp") and p.is_file() and "test" not in rel.parent.parts:
                    out.append((prefix + rel.as_posix(), p))
    return sorted(out)


def _merge_cond(conds: list[str | None]) -> str | None:
    if None in conds:
        return None
    seen = set(conds)
    return None if any(neg(c) in seen for c in seen) else " || ".join(sorted(seen))  # type: ignore[arg-type]


def _version(root: Path, bad: list) -> str:
    try:
        text = strip((root / VERSION_HEADER).read_text(encoding="utf-8", errors="replace"))[0]
    except (OSError, _Bad) as e:
        bad.append((VERSION_HEADER, 0, f"cannot read the API version: {e}"))
        return ""
    got = dict(re.findall(r"^#define ZHAC_API_VERSION_(MAJOR|MINOR) (\d+)[ \t]*$", text, re.M))
    for k in ("MAJOR", "MINOR"):
        if k not in got:
            bad.append((VERSION_HEADER, 0, f"no `#define ZHAC_API_VERSION_{k} <digits>` line"))
    return f"{got.get('MAJOR')}.{got.get('MINOR')}"


def _limit(components: Path, bad: list) -> int:
    name = COMPONENTS_NAME + LIMIT_HEADER
    try:
        text = strip((components / LIMIT_HEADER).read_text(encoding="utf-8", errors="replace"))[0]
    except (OSError, _Bad) as e:
        bad.append((name, 0, f"cannot read the URI-handler limit: {e}"))
        return 0
    m = re.search(r"\bWS_SERVER_MAX_URI_HANDLERS\s*=\s*(\d+)", text)
    if not m:
        bad.append((name, 0, "no `WS_SERVER_MAX_URI_HANDLERS = <n>`"))
    return int(m.group(1)) if m else 0


def _scan(root: Path, components: Path) -> tuple[dict, int]:
    root, components = Path(root), Path(components)
    bad: list[tuple[str, int, str]] = []
    if not components.is_dir():
        raise ContractError(f"{components}: no such directory (the zhac-components checkout: pass --components DIR)")
    rest: list[dict] = []
    cmds: list[dict] = []
    pushes: list[dict] = []
    for name, path in _sources(root, components):
        problems: list[tuple[int, str]] = []
        try:
            found = scan_file(Src(name, path.read_text(encoding="utf-8", errors="replace")), problems)
        except _Bad as e:
            problems.append((e.line, e.what))
            found = ([], [], [])
        bad += [(name, line, what) for line, what in problems]
        for acc, got in zip((rest, cmds, pushes), found):
            acc += got
    version = _version(root, bad)
    limit = _limit(components, bad)

    routes: dict[tuple[str, str], dict] = {}
    for r in rest:
        e = routes.setdefault((r["method"], r["path"]), dict(r, conds=[]))
        if e["auth"] != r["auth"]:
            bad.append((r["file"], r["line"], f"{r['method']} {r['path']} is {r['auth']} here and {e['auth']} at {e['file']}:{e['line']}"))
        e["conds"].append(r["cond"])
    out_rest = []
    for k in sorted(routes, key=lambda k: (k[1], k[0])):
        e = routes[k]
        out_rest.append({"method": k[0], "path": k[1], "auth": e["auth"], **_if(_merge_cond(e["conds"]))})
    if limit and len(out_rest) > limit:
        bad.append((COMPONENTS_NAME + LIMIT_HEADER, 0,
                    f"{len(out_rest)} REST routes need URI handlers, WS_SERVER_MAX_URI_HANDLERS is {limit}: raise it"))

    names: dict[str, list] = {}
    for c in cmds:
        names.setdefault(c["name"], []).append(c["cond"])
    out_cmds = [{"name": n, **_if(_merge_cond(names[n]))} for n in sorted(names)]

    pn: dict[str, tuple[set, list]] = {}
    for p in pushes:
        aud, conds = pn.setdefault(p["name"], (set(), []))
        aud |= _audience(p["reach"])
        conds.append(p["cond"])
    out_pushes = [{"name": n, "reach": "both" if len(pn[n][0]) == 2 else next(iter(pn[n][0])), **_if(_merge_cond(pn[n][1]))}
                  for n in sorted(pn)]

    if bad:
        raise ContractError("\n".join(f"{f}:{ln}: {w}" if ln else f"{f}: {w}" for f, ln, w in sorted(set(bad))))
    return {"api_version": version, "rest": out_rest, "ws_commands": out_cmds, "pushes": out_pushes}, limit


def _audience(reach: str) -> set[str]:
    return {"local", "cloud"} if reach == "both" else {reach}


def _if(cond: str | None) -> dict:
    return {"if": cond} if cond else {}


def scan(root: Path, components: Path) -> dict:
    """{"api_version", "rest", "ws_commands", "pushes"}, each list sorted; ContractError for what it cannot attribute."""
    return _scan(root, components)[0]


def render(doc: dict) -> str:
    """The exact bytes of api/api.json: one entry per line, two-space indent, a final newline."""
    def block(key: str) -> str:
        rows = [f"    {json.dumps(e, ensure_ascii=False)}" for e in doc[key]]
        return f'  "{key}": [\n' + "".join(r + ("," if n < len(rows) - 1 else "") + "\n" for n, r in enumerate(rows)) + "  ]"
    parts = [f'  "api_version": {json.dumps(doc["api_version"])}'] + [block(k) for k in ("rest", "ws_commands", "pushes")]
    return "{\n" + ",\n".join(parts) + "\n}\n"


# ---- api/schemas.json -----------------------------------------------------------------------------------------------
def check_schemas(doc: dict, text: str, commands: frozenset[str] | None = None,
                  pushes: frozenset[str] | None = None) -> list[str]:
    """What is wrong with the text of api/schemas.json, one string each; [] when it is sound. `doc` is api.json's content.
    commands / pushes: the scope to cover (None: SCOPE_COMMANDS / SCOPE_PUSHES, read now, so a test can patch them)."""
    # ponytail: the schemas are checked for coverage, not against real payloads: no validator in the standard library and
    # no new dependency (D5); add one when a client needs it.
    try:
        sch = json.loads(text)
    except ValueError as e:
        return [f"api/schemas.json is not valid JSON: {e}"]
    if not isinstance(sch, dict):
        sch = {}
    errors: list[str] = []
    for section, known, scope, what in (
            ("commands", {c["name"] for c in doc["ws_commands"]}, SCOPE_COMMANDS if commands is None else commands, "WS command"),
            ("pushes", {p["name"] for p in doc["pushes"]}, SCOPE_PUSHES if pushes is None else pushes, "push")):
        entries = sch.get(section)
        if not isinstance(entries, dict):
            errors.append(f'api/schemas.json: "{section}" is missing or not an object')
            continue
        for name in sorted(entries):
            if name not in known:
                errors.append(f'api/schemas.json: "{section}" names "{name}", which is not a {what} in api/api.json')
            if not isinstance(entries[name], dict):
                errors.append(f'api/schemas.json: "{section}"."{name}" is not an object')
                continue
            for key in sorted(set(entries[name]) - set(SCHEMA_KEYS[section])):
                errors.append(f'api/schemas.json: "{section}"."{name}" has "{key}"; the keys are {", ".join(SCHEMA_KEYS[section])}')
        errors += [f'api/schemas.json: no schema for {what} "{name}"' for name in sorted(set(scope) - set(entries))]
    return errors


# ---- Compatibility with the last release (D4) ----------------------------------------------------------------------
def _git(root: Path, *args: str) -> str | None:
    """The stdout of `git -C root args`, or None when git fails (no tag, no such file, not a repository)."""
    try:
        r = subprocess.run(["git", "-C", str(root), *args], capture_output=True, text=True, encoding="utf-8")
    except OSError as e:
        raise ContractError(f"cannot run git: {e}") from e
    return r.stdout if r.returncode == 0 else None


def baseline(root: Path) -> tuple[str | None, dict | None]:
    """(the newest tag without a "-", its api/api.json). (None, None): no tag. (tag, None): that tag has no api.json.
    A shallow clone is an error: it has no tags to find, and "no tag" would pass the check."""
    if (_git(root, "rev-parse", "--is-shallow-repository") or "").strip() == "true":
        raise ContractError("shallow clone: fetch tags (fetch-depth 0) to check compatibility")
    tag = (_git(root, "describe", "--tags", "--abbrev=0", "--exclude", "*-*") or "").strip()
    if not tag:
        return None, None
    text = _git(root, "show", f"{tag}:./api/api.json")      # ./: relative to root, not to the top of a bigger repository
    if text is None:
        return tag, None
    try:
        return tag, json.loads(text)
    except ValueError as e:
        raise ContractError(f"{tag}:api/api.json is not valid JSON: {e}") from e


def _major_minor(doc: dict) -> tuple[int, int]:
    m = re.fullmatch(r"(\d+)\.(\d+)", doc["api_version"])
    return int(m[1]), int(m[2])                              # no match: TypeError, a ContractError in compat_errors


def compat_errors(base: dict, cur: dict) -> list[str]:
    """What `cur` took away from `base` (the last release's api.json) or added without the version moving, one string each."""
    try:
        b, c = _major_minor(base), _major_minor(cur)
        old_rest = {(r["path"], r["method"]): r["auth"] for r in base["rest"]}
        new_rest = {(r["path"], r["method"]): r["auth"] for r in cur["rest"]}
        old_cmds, new_cmds = {x["name"] for x in base["ws_commands"]}, {x["name"] for x in cur["ws_commands"]}
        old_push = {x["name"]: x["reach"] for x in base["pushes"]}
        new_push = {x["name"]: x["reach"] for x in cur["pushes"]}
        errs: list[str] = []
        if c[0] <= b[0]:                                     # the major did not move: nothing may be taken away
            for k in sorted(old_rest):
                item = f"REST {k[1]} {k[0]}"
                if k not in new_rest:
                    errs.append(f"removed without a major bump: {item}")
                elif old_rest[k] == "public" and new_rest[k] != "public":
                    errs.append(f"public to token without a major bump: {item}")
            errs += [f"removed without a major bump: WS command {n}" for n in sorted(old_cmds - new_cmds)]
            for n in sorted(old_push):
                if n not in new_push:
                    errs.append(f"removed without a major bump: push {n}")
                elif not _audience(old_push[n]) <= _audience(new_push[n]):
                    errs.append(f"reach narrowed without a major bump: push {n} ({old_push[n]} -> {new_push[n]})")
        if c <= b:                                           # the version did not move: nothing may be added
            added = [f"REST {m} {p}" for p, m in sorted(set(new_rest) - set(old_rest))]
            added += [f"WS command {n}" for n in sorted(new_cmds - old_cmds)] + [f"push {n}" for n in sorted(set(new_push) - set(old_push))]
            errs += [f"added without a version bump: {item}" for item in added]
        return errs
    except (KeyError, TypeError, AttributeError, ValueError) as e:
        raise ContractError(f"an api.json has an unexpected shape ({type(e).__name__}: {e})") from e


# ---- The command line -----------------------------------------------------------------------------------------------
def _check(root: Path, doc: dict, limit: int) -> int:
    """--check: api/api.json is what the code says, and api/schemas.json covers its scope."""
    path, want = root / "api" / "api.json", render(doc)
    have = path.read_bytes().decode("utf-8", errors="replace") if path.is_file() else ""
    if have != want:
        for line in difflib.unified_diff(have.splitlines(True), want.splitlines(True), "api/api.json (committed)",
                                         "api/api.json (from the code)", lineterm=""):
            print(line.rstrip("\n"), file=sys.stderr)
        print("api/api.json is out of date: run python3 tools/api_contract.py --write and commit it", file=sys.stderr)
        return 1
    try:
        text = (root / "api" / "schemas.json").read_text(encoding="utf-8", errors="replace")
    except OSError as e:
        print(f"api/schemas.json: cannot read it ({e.strerror})", file=sys.stderr)
        return 1
    errors = check_schemas(doc, text)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    schemas = json.loads(text)
    print(f"api/api.json is current: REST routes {len(doc['rest'])} (URI handlers {len(doc['rest'])} of {limit}), "
          f"WS commands {len(doc['ws_commands'])}, pushes {len(doc['pushes'])}")
    print(f"api/schemas.json: {len(schemas['commands'])} commands, {len(schemas['pushes'])} pushes")
    return 0


def _compat(root: Path, doc: dict) -> int:
    """--compat: the scan (not the committed file) against the newest release tag's api/api.json."""
    try:
        tag, base = baseline(root)
        errors = compat_errors(base, doc) if base is not None else []
    except ContractError as e:
        print(e, file=sys.stderr)
        return 1
    if tag is None:
        print("api contract: no release tag; compatibility not checked")
    elif base is None:
        print(f"api contract: {tag} has no api/api.json; compatibility not checked")
    elif not errors:
        print(f"api contract: compatible with {tag} (API {base['api_version']} -> {doc['api_version']})")
    else:
        print("\n".join(errors), file=sys.stderr)
        print(f"api contract: not compatible with {tag} (API {base['api_version']} -> {doc['api_version']}); "
              "see docs/API_CONTRACT.md", file=sys.stderr)
        return 1
    return 0


def main(argv: list[str] | None = None) -> int:
    here = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(prog="api_contract.py", description="The hub's API contract: api/api.json from the sources.")
    ap.add_argument("--root", type=Path, default=here, help="the zhac-wired-core checkout (default: this script's repo)")
    ap.add_argument("--components", type=Path, help="the zhac-components/components directory (default: <root>/../zhac-components/components)")
    ap.add_argument("--write", action="store_true", help="write <root>/api/api.json")
    ap.add_argument("--check", action="store_true", help="api/api.json is current and api/schemas.json covers its scope")
    ap.add_argument("--compat", action="store_true", help="nothing the newest release tag offered is gone without a major bump")
    args = ap.parse_args(argv)
    if not (args.write or args.check or args.compat):
        ap.print_usage(sys.stderr)
        return 2
    components = args.components or args.root.parent / "zhac-components" / "components"
    try:
        doc, limit = _scan(args.root, components)
    except ContractError as e:
        print(e, file=sys.stderr)
        print(FIX_HINT, file=sys.stderr)
        return 1
    if args.write:
        (args.root / "api").mkdir(exist_ok=True)
        (args.root / "api" / "api.json").write_bytes(render(doc).encode("utf-8"))
        print(f"api/api.json: REST routes {len(doc['rest'])} (URI handlers {len(doc['rest'])} of {limit}), "
              f"WS commands {len(doc['ws_commands'])}, pushes {len(doc['pushes'])}")
    if args.check and _check(args.root, doc, limit):
        return 1
    return _compat(args.root, doc) if args.compat else 0


if __name__ == "__main__":
    sys.exit(main())
