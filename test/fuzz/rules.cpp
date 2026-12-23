// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the rule engine's two text parsers (zhac-components simple_rules, built from the sibling checkout).
//   input: [selector byte][text]; selector & 1 =
//     0 dsl_parse: a rule such as "ON x#a=1 DO log m ENDON"; reached when it parses (ParseResult::OK), then dsl_check_new
//     1 expr_compile: a %value% expression such as "%value%/(%value%-1)"; reached when it compiles, then evaluated for
//       0, -7, INT32_MAX and INT32_MIN
// The text is an exact-size heap copy of the rest of the input with its NUL, so ASan sees any read past it.
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "expr_eval.h"
#include "fuzz.h"
#include "simple_rules.h"

namespace {

void rule(const char* text) {
    static ParsedRule parsed;
    const ParseResult r = dsl_parse(text, 1, &parsed);
    if (r == ParseResult::OK) {
        fuzz_reached();
        dsl_check_new(text, parsed);   // what a save checks on top
    }
    FUZZ_CHECK(std::strlen(dsl_last_error()) < 192, "rules: dsl_last_error is at most 191 characters");
}

void expression(const char* text) {
    ExprProg prog;
    char err[64];
    if (!expr_compile(text, prog, err, sizeof err)) return;
    fuzz_reached();
    for (int32_t v : {0, -7, INT32_MAX, INT32_MIN}) {
        int32_t out;
        expr_eval(prog, v, out);
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const size_t n = size - 1;
    const auto text = std::make_unique<char[]>(n + 1);   // exact size, NUL-terminated
    if (n) std::memcpy(text.get(), data + 1, n);
    if (data[0] & 1) expression(text.get());
    else rule(text.get());
    return 0;
}
