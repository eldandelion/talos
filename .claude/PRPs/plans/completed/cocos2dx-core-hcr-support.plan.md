# Plan: Cocos2d-x Core HCR Support (Bitmap Text, Audio Bridge, `argN` Hooks)

## Summary
Add the three game-agnostic core capabilities needed to run Hill Climb Racing (a Cocos2d-x 2.x APK) without a wrapper repository: (1) `Cocos2dxBitmap.createTextBitmap` rasterization via vendored `stb_truetype` that feeds guest `nativeInitBitmapDC`, (2) `Cocos2dxActivity` Java audio hooks backed by a new M4 SDL2 OGG file mixer (`stb_vorbis`) reading APK/assets audio, and (3) a generic `argN` return spec in `[jni.hooks]` so trace-generated hooks can pass through existing method arguments.

## User Story
As a Talos developer porting a Cocos2d-x APK,
I want the core runtime to render Java-requested bitmap text, play the game's Java-requested music/effects, and pass through JNI arguments via INI hooks,
So that a game like HCR can get past its font, audio, and settings-wrapper JNI calls with only an INI file instead of a custom C++ wrapper.

## Problem → Solution
`Cocos2dxBitmap.createTextBitmap` is unhooked (no `nativeInitBitmapDC` callback), `Cocos2dxActivity` music/effect methods are no-op stubs returning `0`/`1.0f`, and `[jni.hooks]` can only return constants/log defaults — so HCR gets no glyph textures, no sound, and cannot implement `MainActivity.getSettingInt(String, int)`-style pass-through methods via INI → Implement a TTF text rasterizer, an OGG file mixer in M4 wired to the Cocos2d-x audio hooks with HCR's Java semantics, and an `argN` hook return spec.

## Metadata
- **Complexity**: Large
- **Source PRD**: N/A
- **PRD Phase**: standalone
- **Estimated Files**: 22 (10 create, 12 update)

---

## UX Design

### Before
N/A — internal runtime change; no CLI/TUI redesign.

### After
N/A — internal runtime change; the same `talos-loader game.apk` command now produces text glyph callbacks and audio output for Cocos2d-x games.

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| Cocos2d-x game calls `Cocos2dxBitmap.createTextBitmap(...)` | Unimplemented JNI member -> probe trace / no text callback | Rasterizes TTF text and calls guest `Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC(w, h, byte[])` | Font source: `TALOS_FONT_PATH` -> APK/asset `.ttf` -> system fallback |
| Cocos2d-x game calls `Cocos2dxActivity` music/effect methods | No-op stubs (`isPlaying=false`, volume `1.0f`, `playEffect` returns `0`) | Plays/controls OGG assets through the M4 SDL2 mixer; defaults `0.5f` volume, `-1` on failed effect load | Disabled/dummy audio still preserves hook state and defaults |
| Port author writes `[jni.hooks]` for `(String) -> int` settings getter | Must use constant/log spec or write C++ wrapper | `= arg2` (or `argN`) returns the N-th method argument unchanged | 1-based parameter index; instance methods do not count `this` |
| Test suite / validation | 13 CTest cases pass | Same 13 CTest cases extended (no new test executables); fixtures under `tests/fixtures/` | Must run in `talos-armhf-buster` Docker |

---

## Mandatory Reading

Files that MUST be read before implementing:

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `src/jni/talos_jni_runtime.cpp` | 25-290, 335-415 | `TalosSpecKind`/`TalosReturnSpec`, `talos_parse_return_spec`, `TalosDynamicMethodHandle::ComputeResult`, `TALOS_DECL_TYPED_OPS`, hook registration. All changes for `argN` happen here. |
| P0 (critical) | `src/jni/android_cocos2dx_m2.cpp` | 1-185, 232-629 | Cocos proxy classes/typedefs, `hook_cocos2dx` audio no-op block (lines 156-179), `hook_cocos2dx_framework` call, `talos_boot_cocos2dx` export lookup/frame loop/cleanup. |
| P0 (critical) | `src/audio/opensl_sdl2_m4.c` | 320-435, 480-560, 630-670, 1200-1315 | Existing SDL2 callback/player model, `init_sdl_audio_subsystem`, `g_sdl_audio_owned`, `shutdown_player_resources`, `m4_audio_init`/`m4_audio_shutdown` lifecycle. |
| P0 (critical) | `include/loader/m4_audio.h` | all | `m4_audio_*` public API and config/stat types; add `m4_sound.h` alongside it. |
| P0 (critical) | `CMakeLists.txt` | 85-150, 205-340 | `talos_runtime`, `talos_audio` targets, SDL2 discovery, test target/link flags (`--dynamic-list`, static libstdc++). |
| P1 (important) | `src/loader/talos_runtime.c` | 405-470, 660-695 | M3/M4/M5/JNI init and LIFO shutdown order; where `m4_sound_set_sources` is called after `m4_audio_init`. |
| P1 (important) | `include/loader/talos_zip.h` + `src/stubs/ndk_stubs_m1.c` | 1-40; 540-645 | `talos_zip_*` API (caller frees `talos_zip_read_entry` buffer) and existing `assets/%s` APK lookup pattern. |
| P1 (important) | `src/jni/android_classes_m2_internal.hpp` + `src/jni/android_classes_m2.hpp` | 1-75; 33-95 | `make_jobj`/`make_jstr`/`str_or` helpers and `M2RuntimeState` (`apk_path`, `assets_dir`). |
| P1 (important) | `tests/test_apk_config.cpp` | 1510-1835 | `make_hook`, `load_jni_fn`, softfp `Call*FloatMethodA`/bit-copy pattern, `jni_m2_init` hook test flow. |
| P1 (important) | `tests/test_m2_boot.cpp` | 548-830 | Fake Cocos module glue (`ABI_SOFTFP` fake exports, `add_fake_cocos_sym`, `test_cocos2dx_boot_loop_m2`). |
| P1 (important) | `tests/test_m2_state.cpp` | 1-40, 363-520 | Cocos state/hooks test harness (`std::unique_ptr<jnivm::VM>`, `m2_register_all_classes`), `main` list, state cleanup assertions. |
| P1 (important) | `tests/test_m4_audio.cpp` | 1-270 | M4 dummy audio test setup, `ABI_SOFTFP` mirrors, polling deadline style, `test_opensl_abi_and_sdl2_streaming`, storage test. |
| P2 (reference) | `docs/porting-guide.md` | 44-63, 150-173 | Cocos2d-x runtime notes, env vars, `[jni.hooks]` return-spec table to update. |
| P2 (reference) | `README.md` | 9-33, 60-75 | Feature/layout/testing sections to update. |

## External Documentation

| Topic | Source | Key Takeaway |
|---|---|---|
| `stb_truetype.h` | https://github.com/nothings/stb/blob/master/stb_truetype.h | Public-domain/MIT single-header. Define `STB_TRUETYPE_IMPLEMENTATION` in exactly one TU before `#include "stb_truetype.h"`. Use `stbtt_InitFont`, `stbtt_ScaleForPixelHeight`, `stbtt_GetFontVMetrics`, `stbtt_GetCodepointHMetrics`, `stbtt_GetCodepointBitmap`, `stbtt_FreeBitmap`. |
| `stb_vorbis.c` | https://github.com/nothings/stb/blob/master/stb_vorbis.c | Public-domain/MIT single-file Ogg Vorbis decoder. `#include "stb_vorbis.c"` in exactly one C TU (do not also add it as a CMake source). Memory decode: `stb_vorbis_open_memory`, `stb_vorbis_get_info`, `stb_vorbis_get_samples_short_interleaved`, `stb_vorbis_close`. |
| SDL2 audio devices | https://wiki.libsdl.org/SDL2/SDL_OpenAudioDevice | Callback device requires an initialized SDL audio subsystem; `SDL_PauseAudioDevice(dev, 0)` starts callbacks; `SDL_CloseAudioDevice` joins/calls the callback, so it must not be called while holding the mutex the callback locks. `SDL_AUDIO_ALLOW_FREQUENCY_CHANGE` lets live devices run at their native rate. |
| HCR Java semantics (local reference, untracked) | `Testing/hcr/inspection_output/jadx/sources/org/cocos2dx/lib/{Cocos2dxBitmap,Cocos2dxActivity,Cocos2dxMusic,Cocos2dxSound,Cocos2dxTypefaces}.java` | Behavior is fully summarized in Tasks 3, 5, and 6 below so the plan is self-contained even if that local folder is absent. |
| Host fixture generation | `/opt/homebrew/bin/ffmpeg` (`vorbis` encoder confirmed available) and Homebrew rdoc `Lato-Regular.ttf` | Used only to create committed test fixtures; Docker image has no font/vorbis tools. |

---

## Patterns to Mirror

Code patterns discovered in the codebase. Follow these exactly.

### NAMING_CONVENTION
```cpp
// SOURCE: src/jni/android_cocos2dx_m2.cpp:33-42
typedef jint (ABI_SOFTFP *cocos_jni_onload_fn)(JavaVM *, void *);
typedef void (ABI_SOFTFP *cocos_native_init_fn)(JNIEnv *, jclass, jint, jint);
typedef void (ABI_SOFTFP *cocos_native_render_fn)(JNIEnv *, jclass);
...
typedef void (ABI_SOFTFP *cocos_native_string_fn)(JNIEnv *, jclass, jstring);
```
- JNI/M2 C++ files use `_m2.cpp`; M4 C files use `_m4.c`; public headers are `include/loader/<stage>_<area>.h` (`m4_audio.h` -> new `m4_sound.h`).
- Log prefixes: `[Cocos2dx]`, `[M4]`, `[M4-SOUND]`, `[JNI-HOOK]`.

### ERROR_HANDLING
```cpp
// SOURCE: src/audio/opensl_sdl2_m4.c:1240-1244
if (init_sdl_audio_subsystem() != 0) {
    abi_dlsym_set_opensl_resolver(NULL);
    return -1;
}
```
```cpp
// SOURCE: src/jni/android_cocos2dx_m2.cpp:622-624
} catch (const std::exception &e) {
    std::fprintf(stderr, "[Cocos2dx] FAIL: C++/JNI exception during Cocos2d-x boot: %s\n", e.what());
```
- Public C helpers return `int` (`0` ok, `-1` fail) or C++ `bool`; warnings go to `stderr` with the module prefix; optional features warn + continue, fatal boot errors print `FAIL:` + return non-zero.

### LOGGING_PATTERN
```cpp
// SOURCE: src/jni/android_cocos2dx_m2.cpp:465-467
std::printf("[Cocos2dx] Calling nativeInit(%d, %d)...\n", ...);
```
```cpp
// SOURCE: src/audio/opensl_sdl2_m4.c:432-434 (talos_runtime.c:438-439 pattern)
printf("[M4] Audio ready: driver=%s rate=%dHz ch=%d muted=%d\n", ...);
```
- Normal lifecycle: `std::printf("[Tag] ...")`; warnings/errors: `std::fprintf(stderr, "[Tag] Warning: ...")` / `[Tag] FAIL: ...`.
- Tests print `[PASS] test_name` after assertions (see `tests/test_m4_audio.cpp` / `tests/test_m2_state.cpp`).

### SERVICE_PATTERN (hook handler / typed return computation)
```cpp
// SOURCE: src/jni/talos_jni_runtime.cpp:187-201
template <class T>
T ComputeResult(jnivm::ENV *env, const char *op) {
    LogInvocation(op);
    if constexpr (std::is_same<T, void>::value) {
        (void)env;
        return;
    } else if constexpr (std::is_same<T, jobject>::value) {
        if (has_stored_raw()) return GetStoredObject();
        if (spec_.kind == TalosSpecKind::kString) {
            JNIEnv *je = env ? env->GetJNIEnv() : nullptr;
            if (je) return je->NewStringUTF(spec_.string_value.c_str());
        }
```
```cpp
// SOURCE: src/jni/talos_jni_runtime.cpp:240-258
#define TALOS_DECL_TYPED_OPS(T)                                                                       \
    T InstanceInvoke(jnivm::ENV *env, jobject obj, const jvalue *values,                              \
                     jnivm::impl::MethodHandleBase<T>) override {                                     \
        (void)obj; (void)values;                                                                      \
        return ComputeResult<T>(env, "InstanceInvoke");                                               \
    }                                                                                                 \
```
- All spec behavior lives inside `TalosDynamicMethodHandle`; `values` already arrives in every invoke override but is currently ignored — thread it into `ComputeResult`.

### LIFECYCLE_WIRING_PATTERN
```c
// SOURCE: src/loader/talos_runtime.c:431-441
if (opts->use_m4) {
    if (m4_audio_init(&opts->m4) != 0) {
        fprintf(stderr, "[M4] FAIL initializing OpenSL ES / SDL2 audio backend\n");
        talos_runtime_shutdown(ctx);
        return 1;
    }
    ctx->stages |= TALOS_STAGE_M4;
    printf("[M4] Audio ready: driver=%s rate=%dHz ch=%d muted=%d\n",
           m4_audio_get_driver_name(), opts->m4.sample_rate_hz, opts->m4.channels, opts->m4.muted);
}
```
```c
// SOURCE: src/audio/opensl_sdl2_m4.c:1250-1271
void m4_audio_shutdown(void) {
    abi_dlsym_set_opensl_resolver(NULL);

    for (;;) {
        m4_sl_player_t *pl = NULL;
        pthread_mutex_lock(&g_audio_mtx);
        ...
        shutdown_player_resources(pl);
    }

    if (g_sdl_audio_owned) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_sdl_audio_owned = 0;
    }
```
- Host sound init/shutdown must slot into `m4_audio_init`/`m4_audio_shutdown` so every existing caller (`talos_runtime.c`, tests) gets it automatically; source paths are set right after successful M4 init in `talos_runtime.c`.

### ASSET_ACCESS_PATTERN
```c
// SOURCE: src/stubs/ndk_stubs_m1.c:604-615
char target[1024];
snprintf(target, sizeof(target), "assets/%s", rel_name);

talos_zip_t *zip = talos_zip_open(apk_path);
if (!zip) return NULL;

const talos_zip_entry_t *entry = talos_zip_find(zip, target);
...
uint8_t *buf = NULL;
size_t len = 0;
if (talos_zip_read_entry(zip, entry, &buf, &len) != 0) { ... }
```
- `talos_zip_read_entry` returns a `malloc`'d buffer owned by the caller (`free` it after decode). `talos_zip_open` opens the file; always `talos_zip_close`.

### FAKE GUEST EXPORT / TEST_STRUCTURE
```cpp
// SOURCE: tests/test_m2_boot.cpp:579-590
static ABI_SOFTFP jint fake_cocos_jni_onload(JavaVM *, void *) {
    g_cocos_onload++;
    return JNI_VERSION_1_4;
}
static ABI_SOFTFP void fake_cocos_native_render(JNIEnv *, jclass) {
    g_cocos_render_calls++;
}
```
```cpp
// SOURCE: tests/test_m2_boot.cpp:655-666
static void add_fake_cocos_sym(std::vector<Elf32_Sym> &syms, std::string &strtab,
                               const char *name, void *fn) {
    Elf32_Sym s{};
    s.st_name = (Elf32_Word)strtab.size();
    strtab += name;
    strtab.push_back('\0');
    s.st_value = (Elf32_Addr)(uintptr_t)fn;
    ...
}
```
```cpp
// SOURCE: tests/test_apk_config.cpp:1516-1530
static talos_jni_hook_entry_t make_hook(talos_jni_hook_kind_t kind, const char *cls,
                                        const char *member, const char *sig,
                                        const char *spec) { ... }
```
```cpp
// SOURCE: tests/test_m4_audio.cpp:132-145 (dummy audio init pattern)
m4_audio_config_t acfg{};
acfg.backend = M4_AUDIO_SDL2_DUMMY;
acfg.sample_rate_hz = 44100;
acfg.channels = 2;
acfg.buffer_frames = 512;
acfg.muted = 0;
TEST_CHECK(m4_audio_init(&acfg) == 0);
```

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `third_party/stb/stb_truetype.h` | CREATE | Vendored TTF rasterizer (one TU uses `STB_TRUETYPE_IMPLEMENTATION`). |
| `third_party/stb/stb_vorbis.c` | CREATE | Vendored Ogg Vorbis decoder (included into `m4_sound_m4.c`; not a separate CMake source). |
| `third_party/stb/README.md` | CREATE | Provenance: upstream URLs, fetch date, license (public domain/MIT), sha256. |
| `tests/fixtures/tone_440.ogg` | CREATE | Deterministic audio fixture generated with host ffmpeg. |
| `tests/fixtures/test_font.ttf` | CREATE | Copy of OFL `Lato-Regular.ttf`; deterministic font fixture. |
| `tests/fixtures/OFL-Lato.txt` | CREATE | License text for the Lato fixture. |
| `include/loader/m4_sound.h` | CREATE | Public C API for the M4 host file mixer and stats. |
| `src/audio/m4_sound_m4.c` | CREATE | OGG decode, APK/asset loading, BGM + effect mixer, SDL device, stats. |
| `src/audio/opensl_sdl2_m4.c` | UPDATE | Include `m4_sound.h`; call `m4_sound_init()` after SDL audio init; call `m4_sound_shutdown()` before `SDL_QuitSubSystem` (and when disabling). |
| `src/jni/cocos_text_m2.hpp` | CREATE | Internal `CocosTextBitmap` struct + `talos_cocos_render_text` declaration. |
| `src/jni/cocos_text_m2.cpp` | CREATE | Font resolution/cache, HCR-compatible layout, stb_truetype rasterization. |
| `src/jni/android_cocos2dx_m2.cpp` | UPDATE | Add `cocos_native_bitmap_dc_fn` global + `createTextBitmap` hook + `nativeInitBitmapDC` lookup/RAII clear; rewire audio hooks (lines 156-179) to `m4_sound_*`. |
| `src/jni/talos_jni_runtime.cpp` | UPDATE | Add `kArg`/`arg_index`, parse `argN`, param-count helper, pass `values` into `ComputeResult`, resolve `argN` for objects/primitives. |
| `src/loader/talos_runtime.c` | UPDATE | Include `loader/m4_sound.h`; after successful `m4_audio_init`, call `m4_sound_set_sources(opts->m2.assets_dir, opts->m2.apk_path)`. |
| `CMakeLists.txt` | UPDATE | Add `cocos_text_m2.cpp` + `third_party/stb` include to `talos_runtime`; link `talos_audio` into `talos_runtime`; add `m4_sound_m4.c` + `third_party/stb` include to `talos_audio`. |
| `tests/test_apk_config.cpp` | UPDATE | New `test_arg_passthrough_return_specs()` + `main` call. |
| `tests/test_m2_state.cpp` | UPDATE | New `test_cocos_text_rasterizer()` and `test_cocos2dx_audio_hooks()` + `main` calls. |
| `tests/test_m2_boot.cpp` | UPDATE | Fake `nativeInitBitmapDC` export + fake render triggers `createTextBitmap`; assertions. |
| `tests/test_m4_audio.cpp` | UPDATE | New `test_host_sound_file_mixer()` (BGM/effects/cache/assets_dir/zip/unload/defaults) + `main` call. |
| `docs/porting-guide.md` | UPDATE | Document bitmap text, audio bridge, `TALOS_FONT_PATH`, `argN` spec, remove items from "Not implemented". |
| `README.md` | UPDATE | Mention new runtime capabilities/files/fixtures and keep test description accurate (13 CTest cases). |

## NOT Building

- HCR-specific hooks/config: `com/fingersoft/game/MainActivity` helpers (`getSettingInt`, `getSettingString`, `getFirebaseSetting*`, etc.), `[jni.deny]` entries, HCR `game.ini`, package/activity overrides. Those are game-port artifacts, not core.
- Any test or build dependency on `Testing/hcr/HCR.apk` (git-ignored local artifact) or `Testing/` files.
- Accelerometer wiring (`enableAccelerometer`/`disableAccelerometer` stay no-ops), IME/text input (`nativeInsertText`, `nativeDeleteBackward`, `nativeGetContentText`), `Cocos2dxBitmap.createTextBitmapShadowStroke` variant, Android font-family matching beyond fallback candidate files.
- Audio formats other than Ogg Vorbis (no MP3/WAV), streaming decode (whole file decoded into RAM), and exact Android SoundPool queue/priority internals beyond HCR's Java-visible semantics listed below.
- M2 headless EGL 480x320 surface sizing or display/window changes.
- New CLI flags/INI keys (font override is `TALOS_FONT_PATH` env only), wrapper repository scaffolding, or edits to `third_party/libjnivm` (project rule: never modify vendored libjnivm).
- New system packages in Docker/freetype/fontconfig dependencies.

---

## Step-by-Step Tasks

### Task 1: Vendor `stb` headers and add committed test fixtures
- **ACTION**: Download/pin `stb_truetype.h` and `stb_vorbis.c` into `third_party/stb/`; create `tests/fixtures/tone_440.ogg`, `tests/fixtures/test_font.ttf`, `tests/fixtures/OFL-Lato.txt`.
- **IMPLEMENT**:
  ```sh
  mkdir -p third_party/stb tests/fixtures
  curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_truetype.h -o third_party/stb/stb_truetype.h
  curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_vorbis.c -o third_party/stb/stb_vorbis.c
  shasum -a 256 third_party/stb/stb_truetype.h third_party/stb/stb_vorbis.c
  ```
  Create `third_party/stb/README.md` with upstream URLs, fetch date, sha256 values, and "Public Domain / MIT (see header comments)".
  Generate audio fixture on host:
  ```sh
  /opt/homebrew/bin/ffmpeg -y -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=0.25" \
    -ac 2 -c:a vorbis -strict -2 -map_metadata -1 tests/fixtures/tone_440.ogg
  ```
  Copy font fixture:
  ```sh
  cp "/opt/homebrew/Library/Homebrew/vendor/portable-ruby/4.0.5_1/lib/ruby/gems/4.0.0/gems/rdoc-7.0.4/lib/rdoc/generator/template/darkfish/fonts/Lato-Regular.ttf" tests/fixtures/test_font.ttf
  curl -fsSL https://raw.githubusercontent.com/google/fonts/main/ofl/lato/OFL.txt -o tests/fixtures/OFL-Lato.txt
  ```
- **MIRROR**: `third_party/` currently only holds `libjnivm`; keep vendored third-party code under `third_party/<project>/` untouched by project edits.
- **IMPORTS**: N/A (files only).
- **GOTCHA**:
  - `.gitignore` ignores `Testing/`, `*.apk`, `*.obb`, `*.zip`, `*.so`, `build*/`; confirm fixtures are not ignored (`git check-ignore tests/fixtures/tone_440.ogg tests/fixtures/test_font.ttf` must print nothing).
  - ffmpeg's native `vorbis` encoder requires `-strict -2`; if it fails on another host, any valid small stereo 44.1kHz Ogg Vorbis clip (~0.2-0.5 s sine) works — adjust duration assertions to only require `frames > 2000`.
  - Do not add `stb_vorbis.c` as a CMake source (it is `#include`d directly in Task 5); adding both causes duplicate symbols/compile mismatch.
  - Font is SIL OFL 1.1; keep `OFL-Lato.txt` with the fixture.
- **VALIDATE**:
  ```sh
  file tests/fixtures/tone_440.ogg        # "Ogg data, Vorbis audio"
  xxd -l 4 tests/fixtures/test_font.ttf   # 00010000 (TrueType sfnt header)
  head -5 third_party/stb/stb_truetype.h third_party/stb/stb_vorbis.c
  git check-ignore -v tests/fixtures/tone_440.ogg tests/fixtures/test_font.ttf || true
  ```

### Task 2: Add `argN` method-argument passthrough return spec
- **ACTION**: Extend `[jni.hooks]` return specs in `src/jni/talos_jni_runtime.cpp` so `argN` (`N >= 1`) returns the N-th method parameter (1-based; excludes `this`). Update docs table in `docs/porting-guide.md` alongside (remaining docs edits in Task 7).
- **IMPLEMENT**:
  1. `TalosSpecKind` (`talos_jni_runtime.cpp:31-40`): add `kArg`. Add `int arg_index = 0;` to `TalosReturnSpec`.
  2. `talos_parse_return_spec` (`talos_jni_runtime.cpp:77-110`): after `string` parsing and before float/double checks, detect `"arg" + all-digits`:
     ```cpp
     if (s.size() > 3 && s.compare(0, 3, "arg") == 0) {
         bool digits = true;
         for (size_t i = 3; i < s.size(); ++i) {
             if (s[i] < '0' || s[i] > '9') { digits = false; break; }
         }
         if (digits) {
             r.kind = TalosSpecKind::kArg;
             r.arg_index = std::atoi(s.c_str() + 3);
             return r;
         }
     }
     ```
  3. Add helper near `talos_method_return_char`:
     ```cpp
     int talos_count_method_params(const std::string &sig) {
         size_t lp = sig.find('(');
         size_t rp = (lp == std::string::npos) ? std::string::npos : sig.find(')', lp);
         if (lp == std::string::npos || rp == std::string::npos || rp <= lp) return 0;
         int count = 0;
         size_t i = lp + 1;
         while (i < rp) {
             while (i < rp && sig[i] == '[') ++i;
             if (i >= rp) break;
             if (sig[i] == 'L') {
                 size_t semi = sig.find(';', i);
                 if (semi == std::string::npos || semi >= rp) return count;
                 i = semi + 1;
             } else {
                 ++i;
             }
             ++count;
         }
         return count;
     }
     ```
  4. In `TalosDynamicMethodHandle` constructor, initialize `param_count_(talos_count_method_params(signature))`; add `int param_count_ = 0;` private member. Add:
     ```cpp
     bool TryGetArg(const jvalue *values, jvalue &out) const {
         if (!values || spec_.arg_index < 1 || spec_.arg_index > param_count_) {
             std::fprintf(stderr,
                          "[JNI-HOOK] WARN: %s#%s%s = arg%d out of range (params=%d); returning default\n",
                          class_name_.c_str(), member_name_.c_str(), signature_.c_str(),
                          spec_.arg_index, param_count_);
             return false;
         }
         out = values[spec_.arg_index - 1];
         return true;
     }
     ```
  5. Change signature to `template <class T> T ComputeResult(jnivm::ENV *env, const jvalue *values, const char *op)` and update all `TALOS_DECL_TYPED_OPS(T)` overrides to pass `values` (keep `HandleSet` untouched). In `T ComputeResult`:
     - `void`: unchanged.
     - `jobject`: before stored/string handling:
       ```cpp
       if (spec_.kind == TalosSpecKind::kArg) {
           jvalue arg{};
           if (!TryGetArg(values, arg)) return nullptr;
           return arg.l;
       }
       ```
     - primitive branch: before `switch (spec_.kind)`:
       ```cpp
       if (spec_.kind == TalosSpecKind::kArg) {
           jvalue arg{};
           if (!TryGetArg(values, arg)) return static_cast<T>(0);
           if constexpr (std::is_same<T, jboolean>::value) return static_cast<T>(arg.z);
           else if constexpr (std::is_same<T, jbyte>::value) return static_cast<T>(arg.b);
           else if constexpr (std::is_same<T, jchar>::value) return static_cast<T>(arg.c);
           else if constexpr (std::is_same<T, jshort>::value) return static_cast<T>(arg.s);
           else if constexpr (std::is_same<T, jint>::value) return static_cast<T>(arg.i);
           else if constexpr (std::is_same<T, jlong>::value) return static_cast<T>(arg.j);
           else if constexpr (std::is_same<T, jfloat>::value) return static_cast<T>(arg.f);
           else if constexpr (std::is_same<T, jdouble>::value) return static_cast<T>(arg.d);
           else return static_cast<T>(0);
       }
       ```
     - Leave existing `LogInvocation(op)` first so logs show `=> argN`.
  6. Update `docs/porting-guide.md` return-spec table (around lines 162-171) with:
     `| argN | return the N-th method parameter (1-based, `this` excluded); out-of-range/fields warn and return the default value |`
  7. Add `test_arg_passthrough_return_specs()` in `tests/test_apk_config.cpp` mirroring `test_dynamic_jni_hooks_and_trace_gen` setup (temp dir, `write_file(apk_path, ...)`, `m2_config_t cfg{}` + `jni_m2_init` with hooks), and call it from `main`:
     - Hooks on class `com/example/ArgHooks`:
       - `static pickInt(II)I = arg2` -> `CallStaticIntMethod(cls, mid, 7, 42) == 42`
       - `static pickBool(IZ)Z = arg2` -> `(JNI_TRUE) == JNI_TRUE`, `(JNI_FALSE) == JNI_FALSE`
       - `static pickStr(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String; = arg2` -> returns second string (`"second"`)
       - `static pickObj(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object; = arg1` -> returns first `jstring` (`"first"`)
       - `static pickFloat(IF)F = arg2` -> use existing `call_static_float_a_fn` + `load_jni_fn` + `jvalue args[2]` with `args[0].i = 3; args[1].f = 1.25f;`, bit-copy result and check `fabs(got - 1.25f) < 1e-5f`
       - `static pickOob(II)I = arg3` -> returns `0` (warning printed by hook; not asserted)
     - Shut down with `jni_m2_shutdown(); talos_jni_trace_reset(); rm_rf_dir(tmp.c_str());` and print `[PASS] test_arg_passthrough_return_specs\n`.
- **MIRROR**: `ComputeResult`/`TALOS_DECL_TYPED_OPS` pattern (`src/jni/talos_jni_runtime.cpp:187-285`), test setup/invocation in `tests/test_apk_config.cpp:1537-1833`.
- **IMPORTS**: `src/jni/talos_jni_runtime.cpp` already includes `<cstdlib>`, `<type_traits>`, `<cstdio>`, `<cstring>`; no new headers expected. Test uses existing `<cmath>`, `<cstring>`.
- **GOTCHA**:
  - In libjnivm `j2invoke`, `values` contains only method parameters (no `this` even for instance methods) — `arg1` is the first declared parameter.
  - `argN` must not break numeric parsing: check `arg` prefix before float/int fallback, and only accept all-digit suffix (`arg`, `argX` fall through to existing behavior).
  - Fields (`field`/`static_field`) have `param_count_ == 0`; `argN` on a field warns and returns default (safe).
  - Type of the referenced parameter must match the hook return type (author responsibility); read only the matching `jvalue` union member.
  - Do not touch `third_party/libjnivm` (talos_jni_runtime.cpp header comment).
- **VALIDATE**:
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R talos_apk_config_tests'
  ```

### Task 3: Implement TTF bitmap text rasterizer module (`cocos_text_m2`)
- **ACTION**: Create `src/jni/cocos_text_m2.hpp` and `src/jni/cocos_text_m2.cpp` implementing HCR/Cocos2d-x 2.x bitmap text layout/rasterization with stb_truetype, and wire it into `talos_runtime` in CMake.
- **IMPLEMENT**:
  1. `src/jni/cocos_text_m2.hpp`:
     ```cpp
     #ifndef TALOS_JNI_COCOS_TEXT_M2_HPP
     #define TALOS_JNI_COCOS_TEXT_M2_HPP
     #include <cstdint>
     #include <string>
     #include <vector>
     struct CocosTextBitmap {
         int width = 0;
         int height = 0;
         std::vector<uint8_t> pixels; /* width*height*4, premultiplied RGBA, white text */
     };
     bool talos_cocos_render_text(const std::string &text, const std::string &font_name,
                                  int font_size, int alignment, int max_width, int max_height,
                                  CocosTextBitmap &out);
     #endif
     ```
  2. `src/jni/cocos_text_m2.cpp` includes:
     ```cpp
     #include "jni/cocos_text_m2.hpp"
     #include "jni/android_classes_m2.hpp"
     #include "loader/talos_zip.h"
     #define STB_TRUETYPE_IMPLEMENTATION
     #pragma GCC diagnostic push
     #pragma GCC diagnostic ignored "-Wunused-function"
     #pragma GCC diagnostic ignored "-Wunused-parameter"
     #include "stb_truetype.h"
     #pragma GCC diagnostic pop
     ```
     plus `<algorithm>`, `<cmath>`, `<cstdio>`, `<cstdlib>`, `<cstring>`, `<mutex>`, `<sys/stat.h>`.
  3. **Font resolution** (`resolve_font` under `static std::mutex g_font_mtx` caching last resolved path + `std::vector<uint8_t> data` + `stbtt_fontinfo info` + `bool valid`):
     - Read `const char *env_font = std::getenv("TALOS_FONT_PATH");` if non-empty, try local file read first.
     - If `font_name` ends with `.ttf`/`.ttc` (case-insensitive) or contains `/`: try asset lookup for `font_name` and `"fonts/" + font_name` (skip duplicate): `<m2_runtime_state().assets_dir>/<rel>` file, then APK zip entry `"assets/<rel>"` via `talos_zip_open(m2_runtime_state().apk_path)` / `talos_zip_find` / `talos_zip_read_entry` (free buffer after copying/moving into cache). Reject `..` path components in relative asset names.
     - Fallback system font files (first readable): `/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf`, `/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf`, `/usr/share/fonts/truetype/freefont/FreeSans.ttf`, `/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf`, `/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf`, `/usr/share/fonts/TTF/DejaVuSans.ttf`, `/system/fonts/Roboto-Regular.ttf`. Log once per chosen path: `[Cocos2dx] Using fallback font "%s" for "%s"\n`.
     - None found or `stbtt_InitFont` fails: `std::fprintf(stderr, "[Cocos2dx] Warning: createTextBitmap: no usable TTF font for \"%s\" (set TALOS_FONT_PATH)\n", font_name.c_str()); return false;`. Use `stbtt_GetFontOffsetForIndex(data, 0)` for TTC support.
     - Hold `g_font_mtx` for the duration of render (guest calls are synchronous on the render thread; release before returning so Task 4's callback runs outside the lock).
  4. **Sanitize inputs**: `if (font_size < 1) font_size = 1; if (max_width < 0) max_width = 0; if (max_height < 0) max_height = 0;` caps `kMaxDim = 4096`, `kMaxPixels = 8u * 1024u * 1024u`; reject (warn + false) if `font_size > 512` or computed dims exceed caps.
  5. **Metrics**:
     ```cpp
     float scale = stbtt_ScaleForPixelHeight(&font, (float)font_size);
     int asc = 0, desc = 0, gap = 0;
     stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
     int top_neg = (int)std::ceil((float)asc * scale);          /* baseline from line top */
     int desc_px = (int)std::ceil((float)(-desc) * scale);
     int height_per_line = top_neg + desc_px;
     if (height_per_line <= 0) height_per_line = 1;
     ```
     Advance width per codepoint: `int adv = 0, lsb = 0; stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb); width += (float)adv * scale;` (no kerning needed). Measure helpers return `float`; all comparisons/widths use `(int)std::ceil(measure)` like Java `Math.ceil(paint.measureText(...))`.
     Decode UTF-8 into `std::vector<uint32_t>` per line; invalid/truncated bytes become U+FFFD or skipped; missing glyph uses `stbtt_FindGlyphIndex == 0` then advance from `.notdef` via `stbtt_GetCodepointHMetrics` with codepoint 0 fallback.
  6. **Refactor + split + wrap (mirror `Cocos2dxBitmap.java`)**:
     - `refactor_string`: if input empty -> `" "`; convert `\r\n` and lone `\r` to `\n`; collapse runs of 2+ `\n` into one `\n`; if first char is `\n` replace it with `' '`; if last char is `\n` replace it with `' '`.
     - Split on `'\n'` into lines; drop trailing empty segment(s) (Java `String.split` behavior); ensure at least one line (if all dropped, use `" "`).
     - Wrap each line when `max_width > 0`: decode line to codepoints; greedily append codepoints while `ceil(measure) <= max_width`; if adding overflows, break at the last `' '` codepoint in the fitted prefix (drop the space and any spaces immediately after it); if no space in prefix, hard-break before the overflowing codepoint (always take at least 1 codepoint to guarantee progress); if a single codepoint itself exceeds `max_width`, keep it as a one-codepoint line (clipping happens at paint time). Skip leading spaces at the start of a continuation line. Equivalent to Java `divideStringWithMaxWidth`.
     - Line limit: `int max_lines = (max_height > 0 && height_per_line > 0) ? (max_height / height_per_line) : 0;` If `max_lines > 0`, stop adding lines once `lines.size() >= max_lines` (mirror Java `ceil > 0 && size >= ceil`).
  7. **Bitmap dimensions / alignment (mirror HCR Java)**:
     - `int total_height = height_per_line * (int)lines.size();`
     - `int max_line_width = max over lines of ceil(measure(line));`
     - `int width = (max_width == 0) ? max_line_width : max_width;`
     - `int height = (max_height == 0) ? total_height : max_height;`
     - Reject if `width <= 0 || height <= 0`.
     - Horizontal (`h_align = alignment & 15`): `1`/default = left (x=0), `2` right (`x = width - ceil(measure)`), `3` center (`x = (width - ceil(measure)) / 2`).
     - Vertical (`v_align = (alignment >> 4) & 15`, applied only when `height > total_height`): `1`/default top (`extra=0`), `2` bottom (`extra = height - total_height`), `3` center (`extra = (height - total_height) / 2`); baseline for line `i` = `top_neg + extra + i * height_per_line`.
  8. **Rasterize**:
     - `out.width = width; out.height = height; out.pixels.assign((size_t)width * height * 4, 0);`
     - For each line at pen `pen_x = x0`, baseline `by`: iterate codepoints:
       ```cpp
       int gw = 0, gh = 0, xoff = 0, yoff = 0;
       unsigned char *glyph = stbtt_GetCodepointBitmap(&font, scale, scale, cp, &gw, &gh, &xoff, &yoff);
       if (glyph) {
           int gx = pen_x + xoff, gy = by + yoff;
           for (int row = 0; row < gh; ++row) {
               int dy = gy + row;
               if (dy < 0 || dy >= height) continue;
               for (int col = 0; col < gw; ++col) {
                   int dx = gx + col;
                   if (dx < 0 || dx >= width) continue;
                   int cov = glyph[row * gw + col];
                   if (!cov) continue;
                   uint8_t *px = &out.pixels[((size_t)dy * width + dx) * 4];
                   int na = (int)px[3] + cov;
                   if (na > 255) na = 255;
                   px[0] = px[1] = px[2] = px[3] = (uint8_t)na; /* white premultiplied: {a,a,a,a} */
               }
           }
           stbtt_FreeBitmap(glyph, nullptr);
       }
       int adv = 0, lsb = 0;
       stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
       pen_x += (int)std::lround((float)adv * scale);
       ```
     - All bytes equal alpha (`{c,c,c,c}`) satisfies both RGBA/BGRA interpretations of Android `ARGB_8888` white paint copy.
  9. **CMake** (`CMakeLists.txt`):
     - Add `src/jni/cocos_text_m2.cpp` to `talos_runtime` sources.
     - Add `target_include_directories(talos_runtime PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)` after `talos_runtime` compile options.
  10. **Tests** in `tests/test_m2_state.cpp`: include `"jni/cocos_text_m2.hpp"`, `<cstdlib>`, add `test_cocos_text_rasterizer()` (call from `main`):
      - `setenv("TALOS_FONT_PATH", "tests/fixtures/test_font.ttf", 1);` (restore/unset at end).
      - Basic render `"Hello"`, font `"Arial"`, size 24, alignment `1 | (1 << 4)`, `max_width=0,max_height=0`: `ok`, `width>0`, `height>0`, `pixels.size()==(size_t)width*height*4`; there is at least one nonzero alpha; every pixel satisfies `px[0]==px[1] && px[1]==px[2] && px[2]==px[3]` (premultiplied white).
      - Empty text `""` returns `ok`, width/height > 0 (refactored to space), same height as `" "`? check height equals single-line height.
      - Newlines: line height `lh` from rendering `"A"`; `"AB\nCD"` height == `2 * lh`; `"AB\n"` height == `lh` (trailing newline replaced with space / trailing empty dropped).
      - Wrapping/clipping: with `max_width = 1, max_height = 0`, `"abc"` -> `width == 1`, `height == 3 * lh`; with `max_width = 1, max_height = lh` -> `width == 1`, `height == lh`.
      - `max_height > total_height`: render `"A"` with `max_height = 4 * lh, max_width = 0` -> `height == 4 * lh`; compute first/last nonzero row for alignments `(1<<4)`, `(3<<4)`, `(2<<4)`; assert top first row < center first row < bottom first row and bottom last row > top last row + 2*lh.
      - Horizontal alignment: render `"A"` with `max_width = 4 * w_single`, `height = 0`; first/last nonzero column for left(1), center(3), right(2): `left_first < center_first < right_first` and right is shifted near the right edge (last col close to `max_width-1`).
      - Asset font resolution: create temp dir, create `<tmp>/assets/fonts/`, copy `tests/fixtures/test_font.ttf` to `<tmp>/assets/fonts/test.ttf`; `unsetenv("TALOS_FONT_PATH");` set `m2_runtime_state().assets_dir = tmp + "/assets"`; `talos_cocos_render_text("A", "test.ttf", 20, 1|(1<<4), 0, 0, bmp)` -> `ok` and non-empty pixels; then `m2_runtime_state().assets_dir.clear();`.
      - Missing font: with `TALOS_FONT_PATH` unset and `assets_dir` empty, `talos_cocos_render_text("A", "definitely_missing.ttf", 20, 1|(1<<4), 0, 0, bmp)` -> `false` in the Docker test image (no system fonts installed).
- **MIRROR**: C++ anonymous-namespace helpers + `std::fprintf(stderr, "[Cocos2dx] Warning: ...")` style from `src/jni/android_cocos2dx_m2.cpp`; stderr warning + bool return style.
- **IMPORTS**: `#include "jni/cocos_text_m2.hpp"`, `"jni/android_classes_m2.hpp"`, `"loader/talos_zip.h"`, `"stb_truetype.h"` (via `third_party/stb` include dir), standard headers listed above.
- **GOTCHA**:
  - `stbtt_fontinfo` stores pointers into the font byte buffer — never reallocate/free the cached `std::vector<uint8_t>` while `info` is in use; replace cache only together under `g_font_mtx`.
  - Do not define `STB_TRUETYPE_IMPLEMENTATION` anywhere except `cocos_text_m2.cpp`.
  - Keep `TALOS_FONT_PATH` relative to test working directory (`tests/fixtures/test_font.ttf`); CTest sets `WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}`.
  - Alignment constants: horizontal 1=left, 2=right, 3=center (low nibble); vertical 1=top, 2=bottom, 3=center (bits 4-7). Do not swap vertical bottom/center values.
  - `max_height`/`max_width` of `0` means "auto", not "empty bitmap".
- **VALIDATE**:
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R talos_m2_state_tests'
  ```

### Task 4: Wire `Cocos2dxBitmap.createTextBitmap` hook and `nativeInitBitmapDC` callback
- **ACTION**: In `src/jni/android_cocos2dx_m2.cpp`, resolve guest `Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC`, register the `createTextBitmap` hook on the `Cocos2dxBitmap` proxy class, and invoke the callback with rendered pixels. Add end-to-end test in `tests/test_m2_boot.cpp`.
- **IMPLEMENT**:
  1. In `android_cocos2dx_m2.cpp` anonymous namespace:
     ```cpp
     #include "jni/cocos_text_m2.hpp"
     typedef void (ABI_SOFTFP *cocos_native_bitmap_dc_fn)(JNIEnv *, jclass, jint, jint, jbyteArray);
     cocos_native_bitmap_dc_fn g_native_bitmap_dc = nullptr;
     struct CocosBitmapDcGuard {
         ~CocosBitmapDcGuard() { g_native_bitmap_dc = nullptr; }
     };
     ```
  2. In `hook_cocos2dx(env)` (after `hook_cocos2dx_framework(env)` / near `Cocos2dxGC`/GLSurface hooks, using `env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap")`):
     ```cpp
     auto bmp_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
     if (bmp_cl) {
         bmp_cl->Hook(env, "createTextBitmap",
             +[](jnivm::ENV *env, std::shared_ptr<jnivm::String> text,
                 std::shared_ptr<jnivm::String> font, jint font_size, jint alignment,
                 jint max_width, jint max_height) {
                 CocosTextBitmap bmp;
                 if (!talos_cocos_render_text(str_or(text), str_or(font), (int)font_size,
                                              (int)alignment, (int)max_width, (int)max_height, bmp)) {
                     return;
                 }
                 if (!g_native_bitmap_dc) {
                     static std::atomic<bool> warned{false};
                     if (!warned.exchange(true)) {
                         std::fprintf(stderr, "[Cocos2dx] Warning: nativeInitBitmapDC export not found; bitmap text skipped\n");
                     }
                     return;
                 }
                 JNIEnv *jenv = static_cast<JNIEnv *>(jni_m2_get_jnienv_softfp());
                 if (!jenv || !env) return;
                 auto bmp_cls = env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
                 if (!bmp_cls) return;
                 jbyteArray arr = jenv->NewByteArray((jsize)bmp.pixels.size());
                 if (!arr) {
                     cocos_clear_jni_exception(jenv, "createTextBitmap NewByteArray");
                     return;
                 }
                 jenv->SetByteArrayRegion(arr, 0, (jsize)bmp.pixels.size(),
                                          reinterpret_cast<const jbyte *>(bmp.pixels.data()));
                 g_native_bitmap_dc(jenv, reinterpret_cast<jclass>(bmp_cls.get()),
                                    (jint)bmp.width, (jint)bmp.height, arr);
                 jenv->DeleteLocalRef(arr);
             });
     }
     ```
  3. In `talos_boot_cocos2dx` (`android_cocos2dx_m2.cpp:232`): at function entry set `g_native_bitmap_dc = nullptr;` and create `CocosBitmapDcGuard bitmap_dc_guard;` (cleared on all returns/exceptions). After optional native exports are resolved (around lines 345-370 where `native_pause`/`native_resume`/touch/keydown are looked up with `find_export`), add:
     ```cpp
     g_native_bitmap_dc = reinterpret_cast<cocos_native_bitmap_dc_fn>(
         find_export("Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC"));
     ```
  4. Extend `tests/test_m2_boot.cpp`:
     - Add globals/counters:
       ```cpp
       static int g_cocos_bitmap_calls = 0;
       static int g_cocos_bitmap_w = 0;
       static int g_cocos_bitmap_h = 0;
       static std::vector<uint8_t> g_cocos_bitmap_dc;
       static ABI_SOFTFP void fake_cocos_native_bitmap_dc(JNIEnv *jenv, jclass, jint w, jint h,
                                                          jbyteArray pixels) {
           g_cocos_bitmap_calls++;
           g_cocos_bitmap_w = w;
           g_cocos_bitmap_h = h;
           g_cocos_bitmap_dc.clear();
           if (jenv && pixels) {
               jsize n = jenv->GetArrayLength(pixels);
               if (n > 0) {
                   g_cocos_bitmap_dc.resize((size_t)n);
                   jenv->GetByteArrayRegion(pixels, 0, n,
                                            reinterpret_cast<jbyte *>(g_cocos_bitmap_dc.data()));
               }
           }
       }
       ```
     - In `fake_cocos_native_render(JNIEnv *jenv, jclass)`: after incrementing the counter, if `g_cocos_render_calls == 1 && jenv`, find `org/cocos2dx/lib/Cocos2dxBitmap`, get static method `createTextBitmap` with signature `(Ljava/lang/String;Ljava/lang/String;IIII)V`, and call it with `"Hello"`, `"Arial"`, `24`, `3` (center), `0`, `0` via `NewStringUTF` + `CallStaticVoidMethod`.
     - In `reset_cocos_mock_counters()`: reset bitmap globals (`g_cocos_bitmap_calls=0`, w/h=0, clear `g_cocos_bitmap_dc`).
     - In `test_cocos2dx_boot_loop_m2`: register symbol `Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC` with `add_fake_cocos_sym(..., (void *)&fake_cocos_native_bitmap_dc);`; set `setenv("TALOS_FONT_PATH", "tests/fixtures/test_font.ttf", 1);` before `jni_m2_init`; after boot assertions verify:
       - `g_cocos_bitmap_calls == 1`
       - `g_cocos_bitmap_w > 0 && g_cocos_bitmap_h > 0`
       - `g_cocos_bitmap_dc.size() == (size_t)g_cocos_bitmap_w * g_cocos_bitmap_h * 4`
       - at least one nonzero byte in `g_cocos_bitmap_dc`
       - for all bytes in groups of 4: `r == g && g == b && b == a`
       - `unsetenv("TALOS_FONT_PATH")` after `jni_m2_shutdown()` (before `rm_rf_dir`).
     - Keep existing boot-loop assertions (`g_cocos_render_calls == 3`, input/paths checks) unchanged.
- **MIRROR**: Export resolution via `find_export` + softfp callback typedefs (`android_cocos2dx_m2.cpp:33-42, 250-255, 345-370`); hook registration style (`android_cocos2dx_m2.cpp:107-185`); fake module test glue (`test_m2_boot.cpp:655-745`).
- **IMPORTS**: `android_cocos2dx_m2.cpp` add `"jni/cocos_text_m2.hpp"`; test already has `<vector>`, `<cstdlib>`? Add `<cstdlib>` if missing for `setenv`/`unsetenv`.
- **GOTCHA**:
  - Hook lambdas can take `jnivm::ENV *` as first parameter, followed by Java parameter types (`std::shared_ptr<jnivm::String>`, `jint`); no JNI signature string is needed for `Hook(env, "name", lambda)`.
  - Use `jni_m2_get_jnienv_softfp()` for the guest callback env (same env boot passes to guest exports), not a hard-float host env.
  - `values`/callback class object: `reinterpret_cast<jclass>(bmp_cls.get())` matches how jnivm exposes class objects in this codebase; `DeleteLocalRef(arr)` after callback.
  - `g_native_bitmap_dc` must be cleared on every boot exit (reject path, failure path, exceptions) via the RAII guard; otherwise a stale guest function pointer survives `so_unload`.
  - `createTextBitmap` may be called from guest `nativeRender` on the same thread; do not hold `g_font_mtx` during the callback (render helper releases it before returning).
- **VALIDATE**:
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R talos_runtime_tests'
  ```

### Task 5: Implement M4 host OGG file mixer and wire it into M4 lifecycle/runtime
- **ACTION**: Create `include/loader/m4_sound.h` and `src/audio/m4_sound_m4.c`; hook init/shutdown into `m4_audio_init`/`m4_audio_shutdown`; call `m4_sound_set_sources` after M4 init in `talos_runtime.c`; update CMake; add tests in `tests/test_m4_audio.cpp`.
- **IMPLEMENT**:
  1. `include/loader/m4_sound.h` (C API, C++ guards):
     ```c
     typedef struct m4_sound_stats {
         uint64_t mixed_frames;
         uint64_t bgm_position;
         uint64_t bgm_frames;
         uint64_t total_effect_plays;
         int bgm_loaded;
         int bgm_playing;
         int bgm_paused;
         int bgm_looping;
         int effect_cache_entries;
         int active_effects;
         int peak_abs_sample;
     } m4_sound_stats_t;

     void m4_sound_init(void);
     void m4_sound_shutdown(void);
     void m4_sound_set_sources(const char *assets_dir, const char *apk_path);
     int  m4_sound_is_initialized(void);
     void m4_sound_get_stats(m4_sound_stats_t *out_stats);

     void  m4_sound_bgm_preload(const char *path);
     void  m4_sound_bgm_play(const char *path, int loop);
     void  m4_sound_bgm_stop(void);
     void  m4_sound_bgm_pause(void);
     void  m4_sound_bgm_resume(void);
     void  m4_sound_bgm_rewind(void);
     int   m4_sound_bgm_is_playing(void);
     float m4_sound_bgm_get_volume(void);
     void  m4_sound_bgm_set_volume(float volume);

     void  m4_sound_effect_preload(const char *path);
     void  m4_sound_effect_unload(const char *path);
     int   m4_sound_effect_play(const char *path, int loop, float volume, float pitch);
     void  m4_sound_effect_stop(int handle);
     void  m4_sound_effect_pause(int handle);
     void  m4_sound_effect_resume(int handle);
     float m4_sound_effect_get_volume(void);
     void  m4_sound_effect_set_volume(float volume);
     void  m4_sound_effect_set_voice_volume(int handle, float volume);
     void  m4_sound_effect_set_voice_rate(int handle, float rate);
     void  m4_sound_effect_stop_all(void);
     void  m4_sound_effect_pause_all(void);
     void  m4_sound_effect_resume_all(void);
     ```
  2. `src/audio/m4_sound_m4.c` — includes/guard:
     ```c
     #include "loader/m4_sound.h"
     #include "loader/m4_audio.h"
     #include "loader/talos_zip.h"
     #include <SDL.h>
     #include <math.h>
     #include <pthread.h>
     #include <stdio.h>
     #include <stdlib.h>
     #include <string.h>
     #include "stb_vorbis.c"
     ```
     Wrap `#include "stb_vorbis.c"` with `#pragma GCC diagnostic push/ignored "-Wunused-function" "-Wsign-compare" "-Wunused-parameter"` and `#pragma GCC diagnostic pop`.
  3. **State** (all protected by `static pthread_mutex_t g_sound_mtx = PTHREAD_MUTEX_INITIALIZER;`):
     ```c
     #define M4_SOUND_MAX_PATH 256
     #define M4_SOUND_MAX_EFFECT_CACHE 16
     #define M4_SOUND_MAX_EFFECT_VOICES 8
     #define M4_SOUND_DEFAULT_VOLUME 0.5f
     #define M4_SOUND_MAX_FRAMES (44100u * 300u)
     #define M4_SOUND_MIN_RATE 0.501f
     #define M4_SOUND_MAX_RATE 1.99f

     typedef struct { int16_t *samples; uint32_t frames; uint32_t sample_rate; } m4_sound_pcm_t;
     typedef struct { int used; char path[M4_SOUND_MAX_PATH]; m4_sound_pcm_t pcm; } m4_sound_effect_slot_t;
     typedef struct {
         char path[M4_SOUND_MAX_PATH]; m4_sound_pcm_t pcm;
         int loaded, playing, paused, looping; double pos;
     } m4_sound_bgm_t;
     typedef struct {
         int active, handle, slot, loop, paused;
         double pos; float volume; float rate;
     } m4_sound_voice_t;
     ```
     Globals: `g_initialized`, `SDL_AudioDeviceID g_dev`, `int g_out_freq = 44100`, `char g_assets_dir[512]`, `char g_apk_path[512]`, `g_bgm`, `g_eff_cache[16]`, `g_voices[8]`, `int g_next_handle = 1`, `float g_bgm_volume`, `float g_effects_volume`, `m4_sound_stats_t g_stats`, `int g_fallback_warned` (or static flags for warnings).
  4. **OGG decode** (`m4_sound_decode_ogg(const uint8_t *data, size_t len, m4_sound_pcm_t *out)`):
     - `stb_vorbis *v = stb_vorbis_open_memory(data, (int)len, &err, NULL);` fail -> warning + `-1`.
     - `info = stb_vorbis_get_info(v)`; require `info.channels >= 1 && info.sample_rate > 0`.
     - `uint32_t frames = stb_vorbis_stream_length_in_samples(v);` if `frames == 0 || frames > M4_SOUND_MAX_FRAMES` -> warning + fail. `int16_t *pcm = malloc(frames * 2 * sizeof(int16_t));`
     - Loop chunks: `int16_t chunk[2048 * 8]; int n = stb_vorbis_get_samples_short_interleaved(v, info.channels, chunk, 2048 * info.channels); if (n <= 0) break;` for each frame copy `l = chunk[i*ch]`, `r = (ch >= 2) ? chunk[i*ch+1] : l`; stop at `total >= frames`.
     - `stb_vorbis_close(v); if (total == 0) fail;` set `out->samples = pcm; out->frames = total; out->sample_rate = info.sample_rate;`.
  5. **Asset read** (`m4_sound_read_asset(const char *rel, uint8_t **out_buf, size_t *out_len)`):
     - Null/empty -> fail. If `rel[0] == '/'`: read local file directly (fopen/fseek/ftell/malloc/fread), cap file size (e.g., `64 * 1024 * 1024`).
     - Else reject `".."` path components (`strstr(rel, "..")`); copy `assets_dir` runtime state under lock into local `char` snapshots before file I/O (never hold `g_sound_mtx` while opening zip? The callers hold `g_sound_mtx` currently; acceptable to keep simple since decode/load happens on guest thread, but **do not** call `m4_audio_is_muted()` while doing this; see locking note). Try `<assets_dir>/<rel>` with `fopen`; if found read file.
     - Else if `apk_path` non-empty: allow `"assets/%s"` via `talos_zip_open(apk_path)` -> `talos_zip_find(zip, name)` -> `talos_zip_read_entry(zip, entry, &buf, &len)` -> `talos_zip_close(zip)`; return buffer (caller frees).
     - On failure log `[M4-SOUND] Warning: cannot load audio asset "%s"\n` (once per call is fine; avoid log spam on every render frame by caching failed effect lookups? `playEffect` failing repeatedly is game-driven; acceptable, but preload failure logs).
  6. **Sample cache**:
     - `m4_sound_effect_find_or_load(const char *path, int load_if_missing)`: clear comparison via `strncmp(slot->path, path, M4_SOUND_MAX_PATH - 1)` and require NUL-terminated copy; slot 0..15. On load: read asset -> decode -> copy path -> store. On failure return `-1`.
     - `m4_sound_bgm_preload` (path): under lock, if `bgm.loaded && strcmp(bgm.path, path) == 0` return; free old pcm; clear state; read+decode new; on success set path/loaded/pos=0/playing=0/paused=0; on failure set `loaded=0, playing=0`.
     - `m4_sound_effect_unload(path)`: under lock stop active voices whose cache slot path matches `path` (`active=0`), clear that slot (free pcm, zero struct).
  7. **HCR Java audio semantics (implement exactly)**:
     - Clamp helpers: `clamp01(v)` for volumes (`v < 0 ? 0 : v > 1 ? 1 : v`), `clamp_rate(v)` = clamp `[0.501f, 1.99f]`.
     - Defaults after init/reset: `g_bgm_volume = 0.5f`, `g_effects_volume = 0.5f`. Getters also return `0.5f` when uninitialized; `is_playing` returns 0 when uninitialized; `playEffect` returns `-1` when uninitialized/load fails/no free voice.
     - BGM:
       - `play(path, loop)`: under lock, if not loaded for `path` decode+load; if failed -> no-op; set `looping = loop != 0; pos = 0; playing = 1; paused = 0;`.
       - `stop`: `playing = 0; paused = 0; pos = 0;` (keep decoded sample/path for reuse; `stopBackgroundMusic` in HCR Java stops playback).
       - `pause`: if `playing`, `paused = 1`; `resume`: if `playing && paused`, `paused = 0`; `rewind`: `pos = 0`; `is_playing`: `loaded && playing && !paused`; `get_volume`/`set_volume` clamp `[0,1]`.
     - Effects:
       - `play(path, loop, volume, pitch)`: if uninitialized return `-1`; load cache slot (fail -> `-1`); find free voice (`!active`); if none free, return `-1`; allocate `handle = g_next_handle++` (skip 0/overflow wrap back to 1), `slot`, `loop`, `paused=0`, `pos=0`, `volume=clamp01(volume)` (NOT multiplied by global `g_effects_volume`), `rate=clamp_rate(pitch)`; `active=1`; `g_stats.total_effect_plays++`; return handle.
       - `stop(handle)`: find active voice with handle -> `active=0` (no-op if missing).
       - `pause(handle)`: if active -> `paused=1`; `resume(handle)`: if active -> `paused=0`.
       - `m4_sound_effect_preload(path)`: read asset+decode into cache slot (no playback); failure logs warning.
       - `get_volume`: `g_effects_volume` (default 0.5).
       - `set_volume(v)`: `f = clamp01(v); g_effects_volume = f;` and for every active voice set `voice->volume = f` (mirrors HCR SoundPool applying new global volume to currently playing streams; future `play` still uses its explicit clamped arg).
       - `set_voice_volume(handle, v)`: clamp01 -> set `voice->volume` for matching active handle.
       - `set_voice_rate(handle, r)`: clamp_rate -> set `voice->rate` for matching active handle.
       - `stop_all`: all active voices `active=0`; `pause_all`: all active voices `paused=1`; `resume_all`: all active voices `paused=0`.
  8. **SDL device + mixer callback**:
     - `m4_sound_init()`: call `m4_sound_shutdown()` first (clears stale state); under lock reset all state, `g_bgm_volume = g_effects_volume = 0.5f`, `g_next_handle = 1`, `g_out_freq = 44100`, `g_initialized = 1`, unlock. Open device (SDL audio subsystem is already initialized by `m4_audio_init` -> `init_sdl_audio_subsystem()`):
       ```c
       SDL_AudioSpec want, have;
       SDL_zero(want);
       want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2;
       want.samples = 512; want.callback = m4_sound_callback;
       SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have,
                                                   SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
       if (!dev) {
           fprintf(stderr, "[M4-SOUND] Warning: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
           pthread_mutex_lock(&g_sound_mtx); g_initialized = 0; pthread_mutex_unlock(&g_sound_mtx);
           return;
       }
       pthread_mutex_lock(&g_sound_mtx);
       g_dev = dev; g_out_freq = have.freq > 0 ? have.freq : 44100;
       pthread_mutex_unlock(&g_sound_mtx);
       SDL_PauseAudioDevice(dev, 0);
       printf("[M4-SOUND] File mixer ready: rate=%dHz\n", g_out_freq);
       ```
     - `m4_sound_shutdown()`: under lock take `dev = g_dev; g_dev = 0; g_initialized = 0;` unlock; if `dev` call `SDL_CloseAudioDevice(dev)` outside the mutex (joins callback); then lock, free `g_bgm.pcm.samples` and all cache slot pcm buffers, memset state/stats/paths, reset volumes to 0.5, `g_next_handle = 1`, unlock.
     - `m4_sound_callback(void *ud, Uint8 *stream, int len)`: `(void)ud;` `int frames = len / 4; int16_t *out = (int16_t *)stream;` Handle `frames <= 0` return. Check initialized snapshot under lock; if `!g_initialized` -> memset(stream, 0, len); return. Determine `int muted = m4_audio_is_muted();` — **lock ordering**: `g_sound_mtx` -> `m4_audio_is_muted()` (`g_audio_mtx`); never the reverse (verified: `m4_audio_shutdown` drains players and unlocks `g_audio_mtx` before calls; add `m4_sound_*` calls outside `g_audio_mtx`).
       Process in chunks of up to 512 frames with a stack `float mix[512 * 2]` (RT-safe, no malloc):
       - zero `mix`; for each sample frame:
         - BGM: if `g_bgm.loaded && g_bgm.playing && !g_bgm.paused && g_bgm.pcm.frames > 0 && g_bgm.pcm.samples`:
           `double step = (double)g_bgm.pcm.sample_rate / (double)g_out_freq;` read interpolated stereo at `pos` (guard index `idx < frames-1`); add `l * g_bgm_volume`, `r * g_bgm_volume`; `pos += step`; if `pos >= frames`: if `looping` `pos = fmod(pos, frames)` else `playing = 0; paused = 0; pos = frames;`.
         - Each active, non-paused voice: `m4_sound_pcm_t *pcm = &g_eff_cache[v->slot].pcm;` `step = (double)v->rate * (double)pcm->sample_rate / (double)g_out_freq;` read interpolated sample at `v->pos`, add `l * v->volume`, `r * v->volume`; advance; loop/stop same rule (`active = 0` when finished non-looping).
         - Clamp each channel to `[-1.0f, 1.0f]`; if `muted` write 0, else `int16_t s = (int16_t)lrintf(ch * 32767.0f)` and update `g_stats.peak_abs_sample = max(peak, abs((int)s))`.
       - Update `g_stats.mixed_frames += frames;` and `g_stats.bgm_position = (uint64_t)g_bgm.pos; g_stats.bgm_frames = g_bgm.pcm.frames; g_stats.bgm_loaded = g_bgm.loaded; g_stats.bgm_playing = g_bgm.loaded && g_bgm.playing && !g_bgm.paused; g_stats.bgm_paused = g_bgm.paused; g_stats.bgm_looping = g_bgm.looping;` recompute `effect_cache_entries`/`active_effects` counters in `get_stats` under lock (or update at end of callback).
     - `m4_sound_get_stats`: under lock, fill all fields from `g_stats` + computed cache/active counts; safe if `out_stats == NULL`.
     - `m4_sound_set_sources`: copy strings with `snprintf(..., sizeof-1, "%s", value ? value : "")` under lock; `m4_sound_init` clears paths (runtime/tests must call `set_sources` after init).
  9. **Hook into `opensl_sdl2_m4.c`**:
     - Add `#include "loader/m4_sound.h"`.
     - In `m4_audio_init` (`opensl_sdl2_m4.c:1217`): after `init_sdl_audio_subsystem() == 0` and setting the OpenSL resolver (just before `g_initialized = 1;`), call `m4_sound_init();`. Disabled backend path leaves sound uninitialized (no device opened).
     - In `m4_audio_shutdown` (`opensl_sdl2_m4.c:1250`): after the player drain loop and before `if (g_sdl_audio_owned) SDL_QuitSubSystem(SDL_INIT_AUDIO);`, call `m4_sound_shutdown();` (outside `g_audio_mtx`).
  10. **Runtime wiring** in `src/loader/talos_runtime.c`: include `loader/m4_sound.h`; inside `if (opts->use_m4)` after the success print (line 440):
      ```c
      m4_sound_set_sources(opts->m2.assets_dir ? opts->m2.assets_dir : NULL,
                           opts->m2.apk_path ? opts->m2.apk_path : NULL);
      ```
      (`opts->m2.assets_dir/apk_path` are `const char *` resolved during prepare; pass directly.)
  11. **CMake**:
      - `talos_audio` sources add `${CMAKE_CURRENT_SOURCE_DIR}/src/audio/m4_sound_m4.c`.
      - `talos_audio` include dirs: `target_include_directories(talos_audio PRIVATE ${SDL2_INCLUDE_DIRS} ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)`.
  12. **Tests** in `tests/test_m4_audio.cpp`: include `"loader/m4_sound.h"`, `<zlib.h>` (for CRC in a minimal STORE zip helper), `<vector>`, `<fstream>` optional; add helper:
      ```cpp
      static void make_store_zip(const std::string &zip_path, const std::string &entry_name,
                                 const std::vector<uint8_t> &data);
      ```
      Build a minimal valid ZIP (local file header 30 bytes + name + data, central directory header 46 bytes + name, EOCD 22 bytes) with `crc32(0, data.data(), data.size())`, little-endian writes; entry `assets/audio/tone_440.ogg`. (Mirror the ZIP knowledge in `tests/test_apk_config.cpp`'s zip tests.)
      Add `test_host_sound_file_mixer()` (call from `main`):
      - Pre-init defaults: `TEST_CHECK(m4_sound_is_initialized() == 0); TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 0.5f) < 1e-6f); TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.5f) < 1e-6f); TEST_CHECK(m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f) == -1);`
      - `m4_audio_init` dummy (`M4_AUDIO_SDL2_DUMMY`, 44100/2/512/unmuted); `m4_sound_set_sources("tests/fixtures", nullptr);` `TEST_CHECK(m4_sound_is_initialized() == 1)`.
      - BGM volume clamps: set `2.0f` -> get `1.0f`; set `-1.0f` -> `0.0f`; set `0.5f` -> `0.5f`.
      - `m4_sound_bgm_preload("tone_440.ogg");` stats: `bgm_loaded == 1`, `bgm_frames > 2000`; `m4_sound_bgm_play("tone_440.ogg", 1)` -> `bgm_is_playing() == 1`; poll with `std::chrono::steady_clock` deadline ≤1500ms until `stats.mixed_frames > 0 && stats.bgm_position > 0`; assert.
      - Pause: `m4_sound_bgm_pause()` -> `!is_playing()`; snapshot `bgm_position`, sleep 60ms, poll stats -> `bgm_position` unchanged (compare via get; the audio callback may still run silence/effects but BGM must not advance); `m4_sound_bgm_resume()` -> playing; `m4_sound_bgm_rewind()` -> position < previous (poll/sleep small or read stats right after? rewind sets `pos=0` under mutex, `get_stats` may see callback advancing; assert `bgm_position <= previous` or capture immediately; use `bgm_position < old_pos` right after call via stats copy could race with callback advancing up to ~50ms of frames; safer: pause first, rewind, assert `bgm_position == 0`, resume). Use pause -> rewind -> assert stats.bgm_position == 0 -> resume -> playing; `m4_sound_bgm_stop()` -> `!is_playing()`.
      - Effects: default volume 0.5f. `h1 = m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f)` -> `h1 > 0`; stats `active_effects == 1`, `total_effect_plays == 1`; `m4_sound_effect_pause(h1);` (no direct state getter — verify via stats? stats has only counts; confirm no crash), `m4_sound_effect_resume(h1);`, `m4_sound_effect_set_voice_volume(h1, 0.25f);`, `m4_sound_effect_set_voice_rate(h1, 5.0f);` (clamped internally), `m4_sound_effect_stop(h1);` -> stats `active_effects == 0`.
      - Loop/global volume: `h2 = m4_sound_effect_play("tone_440.ogg", 1, 2.0f, 0.0f)` -> `h2 > 0` (volume clamped to 1, rate clamped to 0.501); wait mixed_frames increases, effect remains active; `m4_sound_effect_set_volume(2.0f)` -> `get_volume() == 1.0f`; `set_volume(-0.5f)` -> `0.0f`; `set_volume(0.25f)` -> `0.25f`; `m4_sound_effect_pause_all()` / `resume_all()`; `m4_sound_effect_stop_all()` -> `active_effects == 0`.
      - Missing asset: `m4_sound_effect_play("does_not_exist.ogg", 0, 1.0f, 1.0f) == -1`; `m4_sound_bgm_preload("does_not_exist.ogg")` -> stats `bgm_loaded == 0`.
      - Cache/unload: `m4_sound_effect_preload("tone_440.ogg")` -> stats `effect_cache_entries >= 1`; play `h3`, then `m4_sound_effect_unload("tone_440.ogg")` -> voice stopped (`active_effects == 0`), `effect_cache_entries == 0`.
      - Asset dir source: create temp dir, write `<tmp>/assets/audio/tone_440.ogg` (copy fixture bytes), `m4_sound_set_sources((tmp + "/assets").c_str(), nullptr)`; `h4 = m4_sound_effect_play("audio/tone_440.ogg", 0, 1.0f, 1.0f)` -> `h4 > 0`; stop.
      - APK zip source: create temp zip with `make_store_zip(zip_path, "assets/audio/tone_440.ogg", fixture_bytes)`; `m4_sound_set_sources(nullptr, zip_path.c_str())`; `m4_sound_bgm_preload("audio/tone_440.ogg")` -> stats `bgm_loaded == 1`; `m4_sound_bgm_play("audio/tone_440.ogg", 0)` -> playing; stop.
      - Mute: `m4_audio_set_muted(1)` then play effect/wait one callback; stats `peak_abs_sample` should not increase while muted (or leave muted test to peak check: snapshot peak, wait 30ms, unmuted peak unchanged); `m4_audio_set_muted(0)`.
      - Shutdown: `m4_audio_shutdown();` -> `TEST_CHECK(m4_sound_is_initialized() == 0); TEST_CHECK(m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f) == -1);` and `m4_audio_is_initialized() == 0`. Re-init cycle once (`m4_audio_init` dummy -> `m4_sound_set_sources("tests/fixtures", nullptr)` -> play effect -> shutdown) to exercise repeated lifecycle.
      - Cleanup temp dir, print `[PASS] test_host_sound_file_mixer\n`.
- **MIRROR**: SDL subsystem/device lifecycle and mutex style (`src/audio/opensl_sdl2_m4.c:493-560, 1217-1311`), M4 init/shutdown wiring (`src/loader/talos_runtime.c:431-441, 680-686`), polling deadline test style (`tests/test_m4_audio.cpp:216-228`), zip asset naming (`src/stubs/ndk_stubs_m1.c:604-620`).
- **IMPORTS**: `include/loader/m4_sound.h` in `talos_runtime.c` and `test_m4_audio.cpp`; `loader/m4_sound.h` in `src/audio/opensl_sdl2_m4.c`; `<zlib.h>`/`<vector>` in `test_m4_audio.cpp`.
- **GOTCHA**:
  - `m4_sound_shutdown` must close the SDL device **outside** `g_sound_mtx`; `SDL_CloseAudioDevice` waits for the callback thread, which locks `g_sound_mtx`. Call it before `SDL_QuitSubSystem(SDL_INIT_AUDIO)` in `m4_audio_shutdown`.
  - Never call `m4_audio_is_muted()` while holding `g_audio_mtx` from sound code paths; `m4_audio_shutdown` drains players and unlocks `g_audio_mtx` before anything else, so callback locking order `g_sound_mtx -> g_audio_mtx` is safe.
  - `m4_audio_init` calls `m4_sound_init()` only on the non-disabled path; `m4_sound_init` begins with `m4_sound_shutdown()` (safe no-op when no device).
  - `m4_sound_set_sources` must be called after `m4_audio_init` (init clears paths); `talos_runtime.c` and tests follow this order.
  - Use `fmod` for loop wrap only after `pos >= frames`; guard against zero-frame samples before divisions/indexing.
  - `SDL_OpenAudioDevice` with `SDL_AUDIO_ALLOW_FREQUENCY_CHANGE` may return `have.freq != 44100`; always resample by `pcm.sample_rate / g_out_freq`.
  - `stb_vorbis.c` compiled via `#include` in `m4_sound_m4.c` — suppress warnings around include; do not add to CMake sources. Decode buffer ownership: free `talos_zip_read_entry` buffer after `m4_sound_decode_ogg`.
  - Effect cache `path` matching must normalize nothing (HCR passes exact asset-relative path consistently) but compare bounded strings; `unload` by path stops matching voices before freeing PCM so callback never reads freed memory.
- **VALIDATE**:
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R talos_audio_tests'
  ```

### Task 6: Rewire `Cocos2dxActivity` audio hooks to `m4_sound_*`
- **ACTION**: Replace the 24 audio no-op hooks in `src/jni/android_cocos2dx_m2.cpp:156-179` with calls into `m4_sound_*`, link `talos_audio` into `talos_runtime`, and add hook-level tests in `tests/test_m2_state.cpp`.
- **IMPLEMENT**:
  1. In `src/jni/android_cocos2dx_m2.cpp`: add `#include "loader/m4_sound.h"`; replace lines 156-179 with:
     ```cpp
     act_cl->Hook(env, "preloadBackgroundMusic",
                  +[](std::shared_ptr<jnivm::String> path) {
                      m4_sound_bgm_preload(str_or(path).c_str());
                  });
     act_cl->Hook(env, "playBackgroundMusic",
                  +[](std::shared_ptr<jnivm::String> path, jboolean loop) {
                      m4_sound_bgm_play(str_or(path).c_str(), loop != JNI_FALSE);
                  });
     act_cl->Hook(env, "stopBackgroundMusic", +[]() { m4_sound_bgm_stop(); });
     act_cl->Hook(env, "pauseBackgroundMusic", +[]() { m4_sound_bgm_pause(); });
     act_cl->Hook(env, "resumeBackgroundMusic", +[]() { m4_sound_bgm_resume(); });
     act_cl->Hook(env, "rewindBackgroundMusic", +[]() { m4_sound_bgm_rewind(); });
     act_cl->Hook(env, "isBackgroundMusicPlaying",
                  +[]() -> jboolean { return m4_sound_bgm_is_playing() ? JNI_TRUE : JNI_FALSE; });
     act_cl->Hook(env, "getBackgroundMusicVolume",
                  +[]() -> jfloat { return (jfloat)m4_sound_bgm_get_volume(); });
     act_cl->Hook(env, "setBackgroundMusicVolume",
                  +[](jfloat volume) { m4_sound_bgm_set_volume((float)volume); });
     act_cl->Hook(env, "playEffect",
                  +[](std::shared_ptr<jnivm::String> path, jboolean loop, jfloat volume,
                      jfloat pitch) -> jint {
                      return (jint)m4_sound_effect_play(str_or(path).c_str(), loop != JNI_FALSE,
                                                        (float)volume, (float)pitch);
                  });
     act_cl->Hook(env, "stopEffect", +[](jint handle) { m4_sound_effect_stop((int)handle); });
     act_cl->Hook(env, "pauseEffect", +[](jint handle) { m4_sound_effect_pause((int)handle); });
     act_cl->Hook(env, "resumeEffect", +[](jint handle) { m4_sound_effect_resume((int)handle); });
     act_cl->Hook(env, "getEffectsVolume",
                  +[]() -> jfloat { return (jfloat)m4_sound_effect_get_volume(); });
     act_cl->Hook(env, "setEffectsVolume",
                  +[](jfloat volume) { m4_sound_effect_set_volume((float)volume); });
     act_cl->Hook(env, "setEffectVolume", +[](jint handle, jfloat volume) {
         m4_sound_effect_set_voice_volume((int)handle, (float)volume);
     });
     act_cl->Hook(env, "setEffectRate", +[](jint handle, jfloat rate) {
         m4_sound_effect_set_voice_rate((int)handle, (float)rate);
     });
     act_cl->Hook(env, "preloadEffect",
                  +[](std::shared_ptr<jnivm::String> path) {
                      m4_sound_effect_preload(str_or(path).c_str());
                  });
     act_cl->Hook(env, "unloadEffect",
                  +[](std::shared_ptr<jnivm::String> path) {
                      m4_sound_effect_unload(str_or(path).c_str());
                  });
     act_cl->Hook(env, "stopAllEffects", +[]() { m4_sound_effect_stop_all(); });
     act_cl->Hook(env, "pauseAllEffects", +[]() { m4_sound_effect_pause_all(); });
     act_cl->Hook(env, "resumeAllEffects", +[]() { m4_sound_effect_resume_all(); });
     ```
     (Note: hook names/signatures are the existing `jnivm::Hook` lookups; keep exact member names and parameter types from lines 156-179.)
  2. `CMakeLists.txt`: change `talos_runtime` link line to
     `target_link_libraries(talos_runtime PUBLIC talos_loader talos_graphics talos_audio)`.
     (CMake allows forward reference to `talos_audio` defined later; if configure errors on older CMake, also add `target_link_libraries(talos_runtime PUBLIC talos_audio)` after the `talos_audio` block.)
  3. `tests/test_m2_state.cpp`: add includes `"loader/m4_audio.h"`, `"loader/m4_sound.h"`, and `test_cocos2dx_audio_hooks()` (called from `main`):
     - Setup temp data dir; `m4_audio_config_t acfg{}; acfg.backend = M4_AUDIO_SDL2_DUMMY; acfg.sample_rate_hz = 44100; acfg.channels = 2; acfg.buffer_frames = 512; TEST_CHECK(m4_audio_init(&acfg) == 0);` then `m4_sound_set_sources("tests/fixtures", nullptr);`.
     - Configure `M2RuntimeState` / VM same as `test_cocos2dx_state_and_hooks` (`s.runtime_mode = M2_RUNTIME_COCOS2DX`, `s.activity_class = "org/cocos2dx/lib/Cocos2dxActivity"`, data dirs, `std::unique_ptr<jnivm::VM>(new jnivm::VM(true, false))`, `vm->initialize()`, `m2_register_all_classes(env.get())`, `jenv = env->GetJNIEnv()` or `jni_m2_get_jnienv_softfp()`? Existing test uses `env->GetJNIEnv()`? Match line 363-478 pattern; call static methods through the jnivm VM's JNIEnv used there).
     - Call static hooks on `org/cocos2dx/lib/Cocos2dxActivity` (get method IDs via `GetStaticMethodID`):
       - `getBackgroundMusicVolume()F` -> `0.5f`; `setBackgroundMusicVolume(2.0f)` -> `get` returns `1.0f`; set `0.5f`.
       - `playBackgroundMusic("tone_440.ogg", Z)` -> `isBackgroundMusicPlaying() == JNI_TRUE`; `pauseBackgroundMusic()` -> false; `resumeBackgroundMusic()` -> true; `rewindBackgroundMusic()`; `stopBackgroundMusic()` -> false.
       - `getEffectsVolume()F` -> `0.5f`; `setEffectsVolume(2.0f)` -> `1.0f`; `setEffectsVolume(0.5f)` -> `0.5f`.
       - `playEffect("tone_440.ogg", false, 1.0f, 1.0f)I` -> handle > 0; `pauseEffect(h)`, `resumeEffect(h)`, `setEffectVolume(h, 0.25f)`, `setEffectRate(h, 1.5f)`, `stopEffect(h)`; `stopAllEffects()`, `pauseAllEffects()`, `resumeAllEffects()`.
       - `playEffect("missing.ogg", false, 1.0f, 1.0f)I` -> `-1`; `preloadEffect("tone_440.ogg")`, `unloadEffect("tone_440.ogg")` return void no crash.
     - Teardown order: destroy VM (`vm.reset()`), `m4_audio_shutdown()`, restore/clear `m2_runtime_state`, `rm_rf_dir(tmp.c_str())`, print `[PASS] test_cocos2dx_audio_hooks\n`.
     - Existing `test_cocos2dx_state_and_hooks` and `test_cocos2dx_init_defaults` keep passing (audio hooks not exercised there).
- **MIRROR**: Hook block style (`android_cocos2dx_m2.cpp:156-179`), `str_or(path).c_str()` usage (`android_cocos2dx_m2.cpp:198-210`), Cocos state test setup/cleanup (`test_m2_state.cpp:363-478`).
- **IMPORTS**: `android_cocos2dx_m2.cpp` add `"loader/m4_sound.h"`; test add `"loader/m4_audio.h"`, `"loader/m4_sound.h"`.
- **GOTCHA**:
  - `jboolean` is `uint8_t`; compare `loop != JNI_FALSE` when passing to `int`.
  - Passing `jfloat` into C `float` is safe in the hard-float host hook (hook lambdas are host C++ ABI, not guest softfp); existing hooks use `jfloat` directly.
  - In `test_m2_state.cpp`, `test_cocos2dx_state_and_hooks` currently asserts `check_state_defaults(s)` after `vm.reset()`; the new audio test must leave global audio uninitialized (`m4_audio_shutdown`) and M2 state reset/cleared so later tests/cleanup checks remain valid.
  - `m4_sound` functions must be safe before init (hooks may be installed/called with `--audio off`): defaults `0.5f`, `false`, `-1`, no-ops (Task 5 implementation requirement).
  - `talos_runtime` now publicly links `talos_audio`; tests linking `talos_runtime` (including `talos_m2_state_tests`) get SDL2 transitively through `talos_app`/`talos_runtime` (SDL2 flags are PUBLIC on `talos_audio`).
- **VALIDATE**:
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R "talos_m2_state_tests|talos_audio_tests"'
  ```

### Task 7: Update porting guide and README documentation
- **ACTION**: Update `docs/porting-guide.md` and `README.md` to describe the newly implemented Cocos2d-x core features, `TALOS_FONT_PATH`, `argN`, and updated test/fixture notes.
- **IMPLEMENT**:
  1. `docs/porting-guide.md`:
     - Environment variables line 44: add `TALOS_FONT_PATH=/path/to/font.ttf` overrides the TTF font used by `Cocos2dxBitmap.createTextBitmap` (otherwise `.ttf` font names resolve from APK/assets `fonts/` or system fallbacks).
     - "Cocos2d-x Runtime Notes" (lines 53-63):
       - Java/JNI bridge bullet: mention `Cocos2dxBitmap.createTextBitmap` is implemented and forwards `(width, height, RGBA8888)` via guest `nativeInitBitmapDC`.
       - Add audio bullet: `Cocos2dxActivity` music/effect methods are backed by the M4 host OGG mixer (`Cocos2dxMusic`/`Cocos2dxSound` semantics: default 0.5 volumes, clamped volumes `[0,1]`, effect rate/pitch `[0.501,1.99]`, BGM loop/play/pause/resume/rewind/stop, effect preload/unload/stop all); assets load from APK `assets/` or `<assets_dir>` (or absolute file paths), respecting `--audio off/dummy/live` and mute.
       - "Not implemented" bullet line 62: remove `Cocos2dxBitmap.createTextBitmap` and Java audio hooks from the list; keep IME/text input, accelerometer; note ShadowStroke variant not implemented if relevant.
     - Section 3 return spec table (around lines 162-171): add `argN` row (done in Task 2; ensure wording consistent) and a one-line note that `N` is 1-based method parameter and fields warn/return default.
  2. `README.md`:
     - Line 11 runtime bullet: add bitmap text rendering (`Cocos2dxBitmap.createTextBitmap` via stb_truetype) and Cocos2d-x Java audio via M4 OGG mixer (stb_vorbis, APK asset loading).
     - Line 9/10/23-24 layout bullets: include `m4_sound.h`, `src/audio/m4_sound_m4.c`, `src/jni/cocos_text_m2.cpp`, `third_party/stb`.
     - Line 31 tests bullet: change "Asset-free CTest unit and synthetic integration suite" to mention self-contained fixtures under `tests/fixtures/` (Lato OFL font, generated 440 Hz OGG); line 62 test paragraph keep "All 13 CTest cases" (no new test executables added) and mention bitmap text/audio/`argN` coverage.
     - Optionally mention `[jni.hooks]` `argN` in the README drop-in paragraph (line ~48) or leave detail to porting guide.
- **MIRROR**: Existing doc style/table format in `docs/porting-guide.md` lines 53-63 and 160-173; README bullets lines 9-33 and 60-75.
- **IMPORTS**: N/A.
- **GOTCHA**:
  - Do not promise features outside scope (accelerometer, IME, ShadowStroke bitmap variant, MP3/WAV audio, M2 480x320 resolution fix).
  - Keep the documented defaults accurate: audio defaults changed from `1.0f` to `0.5f` (matching HCR Java).
  - README Quick Start uses `/workspace`; validation docs use `/src`; don't confuse paths in commands.
- **VALIDATE**:
  ```sh
  grep -n "TALOS_FONT_PATH\|argN\|createTextBitmap\|OGG\|m4_sound" docs/porting-guide.md README.md
  git diff --check
  ```

---

## Testing Strategy

### Unit Tests

| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| `test_apk_config.cpp::test_arg_passthrough_return_specs` | hooks `arg2` int/bool/string/object/float, `arg3` out-of-range on `(II)I`, field hook with `arg`? (not required) | int 42, bool JNI_TRUE/FALSE, strings pass through, float 1.25f, out-of-range returns 0 + `[JNI-HOOK] WARN` printed | Yes (out-of-range, object/string) |
| `test_m2_state.cpp::test_cocos_text_rasterizer` | fixture font via `TALOS_FONT_PATH`, `"Hello"`, `""`, `"AB\nCD"`, `"AB\n"`, wrapped/clipped text, alignments, asset font `test.ttf`, missing font | positive dims, `w*h*4` bytes, premultiplied white invariant (`r=g=b=a`), newline heights, wrap width/height clipping, alignment shifts, asset resolution ok, missing font false | Yes (empty, newlines, clip, alignment, missing font) |
| `test_m2_boot.cpp::test_cocos2dx_boot_loop_m2` (extended) | fake render calls `Cocos2dxBitmap.createTextBitmap("Hello","Arial",24,3,0,0)` once; fake module exports `Java_..._nativeInitBitmapDC`; `TALOS_FONT_PATH=tests/fixtures/test_font.ttf` | `nativeInitBitmapDC` called once; `w>0,h>0`; byte array size `w*h*4`; nonzero bytes; `r=g=b=a`; existing loop/input assertions unchanged | Yes (missing callback export path warns, covered indirectly by hook check) |
| `test_m4_audio.cpp::test_host_sound_file_mixer` | dummy SDL audio; BGM preload/play/pause/resume/rewind/stop/volume clamps; effects play/pause/resume/stop/loop/rate/volume/global volume/unload/stop-all/missing file; assets under `tests/fixtures`; `<tmp>/assets/audio/...`; STORE zip entry `assets/audio/tone_440.ogg`; mute; shutdown + re-init | BGM `loaded/frames>2000`, playing transitions, pos freezes on pause, rewind resets to 0 while paused; effect handles >0, missing file -1, clamps 0/1 and 0.501/1.99, cache entry add/remove, zip + assets_dir resolution, pre-init/post-shutdown defaults (0.5f, -1), peak logic under mute | Yes (missing asset, empty cache, unload while playing, repeated init/shutdown) |
| `test_m2_state.cpp::test_cocos2dx_audio_hooks` | Cocos2dxActivity static hooks with dummy M4 audio + `tests/fixtures` sources | volume defaults 0.5f/clamps 1.0f; BGM playing/pause/resume/stop booleans; playEffect handle >0, missing -1; voice/all control calls no crash | Yes (missing asset, uninitialized defaults) |

### Edge Cases Checklist
- [x] Empty input (`createTextBitmap("")` -> space bitmap; empty audio path -> fail/no-op)
- [x] Maximum size input (bitmap dimension/pixel caps, OGG decoded frame cap `M4_SOUND_MAX_FRAMES`)
- [x] Invalid types (argN referencing missing parameter, non-numeric `argX`, field hook with `argN`, wrong referenced arg type documented)
- [x] Concurrent access (SDL callback thread vs guest main thread under `g_sound_mtx`; audio mutex ordering; font cache mutex)
- [ ] Network failure (N/A — no runtime network access; vendoring is build-time only)
- [x] Permission/unreadable asset (missing file/APK entry -> warning, `-1`/false, no crash)
- [x] Repeated lifecycle (`m4_audio_init`/`m4_audio_shutdown` cycles; boot callback cleared via RAII; effect unload while playing)
- [x] Muted/disabled audio (getters keep defaults; mixer outputs silence; hooks safe before init)

---

## Validation Commands

### Static Analysis
No separate type checker; compiler warnings under `-Wall -Wextra` plus whitespace checks:
```sh
git diff --check
```
EXPECT: no output.

Check for compiler warnings in changed files during the Release build (build log tail):
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 2>&1 | tee /tmp/talos_build.log'
```
EXPECT: build succeeds with zero warnings from `cocos_text_m2.cpp`, `android_cocos2dx_m2.cpp`, `m4_sound_m4.c`, `opensl_sdl2_m4.c`, `talos_jni_runtime.cpp`, and tests (stb implementation warnings are suppressed by the pragma guards around its include).

### Unit Tests
```sh
# Targeted suites for all changed areas
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R "talos_apk_config_tests|talos_m2_state_tests|talos_runtime_tests|talos_audio_tests"'
```
EXPECT: 4/4 targeted tests pass.

### Full Test Suite
```sh
# Release
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && (cd build-armhf && ctest --output-on-failure)'

# Debug
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-dbg -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-dbg --parallel 4 && (cd build-dbg && ctest --output-on-failure)'
```
EXPECT: All 13 CTest cases pass in both configurations (`ctest -N` count unchanged; new cases are inside existing test executables).

### Database Validation
N/A — no database.

### Browser Validation
N/A — no browser UI.

### Manual Validation
- [ ] Optional local HCR smoke (only if untracked `Testing/hcr/HCR.apk` exists; never required by CI):
  ```sh
  docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
    'TALOS_FONT_PATH=tests/fixtures/test_font.ttf timeout 120 ./build-armhf/talos-loader --offscreen --audio dummy --frames 10 --data-dir /tmp/talos_hcr /src/Testing/hcr/HCR.apk'
  ```
  EXPECT: boot logs include `[M4-SOUND] File mixer ready`, no crash/hang from audio/bitmap hooks, `[Cocos2dx] Completed 10 nativeRender() frame(s)...`; missing game-specific Java hooks still surface through the normal probe/warn path (expected — HCR-specific hooks are out of scope).
- [ ] Optional M2 headless Cocos smoke (`--m2 --cocos2dx --offscreen --audio dummy --frames 5 ...`) completes without new warnings/errors.
- [ ] Verify `git status` shows only intended files (no `Testing/`, build dirs, or APKs staged).

---

## Acceptance Criteria
- [ ] All 7 tasks completed
- [ ] All validation commands pass (Release + Debug full CTest; targeted suites)
- [ ] `argN` works for static/instance methods across primitive/object returns, warns and returns default when out of range
- [ ] `Cocos2dxBitmap.createTextBitmap` rasterizes text with font resolution/caching and invokes guest `nativeInitBitmapDC(w,h,byte[])` with premultiplied white RGBA8888 pixels
- [ ] `Cocos2dxActivity` audio hooks control the M4 host OGG mixer with HCR Java-compatible defaults/clamps/state; audio loads from `<assets_dir>`, APK zip `assets/`, and absolute paths
- [ ] `m4_sound` lifecycle is clean across repeated init/shutdown and disabled/dummy audio
- [ ] Docs (`docs/porting-guide.md`, `README.md`) reflect new behavior
- [ ] No new compiler warnings in changed files; no changes to `third_party/libjnivm`
- [ ] No HCR-specific hooks/config or HCR APK dependency added

## Completion Checklist
- [ ] Code follows discovered patterns (naming, `[Tag]` logging, `0/-1`/bool error returns, RAII guards, mutex discipline)
- [ ] Error handling matches codebase style (warn + continue for optional, fail fast for required boot pieces)
- [ ] Logging follows codebase conventions (`[Cocos2dx]`, `[M4-SOUND]`, `[JNI-HOOK]`)
- [ ] Tests follow test patterns (`TEST_CHECK`, temp dirs, polling deadlines, `[PASS]` prints, no external assets required beyond committed fixtures)
- [ ] No hardcoded game paths/strings; only generic font/env/system fallbacks
- [ ] Documentation updated (porting guide, README)
- [ ] No unnecessary scope additions (see NOT Building)
- [ ] Self-contained — no questions needed during implementation

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| stb headers unavailable at implement time or emit warnings under `-Wall -Wextra` | Low/Medium | Medium | Curl from GitHub on host, commit vendored files; wrap `stb_vorbis.c` include and `stb_truetype.h` include with GCC diagnostic push/ignore/pop; verify build log |
| SDL callback/shutdown deadlock or use-after-free on effect unload/BGM swap | Medium | High | Close device outside `g_sound_mtx`; `m4_sound_shutdown` before `SDL_QuitSubSystem`; stop voices before freeing PCM on unload/replace; lock ordering `g_sound_mtx -> g_audio_mtx`; repeated init/shutdown test |
| Audio timing tests flaky under dummy SDL thread scheduling | Medium | Medium | Poll with `steady_clock` deadlines (existing 800-1500 ms style) instead of exact sleeps; pause before asserting rewind position; assert monotonic/structure not exact frame counts |
| Font metrics differ from Android `Paint` (leading/kerning/alignment rounding) | Medium | Low/Medium | HCR-compatible formulas captured in Task 3 (ceil widths, line height ascent+descent, alignment bits); tests assert structural invariants, not pixel-exact Android output; document approximation in porting guide |
| Font tests environment-dependent (system fallback fonts on non-Docker host) | Low | Medium | Tests run in `talos-armhf-buster` (no system fonts); font tests use `TALOS_FONT_PATH`/asset fixture; missing-font assertion documented as Docker-only |
| Hook semantics mismatch with HCR Java (`setEffectsVolume` vs per-play volume, pitch clamp bounds) | Medium | Medium | Explicit clamp/default rules in Task 5; hook tests assert 0.5 defaults, 0/1 clamps, `-1` on missing asset, global-volume-overrides-active-voices behavior |
| `g_native_bitmap_dc` stale pointer after unload/re-boot or callback missing | Low | High | RAII guard clears on every boot exit; hook warns once and skips when null |
| OGG fixture generation differs by ffmpeg version | Low | Low | Test asserts `frames > 2000` and playback/mixing stats, not exact byte/sample counts; fixture committed to repo |
| Build ordering/CMake forward link (`talos_runtime -> talos_audio`) | Low | Low | CMake resolves forward targets; fallback append `target_link_libraries(talos_runtime PUBLIC talos_audio)` after `talos_audio` definition |

## Notes
- **HCR Java bitmap reference semantics** (self-contained summary; source was local untracked jadx output under `Testing/hcr/.../org/cocos2dx/lib/Cocos2dxBitmap.java`):
  - White opaque paint (`-1`), antialias on, text size `fontSize` px.
  - `alignment & 15`: `1` left (default), `2` right, `3` center. `(alignment >> 4) & 15`: `1` top (default), `2` bottom, `3` center; vertical offset only applies when requested `maxHeight > totalHeight`.
  - `bitmapWidth = maxWidth == 0 ? ceil(max measured line width) : maxWidth`; `bitmapHeight = maxHeight == 0 ? totalHeight : maxHeight`; `heightPerLine = ceil(fontMetrics.bottom - fontMetrics.top)`.
  - Line splitting drops trailing empty newline tokens; empty text becomes `" "`; multiple consecutive newlines collapse; leading/trailing newline becomes space. Line limit only if `maxHeight / heightPerLine > 0`.
  - `nativeInitBitmapDC(int width, int height, byte[] pixels)` receives `w*h*4` bytes of ARGB_8888 copy (`copyPixelsToBuffer`, native byte order). White premultiplied paint yields `{c,c,c,c}` per pixel for any channel order, which is what Task 3 outputs.
- **HCR Java audio reference semantics** (self-contained summary; source was local untracked jadx output under `Testing/hcr/.../org/cocos2dx/lib/{Cocos2dxMusic,Cocos2dxSound,Cocos2dxActivity}.java`):
  - BGM single player: play(path, loop), stop, pause, resume, rewind, isPlaying, preload, get/set volume; default volume `0.5`, clamp `[0,1]`; path is asset-relative or leading `/` absolute file path.
  - Effects: `playEffect(path, loop, volume, pitch) -> int streamID` (clamp volume `[0,1]`, pitch `[0.501,1.99]`, `-1` on error/load failure); stop/pause/resume per handle; `setEffectVolume(handle, f)` clamp `[0,1]` per voice; `setEffectRate(handle, f)` clamp `[0.501,1.99]`; `setEffectsVolume(f)` clamps, stores global default `0.5`, and applies `f` to all currently playing voices (not multiplied into future `playEffect` volume args); `getEffectsVolume()` returns global; preload/unload per path (unload stops streams for that path); stop/pause/resume all effects.
- **Vendoring rule**: `third_party/libjnivm` must not be modified (stated in `src/jni/talos_jni_runtime.cpp` header comment); new third-party code goes under `third_party/stb/` with provenance in its README.
- **Fixtures are committed**: `tests/fixtures/tone_440.ogg`, `tests/fixtures/test_font.ttf` (Lato Regular, SIL OFL 1.1), `tests/fixtures/OFL-Lato.txt`; `.gitignore` ignores `Testing/`, `*.apk`, `*.obb`, `*.zip`, `*.so`, `build*/` but not `.ogg`/`.ttf`.
- **Build environment**: only `talos-armhf-buster` Docker (`--platform linux/arm/v7`, image has SDL2, zlib, python3, no fonts/ffmpeg/vorbis tools) can compile/run tests; host is macOS arm64 and used only for fixture generation and git.
- **Hook arg layout**: libjnivm's hook dispatch builds `jvalue values[]` containing only declared method parameters (no `this`), which makes `arg1` the first Java parameter for both static and instance hooks.
- **No new CTest binaries**: all new tests extend existing executables (`talos_apk_config_tests`, `talos_m2_state_tests`, `talos_runtime_tests`, `talos_audio_tests`), keeping the documented 13 CTest case count.
