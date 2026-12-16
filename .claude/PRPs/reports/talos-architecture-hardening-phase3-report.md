# Implementation Report: Talos Architecture Hardening — Phase 3

## Summary
Implemented **Phase 3 only** (runtime context, staged init, LIFO teardown) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`, then ran an independent sub-agent code review and applied fixes for the genuine issues it found:

- **Task 3.1**: Created `src/loader/talos_runtime_internal.h` (`talos_runtime_stage_t`, `talos_runtime_ctx_t`, API declarations) and `src/loader/talos_runtime.c`. `talos_runtime_prepare()` owns INI sidecar detection (`<apk-without-.apk>.ini`, then `<apk_dir>/talos.ini`), INI load/merge (all `[app]`/`[paths]`/`[libraries]` values, profile-first `[jni.deny]` and `[jni.settings]` merge with typed setting conversion), APK inspection/extraction/OBB discovery, default full-M5 selection for APK launches, profile `default_lib_dir`/`default_apk_path`/`default_obb_path` fallbacks, display dims, JNI hook wiring, DT_NEEDED sort, and lib selection precedence (CLI `--lib` > INI `order` > discovered APK libs > profile `default_libs` > default `libmain.so/libunity.so/libil2cpp.so`) with `mod_paths` built (absolute entries kept verbatim). `[CFG]`/`[APK]` messages and failure exit contract preserved; loaded config is released on every failure path.
- **Task 3.2**: Added `talos_runtime_init()` (M3 graphics -> M3 dynlib registration -> M4 audio -> M5 input -> JNI -> non-M2 EGL registration) with a stage bit set after each success and `talos_runtime_shutdown(ctx)` on failure. `talos_runtime_shutdown()` unwinds strictly LIFO (JNI -> M5 -> M4 -> M3 only for set bits), unloads modules in reverse index order, frees config, and is idempotent. The old `use_m2 && !talos_native_activity_did_exit()` early-return was removed from the init path; after review, a narrower guest-thread safety guard was restored inside `talos_runtime_shutdown()` (see Deviations #4 and Post-Review Fixes #1).
- **Task 3.3**: Watchdog handler now reads an immutable `talos_watchdog_range_t` snapshot (`g_wd_ranges`, `g_wd_range_count`), published one range at a time after each module loads with the count written last (atomic release/acquire after review). `talos_runtime_shutdown()` disarms `alarm(0)` only if the alarm was actually armed (`ctx->wd_armed`) and zeroes the range count before any `so_unload`. `SO_WATCHDOG`/`SO_WATCHDOG_MAPS`, PC/LR/SP diagnostics and `_exit(124)` inside the handler are preserved. `_exit(rc)` removed from `talos_run_cli`; the optional process-boundary `_exit(rc)` for a still-running guest `android_main` thread lives in `src/main.c` only.
- **Task 3.4**: Added CTest CLI smoke tests under `TALOS_BUILD_CLI` (`talos_cli_help`, `talos_cli_bad_flag` with `WILL_FAIL TRUE`) and asset-free `tests/test_runtime_prepare.cpp` (`talos_runtime_prepare_tests`, 6 test functions after review) covering lib selection, INI merge and precedence, sidecar detection, missing APK, missing lib dir, and runtime init/run/shutdown lifecycle stages.

Phases 4–7 were **not** implemented.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Large (moved 630+ line runtime body) | Medium |
| Files Changed | 5 files for Phase 3 (`talos_runtime_internal.h`, `talos_runtime.c`, `talos_app.c`, `test_runtime_prepare.cpp`, `CMakeLists.txt`) | 6 files (3 created, 3 updated; also `src/main.c` per Task 3.3) |
| Confidence | Not specified | High |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 3.1 | Create the runtime context and config/APK preparation | [done] Complete | `talos_runtime_internal.h` + `talos_runtime_prepare()` in `talos_runtime.c` |
| 3.2 | Stage the subsystem init and make shutdown strictly LIFO | [done] Complete | `talos_runtime_init()` / `talos_runtime_shutdown()`; old early-return removed, narrower guest-thread guard restored post-review (Deviations #4, Post-Review Fixes #1) |
| 3.3 | Replace watchdog globals with a stable snapshot and remove `_exit` from the library | [done] Complete | Snapshot range struct has extra `load_base` field (Deviations #2); conditional `_exit` in `src/main.c` |
| 3.4 | Add CLI/lifecycle smoke coverage | [done] Complete | 2 CTest CLI smoke tests + `talos_runtime_prepare_tests` (6 tests) |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release build in `shadowgun-armhf-buster`: zero first-party warnings/errors; `git diff --check` clean |
| Unit Tests | [done] Pass | ctest 11/11 passed (Release, 3.81 s after review fixes): 8 prior suites + `talos_cli_help`, `talos_cli_bad_flag`, `talos_runtime_prepare_tests` (6/6 functions) |
| Build | [done] Pass | `cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4` |
| Integration | [done] Pass | CLI smoke runs inside `shadowgun-armhf-buster` (see below) |
| Edge Cases | [done] Pass | Failure/unwind and watchdog smokes exercised (see below) |

CLI smoke results inside `shadowgun-armhf-buster`:
- `talos-loader --help` → exit 0, stderr output byte-identical to `talos-loader --m1-only --help` (exit 0).
- `talos-loader --definitely-not-a-flag` → exit 1, `Unknown option: --definitely-not-a-flag` + usage.
- No arguments → exit 1 with usage on stderr.
- `talos-loader --config /tmp/does-not-exist.ini ...` → exit 1, `[CFG] Failed to open config file` + `[CFG] FAIL loading config`.
- `.ini` positional smoke (INI with `[app]`/`[libraries] order = libfoo.so` + dummy lib) → prints `[CFG] Loaded ...`, `[CFG] Loaded config: ...`, `[M1] Loading <dir>/libfoo.so...`, then `[so_load] Failed to read ELF header` → exit 2 with clean shutdown.
- Synthetic armhf `libgood.so` (`JNI_OnLoad` returning `0x10006`) with `--lib libgood.so <dir>` → full M1 PASS, exit 0, returns through `main`.
- Missing module (`--lib libmissing.so <dir>`) → exit 2.
- Forced M3 init failure (`--m3 --sdl2` without a display) → exit 1, `[M3] FAIL initializing graphics backend`, no double shutdown/hang.
- Forced M4 init failure (`--m3 --audio live` with `SDL_AUDIODRIVER=bogusdriver`) → M3 initialized, then `[M4] FAIL initializing OpenSL ES / SDL2 audio backend`, exit 1, M3 unwound with no double shutdown/hang.
- M5 boot failure teardown (`--m5 --lib libgood.so <dir>`, no Unity symbols) → JNI/M5/M4/M3 init succeeded, boot failed (`[M2] FAIL: NativeLoader.load not registered`), exit 6 with clean LIFO shutdown.
- Watchdog smoke (`SO_WATCHDOG=1` with a module whose constructor loops forever) → exit 124, stderr shows `[WATCHDOG] SIGALRM PC=... LR=... SP=...` and `[WATCHDOG] STK <module> +0x000003bf` from the range snapshot.
- Post-review re-run of watchdog smokes: `SO_WATCHDOG=1` hang → exit 124 with `PC`/`LR`/`SP` and `STK /tmp/talos_wd/libhang.so +0x000003bf`; `SO_WATCHDOG=5` with `libgood.so` → exit 0 in 0 s (armed watchdog correctly disarmed by `disarm_watchdog()`, no stray alarm).

## Files Changed

| File | Action | Lines |
|---|---|---|
| `src/loader/talos_runtime_internal.h` | CREATED | +90 |
| `src/loader/talos_runtime.c` | CREATED | +681 |
| `tests/test_runtime_prepare.cpp` | CREATED | +373 |
| `src/loader/talos_app.c` | UPDATED | +10 / -628 (97 lines; `print_usage` + thin `talos_run_cli`) |
| `src/main.c` | UPDATED | +18 / -1 (23 lines) |
| `CMakeLists.txt` | UPDATED | +20 / -2 (306 lines) |

## Deviations from Plan

1. **`talos_runtime_ctx_t.opts` is `talos_cli_options_t *` (mutable) and the struct carries `int want_usage`.** WHAT: plan snippet declared `const talos_cli_options_t *opts` and had no `want_usage` member. WHY: prepare/init mutate `opts` (INI overrides, `lib_dir`, display dims, callbacks, hooks), and `print_usage` stays in `talos_app.c` because it needs `argv[0]`; `talos_runtime_prepare()` therefore sets `ctx->want_usage = 1` on the missing-lib-dir path instead of printing usage itself. `talos_run_cli` prints usage and returns 1, preserving the old output/exit code (same pattern as `opts.want_usage` from Phase 2).
2. **Watchdog range struct has an extra `uintptr_t load_base` field.** WHAT: plan snippet was `{ base; end; name[64] }`. WHY: the handler diagnostics print offsets relative to `load_base` (`pc - m->load_base`); `base` equals `load_base + min_vaddr` so the original offset could not be reproduced from `base`/`end` alone.
3. **No explicit `talos_jni_trace_flush_to_file()` in `talos_run_cli`.** WHAT: plan said "call `talos_runtime_shutdown`, flush trace/config, and return `rc`". WHY: `jni_m2_shutdown()` already calls `talos_jni_trace_flush_to_file()` as its first action, and shutdown is now unconditional, so the trace is always flushed exactly once. Calling it again would duplicate `[JNI-GEN] wrote ...` output. Config freeing likewise happens inside `talos_runtime_shutdown` (`free_loaded_config`), including on prepare/init failure paths where the old code leaked `tcfg`.
4. **Guest-thread guard restored inside `talos_runtime_shutdown()`; `src/main.c` adds the conditional process-boundary `_exit(rc)`.** WHAT: plan Task 3.2 asked to remove the old `use_m2 && !talos_native_activity_did_exit()` early return. After review, when `opts->use_m2` is set and `talos_native_activity_did_exit()` is false (guest `android_main` thread still alive), shutdown flushes the JNI trace via `talos_jni_trace_flush_to_file()` instead of calling `jni_m2_shutdown()`, skips `so_unload()` (the live guest thread may still be executing guest code), still unwinds M5 -> M4 -> M3 and frees config; `src/main.c` then calls `_exit(rc)` to end the process without running static destructors. WHY: the review found that unconditional `jni_m2_shutdown()` + `so_unload()` after the full M2 path could tear down the JVM and unmap code pages while the guest thread is still running. Normal paths (guest thread exited, M1-only, or prepare/init failure) still perform the complete LIFO shutdown including JNI shutdown and module unload.
5. **`enable_testing()` moved out of `if(TALOS_BUILD_TESTS)` to top level.** WHY: the `talos_cli_help`/`talos_cli_bad_flag` `add_test()` calls live under `if(TALOS_BUILD_CLI)` and must register even if tests are disabled; CMake requires `enable_testing()` in the top-level `CMakeLists.txt`.
6. **Prepare error paths free the loaded config** (`apk_inspect_archive`, SDL engine, `apk_extract_libs_cached`, missing lib dir). WHY: resource hygiene; previously `tcfg` leaked on those returns. No observable output change.
7. **Watchdog snapshot starts at count 0 and publishes each range after its module loads** (old code set `g_trace_mod_count = lib_count` up front with NULL slots until loaded). WHY: plan requirement ("set `g_wd_range_count` last") and avoiding exposure of unloaded slots if SIGALRM fires mid-load. After review the publish/zero stores use `__atomic_store_n(..., __ATOMIC_RELEASE)` and the handler loads with `__atomic_load_n(..., __ATOMIC_ACQUIRE)`.
8. **Plan not archived to `.claude/PRPs/plans/completed/`**; report written as a separate phase-scoped file (`talos-architecture-hardening-phase3-report.md`). WHY: only Phase 3 of 7 is complete.
9. **`ctx->wd_armed` tracks whether `talos_runtime_run()` actually armed SIGALRM** and `disarm_watchdog()` only calls `alarm(0)` when set. WHY: review found unconditional `alarm(0)` in shutdown could cancel an alarm set by an embedding host process when `SO_WATCHDOG` was never enabled.
10. **DT_NEEDED sort calls `talos_sort_libs_by_deps(ctx->extracted_lib_dir, ctx->discovered_libs, ctx->discovered_lib_count)` directly.** WHAT: removed the intermediate `join_path_bounded()` + `full_paths`/basename-rewrite block from the initial implementation. WHY: that block truncated paths into a 512-byte buffer and rewrote basenames back into the 128-byte entries; `talos_sort_libs_by_deps` already joins basenames against the lib dir internally.
11. **Sidecar INI derivation checks for a `.apk`/`.APK` suffix** instead of assuming `strlen(path) >= 4` and unconditionally stripping 4 characters. WHY: review found `strlen - 4` could underflow on short or non-`.apk` paths.
12. **`write_hex_async` is compiled only under `#if defined(__arm__)`.** WHY: it is only referenced by the ARM watchdog handler, so non-ARM builds emitted an unused-function warning. Also added `#include "loader/talos_jni_runtime.hpp"` for `talos_jni_trace_flush_to_file()`.

## Post-Review Fixes

Independent read-only sub-agent code review of the uncommitted Phase 3 diff produced 9 findings; dispositions:

| # | Finding | Disposition |
|---|---|---|
| 1 | Stuck NativeActivity guest thread: shutdown called `jni_m2_shutdown()`/`so_unload()` while guest code could still run | Fixed — guest-thread guard + trace-flush fallback + skipped unload (Deviations #4) |
| 2 | DT_NEEDED sort `full_paths` block could truncate/corrupt long names | Fixed — direct `talos_sort_libs_by_deps()` call (Deviations #10) |
| 3 | Coverage gaps: init stages/run failure, CLI-over-INI precedence, sidecar priority | Fixed — added `test_runtime_lifecycle_stages`, CLI `--lib` + positional `.ini` sub-case, sidecar vs `talos.ini` priority check |
| 4 | Non-atomic watchdog range count publication | Fixed — release store / acquire load (Deviations #7) |
| 5 | `write_hex_async` unused on non-ARM | Fixed — `#if defined(__arm__)` guard (Deviations #12) |
| 6 | Unconditional `alarm(0)` in shutdown could cancel host alarm | Fixed — `ctx->wd_armed` + `disarm_watchdog()` (Deviations #9) |
| 7 | `!opts` check after `memset` ordering / stale `opts` pointers after prepare failure | Fixed null-check ordering (`!ctx` then `memset`, then `!opts`); stale `opts` pointers judged not memory-unsafe (config is embedded in ctx) |
| 8 | Sidecar `strlen - 4` assumption | Fixed — `.apk`/`.APK` suffix check (Deviations #11) |
| 9 | Test temp dirs leak if `TEST_CHECK` aborts | Accepted existing test convention — not changed |

## Issues Encountered

- No compile errors or test failures on the first Release build. One smoke-test fixture (`libgood.so` compiled in a previous `docker run`) was missing in a later container because `/tmp` is ephemeral per container; resolved by compiling the synthetic `.so` inside the same container invocation.
- `--controller-db /tmp/no-such-db.txt` does not make `m5_input_init` fail (missing DB is tolerated), so the M5 init-failure unwind branch was not forced by smoke; M3 and M4 init-failure unwinds were forced and verified. The M5/JNI stage bits are exercised on the normal boot-failure path (`--m5` teardown).

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_runtime_prepare.cpp` | 6 (`test_prepare_default_libs_from_libdir`, `test_prepare_ini_merge_and_order`, `test_prepare_sidecar_ini_detection`, `test_prepare_missing_apk_error`, `test_prepare_missing_libdir_requests_usage`, `test_runtime_lifecycle_stages`) | Default unity libs + `mod_paths`; `--lib` override with verbatim absolute path; profile `default_lib_dir`/`default_libs`; INI `[app]` application, `[libraries] order`, profile-first `[jni.deny]`/`[jni.settings]` merge with typed settings; CLI `--lib` overriding INI order + positional `.ini` pickup; sidecar `game.ini` beating fallback `talos.ini` incl. config release on APK failure; missing APK error; missing lib dir sets `want_usage`; NULL opts rejected; M1-mode init sets only JNI stage, failed run returns 2 and leaves stages intact, shutdown clears stages and is idempotent; forced M3 init failure (`SDL_VIDEODRIVER=talos_no_such_driver`) returns 1 with no stages set and safe no-op shutdown |
| CTest `talos_cli_help` | 1 | `talos-loader --help` exits 0 from build directory |
| CTest `talos_cli_bad_flag` | 1 | `talos-loader --definitely-not-a-flag` exits non-zero (`WILL_FAIL TRUE`) |

## Next Steps
- [x] Code review via `/code-review` (sub-agent review completed; findings fixed)
- [ ] Commit changes
- [ ] Proceed to Phase 4 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 4`
