# Implementation Report: Talos Architecture Hardening — Phase 4

## Summary
Implemented **Phase 4 only** (loader lifetime and safe unload) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`, then ran two rounds of independent read-only sub-agent code review of the uncommitted diff and fixed every genuine issue they found:

- **Task 4.1**: Added `so_run_fini(so_module *mod)` in `src/loader/so_util.c` (declared in `include/loader/so_util.h`) and called it first in `so_unload()`, before the atexit purge, `unregister_module()` and `munmap()`. `DT_FINI_ARRAY` entries run in reverse order, skipping `0` and `(uintptr_t)-1` sentinels (same sentinel rule as `so_initialize()` for `init_array`), then `DT_FINI` runs. Finalizers are gated by a new `so_module.initialized` flag set at the end of `so_initialize()` and cleared by `so_run_fini()`, so modules that never reached `DT_INIT` are skipped and repeated calls are idempotent (`so_unload()` also ends with `memset(mod, 0, ...)`).
- **Task 4.2**: Added `abi_cxa_atexit_purge_range(uintptr_t lo, uintptr_t hi)` in `src/abi/bionic_dl_unwind.c` (declared in `include/loader/abi_functions.h`). Destructors matching the range by `dso_handle` or `func` pointer are snapshotted in 32-entry batches under `g_cxa_mtx`, marked inactive, compacted (with the vacated tail zeroed), and invoked outside the lock in reverse registration order. After callbacks the registry is re-scanned (bounded to 4 passes with a per-pass invocation budget) so destructors re-registered during a callback are also run/retired; leftover entries after the bound are retired without invocation. `so_unload()` calls it with `[load_base + min_vaddr, load_base + min_vaddr + map_size)` when the module has a real mapping. Existing exact-handle `abi___cxa_finalize()` behavior is unchanged.
- **Task 4.3**: Added `gc_bridge_shutdown()` (`src/loader/gc_bridge.c`, declared in `include/loader/m2_runtime.h`) clearing GC function pointers/flags under `g_gc_mtx` and calling `abi_dlsym_clear_interposers()`. `talos_runtime_shutdown()` calls it inside the `!guest_thread_alive` block before the reverse-order `so_unload()` loop, then logs a warning if `abi_pthread_active_guest_count()` is non-zero. Added `abi_pthread_active_guest_count()` (excludes the calling thread's own slot by address comparison with `tls_current_slot`) and `abi_pthread_reset_registry()` (clears the pthread TLS key, the `tls_current_slot` fallback pointer and the slot table) to `src/abi/bionic_pthread.c` and `include/loader/abi_functions.h`. Documented in `jni_m2_shutdown()` (`src/jni/jni_bridge_m2.cpp`) that M2 owns the dlsym interposer registry. Partial load/resolve failure in `talos_runtime_run()` needs no scrubbing: modules that never reached `so_initialize()` keep `initialized == 0` and `so_unload()` skips their finalizers.
- **Task 4.4**: Created `tests/test_loader_lifetime.cpp` (11 test functions) and registered CTest `talos_loader_lifetime_tests` in `CMakeLists.txt`.
- **Task 4.5 (conditional)**: **Skipped.** No profiling evidence that `talos_lookup_dynlib()` is hot; the plan marks it not required for correctness.

Phases 5–7 were **not** implemented.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Small–Medium (plan metadata: XL overall) | Small–Medium |
| Files Changed | 10 source/header/build files + 1 test file for Phase 4 | 11 files (10 updated, 1 created) |
| Confidence | Not specified | High |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 4.1 | Run ELF finalizers before unmapping | [done] Complete | `so_run_fini()` called first in `so_unload()`; skips `-1` sentinel; gated by `so_module.initialized` (Deviations #4, #5) |
| 4.2 | Purge DSO-scoped `__cxa_atexit` entries before unmapping | [done] Complete | `abi_cxa_atexit_purge_range()` with batched lock-held snapshot/compaction, bounded re-scan passes, calls outside the lock (Deviations #6, Post-Review Fixes #1, #3) |
| 4.3 | Add GC/interposer/thread shutdown contracts | [done] Complete | `gc_bridge_shutdown()`, `abi_pthread_active_guest_count()` (slot-address self exclusion), `abi_pthread_reset_registry()`, `so_module.initialized` (Deviations #3, #8, #9, Post-Review Fixes #2, #5) |
| 4.4 | Add loader lifetime tests | [done] Complete | `tests/test_loader_lifetime.cpp` (11 tests); target links `talos_runtime` (Deviations #1) |
| 4.5 | Hash the dynlib lookup table (conditional) | [skip] Skipped | Conditional task; no profile evidence lookup is hot; explicitly not required for correctness |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release rebuild in `shadowgun-armhf-buster` after second review round: zero first-party warnings/errors (only vendored `third_party/libjnivm` warnings); `git diff --check` clean |
| Unit Tests | [done] Pass | ctest 12/12 passed (Release, 3.98 s after second review round): 11 prior suites + `talos_loader_lifetime_tests` (11/11 test functions, 0.02 s) |
| Build | [done] Pass | `cmake --build build-armhf --parallel 4` rc 0; Debug `build-dbg` target `talos_loader_lifetime_tests` rc 0, zero first-party warnings, prints `ALL TALOS LOADER LIFETIME TESTS PASSED` |
| Integration | [done] Pass | Synthetic armhf `liblifetime.so` smoke (see below) |
| Edge Cases | [done] Pass | Sentinel slots, uninitialized module, degenerate range, re-purge, reverse-order purge, re-registering destructor, bounded self-reregistering destructor, registry compaction, double shutdown, caller-slot exclusion, NULL arguments (see Tests Written) |

Synthetic `.so` lifetime smoke inside `shadowgun-armhf-buster` (Release `build-armhf/talos-loader --lib liblifetime.so /tmp/talos_life`, exit 0, re-run after second review round):
- Fixture: `__attribute__((constructor))` prints `[LIFE] ctor`; `JNI_OnLoad` prints `[LIFE] JNI_OnLoad`, registers `__cxa_atexit(life_atexit, 0, &__dso_handle)` and returns `0x10006`; `__attribute__((destructor))` prints `[LIFE] dtor`.
- Output order: `[M1] Running DT_INIT / DT_INIT_ARRAY...` → `[LIFE] ctor` → `[LIFE] JNI_OnLoad` → `[M1] ... returned 0x10006` → `[M1] PASS...` → `[LIFE] dtor` (DT_FINI_ARRAY, still mapped) → `[LIFE] atexit` (purge of `__cxa_atexit` entry). Each ran exactly once.

## Files Changed

| File | Action | Lines |
|---|---|---|
| `src/loader/so_util.c` | UPDATED | +25 |
| `src/abi/bionic_dl_unwind.c` | UPDATED | +112 |
| `src/loader/talos_runtime.c` | UPDATED | +11 |
| `src/loader/gc_bridge.c` | UPDATED | +16 |
| `src/abi/bionic_pthread.c` | UPDATED | +26 |
| `include/loader/so_util.h` | UPDATED | +4 |
| `include/loader/abi_functions.h` | UPDATED | +4 |
| `include/loader/m2_runtime.h` | UPDATED | +1 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +1 (comment) |
| `CMakeLists.txt` | UPDATED | +12 |
| `tests/test_loader_lifetime.cpp` | CREATED | +345 |

## Deviations from Plan

1. **`talos_loader_lifetime_tests` links `talos_runtime`, not `talos_loader` directly.** WHAT: plan Task 4.4 said "linked to `talos_loader`". WHY: `gc_bridge_shutdown()` lives in `gc_bridge.c`, which is compiled into `talos_runtime`; `talos_runtime` PUBLIC-links `talos_loader` (`talos_abi` + loader objects), so all `so_*`/`abi_*` symbols and include paths remain available. Mirrors the `talos_ndk_tests` / `talos_runtime_tests` targets.
2. **`gc_bridge.c` does not include `loader/abi_functions.h`.** WHAT: plan listed it under IMPORTS. WHY: `gc_bridge_shutdown()` only calls `abi_dlsym_clear_interposers()`, which is declared in `loader/so_util.h` (already included via `loader/m2_runtime.h`); the include would be unused.
3. **`gc_bridge_shutdown()` is called inside the `!guest_thread_alive` block of `talos_runtime_shutdown()`**, immediately before the reverse `so_unload()` loop. WHAT: plan said "before unmapping modules". WHY: the task's own GOTCHA requires clearing interposers only after guest code is stopped; the `guest_thread_alive` path skips `so_unload()` anyway, and clearing interposers there would race a live guest thread inside `dlsym`.
4. **Finalizers are gated by a new `so_module.initialized` flag instead of scrubbing `fini_*` fields in `talos_runtime_run()`.** WHAT: `so_initialize()` sets `mod->initialized = 1` at its end; `so_run_fini()` returns early when `initialized == 0` and clears the flag once finalizers have run. The load/resolve failure branch in `talos_runtime_run()` (which previously nulled `fini_func`/`fini_array`/`fini_array_count` for modules `0..i`) was removed. WHY: `DT_INIT`/`DT_INIT_ARRAY` run only after every module loads, so partially loaded modules must not have finalizers run by shutdown's `so_unload()`; the per-module flag keeps that invariant local to `so_util.c` instead of coupling two translation units, and also covers a failure after `talos_runtime_run` could have initialized some modules.
5. **`so_run_fini()` skips both `0` and `(uintptr_t)-1` entries.** WHAT: plan snippet checked only `if (fn)`. WHY: mirrors `so_initialize()`'s `init_array` loop, which skips `0` and `-1` sentinels; covers test fixture slots `{one, 0, (uintptr_t)-1, two}`.
6. **`abi_cxa_atexit_purge_range()` invokes destructors outside `g_cxa_mtx`, in bounded batches and passes.** WHAT: per call, the registry is drained by up to `CXA_PURGE_MAX_PASSES` (4) passes; each pass snapshots matching entries in `CXA_PURGE_BATCH` (32) entry batches under the lock (mark inactive, compact live entries, zero the vacated tail, update count), unlocks, invokes the batch in reverse registration order, then continues; a pass's invocation budget is the registry size at pass start. After callbacks, later passes pick up entries re-registered into the same range; if the bound is exhausted, remaining in-range entries are retired without invoking. WHY: guest destructors may re-enter `__cxa_atexit`/`__cxa_finalize` or unload another module, so calling them under the lock risks deadlock/reentrancy corruption; a single full-registry stack snapshot is 32 KiB, which exceeds the 16 KiB minimum guest thread stack; and the bound prevents a destructor that always re-registers itself from looping forever, while the retire sweep ensures no entry pointing into about-to-be-unmapped pages survives.
7. **Task 4.5 skipped** (see Tasks Completed) — conditional task, no profiling evidence, explicitly not required for correctness.
8. **`abi_pthread_active_guest_count()` excludes the calling thread's own slot by comparing `&g_slots[i]` with `tls_current_slot`.** WHY: `ensure_current_slot()` lazily creates a `detached=1` slot for the main thread whose TLS destructor never runs; counting it would always report ≥ 1 and emit a spurious shutdown warning. Address comparison (instead of `pthread_equal(g_slots[i].host_thread, pthread_self())`) also avoids reading `host_thread` on a slot that `abi_pthread_create()` has marked active before its trampoline publishes `host_thread`.
9. **`abi_pthread_reset_registry()` clears the pthread-specific key** (`pthread_once(&g_slot_key_once, init_slot_key); pthread_setspecific(g_slot_tls_key, NULL);`) in addition to `memset(g_slots, ...)` and `tls_current_slot = NULL`. WHY: clearing only the TLS fallback pointer would leave a dangling key value pointing at a zeroed slot.
10. **Plan not archived to `.claude/PRPs/plans/completed/`**; report written as a separate phase-scoped file (`talos-architecture-hardening-phase4-report.md`). WHY: only Phase 4 of 7 is complete (same deviation as Phases 1–3).

## Post-Review Fixes

### Review round 1

Independent read-only sub-agent code review of the uncommitted Phase 4 diff produced 4 findings; all were fixed:

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | Medium | `abi_cxa_atexit_purge_range()` unlocked `g_cxa_mtx` while invoking each destructor and resumed a saved descending raw index on the live array; a reentrant/concurrent purge compaction could leave stale active entries above the live count (double execution), and destructors registered during a callback were never scanned | Fixed — snapshot entries under lock, mark inactive + compact + zero tail + update count before unlocking, invoke outside the lock in reverse order (Deviations #6, #8) |
| 2 | Low | Main-thread slot created by `ensure_current_slot()` is `detached=1` and its TLS destructor never runs, so `abi_pthread_active_guest_count()` would permanently report ≥ 1 and warn at shutdown | Fixed — skip the caller's own slot (Deviations #8) |
| 3 | Low | `abi_pthread_reset_registry()` did not clear the current thread's pthread-specific key | Fixed — `pthread_once()` + `pthread_setspecific(g_slot_tls_key, NULL)` before clearing the table (Deviations #9) |
| 4 | Low | Test suite never asserted that `gc_bridge_shutdown()` actually cleared dlsym interposers | Fixed — added `fake_interposer` + `test_gc_bridge_shutdown_clears_interposers` verifying `abi_dlsym(BIONIC_RTLD_DEFAULT, "pthread_create")` returns the fake address before shutdown and the real symbol address (stable across calls) after |

### Review round 2

A second independent read-only sub-agent review of the updated diff produced 5 findings; all were fixed and re-validated:

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | Medium | Residual half of round-1 fix #1: a destructor that re-enters `__cxa_atexit()` for the same module range during the purge registered an entry after the scan; it survived the purge and pointed into pages that `so_unload()` then unmapped | Fixed — purge re-scans the registry in bounded passes (max 4) and retires leftover in-range entries without invoking after the bound (Deviations #6) |
| 2 | Low | `pthread_equal(g_slots[i].host_thread, self)` read `host_thread` for a slot whose `active` flag is published by `abi_pthread_create()` before the trampoline fills `host_thread` (uninitialized `pthread_t` compare, miscount) | Fixed — compare slot address against `tls_current_slot` instead (Deviation #8) |
| 3 | Low | `cxa_dtor_call calls[MAX_CXA_ATEXIT]` put a 32 KiB snapshot on the stack; guest threads can have stacks as small as 16 KiB if shutdown ever runs off-main | Fixed — batched snapshot of `CXA_PURGE_BATCH` (32) entries (512 B stack) (Deviation #6) |
| 4 | Low | Coverage gaps: self-slot exclusion was never exercised (no `abi_pthread_self()` call), and reverse-registration invocation order of purged destructors was untested | Fixed — `test_pthread_active_guest_count_and_reset` now calls `abi_pthread_self()` and asserts count stays 0; added `test_cxa_atexit_purge_range_reverse_order`, `test_cxa_atexit_purge_range_reregister`, `test_cxa_atexit_purge_range_bounded_reregister` |
| 5 | Low | Failure-path finalizer suppression in `talos_runtime_run()` scrubbed `fini_*` fields from another TU, coupling the "DT_INIT only after all modules load" invariant to one call site | Fixed — `so_module.initialized` flag set by `so_initialize()`, checked and cleared by `so_run_fini()`; failure-path loop removed; added `test_so_run_fini_requires_initialized` (Deviations #4) |

Reviewer also confirmed sound: batch/compaction atomicity under `g_cxa_mtx`, callback invocation order, `abi___cxa_finalize()` non-corruption under reentrant compaction, TLS reset sequence, interposer-clear test, `so_unload()` order/range/idempotency, shutdown ordering (`gc_bridge_shutdown()` inside `!guest_thread_alive`, before unload), `g_gc_mtx` → `g_interposer_mtx` lock ordering, headers/CMake flags, and test cleanliness.

## Issues Encountered

- No compile errors or test failures on the first Release or Debug builds, nor after either review round. Release: zero first-party warnings; ctest 12/12. Smoke fixture `.so` must be compiled inside the same `docker run` invocation because `/tmp` is ephemeral per container (same note as Phase 3).
- Re-validation after review round 1: incremental Release rebuild rc 0 (zero first-party warnings), ctest 12/12 passed (3.86 s), Debug rebuild of `talos_loader_lifetime_tests` rc 0 and test pass, synthetic `.so` smoke exit 0, `git diff --check` clean.
- Re-validation after review round 2: incremental Release rebuild rc 0 (zero first-party warnings), ctest 12/12 passed (3.98 s; `talos_loader_lifetime_tests` 0.02 s, 11/11 functions), Debug rebuild of `talos_loader_lifetime_tests` rc 0 and test pass, synthetic `.so` smoke exit 0 with `[LIFE] ctor` / `[LIFE] JNI_OnLoad` / `[LIFE] dtor` / `[LIFE] atexit` once each, `git diff --check` clean.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_loader_lifetime.cpp` | 11: `test_so_unload_runs_finalizers_in_reverse`, `test_so_run_fini_skips_invalid_slots`, `test_so_run_fini_requires_initialized`, `test_cxa_atexit_purge_range`, `test_cxa_atexit_purge_range_reverse_order`, `test_cxa_atexit_purge_range_reregister`, `test_cxa_atexit_purge_range_bounded_reregister`, `test_cxa_atexit_purge_range_compacts`, `test_gc_bridge_shutdown_without_init`, `test_gc_bridge_shutdown_clears_interposers`, `test_pthread_active_guest_count_and_reset` | `so_unload()` reverse `DT_FINI_ARRAY` order then `DT_FINI`, zeroing/idempotent second unload, NULL args; sentinel skipping (`0`, `-1`), second `so_run_fini()` no-op after finalize, uninitialized module finalizers skipped; atexit purge by handle range, func-pointer match for NULL handle, out-of-range untouched, degenerate range, double purge, reverse-registration invocation order, destructor re-registering an in-range destructor, self-re-registering destructor bounded pass + retire; registry-full compaction reclaiming slots; `gc_bridge_shutdown()` without init and twice; shutdown clearing dlsym interposers (fake interposer then real `pthread_create` resolution); guest thread slot count with main-thread own-slot exclusion (`abi_pthread_self()`), create/join count, and registry reset |
| CTest `talos_loader_lifetime_tests` | 1 executable test | Runs all 11 functions above (Release and Debug verified) |

## Next Steps
- [x] Code review via `/code-review` (two sub-agent review rounds completed; all 9 findings fixed and re-validated)
- [ ] Commit Phase 4 changes
- [ ] Proceed to Phase 5 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 5`
