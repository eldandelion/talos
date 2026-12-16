# Implementation Report: Talos Architecture Hardening — Phase 2

## Summary
Implemented **Phase 2 only** (extract a pure CLI parser) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`:

- **Task 2.1**: Created `include/loader/talos_cli.h` with `talos_cli_status_t`, `talos_cli_options_t` (embedded `m2`/`m3`/`m4`/`m5`/`device` configs), `talos_cli_options_init()`, and `talos_cli_parse()`. Defaults match the former inline block in `talos_run_cli` (`./savedata`, 5 frames, 480x320, `display_dpi` unset (0 → 160 downstream) when `profile == NULL`, 3 GLEs, `M3_BACKEND_AUTO`, 44100/2/512 audio, deadzone 0.08, "Generic Gamepad", `m2.device_profile = &opts->device`).
- **Task 2.2**: Created `src/loader/talos_cli.c`. The complete `for (int i = 1; i < argc; i++)` parser moved verbatim in branch order (order-sensitive `--m2`/`--m3`/`--m4`/`--m5`/`--m1-only`/`--no-input`/`--no-audio`/`--audio`/`--m2-frames=`/`--m3-frames=` transitions, `--lib` overflow, `--rstick`, `--deadzone` validation, profile `on_parse_arg`, positional `.apk`/`.ini`/libdir classification). `-h`/`--help` returns `TALOS_CLI_HELP` without printing; all error paths print the original stderr diagnostic and return `TALOS_CLI_ERROR`.
- **Task 2.3**: `talos_run_cli` is now a thin adapter over `talos_cli_options_init`/`talos_cli_parse`; all runtime logic references `opts.*` directly (`opts.m2`, `opts.m3`, `opts.m4`, `opts.m5`, `opts.use_m*`, etc.) with `opts` kept on the stack for the whole run. Added `tests/test_cli.cpp` (8 test functions) and CMake target `talos_cli_tests` linked to `talos_app`; added `src/loader/talos_cli.c` to the `talos_app` library.

Phases 3–7 were **not** implemented.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | XL (whole 7-phase plan) | Low–Medium (Phase 2 only) |
| Files Changed | 3 files for Phase 2 | 5 files (3 created, 2 updated) |
| Confidence | Not specified | High |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 2.1 | Define the CLI options contract | [done] Complete | Deviated — added `want_usage` flag (see Deviations #1) |
| 2.2 | Move the argv parser into `src/loader/talos_cli.c` | [done] Complete | Branch order and stderr diagnostics preserved verbatim |
| 2.3 | Adapt `talos_run_cli` and add CLI unit tests | [done] Complete | 8 test functions; `talos_cli_tests` registered in CTest |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release build in `shadowgun-armhf-buster`: zero first-party warnings/errors; `git diff --check` clean |
| Unit Tests | [done] Pass | ctest 8/8 passed (Release, 3.61 s); `talos_cli_tests` passes all 8 tests |
| Build | [done] Pass | `cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4` |
| Integration | N/A | No runtime behavior changes beyond the parser extraction |
| Edge Cases | [done] Pass | `--m2`/`--m3` ordering, `--no-input`/`--no-audio` interactions, `--lib` overflow, missing value (`--width` at end), profile `on_parse_arg` return 0 / >0 / <0, help prints nothing from parser, unknown option prints diagnostic + usage, exit codes unchanged |

CLI smoke results inside `shadowgun-armhf-buster`:
- `talos-loader --help` → exit 0; output byte-identical to `talos-loader --m1-only --help` (exit 0).
- `talos-loader --definitely-not-a-flag` → exit 1, `Unknown option: --definitely-not-a-flag` followed by usage.
- `--rstick bogus`, `--deadzone 9`, `--audio bogus` → exit 1 with the original diagnostic lines (no usage text, as before).
- No arguments → exit 1 with usage on stderr.

## Files Changed

| File | Action | Lines |
|---|---|---|
| `include/loader/talos_cli.h` | CREATED | +62 |
| `src/loader/talos_cli.c` | CREATED | +254 |
| `tests/test_cli.cpp` | CREATED | +501 |
| `src/loader/talos_app.c` | UPDATED | +138 / -376 |
| `CMakeLists.txt` | UPDATED | +13 / -0 |

## Deviations from Plan

1. **Added `int want_usage;` to `talos_cli_options_t`** (and `if (opts.want_usage) print_usage(argv[0], profile);` in `talos_run_cli`'s error branch). WHY: the original inline parser prints usage after `Unknown option: ...` but not after other errors. Keeping `print_usage` in `talos_app.c` and forbidding the parser from printing help text would otherwise drop that usage output (or add it to unrelated error paths), breaking the plan's "byte-for-byte behavior preserved" / observable-contract requirement. The flag is set only on the unknown-option paths.
2. **NULL-`opts` guards** in `talos_cli_options_init` (no-op) and `talos_cli_parse` (returns `TALOS_CLI_ERROR`). WHY: plan's Testing Strategy row references `talos_cli_options_init(NULL)` and the defensive guard is harmless.
3. **Positional suffix matching keeps the original exact rules** (`.apk`/`.APK`, `.ini`/`.INI`, `len > 4`) rather than a new general case-insensitive compare. WHY: behavior preservation; mixed-case suffixes were never classified as APK/INI before.
4. **Plan not archived to `.claude/PRPs/plans/completed/`**; report written as a separate phase-scoped file (`talos-architecture-hardening-phase2-report.md`) so the Phase 1 report is preserved. WHY: only Phase 2 of 7 is complete; moving the plan would misrepresent Phases 3–7 as completed.

## Issues Encountered

- Mechanical `cfg.` → `opts.m2.` token replacement produced `opts.m2.opts.generate_config_path` on one line (double replacement); fixed to `opts.m2.generate_config_path = opts.generate_config_path;`.
- First `test_cli.cpp` run aborted: test helper built `argv` from a temporary `std::vector<std::string>`, leaving option pointers dangling before assertion. Fixed by making `parse_args` copy arguments into static storage that stays alive until the next parse call.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_cli.cpp` | 8 (`test_defaults`, `test_profile_defaults_and_hooks`, `test_mode_transitions`, `test_value_flags`, `test_lib_flags`, `test_positionals`, `test_invalid_values`, `test_help`) | Defaults, profile propagation and `on_parse_arg` (0 / >0 / <0), order-sensitive mode transitions, all value flags, `--lib` max/overflow, positional classification, invalid values + stderr messages, help status with no parser output |

## Post-Review Minor Fixes
- `tests/test_cli.cpp`: parse status asserted after `capture_stderr` returns (failures now print `[FAIL]` with stderr restored and unlink the temp file); `--lib` overflow expectation built from `TALOS_MAX_MODULES`; added `talos_cli_parse(nullptr, ...)` NULL-guard test.
- `include/loader/talos_cli.h`: documented the `talos_cli_options_init` precondition for `talos_cli_parse`.
- Report wording: `display_dpi` default is 0 when `profile == NULL` (treated as 160 downstream), matching the pre-change code.

## Next Steps
- [ ] Code review via `/code-review`
- [ ] Commit changes
- [ ] Proceed to Phase 3 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 3`
