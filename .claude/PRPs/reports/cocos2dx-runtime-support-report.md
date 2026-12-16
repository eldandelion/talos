# Implementation Report: Cocos2d-x Runtime Support (Tasks 1–11)

## Summary
Implemented the Cocos2d-x runtime support for Talos through all 11 tasks of `cocos2dx-runtime-support.plan.md`:

- NDK asset JNI entrypoints (`AAssetManager_fromJava`, `AAsset_openFileDescriptor`).
- Android framework extensions: public shared-prefs accessors, `JavaAssetManager` proxy, `Context.getAssets()`, `JavaCocos2dxActivity` proxy, `hook_cocos2dx_framework`, and Cocos2d-x runtime object instantiation branch.
- Internal declarations and registration phase wiring (`register_cocos2dx_types`, `hook_cocos2dx`).
- New `src/jni/android_cocos2dx_m2.cpp` with Cocos2d-x proxy types, Java bridge hooks, and `talos_boot_cocos2dx` host EGL/frame loop.
- JNI bridge dispatch for `M2_RUNTIME_COCOS2DX` and Cocos default activity class.
- CMake source registration and `--help` usage text updates.
- New unit tests for Cocos2d-x state/hooks, init defaults, invalid-module rejection, and a synthetic mock-module M2 frame loop.
- Task 9: extended CLI mode-transition, runtime-prepare Cocos2d-x INI routing, APK engine-detection precedence, and NDK asset fd tests.
- Task 10: documented Cocos2d-x support, engine detection, flags, INI `runtime_mode = "cocos2dx"`, `JNI_OnLoad` version acceptance, persistence bucket, and limitations in `README.md` and `docs/porting-guide.md`.

Task 11: full Release/Debug build + CTest sweep (13/13 in both configs), HCR APK smoke on M3 (10 frames, `[M5] PASS`), HCR M2 smoke (`--m2 --cocos2dx`, 5 frames, `[M2] PASS`), and `--help` verification. Resolving the M2 smoke blocker required adding missing GLES stub entries (`glUniform2f/3f/4f`, `glHint`) to the M2 headless GLES table. Plan archived to `.claude/PRPs/plans/completed/`.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Large | Large |
| Confidence | — | High |
| Files Changed | ~16 | 17 (Tasks 1–11: 9 source/build incl. 1 created, 6 test files, 2 docs) |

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
| 10 | Update documentation | [done] Complete | Updated `README.md` (intro, runtime overview bullet, `src/jni/` layout, runner Cocos detection/`--cocos2dx`/`JNI_OnLoad`, testing coverage) and `docs/porting-guide.md` (engine detection, `--cocos2dx`/`--m2` flags, `runtime_mode = "cocos2dx"` INI example + note, new `Cocos2d-x Runtime Notes` subsection). Docs-only; no code build required. |
| 11 | Build, test, and smoke-validate against HCR | [done] Complete | Release + Debug builds and 13/13 CTest pass; HCR M3 smoke (`--frames 10`) and HCR M2 smoke (`--m2 --cocos2dx --frames 5`) both PASS; `--help` lists `--cocos2dx` and updated `--m2` line. Deviated — added missing M2 GLES stub entries `glUniform2f/3f/4f` and `glHint` (see Deviations). |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Zero warnings from modified TUs (`-Wall -Wextra`), including rebuilt `src/stubs/egl_gles_headless_m2.c`; pre-existing libjnivm header warnings unchanged. Release + Debug builds clean. |
| Unit Tests | [done] Pass | 4 new tests (2 state, 2 boot) pass. Task 9 extended 4 existing suites (CLI, runtime prepare, APK config, NDK assets). Full CTest after Task 11 change: 13/13 in Release and Debug. |
| Build | [done] Pass | Final Release and Debug full builds succeed in `talos-armhf-buster` (linux/arm/v7). |
| Integration | [done] Pass (M3 + M2 HCR smoke) | HCR APK smoke on M3: `JNI_OnLoad -> 0x00010004`, EGL 1.4 M3 init, `nativeSetPaths`, `nativeInit`, 10 nativeRender frames (swaps=10 draws=50), `[M5] PASS: Cocos2d-x boot + 10 live GLES frame(s) succeeded`. HCR M2 smoke (`--m2 --cocos2dx --offscreen --audio dummy --frames 5`): `JNI_OnLoad -> 0x00010004`, EGL 1.4 M2 init, `nativeSetPaths`, `nativeInit(480, 320)`, 5 nativeRender frames (swaps=5 draws=20), `[M2] PASS: Cocos2d-x boot and 5 nativeRender() frame(s) succeeded!`. Mock-module M2 loop test also passes. |
| Edge Cases | [done] Pass | Covered by Task 8–9 unit tests and Task 11 smokes: null/empty/cfg-less module rejection, `JNI_OnLoad` 1.4 acceptance, softfp touch float exactness, multi-touch MOVE arrays, key DOWN dispatch, `nativeSetPaths` APK path, frame loop with swap/render counters, lifecycle resume/pause, no Unity `playerprefs` seeding, last-flag-wins CLI mode transitions, Cocos INI routing/dimension propagation, engine-detection precedence (Unity > Cocos dex marker), NDK asset fd extraction. |

Additional checks:
- `talos-loader --help` (in Docker) lists `--cocos2dx` and updated `--m2` description (`Headless M2 JNI runtime boot check (Unity / Cocos2d-x)`).
- Task 10 docs validation: reviewed the markdown diff; `"13 CTest cases"` in `README.md` remains accurate (Task 9 extended existing suites, no new CTest targets); no code build required for docs-only change.
- HCR M2 smoke (`--m2 --cocos2dx`) initially failed at module load with `[so_resolve] UNRESOLVED symbol ... libgame.so: glUniform2f (rel type 22)` because the M2 headless GLES stub table lacked `glUniform2f/3f/4f` and `glHint` (imported by HCR `libgame.so`). Added softfp no-op stubs and table entries in `src/stubs/egl_gles_headless_m2.c`; M2 smoke now passes.
- Optional gcov coverage run (`bash tools/coverage.sh`) was not executed (marked optional, no threshold required).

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
| `README.md` | UPDATED | +5 / -5 |
| `docs/porting-guide.md` | UPDATED | +21 / -2 |
| `src/stubs/egl_gles_headless_m2.c` | UPDATED | +13 |

Pre-existing 11 prerequisite edits were left untouched; `Testing/` and `savedata/` remain unmodified.

## Deviations from Plan

1. **CMake link dependency** — WHAT: `target_link_libraries(talos_runtime PUBLIC talos_loader talos_graphics)` (was `talos_loader` only). WHY: the new Cocos2d-x TU calls `m3_graphics_lookup_proc` / `m3_graphics_get_swap_count` / `m3_graphics_get_draw_count`; test executables that link only `talos_runtime` failed to link with undefined references. Linking `talos_graphics` to `talos_runtime` resolves all consumers (`talos-loader` and tests) transitively.
2. **M2 GLES stub completion (Task 11)** — WHAT: added `ABI_SOFTFP` no-op stubs `m2_glUniform2f`/`m2_glUniform3f`/`m2_glUniform4f` and `k_egl_gles_m2` entries for those plus `glHint` in `src/stubs/egl_gles_headless_m2.c`. WHY: HCR `libgame.so` imports all four symbols; the M2 headless GLES table only had `glUniform1f` and the vector forms, so `--m2 --cocos2dx` failed module loading. This file was not listed in the plan's Files to Change but was required for the plan's M2 smoke validation criterion. Plan archived to `.claude/PRPs/plans/completed/` after Task 11.
3. **`tests/test_m2_boot.cpp` internal header include** — WHAT: added `#include "jni/android_classes_m2_internal.hpp"`. WHY: `talos_boot_cocos2dx` is declared only in the internal header, not in `android_classes_m2.hpp` or `m2_runtime.h`; the plan's IMPORTS list omitted it.
4. **Mock string table leading NUL** — WHAT: initialized the fake dynstr as `std::string strtab(1, '\0')` before `add_fake_cocos_sym`. WHY: `so_symbol()` skips entries with `st_name == 0`; without a leading NUL the first fake symbol would be ignored (plan GOTCHA requirement).
5. **Extra MOVE array assertions** — WHAT: the mock boot test additionally records and asserts `g_cocos_move_id/x/y` from the `nativeTouchesMove` arrays. WHY: verifies float array contents round-trip, not just array length as in the plan snippet.
6. **README intro line** — WHAT: also updated the one-line project description to "Unity/Cocos2d-x/NDK runtime host". WHY: keeps the top-level description consistent with the Cocos2d-x runtime bullet added in Task 10; no behavioral claim.

## Issues Encountered

1. **Link failure after adding new TU** — `undefined reference to m3_graphics_lookup_proc` etc. in test executables. Resolved via CMake dependency added above (Task 7).
2. **HCR M2 smoke blocker (resolved in Task 11)** — `[so_resolve] UNRESOLVED symbol ... libgame.so: glUniform2f (rel type 22)` because the M2 headless GLES table lacked `glUniform2f/3f/4f` and `glHint`. Resolved by adding softfp no-op stubs and table entries in `src/stubs/egl_gles_headless_m2.c`; M2 smoke and Debug/Release suites pass afterward.
3. **Task 8** — no new issues; state and boot tests passed on first run in both Release and Debug.
4. **Task 10** — no issues; docs-only change, no build required. The feature branch is local-only, so the remote rebase sync was a no-op.
5. **Task 11** — after fixing the M2 stub gaps, both HCR smokes and 13/13 CTest pass in Release and Debug; no `--generate-config` diagnostics were needed (HCR boots cleanly). No HCR-specific config or artifacts were written into the repo.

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
- [ ] Code review via `/code-review`
- [ ] Commit the uncommitted Task 10 docs and Task 11 changes (`README.md`, `docs/porting-guide.md`, report, `src/stubs/egl_gles_headless_m2.c`) via `/prp-commit`
- [ ] Create PR via `/prp-pr` if desired
