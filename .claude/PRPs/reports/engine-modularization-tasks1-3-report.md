# Implementation Report: Engine Modularization (Tasks 1–3)

## Summary

Implemented Tasks 1–3 of `engine-modularization.plan.md` on branch `feat/drop-apk-cache-config-runner`:

- **Task 1** — Created C/C++-compatible `include/loader/talos_engine.h` defining `talos_engine_desc_t` (mirrors `egl_backend_desc_t`: static const table, `void *`-typed callbacks) plus lookup API declarations (`talos_engine_find`, `talos_engine_find_mode`, `talos_engine_find_apk_kind`, `talos_engine_default`, `talos_engine_count`, `talos_engine_at`). Appended `M2_RUNTIME_SDL = 3` to `m2_runtime_mode_t` in `include/loader/m2_runtime.h`.
- **Task 2** — Behavior-preserving framework split in `src/jni/android_framework_m2.cpp`:
  - `register_framework_types` no longer registers Unity/Cocos2d-x classes; new `register_unity_framework_types` and `register_cocos2dx_framework_types` own them (declared in `src/jni/android_classes_m2_internal.hpp`).
  - `UnityPlayerActivity.mUnityPlayer` hook moved from `hook_android_framework` to the end of `hook_unity_player`.
  - `m2_instantiate_runtime_objects` split into `m2_instantiate_native_activity`, `m2_instantiate_cocos2dx`, `m2_instantiate_unity` (bodies moved verbatim), with a temporary mode-switch wrapper retained (removed in Task 5).
  - `m2_register_all_classes` in `src/jni/android_classes_m2.cpp` updated to call the new split helpers in the original effective order (interim body; Task 5 replaces it).
- **Task 3** — `git mv`'d engine TUs into packs: `src/engines/unity/android_unity_m2.cpp`, `src/engines/cocos2dx/android_cocos2dx_m2.cpp`, `src/engines/cocos2dx/cocos_text_m2.cpp`, `src/engines/cocos2dx/cocos_text_m2.hpp`, `src/engines/native_activity/native_activity_m2.cpp`. Created empty `src/engines/sdl/` (descriptor arrives in Task 4). Updated `"jni/cocos_text_m2.hpp"` includes to `"engines/cocos2dx/cocos_text_m2.hpp"` in the cocos TU, rasterizer TU and `tests/test_m2_state.cpp`, and updated `CMakeLists.txt` `talos_runtime` source paths.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Large (full plan) | Small for tasks 1–3 (11 files touched) |
| Confidence | High | High — all 13 existing CTest cases pass |
| Files Changed | 25 (full plan) | 11 tracked files (1 CREATE, 5 MOVE, 5 UPDATE) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 1 | Descriptor header + `M2_RUNTIME_SDL` enum | [done] Complete | `include/loader/talos_engine.h`, `include/loader/m2_runtime.h` |
| 2 | Framework split — engine-neutral core phases + split helpers | [done] Complete | `android_framework_m2.cpp`, `android_classes_m2_internal.hpp`, `android_classes_m2.cpp` |
| 3 | Move engine sources to `src/engines/...` | [done] Complete | 5 `git mv`s, include updates, `CMakeLists.txt` source paths |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | `git diff --check` clean; no new compiler warnings from changed files under `-Wall -Wextra`; stale-include grep (`jni/cocos_text_m2\|src/jni/android_unity_m2\|src/jni/android_cocos2dx_m2\|src/jni/native_activity_m2`) → no hits |
| Unit Tests | [done] Pass | Targeted `talos_runtime_tests` + `talos_m2_state_tests` pass after Task 2 and Task 3 |
| Build | [done] Pass | Incremental Release build in `talos-armhf-buster` succeeds; only pre-existing third_party libjnivm header warnings |
| Integration | N/A | Library-internal refactor; full CTest suite acts as regression check |
| Edge Cases | [done] Pass | Full CTest suite: `100% tests passed, 0 tests failed out of 13` |

## Files Changed

| File | Action | Lines |
|---|---|---|
| `include/loader/talos_engine.h` | CREATED | +45 |
| `include/loader/m2_runtime.h` | UPDATED | +2 / -1 (`M2_RUNTIME_SDL = 3`) |
| `src/jni/android_framework_m2.cpp` | UPDATED | split registration/hook/instantiate helpers |
| `src/jni/android_classes_m2_internal.hpp` | UPDATED | +5 decls (split helpers + instantiate thunks) |
| `src/jni/android_classes_m2.cpp` | UPDATED | +2 interim `m2_register_all_classes` calls |
| `src/jni/android_unity_m2.cpp` → `src/engines/unity/android_unity_m2.cpp` | MOVED | no content change |
| `src/jni/android_cocos2dx_m2.cpp` → `src/engines/cocos2dx/android_cocos2dx_m2.cpp` | MOVED + UPDATED | include path |
| `src/jni/cocos_text_m2.cpp` → `src/engines/cocos2dx/cocos_text_m2.cpp` | MOVED + UPDATED | include path |
| `src/jni/cocos_text_m2.hpp` → `src/engines/cocos2dx/cocos_text_m2.hpp` | MOVED | unchanged |
| `src/jni/native_activity_m2.cpp` → `src/engines/native_activity/native_activity_m2.cpp` | MOVED | unchanged |
| `tests/test_m2_state.cpp` | UPDATED | include path |
| `CMakeLists.txt` | UPDATED | `talos_runtime` engine source paths |

## Deviations from Plan

- **Build mount**: the existing `build-armhf/` CMake cache was configured under `/src`, so builds/tests ran with `-v "$PWD":/src -w /src` instead of `/workspace` (same Docker image, no reconfigure needed).
- **Plan not archived**: per the PRP-implement skill the plan would be moved to `completed/`, but only Tasks 1–3 of 9 are implemented; the plan remains in `.claude/PRPs/plans/` for Tasks 4–9.
- No code-level deviations from the task specs.

## Issues Encountered

None.

## Tests Written

Per-task validation only (new tests for the registry/CLI/APK routing are Task 8). Existing suites re-validated:
`talos_runtime_tests`, `talos_m2_state_tests` (after Tasks 2 and 3), plus all 13 CTest cases after Task 3.

## Next Steps

- [ ] Continue with Task 4 (registry, packs header, SDL descriptor, engine descriptors + Unity boot extraction)
- [ ] Code review via `/code-review` after remaining tasks
