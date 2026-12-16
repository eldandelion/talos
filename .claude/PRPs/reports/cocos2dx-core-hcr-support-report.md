# Implementation Report: Cocos2d-x Core HCR Support

## Summary

Implemented all 7 tasks of `cocos2dx-core-hcr-support.plan.md` on branch `feat/drop-apk-cache-config-runner`:

- Vendored `stb_truetype` (v1.28) and `stb_vorbis` (v1.25) under `third_party/stb/` with provenance/README, plus committed self-contained fixtures under `tests/fixtures/` (Lato Regular OFL font, generated 440 Hz stereo OGG tone, OFL license).
- Added the `argN` method-argument pass-through return spec to `[jni.hooks]` in `talos_jni_runtime.cpp` (1-based parameter, works for static/instance hooks and primitive/object returns; out-of-range and field hooks warn and return the type default).
- Implemented `Cocos2dxBitmap.createTextBitmap` via stb_truetype (`src/jni/cocos_text_m2.cpp/.hpp`) with HCR-compatible layout, alignment, wrapping, font resolution (`TALOS_FONT_PATH` -> asset/APK `fonts/` -> system fallback), and forwarding `(width, height, RGBA8888)` through the guest `nativeInitBitmapDC` export.
- Implemented the M4 host OGG file mixer (`include/loader/m4_sound.h`, `src/audio/m4_sound_m4.c`) with BGM + effects, volume clamps (default `0.5`, `[0,1]`), rate clamp `[0.501,1.99]`, asset/APK-zip loading, preload cache, mute support, and clean repeated init/shutdown; wired it into `m4_audio_init`/`m4_audio_shutdown` and `talos_runtime.c`.
- Rewired all 22 `Cocos2dxActivity` Java audio hooks from no-ops to `m4_sound_*` and updated `talos_runtime -> talos_audio` linkage.
- Updated `docs/porting-guide.md` and `README.md` to document bitmap text, audio bridge, `TALOS_FONT_PATH`, `argN`, and fixtures.

No changes were made to `third_party/libjnivm`; no HCR-specific hooks/config or `HCR.apk` dependency was added; no new CTest executables were added (still 13 CTest cases).

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | High | High — 21 files (11 modified, 10 created) |
| Confidence | High | High — all 13 CTest cases pass in Release and Debug |
| Files Changed | 21 files (10 CREATE, 11 UPDATE in plan table) | 21 files (10 CREATE, 11 UPDATE) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 1 | Vendor `stb` headers and add committed test fixtures | [done] Complete | `stb_truetype.h` v1.28 (sha256 `428cfe93...`), `stb_vorbis.c` v1.25 (sha256 `97a8febc...`), `third_party/stb/README.md`; fixtures `tone_440.ogg` (4650 B), `test_font.ttf` (Lato Regular, 96184 B), `OFL-Lato.txt`; `src/jni/cocos_text_m2.hpp` |
| 2 | Add `argN` method-argument passthrough return spec | [done] Complete | `kArg`/`arg_index`, `talos_parse_return_spec` `argN` parsing, `talos_count_method_params`, `TryGetArg`, `ComputeResult<T>` kArg branches for objects and primitives; docs table row; `test_arg_passthrough_return_specs` in `tests/test_apk_config.cpp` |
| 3 | Implement TTF bitmap text rasterizer module (`cocos_text_m2`) | [done] Complete | Font resolution/cache, HCR layout (alignment nibbles, greedy wrap, newline handling, auto dims, 4096/8M pixel caps), premultiplied-white RGBA8888; CMake wiring; `test_cocos_text_rasterizer` in `tests/test_m2_state.cpp` |
| 4 | Wire `Cocos2dxBitmap.createTextBitmap` hook and `nativeInitBitmapDC` callback | [done] Complete | `cocos_native_bitmap_dc_fn` global, hook + RAII `CocosBitmapDcGuard` clearing `g_native_bitmap_dc`; extended `test_cocos2dx_boot_loop_m2` in `tests/test_m2_boot.cpp` |
| 5 | Implement M4 host OGG file mixer and wire it into M4 lifecycle/runtime | [done] Complete | Deviated — SDL 2.0.9 dummy-driver single-device workaround (timer pump thread; see Deviations); `m4_sound_init/shutdown` hookup in `opensl_sdl2_m4.c`; `m4_sound_set_sources` in `talos_runtime.c`; `test_host_sound_file_mixer` in `tests/test_m4_audio.cpp` |
| 6 | Rewire `Cocos2dxActivity` audio hooks to `m4_sound_*` | [done] Complete | All 22 hooks (BGM preload/play/stop/pause/resume/rewind/isPlaying/volume, effects play/stop/pause/resume/volume/setEffectVolume/setEffectRate/preload/unload/all-controls); `talos_runtime` links `talos_audio`; `test_cocos2dx_audio_hooks` in `tests/test_m2_state.cpp` |
| 7 | Update porting guide and README documentation | [done] Complete | `TALOS_FONT_PATH`, bitmap-text bridge note, audio bullet, `Not implemented` pruned (ShadowStroke variant noted), `argN` note in return-spec section; README runtime/layout/fixtures/test bullets |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | `git diff --check` clean; zero compiler warnings from changed files under `-Wall -Wextra` in clean Release (`--clean-first`) and Debug builds (libjnivm header warnings pre-existing/upstream) |
| Unit Tests | [done] Pass | Targeted suites passed during each task; `talos_apk_config_tests` (incl. `argN`), `talos_audio_tests` (host mixer), `talos_m2_state_tests` (rasterizer + audio hooks), `talos_runtime_tests` (`test_m2_boot.cpp` boot bitmap DC + existing boot/loop assertions) |
| Build | [done] Pass | Release and Debug builds succeed in `talos-armhf-buster` (Debug needed `--parallel 2` due to QEMU `cc1plus` OOM at `--parallel 4`) |
| Integration | [done] Pass | Optional HCR headless smoke: `[M4-SOUND] File mixer ready: rate=44100Hz (timer pump)`, `[Cocos2dx] Completed 10 nativeRender() frame(s)`; optional `--m2 --cocos2dx` smoke completed 5 frames `PASS` |
| Edge Cases | [done] Pass | Empty/newline/wrap/alignment/missing font; missing audio asset `-1`; volume/rate clamps; mute; repeated init/shutdown; unload while playing; zip/assets_dir resolution; `argN` out-of-range/field fallback |

Full CTest results:

- Release: `100% tests passed, 0 tests failed out of 13` (`ctest -N` Total Tests: 13)
- Debug: `100% tests passed, 0 tests failed out of 13` (`ctest -N` Total Tests: 13)

## Files Changed

| File | Action | Lines |
|---|---|---|
| `third_party/stb/stb_truetype.h` | CREATED | +5321 |
| `third_party/stb/stb_vorbis.c` | CREATED | +5720 |
| `third_party/stb/README.md` | CREATED | +22 |
| `tests/fixtures/tone_440.ogg` | CREATED | binary (4650 B) |
| `tests/fixtures/test_font.ttf` | CREATED | binary (96184 B) |
| `tests/fixtures/OFL-Lato.txt` | CREATED | +93 |
| `include/loader/m4_sound.h` | CREATED | +61 |
| `src/audio/m4_sound_m4.c` | CREATED | +867 |
| `src/jni/cocos_text_m2.hpp` | CREATED | +25 |
| `src/jni/cocos_text_m2.cpp` | CREATED | +479 |
| `src/audio/opensl_sdl2_m4.c` | UPDATED | +5 / -0 |
| `src/jni/android_cocos2dx_m2.cpp` | UPDATED | +95 / -22 |
| `src/jni/talos_jni_runtime.cpp` | UPDATED | +84 / -14 |
| `src/loader/talos_runtime.c` | UPDATED | +3 / -0 |
| `CMakeLists.txt` | UPDATED | +5 / -2 |
| `tests/test_apk_config.cpp` | UPDATED | +99 / -1 |
| `tests/test_m2_boot.cpp` | UPDATED | +62 / -1 |
| `tests/test_m2_state.cpp` | UPDATED | +358 / -0 |
| `tests/test_m4_audio.cpp` | UPDATED | +307 / -0 |
| `docs/porting-guide.md` | UPDATED | +7 / -3 |
| `README.md` | UPDATED | +8 / -7 |

## Deviations from Plan

1. **SDL 2.0.9 dummy audio driver single-device limitation** — WHAT: `m4_sound_init()` skips `SDL_OpenAudioDevice` when `SDL_GetCurrentAudioDriver()` is NULL or `"dummy"`, and falls back to a real-time timer pump thread (`m4_sound_pump_main`, `CLOCK_MONOTONIC` + `clock_nanosleep`) that calls `m4_sound_callback` directly; if a real driver's `SDL_OpenAudioDevice` fails, the same pump fallback is used. Live drivers still open a real SDL device. WHY: Debian Buster's SDL 2.0.9 dummy driver sets `OnlyHasDefaultOutputDevice` and rejects a second playback device ("Audio device already open"); the existing OpenSL ES player devices in `test_opensl_abi_and_sdl2_streaming` (and guest OpenSL ES) open their own SDL dummy device, so the mixer must not hold one on the dummy driver. Shutdown joins the pump thread outside `g_sound_mtx` to preserve lock ordering and avoid deadlock with SDL close.
2. **Volume getters pre-init default** — WHAT: `m4_sound_bgm_get_volume()` / `m4_sound_effect_get_volume()` return `0.5f` (`M4_SOUND_DEFAULT_VOLUME`) when the mixer is not initialized. WHY: Plan/GOTCHA requires pre-init and post-shutdown getters to report the HCR-compatible default rather than zeroed state.

## Issues Encountered

- Existing `talos_audio_tests` aborted after Task 5 wiring with `SDL_OpenAudioDevice(...): Audio device already open` in `test_opensl_abi_and_sdl2_streaming`; root-caused to SDL 2.0.9 dummy driver single-device behavior and resolved with the timer-pump fallback (Deviation 1). Re-ran `talos_audio_tests` successfully.
- Debug full build with `--parallel 4` was killed by the kernel under QEMU (`c++: fatal error: Killed signal terminated program cc1plus` while compiling `android_framework_m2.cpp`); reran `cmake --build build-dbg --parallel 2` successfully. Release clean build with `--parallel 4` succeeded.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_apk_config.cpp` | `test_arg_passthrough_return_specs` (1 function, 10 sub-cases) | `argN` static and instance-method hooks: int, bool, string, object, float pass-through; out-of-range and field-hook warn + default |
| `tests/test_m2_state.cpp` | `test_cocos_text_rasterizer` | Font resolution (`TALOS_FONT_PATH`, asset `fonts/`, missing), empty/newline/wrap/clip, alignment shifts, premultiplied white invariant, dimension caps |
| `tests/test_m2_state.cpp` | `test_cocos2dx_audio_hooks` | `Cocos2dxActivity` static hooks: BGM/effect volume defaults & clamps, BGM play/pause/resume/rewind/stop, effect play/stop/pause/resume/voice controls, missing asset `-1`, preload/unload/stop-all |
| `tests/test_m2_boot.cpp` | `test_cocos2dx_boot_loop_m2` (extended) | `createTextBitmap` -> guest `nativeInitBitmapDC(w,h,byte[])` with `w*h*4` premultiplied-white pixels; existing boot/loop assertions unchanged |
| `tests/test_m4_audio.cpp` | `test_host_sound_file_mixer` | Pre-init defaults, BGM preload/play/pause/resume/rewind/stop/volume clamps, effects play/pause/resume/loop/rate/volume/unload/stop-all, assets dir + STORE zip + missing file, mute peak behavior, shutdown + re-init lifecycle |

## Post-Review Fixes

Sub-agent code review returned APPROVE WITH COMMENTS (0 CRITICAL/HIGH/MEDIUM, 6 LOW). All six LOW findings were addressed:

1. `m4_sound_effect_unload` now rejects over-long paths (`strlen(path) >= M4_SOUND_MAX_PATH`) and matches cached slots with `strcmp` instead of prefix `strncmp`.
2. `argN` parsing uses `strtol` with `errno`/`INT_MAX` saturation instead of `atoi`; the `--generate-config` starter comment now lists `argN` among spec forms.
3. APK-zip font loading in `cocos_text_m2.cpp` now enforces the `kMaxFontFileBytes` (64 MB) cap like local files.
4. `m4_sound_init` creates and publishes the pump thread (`g_pump_thread` + `g_pump_started`) atomically under `g_sound_mtx`.
5. `test_arg_passthrough_return_specs` now also covers an instance-method `argN` hook and a field hook with `argN` warning/returning default.
6. Duplicate `argN` out-of-range/field sentence removed from the porting-guide return-spec table row (kept the one-line note below the table).

## Next Steps

- [ ] Code review via `/code-review`
- [ ] Create PR via `/prp-pr`
