<!--
SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
SPDX-License-Identifier: AGPL-3.0-or-later
-->

# Fuzz tests of the hub's input parsers

Six targets feed arbitrary bytes to the code that parses what reaches the hub from outside: a device's OTA file, a
backup file, an imported network, WebSocket and REST JSON, rules and device commands. Each target is one `.cpp` in
this directory with a `LLVMFuzzerTestOneInput`, built from the real sources in `main/` and in the sibling
`zhac-components` checkout, with ASan and UBSan. It runs in two ways:

| Mode | Where | What it does |
|------|-------|--------------|
| replay | `sh test/host/fuzz_replay/run.sh`, part of `sh test/host/run.sh` and CI's host tests | g++ and `replay_driver.cpp`: every committed seed once, then 200 fixed mutations of each. Deterministic, needs no clang. |
| libFuzzer | the `fuzz` job of `.github/workflows/build.yml` | clang and `-fsanitize=fuzzer`: 45 seconds per target, from the same seeds. |

`targets` lists the targets with the `-max_len` of each (the format's limit, at most 64 KB).
`build.sh` builds them: `sh test/fuzz/build.sh replay|libfuzzer OUT [TARGET...]`.

## The targets

Each target's header comment has its input layout and what counts as "reached"; the properties are the `FUZZ_CHECK`
lines. Every buffer a target hands to the code under test ends at the end of its own heap block, so ASan sees a read
one byte past it. A property that fails prints `fuzz property failed: <target>: <what>` and aborts.

| Target | Code under test | Input | Properties besides "no crash, no leak, no over-read" |
|--------|-----------------|-------|------------|
| `ota_header` | `main/device_ota_core.h`: the OTA file check, the Query Next Image read, the session state machine | `[file_len LE16][file][events]` | a parsed header lies inside the file; the progress is 0 to 100 after every event |
| `backup_header` | `main/backup_format.h`: the full backup's file and stage headers, `parts_match`, `fc_target`, `newer_fw` | `[selector][body]`, selector % 3 picks the file header, the stage header or the other two | pack then parse keeps every field; `total` is the 64-bit sum and at most 1 GiB; `parts_match` names a partition iff it refuses; `fc_target`; `newer_fw` is one-way |
| `zb_import` | `main/zb_import_core.cpp`, `zb_import_stage.h`: the network import and its stage blob | `[selector][body]`, selector % 3 picks `parse`, `parse_apply` or the stage decoder | an error leaves an empty plan; the preview fits 1 KB, holds only the documented members with the plan's own values, and never holds the network key; the export fits its documented size, is JSON and holds the key; a document over the size limit is refused; stage decode then encode gives the same blob |
| `ws_json` | `alarm_core.cpp`, `user_io_config.cpp`, `transition_arg.h`, `device_options_key.h`: the JSON helpers behind the WebSocket and REST commands | `[f][body]`, `f` picks the call | a transition is -1 or 0 to 65534; a parsed option key prints back the same |
| `rules` | zhac-components `simple_rules`: `dsl_parse` and `expr_compile` | `[selector][text]` | the parse error text is at most 191 characters; a compiled expression evaluates at the edges of `int32_t` |
| `device_cmd` | zhac-components `device_cmd`: `device_cmd_set_json`, `device_cmd_value_from_json` | `[f][JSON]` | none |

## Seeds

`seeds/<target>/` holds the inputs both modes start from, at most 64 KB per target in all (the replay driver checks it,
and that each seed fits the target's `-max_len`).

- `ok-*`: one per call the target makes. Each must reach the code under test; a replay where one does not fails, so a
  change in a format cannot leave a target quietly fuzzing nothing.
- `gen-*`: edge cases written by the generator, from the same fixtures and test generators as the host suites.
- `regress-*`: the input of a fuzz finding, committed by hand (see "Findings").

`python3 test/fuzz/gen_seeds.py` rewrites the `ok-*` and `gen-*` seeds and never touches `regress-*`. It needs only
Python's standard library, except that the backup seeds use `tools/zhac_backup.py`, which imports `cryptography`; the
rules seeds read the string literals of the sibling zhac-components checkout (`ZHAC_COMPONENTS`, its `components`
directory, overrides `../zhac-components/components`). `.gitattributes` marks the seeds binary.

## The replay suite and its mutants

`sh test/host/fuzz_replay/run.sh` builds every target with g++ and runs it; the exit code is the number of targets that
failed. `MUTANT=<name> sh test/host/fuzz_replay/run.sh` plants one known bug in a copy of a `main/` file (never in the
repo) and runs the target it belongs to; the run must fail, which shows the target can see that kind of bug. The eight
mutants (`total_wrap`, `stage_overread`, `ota_total`, `preview_key`, `preview_key_half`, `preview_key_array`, `export_cut`, `too_large`) are listed in the header
of `run.sh`.

## Reproducing a failure

A replay saves the failing input as `crash-replay-<target>-<seed>-<k>` in the repo root (git ignores it). A CI run
uploads the artifact `fuzz-artifacts` (on the run's summary page) with `<target>-crash-<hash>`, `-leak-`, `-timeout-` or
`-oom-` files. Either way:

```sh
sh test/fuzz/build.sh replay /tmp/f <target>
/tmp/f/<target> <the saved file>        # one input, once; the sanitizer or property report shows what failed
```

## Fuzzing with libFuzzer here

CI installs clang and the libFuzzer runtime (`libclang-rt-<N>-dev` on Ubuntu). With both installed:

```sh
sh test/fuzz/build.sh libfuzzer /tmp/f
mkdir -p /tmp/corpus/<t>
/tmp/f/<t> -max_len=<len> -max_total_time=60 -artifact_prefix=/tmp/corpus/<t>- /tmp/corpus/<t> test/fuzz/seeds/<t>
```

`<len>` is the target's number in `targets`. The first directory is the corpus the run grows, the second one the
committed seeds. Without `-artifact_prefix` a failing input is written to the current directory.

## Findings

A replay or CI failure on unmodified code is a finding, not noise.

1. Copy the saved input to `seeds/<target>/regress-<short-name>` and commit it.
2. Fix the cause where the code lives: here, or in zhac-components or embedded-zhc, with a host test where that repo
   has a suite for it. A fix in zhac-components reaches this CI job only through `release-manifest.json`.
3. If a finding cannot be fixed yet, the target skips that input class, with a `ponytail:` comment that says why. Never
   silently: a skipped class that nobody wrote down is a hole in the test.
