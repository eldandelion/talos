# Implementation Report: Talos Architecture Hardening — Phase 5

## Summary
Implemented **Phase 5 only** (M2 state ownership and JNI structure) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`, then ran one round of independent read-only sub-agent code review of the uncommitted diff and fixed every genuine issue found:

- **Task 5.1**: Completed `M2RuntimeState` reset. Deleted `static jint g_build_sdk_int = 23;`; `Build.VERSION.SDK_INT` now binds directly to `&m2_runtime_state().build_sdk_int`. `m2_runtime_reset_state()` clears all path fields (`lib_dir`, `apk_path`, `obb_path`, `data_dir`, `assets_dir`, `files_dir`, `cache_dir`, `ext_files_dir`, `ext_cache_dir`), restores `runtime_mode = M2_RUNTIME_UNITY` and all existing defaults/atomics/shared_ptrs/callbacks, calls `reset_m2_class_globals()`, and clears `prefs_buckets` under `prefs_mtx` while holding `prefs_io_mtx` (io → prefs order). `reset_m2_class_globals()` now also restores all scalar Android constant globals (`g_context_*`, `g_pm_*`, `g_am_*`, `g_mr_*`, `g_cm_*`, `g_wmlp_*`, `g_ai_orient_*`, `g_ke_*`) to their initializer values in addition to `.reset()`-ing all shared_ptr strings and `g_unity_current_activity`. Created `tests/test_m2_state.cpp` (5 test functions) and CTest target `talos_m2_state_tests` linked to `talos_runtime`.
- **Task 5.2**: Created `src/jni/jni_vm_common.hpp/.cpp` with `JniVmHook`, `jni_vm_create(JniVmHook)` (`new jnivm::VM(true, false)`, `AddHook(std::move(hook))`, `initialize()`) and `jni_vm_destroy(std::unique_ptr<jnivm::VM> &)`. `src/stubs/jni_bridge_m1.cpp` and `src/jni/jni_bridge_m2.cpp` now use the shared helper; each still owns its own VM instance and shutdown remains idempotent. `jni_vm_common.cpp` is compiled into `talos_loader` (PUBLIC-linked into `talos_runtime`).
- **Task 5.3**: Mechanically split the 2,589-line `android_classes_m2.cpp` into:
  - `src/jni/android_classes_m2_internal.hpp` — shared helpers (`make_jobj`/`make_jstr`/`str_or`), shared java.lang/util proxy structs, `extern` declarations of all shared globals, registration/hook phase declarations, and `find_method_relaxed`/`find_field_relaxed` declarations.
  - `src/jni/java_lang_m2.cpp` — java.lang/util proxy structs, `register_java_lang_types`, `hook_java_lang_and_util`.
  - `src/jni/android_framework_m2.cpp` — prefs helpers, Android framework proxy structs, shared globals + `init_static_strings`/`reset_m2_class_globals`, `register_framework_types`, `hook_android_framework`, `find_method_relaxed`/`find_field_relaxed`, `hook_unity_player`, `m2_instantiate_runtime_objects`, `m2_create_surface_obj`/`m2_create_input_event_obj`, and the three state getters needing complete framework types.
  - `src/jni/android_unity_m2.cpp` — Unity/Mojang proxy structs, `register_unity_core_types`, `hook_unity_core`, `talos_jni_get_unity_player`.
  - `src/jni/android_classes_m2.cpp` — now 133 lines: `m2_runtime_state`, `m2_runtime_reset_state`, `m2_is_denied_class_probe`, `m2_find_registered_native`, `m2_send_unity_message`, and `m2_register_all_classes` calling phase functions in the original order.
  New `.cpp` files added to `talos_runtime` in `CMakeLists.txt`.
- **Task 5.4**: `jni_bridge_m2.cpp` now captures `int installed = talos_jni_runtime_register_hooks(...)`; prints `[JNI-HOOK] WARN: installed %d of %zu configured hook(s)` when `installed < 0 || (size_t)installed != cfg->jni_hook_count`; returns `-1` from `jni_m2_init` only when `installed < 0` (after `jni_m2_shutdown()` cleanup); partial installs remain non-fatal. Added `test_partial_jni_hook_install_warns_and_boots` to `tests/test_m2_boot.cpp` (one valid static-method hook + one invalid empty-member hook; captures stderr and checks the caller warning; verifies boot succeeds and the valid hook returns its configured value).

Phases 1–4 and 6–7 were **not** modified.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Medium (plan metadata: XL overall) | Medium |
| Files Changed | 5 updated + 5 created + 1 test (plan Files to Change table) | 5 updated + 7 created (incl. report files excluded) |
| Confidence | Not specified | High |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 5.1 | Complete `M2RuntimeState` reset | [done] Complete | All 9 paths cleared, `runtime_mode` restored, all scalars/strings/prefs reset under locks; `g_build_sdk_int` removed; `tests/test_m2_state.cpp` (5 tests) + CTest target (Deviations #5, #8) |
| 5.2 | Share M1/M2 jnivm VM lifecycle | [done] Complete | `jni_vm_common.hpp/.cpp`; M1/M2 use `jni_vm_create`/`jni_vm_destroy`; separate VMs; shutdown idempotent (Deviation #6) |
| 5.3 | Split `android_classes_m2.cpp` by responsibility | [done] Complete | Mechanical split into internal header + 3 TUs; core TU 133 lines; registration/hook order preserved; CMake updated (Deviations #1–#4) |
| 5.4 | Propagate JNI hook registration failures | [done] Complete | Caller warning + fatal only on `installed < 0`; partial install test added in `test_m2_boot.cpp` (Deviations #7, #8) |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release clean rebuild in `shadowgun-armhf-buster`: zero first-party warnings/errors (only vendored `third_party/libjnivm` warnings); `git diff --check` clean. Full Debug build has one pre-existing warning in `src/loader/talos_runtime.c:572` (`-Wformat-truncation`, Phase 3 code, untouched) |
| Unit Tests | [done] Pass | Release ctest **13/13 passed** (5.16 s): 12 prior suites + `talos_m2_state_tests` (0.13 s, 5/5 functions); `talos_runtime_tests` includes new partial-hook test; `talos_apk_config_tests` hook roundtrip still passes. Debug ctest 13/13 passed (6.02 s) |
| Build | [done] Pass | Release `cmake --build build-armhf --clean-first --parallel 4` rc 0; Debug `build-dbg` rebuild rc 0; both test binaries (Release/Debug) build clean |
| Integration | [done] N/A | No synthetic binary smoke required by Phase 5; M2 boot/hook paths covered by `talos_runtime_tests`, `talos_m2_state_tests`, `talos_apk_config_tests`, `talos_graphics_tests`, `talos_audio_tests`, `talos_input_tests`, `talos_ndk_tests` |
| Edge Cases | [done] Pass | Reset before init, repeated init/shutdown cycles, re-init without shutdown, double shutdown, live SDK_INT hook before/after reset, NULL env registration no-op, class-global scalar/string audit, partial hook install warning + boot, missing-member hook skip |

## Files Changed

| File | Action | Lines |
|---|---|---|
| `src/jni/android_classes_m2.cpp` | UPDATED (rewritten by split) | 133 final (was 2589; -2467 net diff) |
| `src/jni/android_classes_m2_internal.hpp` | CREATED | 306 |
| `src/jni/java_lang_m2.cpp` | CREATED | 293 |
| `src/jni/android_framework_m2.cpp` | CREATED | 1861 |
| `src/jni/android_unity_m2.cpp` | CREATED | 137 |
| `src/jni/jni_vm_common.hpp` | CREATED | 16 |
| `src/jni/jni_vm_common.cpp` | CREATED | 14 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +15 / -2 |
| `src/stubs/jni_bridge_m1.cpp` | UPDATED | +4 / -6 |
| `tests/test_m2_boot.cpp` | UPDATED | +74 |
| `tests/test_m2_state.cpp` | CREATED | 371 |
| `CMakeLists.txt` | UPDATED | +16 |

## Deviations from Plan

1. **Shared java.lang/util proxy structs moved into `android_classes_m2_internal.hpp` at global scope.** WHAT: 16 foundation structs (`JavaClassLoader`, `JavaServiceConnection`, `JavaLog`, `JavaBoolean`, `JavaNumber`, `JavaInteger`, `JavaFloat`, `JavaRunnable`, `JavaFile`, `JavaIterator`, `JavaSet`, `JavaList`, `JavaArrayList`, `JavaMapEntry`, `JavaMap`, `JavaHashMap`) plus `make_jobj`/`make_jstr`/`str_or` live in the internal header rather than `java_lang_m2.cpp`. WHY: framework and unity TUs reference these types directly (e.g. `JavaMap` in ReflectionHelper/UnityWebRequest hooks, `JavaList`/`JavaFile` in framework hooks); libjnivm class proxy identity requires one type definition visible to all TUs.
2. **`JavaContext`, `JavaActivity`, `JavaApplicationErrorReport` moved from the anonymous namespace to global scope in `android_framework_m2.cpp`.** WHAT: definition of `JavaContext` and `JavaActivity` is no longer internal-linkage. WHY: the internal header forward-declares `struct JavaActivity;` at global scope for `extern std::shared_ptr<JavaActivity> g_unity_current_activity` and `M2RuntimeState`'s public `activity`/`unity_player` types; keeping them in an anonymous namespace created two distinct types (compile ambiguity) and would make `JavaUnityPlayerActivity` derive from an internal-linkage base. All other framework structs and prefs helpers remain in the anonymous namespace.
3. **Shared globals/functions are external instead of `static`.** WHAT: all `g_*` Android constant globals, `init_static_strings`, `reset_m2_class_globals`, the `register_*`/`hook_*`/`m2_instantiate_runtime_objects` phases, and `find_method_relaxed`/`find_field_relaxed` are declared `extern`/prototypes in the internal header and defined (without `static`) in `android_framework_m2.cpp`; `find_*_relaxed` remain internal to the M2 TUs (not in the public `.hpp`). WHY: required by cross-TU declarations/shared state per Task 5.3 GOTCHA.
4. **Hook/registration split layout.** WHAT: `hook_unity_player` was split out of the original `hook_unity_core` monolith; `m2_instantiate_runtime_objects`, `m2_create_surface_obj`, `m2_create_input_event_obj` live in `android_framework_m2.cpp`; prefs helpers also live there. WHY: they need complete framework types (`JavaActivity`, `JavaSurface`, `JavaKeyEvent`, `JavaMotionEvent`, `JavaSharedPreferences`) and prefs helpers; `m2_register_all_classes` in `android_classes_m2.cpp` calls `init_static_strings → register_java_lang_types → register_framework_types → register_unity_core_types → hook_java_lang_and_util → hook_android_framework → hook_unity_player → hook_unity_core → m2_instantiate_runtime_objects`, preserving the original type-registration then hook then instantiation order exactly.
5. **Three state getters placed in `android_framework_m2.cpp` instead of `android_unity_m2.cpp`.** WHAT: `m2_get_activity_obj`, `m2_get_activity_global_ref`, `m2_get_unity_player_obj` were moved to the framework TU; `talos_jni_get_unity_player` remains in `android_unity_m2.cpp` and calls `m2_get_unity_player_obj()` via the public `.hpp`. WHY: those three require complete `JavaUnityPlayerActivity`, `JavaUnityPlayer`, and `JavaActivity` definitions to static-cast to `std::shared_ptr<jnivm::Object>`; incomplete types in the unity TU caused compile errors.
6. **`jni_vm_common.cpp` compiled into `talos_loader`, not `talos_runtime`.** WHAT: CMake adds it to `talos_loader` sources. WHY: `jni_bridge_m1.cpp` lives in `talos_loader`; `talos_runtime` PUBLIC-links `talos_loader`, so both bridges resolve the helper without duplicating object definitions.
7. **Fatal hook-registration path calls `jni_m2_shutdown()` before returning `-1`.** WHAT: added cleanup before the `installed < 0` return in `jni_m2_init`. WHY: VM and state are already created at that point; shutdown restores clean state and avoids leaking the VM on a fatal error.
8. **Additional tests beyond the plan text.** WHAT: `test_m2_state.cpp` includes a full `reset_m2_class_globals` scalar/string audit (`test_reset_m2_class_globals_audit`) and a repeated `jni_m2_init`/`jni_m2_shutdown` + double-init cycle test (`test_repeated_jni_init_shutdown_cycles`); the partial-hook test was placed in `tests/test_m2_boot.cpp` (unit boot suite) rather than a CLI test. WHY: directly covers Task 5.1's "audit `reset_m2_class_globals` against every static global" and Task 5.2's "init/shutdown twice cleanly" validation requirements; plan allowed a CLI **or** unit case for Task 5.4.
9. **Mechanical-split compile fixes applied immediately after the move.** WHAT: added missing `#include "loader/abi_functions.h"` to `android_framework_m2.cpp` (needed by `abi_dlopen`/`abi_dlclose`/`abi_dlerror`), and added `#include <cstdlib>` after review (original file relied on transitive includes for `atoi`/`strtol`/`strtof`). WHY: original single TU got these via its old include block; the split TUs must be self-sufficient.
10. **Plan not archived to `.claude/PRPs/plans/completed/`**; report written as a separate phase-scoped file (`talos-architecture-hardening-phase5-report.md`). WHY: only Phase 5 of 7 is complete (same deviation as Phases 1–4).

## Post-Review Fixes

### Review round 1

Independent read-only sub-agent code review of the uncommitted Phase 5 diff confirmed the split is mechanically equivalent (all 73 proxy structs byte-identical, 72 `GetClass` registrations and hook order match HEAD) and produced 3 minor findings plus 2 observations; genuine issues were fixed:

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | Minor | `android_framework_m2.cpp` dropped `#include <cstdlib>` from the original block while using `atoi`/`strtol`/`strtof` | Fixed — added `<cstdlib>` to the include block |
| 2 | Minor | `JavaActivity` (external linkage after split) derived from anonymous-namespace `JavaContext`; linkage drift across global `JavaActivity`/`JavaApplicationErrorReport` | Fixed — moved `JavaContext`, `JavaActivity`, `JavaApplicationErrorReport` to global scope (derivation is now external → external; no `-Wsubobject-linkage`) |
| 3 | Minor | `m2_runtime_reset_state()` cleared path strings without `prefs_io_mtx` while prefs load/save read `s.data_dir` under `prefs_io_mtx` (theoretical shutdown race) | Fixed — reset now holds `prefs_io_mtx` for its full body (including `prefs_mtx` for `prefs_buckets.clear()`), matching the io → prefs lock order used by prefs helpers |
| 4 | Minor (not fixed) | Stale OBB root in ABI module when re-init runs without OBB (`abi_set_obb_root("")` ignores empty paths) | Pre-existing ABI-module behavior outside Phase 5 scope; noted for follow-up (state field itself is cleared by reset) |
| 5 | Minor (not fixed) | `jni_m2_trace_enable` state is not cleared by `jni_m2_shutdown()` (trace flush only) | Pre-existing tracing behavior, unchanged by Phase 5; out of scope |

Reviewer also confirmed sound: no missing resets, exact `[JNI-HOOK]` warning format and non-fatal partial installs, cleanup on fatal path, CMake test target parity with existing suites, separate M1/M2 VM instances, and no link-contract changes.

## Issues Encountered

- Task 5.3 split produced three compile-error categories on the first build, all fixed before running tests:
  1. `android_unity_m2.cpp`: the three state getters failed to convert incomplete `JavaUnityPlayerActivity`/`JavaUnityPlayer` shared_ptrs to `std::shared_ptr<jnivm::Object>` — moved them to `android_framework_m2.cpp` (Deviation #5).
  2. `android_framework_m2.cpp`: `abi_dlopen`/`abi_dlclose`/`abi_dlerror` undeclared — added `#include "loader/abi_functions.h"`.
  3. `JavaActivity` ambiguous between internal-header global forward declaration and anonymous-namespace definition (cascading errors on `JavaUnityPlayerActivity`/`JavaNativeActivity`) — moved `JavaActivity` (and `JavaContext`) to global scope (Deviation #2).
- Container `ctest --test-dir` is unsupported by the old CMake in `shadowgun-armhf-buster`; used `cd build-armhf && ctest --output-on-failure` (same as prior phases).
- Full Debug build emits one pre-existing first-party warning at `src/loader/talos_runtime.c:572` (`%s` directive truncation in a 64-byte region); Release has zero first-party warnings. File untouched by Phase 5.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_m2_state.cpp` | 5: `test_reset_before_init_is_safe`, `test_reset_state_restores_all_fields`, `test_reset_m2_class_globals_audit`, `test_sdk_int_hook_tracks_state`, `test_repeated_jni_init_shutdown_cycles` | Reset before init twice + defaults; mutation of all 9 paths, `runtime_mode`, strings/ints/display/gamepad/device/build fields, `build_sdk_int = 99`, extra settings/denies, atomics, `native_activity`, 5 callbacks, prefs buckets under lock → full defaults; audit of all 24 scalar class globals + 26 shared_ptr strings + `g_unity_current_activity` via `reset_m2_class_globals()` and `m2_runtime_reset_state()`; `m2_register_all_classes(nullptr)` no-op; live `Build.VERSION.SDK_INT` follows `build_sdk_int` (99 → 23 after reset); singletons/getters/global ref/playerprefs seed populated and cleared by reset; repeated `jni_m2_init`/`jni_m2_shutdown` cycles with state mutation between cycles, idempotent double shutdown, and double-init-without-shutdown clean teardown |
| `tests/test_m2_boot.cpp` (added) | 1: `test_partial_jni_hook_install_warns_and_boots` (+ `make_partial_hook` helper) | Config with one valid static-method hook (`com/example/PartialHooks#partialInt()I = 77`) and one invalid hook (empty `member_name`): stderr capture asserts `[JNI-HOOK] WARN: installed 1 of 2 configured hook(s)` and `skipping hook #1`; `jni_m2_init` returns 0; valid hook is resolvable/callable and returns 77 |
| CTest `talos_m2_state_tests` | 1 executable test | Runs all 5 state test functions above (Release and Debug verified) |

## Next Steps
- [x] Code review via `/code-review` (one sub-agent review round completed; 3 findings fixed and re-validated, 2 pre-existing out-of-scope items noted)
- [ ] Commit Phase 5 changes
- [ ] Proceed to Phase 6 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 6`
