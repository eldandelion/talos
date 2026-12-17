# Implementation Report: Engine Modularization (Tasks 4–5)

## Summary

Implemented Tasks 4–5 of `engine-modularization.plan.md` on branch `feat/drop-apk-cache-config-runner`:

- **Task 4** — Created the engine registry seam and all four static descriptors:
  - `src/engines/talos_engine_packs.hpp` — `extern const talos_engine_desc_t` declarations for the four packs.
  - `src/engines/talos_engine_registry.cpp` — static table (`unity`, `native_activity`, `cocos2dx`, `sdl`) + `talos_engine_find` / `find_mode` / `find_apk_kind` / `default` / `count` / `at`.
  - `src/engines/sdl/sdl_engine_m2.cpp` — metadata-only SDL descriptor (`boot == NULL`, `default_activity = "org/libsdl/app/SDLActivity"`).
  - `src/engines/unity/android_unity_m2.cpp` — moved copy of `new_jstr`, `clear_pending_jni_exception`, `find_module_by_name_or_symbol`; moved `m2_send_unity_message` (deleted from `android_classes_m2.cpp`); extracted `unity_engine_boot` from the inline path in `jni_bridge_m2.cpp` with the planned transforms (`env.get()` → `env`, `m2_set_rendered_frames(...)`, `gc_bridge_is_initialized()` for GC verification); appended `unity_register_classes` / `unity_hook_classes` / `unity_instantiate` thunks and `g_unity_engine_desc`.
  - `src/engines/cocos2dx/android_cocos2dx_m2.cpp` — thunks + `g_cocos2dx_engine_desc` (boot = `talos_boot_cocos2dx`, `auto_select = 1`).
  - `src/engines/native_activity/native_activity_m2.cpp` — `native_activity_instantiate` thunk + `g_native_activity_engine_desc` (boot = `talos_boot_native_activity`, `auto_select = 1`).
  - `CMakeLists.txt` — added `talos_engine_registry.cpp` and `sdl/sdl_engine_m2.cpp` to `talos_runtime`.
- **Task 5** — Switched core orchestration to descriptor lookups:
  - `src/jni/jni_bridge_m2.cpp` — `jni_m2_init` validates `runtime_mode` via `talos_engine_find_mode` before shutdown/state setup (`[M2] FAIL: unknown runtime_mode %d`), default activity comes from `engine->default_activity`; inline Unity boot replaced by `engine->boot` dispatch with `no engine descriptor` / `no runtime boot implementation` failure guards; removed moved `new_jstr` / `clear_pending_jni_exception`, the now-unused `has_gc` local and `jni_onload_fn` typedef.
  - `src/jni/android_classes_m2.cpp` — `m2_register_all_classes` gates `register_classes` / `hook_classes` through the active engine descriptor; `m2_instantiate_runtime_objects` now lives here and dispatches through `engine->instantiate`; removed moved `m2_send_unity_message`.
  - `src/jni/android_framework_m2.cpp` — deleted the interim `m2_instantiate_runtime_objects` mode-switch wrapper (the three `m2_instantiate_*` bodies stay).

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Large (full plan) | Medium for tasks 4–5 (10 files touched) |
| Confidence | High | High — all 13 existing CTest cases pass |
| Files Changed | 25 (full plan) | 10 (3 CREATE, 7 UPDATE) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 4 | Registry, packs header, SDL descriptor, engine descriptors + Unity boot extraction | [done] Complete | Build clean; `talos_runtime_tests` + `talos_m2_state_tests` pass |
| 5 | Switch core orchestration to descriptors | [done] Complete | Build clean; full 13/13 CTest suite passes |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Zero project-source warnings from `-Wall -Wextra`; no stale moved-include hits; remaining `M2_RUNTIME_*` branches in core are only `talos_runtime.c`/`talos_cli.c` (Tasks 6–7 scope) plus the allowed state-reset/header defaults; core SDL refs only `apk_inspect.c` detection (intentionally unchanged) and the old `talos_runtime.c` rejection block (Task 6 scope) |
| Unit Tests | [done] Pass | Targeted suites after Task 4 and Task 5; full `ctest`: 13/13 passed |
| Build | [done] Pass | Incremental Release build in `talos-armhf-buster` succeeds (arm/v7) |
| Integration | N/A | Library-internal refactor; full CTest suite acts as regression check |
| Edge Cases | [done] Pass | Unknown-mode rejection path, SDL no-boot rejection path and per-mode init defaults exercised by existing suites + new code paths compile/link cleanly |

## Files Changed

| File | Action | Lines |
|---|---|---|
| `src/engines/talos_engine_packs.hpp` | CREATED | +11 |
| `src/engines/talos_engine_registry.cpp` | CREATED | +46 |
| `src/engines/sdl/sdl_engine_m2.cpp` | CREATED | +18 |
| `src/engines/unity/android_unity_m2.cpp` | UPDATED | +312 |
| `src/engines/cocos2dx/android_cocos2dx_m2.cpp` | UPDATED | +33 |
| `src/engines/native_activity/native_activity_m2.cpp` | UPDATED | +22 |
| `src/jni/android_classes_m2.cpp` | UPDATED | +10 / -23 |
| `src/jni/android_framework_m2.cpp` | UPDATED | -12 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +17 / -231 |
| `CMakeLists.txt` | UPDATED | +2 |

## Deviations from Plan

- **Build mount**: as in Tasks 1–3, the existing `build-armhf/` CMake cache was configured under `/src`, so builds/tests ran with `-v "$PWD":/src -w /src` instead of `/workspace` (same Docker image, no reconfigure needed).
- **Unused typedef cleanup**: removed the `jni_onload_fn` typedef from `jni_bridge_m2.cpp` (moved to the unity pack with the boot body); it became unused after the Unity boot extraction and is not referenced elsewhere in the file.
- **`has_gc` local removed**: per the task's "remove any locals that become unused" instruction; the IL2CPP GC-bridge detection block (`find_module_by_name_or_symbol` → `gc_bridge_init`) is retained unchanged otherwise.
- **Plan not archived**: only Tasks 4–5 of 9 are implemented; the plan remains in `.claude/PRPs/plans/` for Tasks 6–9.
- No other code-level deviations from the task specs.

## Issues Encountered

None.

## Tests Written

Per-task validation only (new tests for the registry/CLI/APK routing are Task 8). Existing suites re-validated:
`talos_runtime_tests`, `talos_m2_state_tests` (after Task 4), `talos_runtime_tests`, `talos_graphics_tests`, `talos_ndk_tests`, `talos_m2_state_tests` (after Task 5), plus all 13 CTest cases after Task 5.

## Next Steps

- [ ] Continue with Task 6 (`talos_runtime.c` registry integration)
- [ ] Then Task 7 (CLI `--engine`), Task 8 (tests), Task 9 (docs)
- [ ] Code review via `/code-review` after remaining tasks
