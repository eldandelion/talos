# Implementation Report: Talos Architecture Hardening — Phase 7

## Summary

Implemented **Phase 7 only** (verification, coverage, and documentation) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`, the final phase of the program, then ran one independent read-only sub-agent code review of the uncommitted diff and fixed every genuine finding before re-validating:

- **Task 7.1**: Created executable `tools/coverage.sh` (105 lines). One invocation inside the armhf Docker image configures a dedicated Debug `--coverage -O0` tree (`build-cov`), builds it with QEMU-safe parallelism (`TALOS_COV_JOBS`, default 4, validated as a positive integer and clamped to 4), deletes stale `.gcda` counters, runs `ctest --output-on-failure`, runs `gcov -b -c` per object directory with `third_party/` excluded from gcov input, aggregates the generated `.gcov` files with a single mawk-compatible `awk` pass over repo-relative sources (excluding `third_party/` from totals too), and writes `build-cov/coverage/summary.txt` plus the raw per-file table `summary.raw`, `.gcov` files and `gcov.log`. No lcov/gcovr or new CI dependency is required. Validated run: 13/13 tests, 49 files, 10662/14867 lines (71.7%) and 8589/21486 branches (40.0%); `tests/test_m1_abi.c` reports 207/209 lines (99.0%), proving the Phase 1 assertion suite executes. Zero `third_party` lines in the summary and zero gcov warning entries.
- **Task 7.2**: Audited the named regression areas against the suites landed in Phases 1–6 — every listed item was already covered, so no new test code was needed (Deviation #2): `tests/test_cli.cpp` (8 test functions) pins every flag class, default, mode-transition order and invalid-value exit; `tests/test_loader_lifetime.cpp` (11 test functions) covers finalizer reverse order, uninitialized-module gating, atexit range purge/order/compaction, GC interposer shutdown and idempotent unload; `tests/test_m2_state.cpp` (5 test functions) covers full reset, defaults, class-global audit, `Build.VERSION.SDK_INT` state read and repeated init/shutdown cycles; `tests/test_apk_config.cpp` covers the large/edge/empty deflated ZIP entries; `tests/test_ndk_runtime.cpp` tracks and cleans its temp dirs (explicit, atexit, SIGABRT handler). Ran the full Docker Release and Debug suites (plus a clean Release rebuild and the exact README commands verbatim): **13/13 CTest cases pass in every configuration**. Fixed the one pre-existing Debug-only `-Wformat-truncation` warning in `src/loader/talos_runtime.c:572` by widening the watchdog snapshot name buffer to match `so_module.name[256]` (Deviation #1), so both configurations now build with zero project warnings. `git diff --check` is clean.
- **Task 7.3**: Updated `README.md` (tools bullet + new "Testing & Coverage" section describing the 13 CTest cases, the 11 unit suites, Release assertion integrity, and the three validated Docker commands verbatim) and `docs/architecture.md` ("Hardened Runtime Structure": CLI/runtime split, LIFO stage teardown with the NativeActivity guest-thread exception, watchdog snapshot, unload contract, M2 state ownership, shared utilities/defaults, test integrity; plus explicit "Deferred Follow-ups": full M2/M3 EGL backend merger, ZIP64, Rust migration). Archived the plan to `.claude/PRPs/plans/completed/`.

Phases 1–6 code was **not** modified except the one-line warning fix in `talos_runtime.c` recorded below.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Low (script + docs) | Low–Medium — container's `mawk 1.3.3` rejects POSIX `[[:space:]]` classes, so the summary parser had to use plain space-run patterns; one concurrent-build OOM needed a solo re-run |
| Confidence | High | High |
| Files Changed | 1 created + 2–3 updated (plan text) | 1 created + 3 updated (plus report), plan moved to `completed/` |
| Behaviour change expected | None | None — 13/13 CTest cases identical in Release, Debug and coverage builds |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 7.1 | Repeatable coverage commands | [done] Complete | `tools/coverage.sh` end-to-end validated: exit 0, 13/13 ctest, summary with 49 files, m1 ABI suite executing (99.0% lines), 0 `third_party` entries, 0 gcov warnings (Deviations #3–#5) |
| 7.2 | Regression coverage + full Release/Debug validation | [done] Complete | Existing suites already cover every listed item (Deviation #2); Release 13/13 and Debug 13/13, clean rebuild 13/13, README commands 13/13 each, zero project warnings after the `name[256]` fix (Deviation #1) |
| 7.3 | Project notes and final report | [done] Complete | `README.md`, `docs/architecture.md`, deferred items listed explicitly; plan archived to `.claude/PRPs/plans/completed/` (Deviation #7) |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Clean Release rebuild (`--clean-first --parallel 4`) rc 0 with **zero first-party warning lines** (110 warning lines, all in vendored `third_party/libjnivm`); incremental Release (`7.18 s` test run), incremental Debug (`7.26 s`), verbatim README Release (`4.79 s`) and Debug (`11.75 s`) builds all report zero warnings; `git diff --check -- CMakeLists.txt include src tests README.md docs` rc 0; `tools/coverage.sh` has no trailing whitespace; coverage build zero warnings |
| Unit Tests | [done] Pass | Release ctest **13/13** (incremental 7.18 s; clean rebuild 4.43 s; README command verbatim 4.79 s); Debug ctest **13/13** (incremental 7.26 s; README command verbatim 11.75 s); coverage build ctest **13/13** (10.02 s). No new tests added — audit confirmed Phases 1–6 suites already cover Task 7.2 |
| Build | [done] Pass | Release (`build-armhf`), Debug (`build-dbg`) and coverage (`build-cov`) all configure and build via the exact documented commands; plan's stale `.gcda` removal, QEMU parallelism clamp and `-DTALOS_BUILD_CLI=ON` exercised |
| Integration | [done] Pass (in-suite) | Phase 7 adds no runtime feature; the two CLI smoke tests (`talos_cli_help`, `talos_cli_bad_flag`) and `talos_runtime_prepare_tests` remain in the 13/13 count in every configuration; the coverage script run is itself the end-to-end integration test of Task 7.1 |
| Edge Cases | [done] Pass | Coverage script: `third_party/` excluded from gcov input and summary (0 matches), `.gcda` reset before ctest for deterministic counters, non-numeric `TALOS_COV_JOBS` rejected, `>4` clamped with warning, gcov failure logged to `gcov.log` + WARN on stderr (0 warnings in final run), empty-data guard exits non-zero; summary shows `src/loader/talos_cli.c` 219/219 lines and `talos_strutil.c` 39/39 lines (100%) alongside `tests/test_m1_abi.c` 207/209 (99.0%) |

### Coverage Baseline (final, `build-cov/coverage/summary.txt`)

| Metric | Plan Notes baseline | Phase 7 result |
|---|---|---|
| Files in summary | — | 49 (no `third_party/`) |
| Line coverage | 55.5% | **10662/14867 = 71.7%** |
| Branch coverage | 36.2% | **8589/21486 = 40.0%** |

Selected new/hardened areas: `src/loader/talos_cli.c` 100.0% lines (202/232 branches), `src/loader/talos_strutil.c` 100.0% (22/36), `src/loader/talos_config.c` 89.4% (222/294), `src/loader/apk_inspect.c` 90.5% (299/452), `src/loader/talos_zip.c` 84.8% (102/174), `tests/test_m1_abi.c` 99.0% lines (207/209), `tests/test_cli.cpp` 100.0%.

## Files Changed

| File | Action | Lines |
|---|---|---|
| `tools/coverage.sh` | CREATED | +105 |
| `README.md` | UPDATED | +18 / -1 |
| `docs/architecture.md` | UPDATED | +18 |
| `src/loader/talos_runtime.c` | UPDATED | +1 / -1 |
| `.claude/PRPs/reports/talos-architecture-hardening-phase7-report.md` | CREATED | report |
| `.claude/PRPs/plans/talos-architecture-hardening.plan.md` | MOVED | → `.claude/PRPs/plans/completed/` |

## Deviations from Plan

1. **Fixed the pre-existing Debug-only `-Wformat-truncation` warning in `src/loader/talos_runtime.c:572`.** WHAT: widened `talos_watchdog_range_t.name` from 64 to 256 bytes (matching `so_module.name[256]`) with a one-line comment. WHY: Task 7.2 and the acceptance criteria require zero project warnings, and the Debug build emitted this warning for Phase 3 watchdog code (recorded as pre-existing/untouched in the Phase 6 report). No behavior change: the SIGALRM handler copies the same name into a larger static snapshot entry.
2. **Task 7.2 required no new test code.** WHAT: audited `test_cli.cpp`, `test_loader_lifetime.cpp`, `test_m2_state.cpp`, `test_apk_config.cpp` and `test_ndk_runtime.cpp` against the listed items; all are already pinned by tests landed in Phases 1–6 (see Summary for the mapping). WHY: adding duplicates would not strengthen coverage; the validation focus shifted to running the full matrix and the new coverage script.
3. **`tools/coverage.sh` output collection differs from the plan snippet's `(cd "$d" && gcov *.gcda)`.** WHAT: gcov runs with `-b -c -o "$objdir" "$objdir"/*.gcda` from `$OUT_DIR` so all `.gcov` files land in one place, per-dir failures are captured in `gcov.log`, `third_party/` object dirs are skipped via `find -not -path '*/third_party/*'`, and `.gcda` files are deleted before `ctest`. WHY: the plan's Task 7.1 GOTCHA requires `third_party/` excluded from the summary and no lcov/gcovr; the plan's snippet had no summary at all. Also adds `-DTALOS_BUILD_CLI=ON` so the CLI smoke tests contribute coverage.
4. **Coverage summary awk uses plain space-run patterns (` *`, ` +`) instead of POSIX character classes.** WHY: the container's `mawk 1.3.3` does not support `[[:space:]]` classes; the class-based version matched nothing (`no gcov data collected` despite 115 `.gcov` files). Verified by a direct container test; rerun passed.
5. **`tools/coverage.sh`, `README.md` and `docs/architecture.md` reference the image name `talos-armhf-buster`** (the name built by the Dockerfile / README Quick Start) rather than the local review image `shadowgun-armhf-buster`. WHY: Task 7.3 requires README commands to match validated Docker commands. The local image was tagged `talos-armhf-buster` (same image ID) and the exact README Release, Debug and coverage commands were run verbatim.
6. **README/test commands include `--platform linux/arm/v7`.** WHAT: added the platform flag to the validated command lines. WHY: matches the repository's Quick Start invocation pattern and the Dockerfile target; review round 1 finding #7.
7. **Plan archived to `.claude/PRPs/plans/completed/`.** WHAT: `mv` of the plan file (Phases 1–6 left it in `plans/`). WHY: Phase 7 is the final phase of the 7-phase program, matching the PRP-implement archive step.

## Post-Review Fixes

### Review round 1

One independent read-only sub-agent reviewed the uncommitted Phase 7 diff (new `tools/coverage.sh`, `README.md`, `docs/architecture.md`, `src/loader/talos_runtime.c`) against the plan text. Findings and dispositions:

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | Minor | `tools/coverage.sh` header usage comment named `shadowgun-armhf-buster` and omitted `--platform linux/arm/v7`, contradicting the validated README command | Fixed — usage comment now matches README (`talos-armhf-buster`, `--platform linux/arm/v7`) |
| 2 | Minor | `tools/coverage.sh` ran `gcov ... \|\| true`, silently masking per-directory gcov failures | Fixed — output captured to `$OUT_DIR/gcov.log`; non-zero status prints a WARN to stderr (0 warnings in final run) |
| 3 | Nit | `TALOS_COV_JOBS` accepted non-numeric values until arithmetic failure | Fixed — validated as positive integer with the standard error message |
| 4 | Nit | All `.gcov` files write to one `$OUT_DIR`, so same-basename sources from different object dirs overwrite each other (headers are re-counted per object that includes them; duplicates would not double-count since the last writer wins) | Accepted — no duplicate project source basenames exist across object dirs today; headers being counted per including TU matches the gcov model. Noted as a follow-up if `src/` ever gains same-named files |
| 5 | Minor | `docs/architecture.md` claimed `talos_runtime_shutdown` always unloads modules and returns normally, omitting the NativeActivity guest-thread-alive path where JNI teardown and module unmapping are skipped and `src/main.c` exits with `_exit(rc)`; also the parenthetical on `_exit(124)` was unqualified | Fixed — bullet now states the grace-period exception (`talos_runtime.c` `guest_thread_alive` branch), `src/main.c`'s `_exit(rc)`, and that the in-library `_exit(124)` lives only in the SIGALRM watchdog handler |
| 6 | Nit | README's parenthetical list of suites omitted "M2 runtime/boot" | Fixed — added to the enumerated list |
| 7 | Minor | README test commands omitted `--platform linux/arm/v7`, diverging from the validated docker invocations | Fixed — added; the exact verbatim Release and Debug README commands were re-run: 13/13 each |
| 8 | Nit | `tests/test_ndk_runtime.cpp::cleanup_on_signal` uses `nftw`/`remove`, which are not async-signal-safe, from a SIGABRT handler | Accepted — pre-existing Phase 1 test-helper cleanup for the failure path; test-only, out of Phase 7 scope |
| 9 | Verified clean (no action) | `talos_watchdog_range_t.name[256]` matches `so_module.name` size and the snprintf call site; summary math and `flush()` accumulation; gcov log capture; docs claims match Phase 1–6 behaviour; README suite names match CMake test registrations | Accepted |

After review fixes: coverage script re-run end-to-end in the container (exit 0, 13/13 tests, 0 gcov warnings, `TOTAL (49 files) lines 10662/14867 71.7% branches 8589/21486 40.0%`); exact README Release and Debug commands re-run verbatim (13/13 each, zero warnings); `git diff --check` clean.

## Issues Encountered

- **Container `mawk 1.3.3` lacks POSIX character classes.** The first passing coverage run produced 115 `.gcov` files and 13/13 tests, but the summary awk failed with `no gcov data collected` because `/^ *-: *0:Source:/`-style patterns using `[[:space:]]` never matched under mawk. Confirmed with a direct pattern test in the container and replaced all classes with plain space runs; `summary.txt` generated correctly on the next run.
- **Concurrent QEMU builds OOM-killed `cc1plus`.** The first coverage Docker run overlapped with a `--clean-first --parallel 4` Release rebuild in the same Docker VM and died with `c++: fatal error: Killed signal terminated program cc1plus`. Re-running the coverage script alone after the clean Release build finished completed the build. Note for future: do not run two 4-parallel QEMU builds at once.
- **README validation image tag.** The repository README/Quick Start builds `talos-armhf-buster` while the earlier phases used the local `shadowgun-armhf-buster` image. Tagged the existing image as `talos-armhf-buster` (identical image ID) so the README commands could be executed verbatim.
- **Plan snippet lacked a summary and `third_party/` filtering**; the script adds both (Tasks 7.1 GOTCHA and VALIDATE requirements) as recorded in Deviations #3–#4.

## Tests Written

Phase 7 added **no new test code** (Deviation #2); the following existing suites were verified against Task 7.2 and executed in Release, Debug and coverage builds:

| Test File | Tests | Coverage verified |
|---|---|---|
| `tests/test_cli.cpp` | 8 test functions | defaults, profile hooks, mode-flag transitions, value flags, lib flag/overflow, positionals, invalid values, `--help`/`TALOS_CLI_HELP`; 100.0% line coverage of `talos_cli.c` |
| `tests/test_loader_lifetime.cpp` | 11 test functions | finalizer reverse order, uninitialized-module gate, atexit range purge/compaction, GC interposer shutdown, guest-thread count, idempotent unload |
| `tests/test_m2_state.cpp` | 5 test functions | pre-init reset, full field restore, class-global audit, `Build.VERSION.SDK_INT` state read, repeated init/shutdown cycles |
| `tests/test_apk_config.cpp` | 7 test functions (ZIP cases extended in Phase 6) | large incompressible deflated ZIP entry (200 000 B), exact `3 × ZIP_CHUNK_SZ` boundary entry, zero-length deflated entry, stored entries, byte-exact extraction + mode preservation |
| `tests/test_ndk_runtime.cpp` | suite | temp-dir tracking and cleanup via explicit call, `atexit`, and SIGABRT handler |
| `tools/coverage.sh` (new runner) | n/a | end-to-end validated: 13/13 ctest, 49 files, lines 10662/14867 71.7%, branches 8589/21486 40.0%, `tests/test_m1_abi.c` 207/209 99.0%, 0 `third_party` entries |

## Next Steps

- [x] Code review via read-only sub-agent (round 1): 5 genuine findings fixed and re-validated, 2 nits accepted with rationale, 2 verified clean
- [ ] Commit Phase 7 changes (`/prp-commit`)
- [ ] Architecture-hardening program complete — all 7 phases implemented; deferred items explicitly out of scope: full M2/M3 EGL backend merger, ZIP64 support, Rust migration; optional follow-ups: `DisplayMetrics`/Unity property-string dedup in `android_framework_m2.cpp` (Phase 6 deviation #10), same-basename `.gcov` isolation in `tools/coverage.sh` if `src/` ever gains duplicate source basenames
