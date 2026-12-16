# Implementation Report: Cocos2d-x Runtime Support (Tasks 1–9)

## Summary
Implemented the Cocos2d-x runtime foundation for Talos through Task 9 of `cocos2dx-runtime-support.plan.md`:

- NDK asset JNI entrypoints (`AAssetManager_fromJava`, `AAsset_openFileDescriptor`).
- Android framework extensions: public shared-prefs accessors, `JavaAssetManager` proxy, `Context.getAssets()`, `JavaCocos2dxActivity` proxy, `hook_cocos2dx_framework`, and Cocos2d-x runtime object instantiation branch.
- Internal declarations and registration phase wiring (`register_cocos2dx_types`, `hook_cocos2dx`).
- New `src/jni/android_cocos2dx_m2.cpp` with Cocos2d-x proxy types, Java bridge hooks, and `talos_boot_cocos2dx` host EGL/frame loop.
- JNI bridge dispatch for `M2_RUNTIME_COCOS2DX` and Cocos default activity class.
- CMake source registration and `--help` usage text updates.
- New unit tests for Cocos2d-x state/hooks, init defaults, invalid-module rejection, and a synthetic mock-module M2 frame loop.
- Task 9: extended CLI mode-transition, runtime-prepare Cocos2d-x INI routing, APK engine-detection precedence, and NDK asset fd tests.

Tasks 10–11 (docs, full HCR validation sweep) were not part of the requested scope and remain pending; the plan is intentionally **not** archived.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Large | Large |
| Confidence | — | High |
| Files Changed | 8 for Tasks 1–7 | 10 (Tasks 1–8: 7 updated, 1 created, 2 test files updated) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 1 | Add NDK asset manager JNI entrypoints | [done] Complete | Added `ndk_AAssetManager_fromJava` and `ndk_AAsset_openFileDescriptor` after `ndk_AAsset_close`; registered in `k_ndk_m1` before `AAssetManager_open`. |
| 2 | Extend Android framework proxies and shared-prefs accessors | [done] Complete | Added `m2_prefs_*` wrappers, `JavaAssetManager`, `JavaContext::getAssets`, `JavaCocos2dxActivity`, registration/hook wiring, `hook_cocos2dx_framework`, Cocos instantiation branch. |
| 3 | Declare internal prefs and Cocos2d-x APIs | [done] Complete | Declarations added after phase prototypes in `android_classes_m2_internal.hpp`. |
| 4 | Wire Cocos registration/hook phases into class registration | [done] Complete | `m2_register_all_classes` now calls `register_cocos2dx_types` before hooks and `hook_cocos2dx` before instantiation. |
| 5 | Create Cocos2d-x runtime translation unit | [done] Complete | Created `src/jni/android_cocos2dx_m2.cpp` (629 lines) per plan. |
| 6 | Wire JNI bridge dispatch and default activity | [done] Complete | Added internal-header include, Cocos default activity fallback, `M2_RUNTIME_COCOS2DX` dispatch to `talos_boot_cocos2dx`. |
| 7 | Add new TU to CMake and update CLI help | [done] Complete | Added source to `talos_runtime`; updated `--m2` text and added `--cocos2dx` help line. Deviated — also linked `talos_graphics` into `talos_runtime` (see Deviations). |
| 8 | Extend M2 state and M2 boot tests | [done] Complete | Added `test_cocos2dx_state_and_hooks` + `test_cocos2dx_init_defaults` (state) and `test_cocos2dx_boot_rejects_invalid_modules` + `test_cocos2dx_boot_loop_m2` (boot). Deviated — added internal-header include and leading-NUL mock string table (see Deviations). |
| 9 | Extend CLI, runtime-prepare, APK-config, and NDK tests | [done] Complete | Extended `test_mode_transitions` (last-flag-wins `--cocos2dx`/`--native-activity`), added `test_prepare_cocos2dx_ini_routing`, added engine-detection cases (i)–(k) to `test_axml_utf8_and_utf16_manifest`, and extended `test_asset_manager_and_config` with `AAssetManager_fromJava` + `AAsset_openFileDescriptor` fd checks. Existing test counts preserved (`all 8 tests passed`, `all 7 tests passed`). |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Zero warnings from modified test TUs (`-Wall -Wextra`); pre-existing libjnivm header warnings unchanged. Release + Debug builds clean. |
| Unit Tests | [done] Pass | 4 new tests (2 state, 2 boot) pass. Task 9 extended 4 existing suites (CLI, runtime prepare, APK config, NDK assets). Full CTest: 13/13 in Release and Debug. |
| Build | [done] Pass | Release and Debug full builds succeed in `talos-armhf-buster` (linux/arm/v7). |
| Integration | [done] Pass (M3 smoke) | HCR APK smoke on M3: `JNI_OnLoad -> 0x00010004`, EGL 1.4 M3 init, `nativeSetPaths`, `nativeInit`, 3 nativeRender frames (swaps=3 draws=8), `[M5] PASS: Cocos2d-x boot + 3 live GLES frame(s) succeeded`. Mock-module M2 loop test also passes. |
| Edge Cases | [done] Partial (Tasks 8–9 scope) | Covered: null/empty/cfg-less module rejection, `JNI_OnLoad` 1.4 acceptance, softfp touch float exactness, multi-touch MOVE array contents, key DOWN dispatch, `nativeSetPaths` APK path, 3-frame loop with swap/render counters, lifecycle resume/pause, no Unity `playerprefs` seeding; Task 9 adds last-flag-wins CLI mode transitions, Cocos INI routing/dimension propagation, engine-detection precedence (Unity > Cocos dex marker), and NDK asset fd extraction. Remaining plan edge-case items live in Tasks 10–11. |

Additional checks:
- `talos-loader --help` lists `--cocos2dx` and updated `--m2` description.
- HCR M2 smoke (`--m2 --cocos2dx`) currently fails at module load with pre-existing missing `glUniform2f` in the M2 headless GLES stub (`src/stubs/egl_gles_headless_m2.c` only defines `glUniform2fv`); unrelated to Tasks 1–9. Note for Task 11 follow-up.

## Files Changed

| File | Action | Lines |
|---|---|---|
| `src/stubs/ndk_stubs_m1.c` | UPDATED | +32 |
| `src/jni/android_framework_m2.cpp` | UPDATED | +135 |
| `src/jni/android_classes_m2_internal.hpp` | UPDATED | +17 |
| `src/jni/android_classes_m2.cpp` | UPDATED | +2 |
| `src/jni/android_cocos2dx_m2.cpp` | CREATED | +629 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +6 |
| `CMakeLists.txt` | UPDATED | +2 / -1 |
| `src/loader/talos_app.c` | UPDATED | +2 / -1 |
| `tests/test_m2_state.cpp` | UPDATED | +147 |
| `tests/test_m2_boot.cpp` | UPDATED | +275 |
| `tests/test_cli.cpp` | UPDATED | +13 |
| `tests/test_runtime_prepare.cpp` | UPDATED | +29 |
| `tests/test_apk_config.cpp` | UPDATED | +39 |
| `tests/test_ndk_runtime.cpp` | UPDATED | +18 |

Pre-existing 11 prerequisite edits were left untouched; `Testing/` and `savedata/` remain unmodified.

## Deviations from Plan

1. **CMake link dependency** — WHAT: `target_link_libraries(talos_runtime PUBLIC talos_loader talos_graphics)` (was `talos_loader` only). WHY: the new Cocos2d-x TU calls `m3_graphics_lookup_proc` / `m3_graphics_get_swap_count` / `m3_graphics_get_draw_count`; test executables that link only `talos_runtime` failed to link with undefined references. Linking `talos_graphics` to `talos_runtime` resolves all consumers (`talos-loader` and tests) transitively.
2. **No plan archive** — tasks 9–11 remain; plan left at `.claude/PRPs/plans/cocos2dx-runtime-support.plan.md`.
3. **`tests/test_m2_boot.cpp` internal header include** — WHAT: added `#include "jni/android_classes_m2_internal.hpp"`. WHY: `talos_boot_cocos2dx` is declared only in the internal header, not in `android_classes_m2.hpp` or `m2_runtime.h`; the plan's IMPORTS list omitted it.
4. **Mock string table leading NUL** — WHAT: initialized the fake dynstr as `std::string strtab(1, '\0')` before `add_fake_cocos_sym`. WHY: `so_symbol()` skips entries with `st_name == 0`; without a leading NUL the first fake symbol would be ignored (plan GOTCHA requirement).
5. **Extra MOVE array assertions** — WHAT: the mock boot test additionally records and asserts `g_cocos_move_id/x/y` from the `nativeTouchesMove` arrays. WHY: verifies float array contents round-trip, not just array length as in the plan snippet.

## Issues Encountered

1. **Link failure after adding new TU** — `undefined reference to m3_graphics_lookup_proc` etc. in test executables. Resolved via CMake dependency added above (Task 7).
2. **HCR M2 smoke blocker (pre-existing, out of scope)** — `[so_resolve] UNRESOLVED symbol ... libgame.so: glUniform2f (rel type 22)` because the M2 headless GLES table lacks `glUniform2f`. Belongs to Task 11 / follow-up; M3 smoke passes.
3. **Task 8** — no new issues; state and boot tests passed on first run in both Release and Debug.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_m2_state.cpp` | 2 (`test_cocos2dx_state_and_hooks`, `test_cocos2dx_init_defaults`) | Cocos runtime instantiation (no Unity singletons, no `playerprefs` bucket), custom activity baseclass, Cocos2dxActivity static hooks, `Cocos2dxHelper.getAssetManager`, UserDefault set/get/has/flush persistence to `cocos2dxprefs.tsv`, `end`/`terminateProcess` state flags, init defaults and clean reset |
| `tests/test_m2_boot.cpp` | 2 (`test_cocos2dx_boot_rejects_invalid_modules`, `test_cocos2dx_boot_loop_m2`) | Null/empty/cfg-less module rejection; synthetic `libgame.so` dynsym/dynstr module with softfp JNI exports (`JNI_OnLoad` 1.4, nativeInit/Render/Resize/Resume/Pause, touchesBegin/Move, keyDown, nativeSetPaths) driving M2 EGL 3-frame loop, input injection counts, frame and swap counters |
| `tests/test_cli.cpp` | 1 extended (`test_mode_transitions`) | `--cocos2dx` selects `M2_RUNTIME_COCOS2DX`; last mode flag wins across `--native-activity` combinations |
| `tests/test_runtime_prepare.cpp` | 1 new (`test_prepare_cocos2dx_ini_routing`) | INI `runtime_mode = cocos2dx` routing, 960x544 + dpi 240 propagation to `opts.m2`/`opts.m3` |
| `tests/test_apk_config.cpp` | 1 extended (`test_axml_utf8_and_utf16_manifest`, cases i–k) | Cocos2d-x detection via `libcocos2dcpp.so` and `classes.dex` marker; Unity precedence over Cocos dex marker; armeabi-v7a selection |
| `tests/test_ndk_runtime.cpp` | 1 extended (`test_asset_manager_and_config`) | `AAssetManager_fromJava` returns default manager; `AAsset_openFileDescriptor` temp fd holds `HELLO_STORED` with start=0 length=12 |

## Next Steps
- [ ] Implement Task 10: update `README.md` and `docs/porting-guide.md`.
- [ ] Implement Task 11: full Release/Debug CTest and HCR smoke validation (resolve M2 `glUniform2f` gap for M2 smoke).
- [ ] Code review via `/code-review`; commit via `/prp-commit`.
