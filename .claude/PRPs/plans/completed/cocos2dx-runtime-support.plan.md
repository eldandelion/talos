# Plan: Cocos2d-x Runtime Support for Talos

## Summary
Add a game-agnostic Cocos2d-x runtime path to Talos that boots an unmodified 32-bit Android Cocos2d-x APK (`armeabi-v7a`, softfp) inside the existing armhf process. The new `M2_RUNTIME_COCOS2DX` path owns an EGL context over the active M2 headless or M3 graphics backend, registers proxy Java classes and hooks for the Cocos2d-x Java bridge (`Cocos2dxActivity`, `Cocos2dxHelper`, `Cocos2dxUserDefault`, `Cocos2dxBitmap`, `Cocos2dxGLSurfaceView`, `MessageRunInUIThread`), and drives the guest renderer exports (`nativeSetPaths`, `nativeInit`, `nativeResize`, `nativeRender`, `nativeOnPause`/`nativeOnResume`, touch/key events) directly through `ABI_SOFTFP` function pointers.

Most of the plumbing already exists in the working tree from prerequisite work: APK engine detection (`APK_ENGINE_COCOS2DX`), INI `runtime_mode = "cocos2dx"`, `--cocos2dx` CLI parsing, APK engine routing to `M2_RUNTIME_COCOS2DX`, and runtime PASS logging. This plan adds the missing runtime implementation, tests, and documentation, and validates against the HCR 1.37.2 fixture (`com.fingersoft.hillclimb`, `MainActivity extends Cocos2dxActivity`, `libgame.so` with `JNI_OnLoad` returning `JNI_VERSION_1_4`).

## User Story
As a Talos user porting a Cocos2d-x Android game,
I want `talos-loader game.apk` to detect and boot the Cocos2d-x Java/JNI bridge without writing C++,
So that the game renders through the existing M2/M3 graphics stack, responds to input, persists user defaults, and can be tuned with a sidecar INI.

## Problem → Solution
Talos detects `APK_ENGINE_COCOS2DX` and routes it to `M2_RUNTIME_COCOS2DX`, but `jni_m2_boot_and_run()` falls through to the UnityPlayer branch (`src/jni/jni_bridge_m2.cpp:378-403`), where there is no `com/unity3d/player/UnityPlayer` and the Cocos2d-x Java/JNI surface is unregistered. Additionally, Android framework proxies lack `getAssets()`/`AssetManager`, shared-prefs access is private to `android_framework_m2.cpp`, and the NDK asset stubs lack `AAssetManager_fromJava`/`AAsset_openFileDescriptor`. → Implement a dedicated Cocos2d-x runtime module (`src/jni/android_cocos2dx_m2.cpp`), extend the framework proxies and shared-prefs accessors, add NDK asset JNI entrypoints, wire the boot dispatch, and cover the path with unit tests and docs.

## Metadata
- **Complexity**: Large
- **Source PRD**: N/A
- **PRD Phase**: standalone
- **Estimated Files**: ~16 (3 new/modified runtime TUs + framework/internal/bridge/CMake/usage + 5-6 test files + 2 docs)

---

## UX Design

### Before
```text
talos-loader game.apk
  -> apk_inspect_archive(): engine=APK_ENGINE_COCOS2DX (4)
  -> talos_runtime.c routes runtime_mode = M2_RUNTIME_COCOS2DX
  -> jni_m2_boot_and_run():
       on_boot_and_run? no
       NATIVE_ACTIVITY? no
       -> UnityPlayer branch
          - looks for libmain.so / UnityPlayer class / JNI_VERSION_1_6
          - FAIL: Unity boot fails on a Cocos2d-x APK
```

### After
```text
talos-loader game.apk
  -> apk_inspect_archive(): engine=APK_ENGINE_COCOS2DX (4)
  -> talos_runtime.c routes runtime_mode = M2_RUNTIME_COCOS2DX
  -> jni_m2_init():
       default activity_class = org/cocos2dx/lib/Cocos2dxActivity
       framework: Register AssetManager, Context.getAssets(), Cocos2dxActivity
       cocos2dx: Register Cocos2dx{Activity,Renderer,Helper,UserDefault,Bitmap,GLSurfaceView}
                 and MessageRunInUIThread proxies
       hooks: Cocos2dxActivity / Helper / UserDefault / Bitmap / GLSurfaceView
       instantiate: game MainActivity (clazz=com/.../MainActivity,
                                        base=Cocos2dxActivity) as native_activity
  -> jni_m2_boot_and_run():
       COCOS2DX -> talos_boot_cocos2dx()
         - find module exporting Cocos2dxRenderer_nativeInit/nativeRender
         - call JNI_OnLoad on modules that export it (accept 1.1/1.2/1.4/1.6)
         - resolve guest exports (ABI_SOFTFP)
         - own EGL display/surface/context on M3 (use_external_egl) or M2 stub
         - nativeSetPaths(apk_path), nativeInit(w,h), nativeResize(w,h), nativeOnResume()
         - loop: poll quit/focus/input -> guest natives -> nativeRender() -> eglSwapBuffers()
         - nativeOnPause(), EGL cleanup, dump JNI trace, counters
  -> [M5] PASS: Cocos2d-x boot + N live GLES frame(s) succeeded ...
     or [M2] PASS: Cocos2d-x boot and N nativeRender() frame(s) succeeded!
```

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| `talos-loader game.apk` (Cocos APK) | Routed to Cocos mode, falls into Unity boot and fails | Boots via Cocos2d-x host loop | Auto-detected via APK libs or dex marker |
| `talos-loader --cocos2dx ...` | Flag parsed, no boot path | Forces Cocos2d-x boot | Existing parser in `talos_cli.c` |
| INI `[app] runtime_mode = "cocos2dx"` | Parsed and applied, no boot path | Boots Cocos2d-x | Existing INI mapping in `talos_runtime.c` |
| CLI `--help` | Does not mention `--cocos2dx`; `--m2` says Unity only | Lists `--cocos2dx`; `--m2` notes Unity / Cocos2d-x | `src/loader/talos_app.c` |
| SharedPreferences via `Cocos2dxUserDefault` | No proxy class | Read/write/contains/flush hooks backed by `<data-dir>/shared_prefs/cocos2dxprefs.tsv` | Bucket key is game-agnostic (`cocos2dxprefs`) |
| `Android.content.Context.getAssets()` / `getAssetManager()` | Unsupported | Returns `AssetManager` proxy | `AAssetManager_fromJava`/`AAsset_openFileDescriptor` added |
| Game-specific Java members (e.g. `MainActivity` non-native helpers) | N/A | Default/unknown behavior; trace with `--generate-config`, fill via `[jni.hooks]` | Not hardcoded in Talos |

---

## Mandatory Reading

Files that MUST be read before implementing:

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `src/jni/jni_bridge_m2.cpp` | 162-290, 340-420 | `jni_m2_init` defaults, EGL table registration, class registration order, `jni_m2_boot_and_run` dispatch, `clear_pending_jni_exception` |
| P0 (critical) | `src/jni/android_framework_m2.cpp` | 18-100, 145-175, 298-445, 814-945, 1088-1200, 1550-1610, 1740-1870 | Prefs normalization/load/save and lock order; `} /* namespace */` boundary; `JavaContext`/`JavaActivity`; registration and hook phases; `m2_instantiate_runtime_objects`; activity accessors |
| P0 (critical) | `src/jni/android_cocos2dx_m2.cpp` | NEW | New file: Cocos proxies, hooks, `talos_boot_cocos2dx` |
| P0 (critical) | `src/jni/android_classes_m2_internal.hpp` | 1-45, 250-292 | `make_jobj`/`make_jstr`/`str_or`; phase prototypes; new declarations |
| P1 (important) | `src/jni/android_classes_m2.hpp` | 33-112 | `M2RuntimeState` fields, `m2_get_cpp_env`, state accessors |
| P1 (important) | `src/jni/android_classes_m2.cpp` | 100-140 | `m2_register_all_classes` phase order |
| P1 (important) | `src/jni/native_activity_m2.cpp` | 60-235 | Monotonic clock, focus/input pumping, timeout, swap counter loop to mirror |
| P1 (important) | `src/jni/android_unity_m2.cpp` | 30-140 | Free-lambda static hooks, leading `ENV*`, `make_jobj`/`make_jstr` |
| P1 (important) | `src/stubs/ndk_stubs_m1.c` | 1-20, 540-725, 779-860 | Asset implementation, includes, `k_ndk_m1` table |
| P1 (important) | `src/stubs/egl_gles_headless_m2.c` | 180-360, 1025-1075 | M2 EGL signatures/behavior, `egl_gles_m2_lookup`, counters |
| P1 (important) | `include/loader/m3_graphics.h` | 1-80 | `m3_graphics_lookup_proc`, swap/draw counters, `m3_graphics_poll_events` |
| P1 (important) | `include/loader/m2_runtime.h` | 13-152 | `m2_input_event_t`, `m2_config_t`, `M2_RUNTIME_COCOS2DX`, M2 EGL prototypes |
| P1 (important) | `include/loader/m5_input.h` | 1-60 | Input sources and actions |
| P1 (important) | `include/loader/abi_bionic.h` | 15-25 | `ABI_SOFTFP` definition |
| P1 (important) | `src/loader/talos_runtime.c` | 185-210, 265-330, 338-350, 400-470, 580-640 | Existing INI/APK routing, M3/M5 init callbacks, PASS output |
| P1 (important) | `CMakeLists.txt` | 85-105, 190-330 | `talos_runtime` sources and test targets |
| P2 (reference) | `tests/test_m2_state.cpp` | 1-210, 315-375 | Manual VM/env, state assertions, init/shutdown cycles |
| P2 (reference) | `tests/test_m2_boot.cpp` | 1-120, 280-450, 485-560 | Softfp JNI calls, partial hook setup, `jni_m2_init` usage |
| P2 (reference) | `tests/test_cli.cpp` | 200-290, 500-525 | Mode flag transition tests |
| P2 (reference) | `tests/test_runtime_prepare.cpp` | 100-230, 355-375 | INI routing test pattern |
| P2 (reference) | `tests/test_apk_config.cpp` | 770-935, 1780-1810 | AXML engine detection tests |
| P2 (reference) | `tests/test_ndk_runtime.cpp` | 315-390 | NDK asset table test |
| P2 (reference) | `tests/test_util.h` | all | `TEST_CHECK`, `make_temp_dir`, `rm_rf_dir` |
| P2 (reference) | `src/loader/talos_app.c` | 8-70 | `--help` usage text |
| P2 (reference) | `README.md`, `docs/porting-guide.md` | relevant sections | Documenting Cocos2d-x mode and limitations |
| P2 (reference) | `third_party/libjnivm/include/jnivm/env.h`, `class.h`, `extends.h` | all | `GetClass<T>` registry semantics, `Extends` registration order, `Hook` static semantics |
| P2 (reference) | `Testing/hcr/inspection_output/jadx/sources/org/cocos2dx/lib/*.java` | all | Verified Cocos2d-x Java API signatures for HCR |

## External Documentation

No web research needed — the feature uses established internal patterns and verified evidence from the fixture APK's decompiled Java sources and `libgame.so` symbol table.

| Topic | Source | Key Takeaway |
|---|---|---|
| HCR APK manifest/activity | `Testing/hcr/inspection_output/audit_report.json` | package `com.fingersoft.hillclimb`, versionCode `197`, MainActivity extends `org.cocos2dx.lib.Cocos2dxActivity`, libs `libgame.so`, `libjs.so`, `libadcolony.so`; `libgame.so` imports GLES2, not EGL/AAsset |
| HCR native exports | `Testing/hcr/inspection_output/disasm/libgame.so.dynsym.txt` | `Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit/nativeRender/nativeResize/nativeOnPause/nativeOnResume/nativeTouchesBegin/End/Move/Cancel/nativeKeyDown/nativeInsertText/nativeDeleteBackward/nativeGetContentText`, `Java_org_cocos2dx_lib_Cocos2dxActivity_nativeSetPaths`, `Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC`, `Java_org_cocos2dx_lib_Cocos2dxAccelerometer_onSensorChanged`, `Java_com_fingersoft_*`; `nativeBeginFrame/nativeEndFrame/nativeSleep/nativeSyncFrameTiming` are NOT exported |
| HCR `JNI_OnLoad` | `Testing/hcr/run1.log` / disassembly note | Returns `JNI_VERSION_1_4` (`0x00010004`); `libadcolony.so` also exports `JNI_OnLoad` (auxiliary, tolerate failure) |
| Cocos2d-x Java API | `Testing/hcr/inspection_output/jadx/sources/org/cocos2dx/lib/` | `MessageRunInUIThread` is a top-level interface `org.cocos2dx.lib.MessageRunInUIThread`; `Cocos2dxUserDefault` is static and uses `hillclimbprefs`; `Cocos2dxBitmap.createTextBitmap` not decompiled (do not hook) |
| jnivm hook rules | `third_party/libjnivm/include/jnivm/class.h`, `env.h`, `extends.h` | `Class::Hook` with a free lambda registers a **static** method; leading `ENV*` is excluded from the JNI signature; proxy types used in hook params/returns must be registered with `env->GetClass<T>()` first; base classes must be registered before derived proxies; `RegisterNatives`-bound methods are not dispatched via `CallMethod`, so guest JNI exports must be called directly |

---

## Patterns to Mirror

### NAMING_CONVENTION
```cpp
// SOURCE: src/jni/android_unity_m2.cpp:32-39, 57-66
void register_unity_core_types(jnivm::ENV *env) {
    env->GetClass<JavaNativeLoader>("com/unity3d/player/NativeLoader");
    env->GetClass<JavaReflectionHelper>("com/unity3d/player/ReflectionHelper");
    ...
}
void hook_unity_core(jnivm::ENV *env) {
    auto rh_cl = env->GetClass("com/unity3d/player/ReflectionHelper");
    rh_cl->Hook(env, "getConstructorID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl, ...) { ... });
}
```

### ERROR_HANDLING
```cpp
// SOURCE: src/jni/native_activity_m2.cpp:91-131
if (!mods || mod_count == 0 || !cfg) return -1;
...
if (!on_create) {
    std::fprintf(stderr, "[NativeActivity] FAIL: ANativeActivity_onCreate not found in %zu module(s)\n",
                 mod_count);
    return -1;
}
...
if (target_frames > 0 && swaps == 0) {
    std::fprintf(stderr, "[NativeActivity] FAIL: 0 swapped frames produced\n");
    return -1;
}
```
```cpp
// SOURCE: src/jni/jni_bridge_m2.cpp:344-351
static void clear_pending_jni_exception(JNIEnv *jenv, const char *step) {
    if (jenv->ExceptionCheck()) {
        std::fprintf(stderr, "[M2] Pending Java exception after %s:\n", step);
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
    }
}
```

### LOGGING_PATTERN
```cpp
// SOURCE: src/jni/native_activity_m2.cpp:172-236
std::printf("[NativeActivity] Calling ANativeActivity_onCreate in %s (sdk=%d, %dx%d)...\n", ...);
std::fprintf(stderr, "[NativeActivity] Timeout waiting for %d frame(s) (swaps=%u)\n", ...);
std::printf("[NativeActivity] Loop finished (swaps=%u, draws=%u, timed_out=%d)\n", ...);
// SOURCE: src/loader/talos_runtime.c:619-629
const char *mode_label =
    opts->m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY ? "NativeActivity" :
    (opts->m2.runtime_mode == M2_RUNTIME_COCOS2DX ? "Cocos2d-x" : "UnityPlayer");
printf("[%s] PASS: %s boot + %d live GLES frame(s) succeeded ...", ...);
```

### REPOSITORY_PATTERN
```cpp
// SOURCE: src/jni/android_framework_m2.cpp:19-44, 79-101, 365-370
std::string normalize_prefs_key(const std::string &name) {
    if (name.empty()) return "playerprefs";
    ...
    if (lower.find("playerprefs") != std::string::npos) return "playerprefs";
    ...
}
std::string prefs_file_path(const M2RuntimeState &s, const std::string &prefs_key) {
    if (s.data_dir.empty()) return "";
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    return s.data_dir + "/shared_prefs/" + key + ".tsv";
}
bool save_shared_prefs_to_disk(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    ...
    { std::lock_guard<std::mutex> lock(s.prefs_mtx); /* snapshot */ }
    ...
}
void ensure_shared_prefs_loaded(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    { std::lock_guard<std::mutex> lock(s.prefs_mtx); if (s.prefs_buckets[key].loaded_from_disk) return; }
    ...
}
```

### SERVICE_PATTERN
```cpp
// SOURCE: src/jni/android_framework_m2.cpp:1741-1795 (runtime object instantiation branch)
if (s.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY) {
    std::string act_cls = s.activity_class.empty() ? std::string("android/app/NativeActivity") : s.activity_class;
    auto act_obj = make_jobj<JavaNativeActivity>(env, act_cls.c_str());
    if (act_cls != "android/app/NativeActivity") {
        auto act_cl = env->GetClass(act_cls.c_str());
        if (!act_cl->baseclasses) {
            act_cl->baseclasses = [](jnivm::ENV *e) -> std::vector<std::shared_ptr<jnivm::Class>> {
                return {e->GetClass("android/app/NativeActivity")};
            };
        }
        if (!act_cl->Instantiate) {
            act_cl->Instantiate = [](jnivm::ENV *) -> std::shared_ptr<jnivm::Object> {
                return std::make_shared<JavaNativeActivity>();
            };
        }
    }
    s.native_activity = act_obj;
    s.activity.reset();
    s.unity_player.reset();
    g_unity_current_activity = act_obj;
    return;
}
```

### TEST_STRUCTURE
```cpp
// SOURCE: tests/test_m2_state.cpp:145-186
static void test_sdk_int_hook_tracks_state(void) {
    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();
    ...
    auto vm = std::unique_ptr<jnivm::VM>(new jnivm::VM(true /* skipInit */, false /* ReturnNull */));
    vm->initialize();
    auto env = vm->GetEnv();
    TEST_CHECK(env != nullptr);
    m2_register_all_classes(env.get());
    JNIEnv *jenv = env->GetJNIEnv();
    ...
}
// SOURCE: tests/test_m2_boot.cpp:491-548
static void test_partial_jni_hook_install_warns_and_boots(void) {
    std::string tmp = make_temp_dir("talos_m2_partial_hooks");
    ...
    int init_rc = jni_m2_init(&cfg);
    ...
    jni_m2_shutdown();
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_partial_jni_hook_install_warns_and_boots\n");
}
```

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `src/stubs/ndk_stubs_m1.c` | UPDATE | Add `AAssetManager_fromJava` + `AAsset_openFileDescriptor` and register in `k_ndk_m1` |
| `src/jni/android_framework_m2.cpp` | UPDATE | Public prefs helpers, `JavaAssetManager`, `Context.getAssets`, `JavaCocos2dxActivity`, registration order, `hook_cocos2dx_framework`, Cocos instantiation branch |
| `src/jni/android_classes_m2_internal.hpp` | UPDATE | Declare prefs helpers and Cocos register/hook/boot functions |
| `src/jni/android_classes_m2.cpp` | UPDATE | Call `register_cocos2dx_types` / `hook_cocos2dx` in `m2_register_all_classes` |
| `src/jni/android_cocos2dx_m2.cpp` | CREATE | Cocos proxy types, hooks, and `talos_boot_cocos2dx` |
| `src/jni/jni_bridge_m2.cpp` | UPDATE | Default activity class in Cocos mode; dispatch `M2_RUNTIME_COCOS2DX` to `talos_boot_cocos2dx` |
| `CMakeLists.txt` | UPDATE | Add `android_cocos2dx_m2.cpp` to `talos_runtime` |
| `src/loader/talos_app.c` | UPDATE | `--help` text for `--m2` and `--cocos2dx` |
| `tests/test_m2_state.cpp` | UPDATE | Cocos state/hooks/init-defaults tests |
| `tests/test_m2_boot.cpp` | UPDATE | Cocos boot invalid-module + mock module frame loop tests |
| `tests/test_cli.cpp` | UPDATE | `--cocos2dx` parse/transition checks |
| `tests/test_runtime_prepare.cpp` | UPDATE | INI `runtime_mode = cocos2dx` routing test |
| `tests/test_apk_config.cpp` | UPDATE | Cocos engine detection cases (lib, dex, Unity precedence) |
| `tests/test_ndk_runtime.cpp` | UPDATE | `AAssetManager_fromJava` / `AAsset_openFileDescriptor` test |
| `README.md` | UPDATE | Cocos2d-x support mention in overview/layout/runner/docs |
| `docs/porting-guide.md` | UPDATE | Cocos2d-x engine detection, runtime_mode, limitations, `--generate-config` workflow |

## NOT Building

- Cocos2d-x C++ native runtime replacement: the guest's own `libgame.so`/`libcocos2d*.so` still runs.
- `libcocos2d.so`/`cocos2d-x` binary patching or C++ symbol interposition beyond existing ABI shims.
- Java text input/IME bridge (`nativeInsertText`, `nativeDeleteBackward`, `nativeGetContentText`) — not required for HCR, not wired into input pump; optional exports resolved only if needed in future.
- Accelerometer/sensor callback wiring (`Cocos2dxAccelerometer_onSensorChanged`) — not wired; existing ASensor stubs return no events.
- OpenSL ES audio bindings for `SimpleAudioEngine` — existing M4 audio/NDK stubs remain as-is; audio hooks in `Cocos2dxActivity` are no-ops.
- Game-specific Java behavior (HCR `MainActivity` helpers, `CloudHelper`, Firebase/IAP/ad SDKs) — handled through `[jni.hooks]`, `[jni.deny]`, `--generate-config`, or wrapper repo callbacks, not hardcoded in Talos.
- `Cocos2dxBitmap.createTextBitmap` hook — decompiled source unavailable for exact behavior; document limitation.
- ZIP64, Android `arm64-v8a`, TLS relocations, `R_ARM_IRELATIVE` (existing Talos limits).

---

## Step-by-Step Tasks

### Task 1: Add NDK asset manager JNI entrypoints
- **ACTION**: Implement `AAssetManager_fromJava` and `AAsset_openFileDescriptor` in `src/stubs/ndk_stubs_m1.c` and register them in `k_ndk_m1`.
- **IMPLEMENT**: Insert after `ndk_AAsset_close` (`src/stubs/ndk_stubs_m1.c` around line 706, before `ndk_AConfiguration_new`):
```c
static void *ndk_AAssetManager_fromJava(void *env, void *mgr) {
    (void)env;
    (void)mgr;
    return &g_dummy_asset_mgr;
}

static int ndk_AAsset_openFileDescriptor(void *asset, long *outStart, long *outLength) {
    talos_asset_t *a = (talos_asset_t *)asset;
    if (!a || !outStart || !outLength) return -1;
    char tmpl[] = "/tmp/talos_asset_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    unlink(tmpl);
    size_t off = 0;
    while (off < a->len) {
        ssize_t n = write(fd, a->data + off, a->len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) { close(fd); return -1; }
        off += (size_t)n;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) { close(fd); return -1; }
    *outStart = 0;
    *outLength = (long)a->len;
    return fd;
}
```
Add to `k_ndk_m1` near the other `AAsset*` entries (before `AAssetManager_open`):
```c
    {"AAssetManager_fromJava",                  (uintptr_t)ndk_AAssetManager_fromJava},
    {"AAsset_openFileDescriptor",               (uintptr_t)ndk_AAsset_openFileDescriptor},
```
- **MIRROR**: Existing `ndk_AAsset_*` functions in `src/stubs/ndk_stubs_m1.c:649-710` (cast `void*` to `talos_asset_t*`, return -1/0/long, no softfp attributes needed for non-float signatures).
- **IMPORTS**: Already present at top of `ndk_stubs_m1.c` (`errno.h`, `fcntl.h`, `stdio.h`, `stdlib.h`, `string.h`, `unistd.h`); no new includes.
- **GOTCHA**: `AAsset_openFileDescriptor` must return a readable fd positioned at 0 and write `*outStart = 0`, `*outLength = len`; caller owns/closes the fd. Unlink the temp file immediately after `mkstemp` so cleanup is automatic. `AAssetManager_fromJava` must be a no-op-safe function callable via JNI (`env` is `JNIEnv*`, `mgr` is `jobject`), not `ABI_SOFTFP`.
- **VALIDATE**: Extend `tests/test_ndk_runtime.cpp` (Task 9) and compile; inside armhf Docker `ctest -R test_ndk_runtime --output-on-failure`.

### Task 2: Extend Android framework proxies and shared-prefs accessors
- **ACTION**: In `src/jni/android_framework_m2.cpp`, add public prefs helper functions, `JavaAssetManager`, `JavaContext::getAssets`, `JavaCocos2dxActivity`, registration/hook wiring, `hook_cocos2dx_framework`, and Cocos instantiation branch.
- **IMPLEMENT**:
  1. At the very end of the file (global scope, after anonymous namespace helpers and other exported functions), define wrappers. Because `normalize_prefs_key`, `ensure_shared_prefs_loaded`, `save_shared_prefs_to_disk` are in the file's anonymous namespace (`android_framework_m2.cpp:18-814`), global functions in the same TU can call them:
```cpp
bool m2_prefs_contains(const char *prefs_key, const char *key) {
    if (!key) return false;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return false;
    const auto &b = bit->second;
    return b.bools.count(key) || b.ints.count(key) ||
           b.floats.count(key) || b.strings.count(key);
}

int32_t m2_prefs_get_int(const char *prefs_key, const char *key, int32_t def) {
    if (!key) return def;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return def;
    auto it = bit->second.ints.find(key);
    return it != bit->second.ints.end() ? it->second : def;
}

float m2_prefs_get_float(const char *prefs_key, const char *key, float def) {
    if (!key) return def;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return def;
    auto it = bit->second.floats.find(key);
    return it != bit->second.floats.end() ? it->second : def;
}

std::string m2_prefs_get_string(const char *prefs_key, const char *key, const char *def) {
    std::string fallback = def ? def : "";
    if (!key) return fallback;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return fallback;
    auto it = bit->second.strings.find(key);
    return it != bit->second.strings.end() ? it->second : fallback;
}

void m2_prefs_set_int(const char *prefs_key, const char *key, int32_t value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].ints[key] = value;
}

void m2_prefs_set_float(const char *prefs_key, const char *key, float value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].floats[key] = value;
}

void m2_prefs_set_string(const char *prefs_key, const char *key, const char *value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].strings[key] = value ? value : "";
}

bool m2_prefs_flush(const char *prefs_key) {
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    return save_shared_prefs_to_disk(s, bucket);
}
```
  2. Right after `} /* namespace */` (line 814) and before `struct JavaContext`:
```cpp
struct JavaAssetManager : jnivm::Extends<jnivm::Object> {};
```
  3. Inside `JavaContext` (near `getClassLoader`, line ~858):
```cpp
    std::shared_ptr<JavaAssetManager> getAssets(jnivm::ENV *env) {
        return make_jobj<JavaAssetManager>(env, "android/content/res/AssetManager");
    }
```
  4. After `struct JavaNativeActivity` (line ~939):
```cpp
struct JavaCocos2dxActivity : jnivm::Extends<JavaActivity> {};
```
  5. In `register_framework_types`:
     - Before `env->GetClass<JavaContext>("android/content/Context");` (line 1181) add:
```cpp
    env->GetClass<JavaAssetManager>("android/content/res/AssetManager");
```
     - After `env->GetClass<JavaNativeActivity>("android/app/NativeActivity");` (line 1183) add:
```cpp
    env->GetClass<JavaCocos2dxActivity>("org/cocos2dx/lib/Cocos2dxActivity");
```
  6. In `hook_android_framework`, near `ctx_cl->Hook(env, "getClassLoader", ...)` (line ~1568) add:
```cpp
    ctx_cl->Hook(env, "getAssets", &JavaContext::getAssets);
```
  7. Append at end of file:
```cpp
void hook_cocos2dx_framework(jnivm::ENV *env) {
    auto helper_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxHelper");
    helper_cl->Hook(env, "init", +[](std::shared_ptr<JavaContext>) {});
    helper_cl->Hook(env, "getAssetManager",
                    +[](jnivm::ENV *e) -> std::shared_ptr<JavaAssetManager> {
                        return make_jobj<JavaAssetManager>(e, "android/content/res/AssetManager");
                    });

    auto bmp_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
    bmp_cl->Hook(env, "setContext", +[](std::shared_ptr<JavaContext>) {});

    auto ud_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    ud_cl->Hook(env, "initPreferences", +[](std::shared_ptr<JavaContext>) {});
}
```
  8. In `m2_instantiate_runtime_objects`, insert a Cocos2d-x branch after the `M2_RUNTIME_NATIVE_ACTIVITY` branch and before the Unity branch (line ~1741-1795):
```cpp
    if (s.runtime_mode == M2_RUNTIME_COCOS2DX) {
        std::string act_cls = s.activity_class.empty()
                                  ? std::string("org/cocos2dx/lib/Cocos2dxActivity")
                                  : s.activity_class;
        auto act_obj = make_jobj<JavaCocos2dxActivity>(env, act_cls.c_str());
        if (act_cls != "org/cocos2dx/lib/Cocos2dxActivity") {
            auto act_cl = env->GetClass(act_cls.c_str());
            if (!act_cl->baseclasses) {
                act_cl->baseclasses = [](jnivm::ENV *e) -> std::vector<std::shared_ptr<jnivm::Class>> {
                    return {e->GetClass("org/cocos2dx/lib/Cocos2dxActivity")};
                };
            }
            if (!act_cl->Instantiate) {
                act_cl->Instantiate = [](jnivm::ENV *) -> std::shared_ptr<jnivm::Object> {
                    return std::make_shared<JavaCocos2dxActivity>();
                };
            }
        }
        s.native_activity = act_obj;
        s.activity.reset();
        s.unity_player.reset();
        g_unity_current_activity = act_obj;
        return;
    }
```
- **MIRROR**: `m2_instantiate_runtime_objects` NativeActivity branch (`android_framework_m2.cpp:1741-1767`); `JavaContext::getClassLoader`/`make_jobj` usage (`816-888`); `hook_android_framework` Context hook block (`1552-1582`); `save_shared_prefs_to_disk`/`ensure_shared_prefs_loaded` lock order (`79-175`).
- **IMPORTS**: Existing includes in `android_framework_m2.cpp` already provide `<memory>`, `<mutex>`, `<string>`, `<vector>`, jnivm types, `make_jobj`, `make_jstr`, `str_or`.
- **GOTCHA**:
  - Registration order is critical: `JavaAssetManager` before `JavaContext` (its method return type is looked up in `VM::typecheck`); `JavaCocos2dxActivity` after `JavaActivity` (its base class must be registered first or `Extends::GetBaseClasses` throws in Debug / returns null in Release).
  - `JavaCocos2dxActivity` must not be registered before `JavaActivity`.
  - `hook_cocos2dx_framework` assumes `Cocos2dxHelper`, `Cocos2dxBitmap`, `Cocos2dxUserDefault` classes are already registered by `register_cocos2dx_types` (called before hooks).
  - Do not hold `prefs_mtx` while calling `ensure_shared_prefs_loaded` or `save_shared_prefs_to_disk` (lock order is `prefs_io_mtx` -> `prefs_mtx`; inverted locking deadlocks).
  - `m2_prefs_flush` must call `ensure_shared_prefs_loaded` first, otherwise a flush before any read can overwrite an existing TSV with an empty bucket.
  - In the hook lambda `init`, `getAssetManager`, etc., the parameter type must be `std::shared_ptr<JavaContext>` (not `jnivm::Object`) so the derived JNI signature is `(Landroid/content/Context;)V` / `()Landroid/content/res/AssetManager;`.
- **VALIDATE**: Build `talos_runtime` and run `test_m2_state` / `test_m2_boot` after Tasks 3-6; compile check catches registration/proxy type errors.

### Task 3: Declare internal prefs and Cocos2d-x APIs
- **ACTION**: Add declarations to `src/jni/android_classes_m2_internal.hpp`.
- **IMPLEMENT**: After the phase prototypes (`void m2_instantiate_runtime_objects(jnivm::ENV *env);`) add:
```cpp
/* Shared-prefs accessors shared with the Cocos2d-x runtime TU. */
bool        m2_prefs_contains(const char *prefs_key, const char *key);
int32_t     m2_prefs_get_int(const char *prefs_key, const char *key, int32_t def);
float       m2_prefs_get_float(const char *prefs_key, const char *key, float def);
std::string m2_prefs_get_string(const char *prefs_key, const char *key, const char *def);
void        m2_prefs_set_int(const char *prefs_key, const char *key, int32_t value);
void        m2_prefs_set_float(const char *prefs_key, const char *key, float value);
void        m2_prefs_set_string(const char *prefs_key, const char *key, const char *value);
bool        m2_prefs_flush(const char *prefs_key);

/* Cocos2d-x JNI bridge (android_cocos2dx_m2.cpp). */
void register_cocos2dx_types(jnivm::ENV *env);
void hook_cocos2dx(jnivm::ENV *env);
void hook_cocos2dx_framework(jnivm::ENV *env);
int  talos_boot_cocos2dx(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                         void *jnivm_env, void *user_data);
```
- **MIRROR**: Phase prototype block at `android_classes_m2_internal.hpp:282-292`.
- **IMPORTS**: Header already includes `jni/android_classes_m2.hpp` -> `loader/m2_runtime.h` -> `loader/so_util.h` (`so_module`) and `<jni.h>`/`<string>`/`<memory>`; `std::string`, `int32_t`, `bool`, `m2_config_t` are available.
- **GOTCHA**: `hook_cocos2dx_framework` is implemented in `android_framework_m2.cpp` (needs its anonymous-namespace prefs and proxy types); `hook_cocos2dx` is implemented in the new Cocos TU and calls it. Keep both declarations in the shared internal header.
- **VALIDATE**: Compile `talos_runtime` and tests; no signature mismatch.

### Task 4: Wire Cocos registration/hook phases into class registration
- **ACTION**: Update `m2_register_all_classes` in `src/jni/android_classes_m2.cpp`.
- **IMPLEMENT**: Change the function (`android_classes_m2.cpp:122-133`) to:
```cpp
void m2_register_all_classes(jnivm::ENV *env) {
    if (!env) return;
    init_static_strings(env);
    register_java_lang_types(env);
    register_framework_types(env);
    register_unity_core_types(env);
    register_cocos2dx_types(env);
    hook_java_lang_and_util(env);
    hook_android_framework(env);
    hook_unity_player(env);
    hook_unity_core(env);
    hook_cocos2dx(env);
    m2_instantiate_runtime_objects(env);
}
```
- **MIRROR**: Existing order in `src/jni/android_classes_m2.cpp:122-133`.
- **IMPORTS**: `android_classes_m2_internal.hpp` already declares the new functions (Task 3).
- **GOTCHA**: `register_cocos2dx_types` must run before `hook_cocos2dx`; `register_cocos2dx_types` also must run before `m2_instantiate_runtime_objects` (custom activity baseclasses lookup uses `org/cocos2dx/lib/Cocos2dxActivity` registered in framework phase). Keep all registrations before all hooks.
- **VALIDATE**: `test_m2_state` (new Cocos state test) and any Unity tests still passing (registration is additive; Unity classes remain registered in all modes).

### Task 5: Create Cocos2d-x runtime translation unit
- **ACTION**: Create `src/jni/android_cocos2dx_m2.cpp` with proxy types, registration, hooks, and the Cocos2d-x boot/frame loop.
- **IMPLEMENT**:

  File header and proxies:
```cpp
#include "jni/android_classes_m2_internal.hpp"
#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m5_input.h"
#include "loader/talos_defaults.h"

#include <jnivm.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {

const char *const k_cocos_prefs_bucket = "cocos2dxprefs";

struct JavaCocos2dxRenderer : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxHelper : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxUserDefault : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxBitmap : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxGLSurfaceView : jnivm::Extends<jnivm::Object> {};
struct JavaMessageRunInUIThread : jnivm::Extends<jnivm::Object> {
    void execute() {}
};

typedef jint (ABI_SOFTFP *cocos_jni_onload_fn)(JavaVM *, void *);
typedef void (ABI_SOFTFP *cocos_native_init_fn)(JNIEnv *, jclass, jint, jint);
typedef void (ABI_SOFTFP *cocos_native_render_fn)(JNIEnv *, jclass);
typedef void (ABI_SOFTFP *cocos_native_resize_fn)(JNIEnv *, jclass, jint, jint);
typedef void (ABI_SOFTFP *cocos_native_void_fn)(JNIEnv *, jclass);
typedef void (ABI_SOFTFP *cocos_native_touch_fn)(JNIEnv *, jclass, jint, jfloat, jfloat);
typedef void (ABI_SOFTFP *cocos_native_touches_multi_fn)(JNIEnv *, jclass, jintArray, jfloatArray, jfloatArray);
typedef jboolean (ABI_SOFTFP *cocos_native_keydown_fn)(JNIEnv *, jclass, jint);
typedef void (ABI_SOFTFP *cocos_native_string_fn)(JNIEnv *, jclass, jstring);

typedef void *(ABI_SOFTFP *cocos_egl_get_display_fn)(void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_initialize_fn)(void *, int *, int *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_choose_config_fn)(void *, const int *, void **, int, int *);
typedef void *(ABI_SOFTFP *cocos_egl_create_window_surface_fn)(void *, void *, void *, const int *);
typedef void *(ABI_SOFTFP *cocos_egl_create_context_fn)(void *, void *, void *, const int *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_make_current_fn)(void *, void *, void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_swap_buffers_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_destroy_surface_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_destroy_context_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_terminate_fn)(void *);
typedef int (ABI_SOFTFP *cocos_egl_get_error_fn)(void);

void cocos_clear_jni_exception(JNIEnv *jenv, const char *step) {
    if (jenv && jenv->ExceptionCheck()) {
        std::fprintf(stderr, "[Cocos2dx] Pending JNI exception after %s:\n", step);
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
    }
}

int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

struct CocosEgl {
    void *dpy = nullptr;
    void *surface = nullptr;
    void *context = nullptr;
    bool  initialized = false;
    cocos_egl_make_current_fn    make_current = nullptr;
    cocos_egl_destroy_surface_fn destroy_surface = nullptr;
    cocos_egl_destroy_context_fn destroy_context = nullptr;
    cocos_egl_terminate_fn       terminate = nullptr;

    void cleanup() {
        if (make_current) make_current(dpy, nullptr, nullptr, nullptr);
        if (dpy && surface && destroy_surface) destroy_surface(dpy, surface);
        if (dpy && context && destroy_context) destroy_context(dpy, context);
        if (dpy && terminate) terminate(dpy);
        dpy = nullptr;
        surface = nullptr;
        context = nullptr;
        initialized = false;
    }
    ~CocosEgl() { cleanup(); }
};

bool valid_jni_onload_version(jint v) {
    return v == JNI_VERSION_1_1 || v == JNI_VERSION_1_2 ||
           v == JNI_VERSION_1_4 || v == JNI_VERSION_1_6;
}

} /* namespace */
```

  Type registration:
```cpp
void register_cocos2dx_types(jnivm::ENV *env) {
    env->GetClass<JavaCocos2dxRenderer>("org/cocos2dx/lib/Cocos2dxRenderer");
    env->GetClass<JavaCocos2dxHelper>("org/cocos2dx/lib/Cocos2dxHelper");
    env->GetClass<JavaCocos2dxUserDefault>("org/cocos2dx/lib/Cocos2dxUserDefault");
    env->GetClass<JavaCocos2dxBitmap>("org/cocos2dx/lib/Cocos2dxBitmap");
    env->GetClass<JavaCocos2dxGLSurfaceView>("org/cocos2dx/lib/Cocos2dxGLSurfaceView");
    env->GetClass<JavaMessageRunInUIThread>("org/cocos2dx/lib/MessageRunInUIThread");
}
```

  Hooks (`hook_cocos2dx`):
```cpp
void hook_cocos2dx(jnivm::ENV *env) {
    hook_cocos2dx_framework(env);

    auto act_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    act_cl->Hook(env, "getCurrentLanguage",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> { return make_jstr(e, "en"); });
    act_cl->Hook(env, "getCocos2dxPackageName",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().package_name);
                 });
    act_cl->Hook(env, "getFilesDirectory",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().files_dir);
                 });
    act_cl->Hook(env, "getAndroidVersion",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().build_release);
                 });
    act_cl->Hook(env, "getAndroidModel",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().device_model);
                 });

    act_cl->Hook(env, "disableAdManagerPopupDialogs", +[]() {});
    act_cl->Hook(env, "showMessageBox", +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "trackPage", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "showMore", +[]() {});
    act_cl->Hook(env, "requestInAppPurchaseGooglePlay",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "requestInAppPurchaseGooglePlay", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "requestInAppRestoreGooglePlay", +[]() {});
    act_cl->Hook(env, "requestInAppPurchaseGetJar",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>,
                     std::shared_ptr<jnivm::String>, jint) {});
    act_cl->Hook(env, "enterInGame", +[]() {});
    act_cl->Hook(env, "leaveInGame", +[]() {});
    act_cl->Hook(env, "startAdView", +[]() {});
    act_cl->Hook(env, "stopAdView", +[]() {});
    act_cl->Hook(env, "showInterstitialPromo", +[]() {});
    act_cl->Hook(env, "runInUiThread", +[](std::shared_ptr<JavaMessageRunInUIThread>) {});
    act_cl->Hook(env, "suggestAppRating", +[]() {});
    act_cl->Hook(env, "shareImage",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>,
                     std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "iapFacebookLike", +[]() {});
    act_cl->Hook(env, "moreFacebookLike", +[]() {});
    act_cl->Hook(env, "iapViewVideo", +[]() {});
    act_cl->Hook(env, "enableAccelerometer", +[]() {});
    act_cl->Hook(env, "disableAccelerometer", +[]() {});
    act_cl->Hook(env, "preloadBackgroundMusic", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "playBackgroundMusic",
                 +[](std::shared_ptr<jnivm::String>, jboolean) {});
    act_cl->Hook(env, "stopBackgroundMusic", +[]() {});
    act_cl->Hook(env, "pauseBackgroundMusic", +[]() {});
    act_cl->Hook(env, "resumeBackgroundMusic", +[]() {});
    act_cl->Hook(env, "rewindBackgroundMusic", +[]() {});
    act_cl->Hook(env, "isBackgroundMusicPlaying", +[]() -> jboolean { return JNI_FALSE; });
    act_cl->Hook(env, "getBackgroundMusicVolume", +[]() -> jfloat { return 1.0f; });
    act_cl->Hook(env, "setBackgroundMusicVolume", +[](jfloat) {});
    act_cl->Hook(env, "playEffect",
                 +[](std::shared_ptr<jnivm::String>, jboolean, jfloat, jfloat) -> jint { return 0; });
    act_cl->Hook(env, "stopEffect", +[](jint) {});
    act_cl->Hook(env, "pauseEffect", +[](jint) {});
    act_cl->Hook(env, "resumeEffect", +[](jint) {});
    act_cl->Hook(env, "getEffectsVolume", +[]() -> jfloat { return 1.0f; });
    act_cl->Hook(env, "setEffectsVolume", +[](jfloat) {});
    act_cl->Hook(env, "setEffectVolume", +[](jint, jfloat) {});
    act_cl->Hook(env, "setEffectRate", +[](jint, jfloat) {});
    act_cl->Hook(env, "preloadEffect", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "unloadEffect", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "stopAllEffects", +[]() {});
    act_cl->Hook(env, "pauseAllEffects", +[]() {});
    act_cl->Hook(env, "resumeAllEffects", +[]() {});
    act_cl->Hook(env, "end", +[]() { m2_runtime_state().finishing.store(true); });
    act_cl->Hook(env, "terminateProcess", +[]() {
        std::printf("[Cocos2dx] terminateProcess requested\n");
        m2_runtime_state().quit_requested.store(true);
    });

    auto renderer_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxRenderer");
    renderer_cl->Hook(env, "setAnimationInterval", +[](jdouble) {});

    auto gl_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxGLSurfaceView");
    gl_cl->Hook(env, "openIMEKeyboard", +[]() {});
    gl_cl->Hook(env, "closeIMEKeyboard", +[]() {});

    auto ud_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    ud_cl->Hook(env, "setIntegerForKey",
                +[](std::shared_ptr<jnivm::String> k, jint v) {
                    m2_prefs_set_int(k_cocos_prefs_bucket, str_or(k).c_str(), (int32_t)v);
                });
    ud_cl->Hook(env, "setFloatForKey",
                +[](std::shared_ptr<jnivm::String> k, jfloat v) {
                    m2_prefs_set_float(k_cocos_prefs_bucket, str_or(k).c_str(), (float)v);
                });
    ud_cl->Hook(env, "setStringForKey",
                +[](std::shared_ptr<jnivm::String> k, std::shared_ptr<jnivm::String> v) {
                    m2_prefs_set_string(k_cocos_prefs_bucket, str_or(k).c_str(), str_or(v).c_str());
                });
    ud_cl->Hook(env, "hasValue", +[](std::shared_ptr<jnivm::String> k) -> jboolean {
        return m2_prefs_contains(k_cocos_prefs_bucket, str_or(k).c_str()) ? JNI_TRUE : JNI_FALSE;
    });
    ud_cl->Hook(env, "getIntegerForKey",
                +[](std::shared_ptr<jnivm::String> k, jint def) -> jint {
                    return (jint)m2_prefs_get_int(k_cocos_prefs_bucket, str_or(k).c_str(), (int32_t)def);
                });
    ud_cl->Hook(env, "getFloatForKey",
                +[](std::shared_ptr<jnivm::String> k, jfloat def) -> jfloat {
                    return (jfloat)m2_prefs_get_float(k_cocos_prefs_bucket, str_or(k).c_str(), (float)def);
                });
    ud_cl->Hook(env, "getStringForKey",
                +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> k,
                    std::shared_ptr<jnivm::String> def) -> std::shared_ptr<jnivm::String> {
                    std::string fallback = str_or(def);
                    return make_jstr(e, m2_prefs_get_string(k_cocos_prefs_bucket,
                                                            str_or(k).c_str(),
                                                            fallback.c_str()));
                });
    ud_cl->Hook(env, "flush", +[]() {
        if (!m2_prefs_flush(k_cocos_prefs_bucket)) {
            std::fprintf(stderr, "[Cocos2dx] Warning: failed to flush user defaults\n");
        }
    });
}
```
(Implementer note: if the compiler rejects a hook overload with ambiguous lambda conversion, keep the exact C++ parameter types shown; jnivm derives the JNI signature from those types. `jdouble`/`jfloat`/`jboolean`/`jint` are standard JNI typedefs available via `<jni.h>`.)

  Boot function (`talos_boot_cocos2dx`):
```cpp
int talos_boot_cocos2dx(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                        void *jnivm_env, void *user_data) {
    if (!mods || mod_count == 0 || !cfg) return -1;

    so_module *primary = nullptr;
    for (size_t i = 0; i < mod_count; i++) {
        if (so_symbol(&mods[i], "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit") != 0 ||
            so_symbol(&mods[i], "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender") != 0) {
            primary = &mods[i];
            break;
        }
    }
    if (!primary) {
        std::fprintf(stderr,
                     "[Cocos2dx] FAIL: no module exports Cocos2dxRenderer native methods (nativeInit/nativeRender)\n");
        return -1;
    }

    auto find_export = [&](const char *sym) -> uintptr_t {
        uintptr_t addr = so_symbol(primary, sym);
        if (addr) return addr;
        for (size_t i = 0; i < mod_count; i++) {
            if (&mods[i] == primary) continue;
            addr = so_symbol(&mods[i], sym);
            if (addr) return addr;
        }
        return 0;
    };

    jnivm::ENV *env = jnivm_env ? static_cast<jnivm::ENV *>(jnivm_env) : m2_get_cpp_env();
    if (!env) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: libjnivm environment is not initialized\n");
        return -1;
    }
    JNIEnv *jenv = static_cast<JNIEnv *>(jni_m2_get_jnienv_softfp());
    JavaVM *jvm = static_cast<JavaVM *>(jni_m2_get_javavm_softfp());
    if (!jenv || !jvm) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: JNIEnv/JavaVM unavailable\n");
        return -1;
    }

    auto renderer_cls = env->GetClass("org/cocos2dx/lib/Cocos2dxRenderer");
    auto activity_cls = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    if (!renderer_cls || !activity_cls) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: Cocos2d-x proxy classes are not registered\n");
        return -1;
    }
    jclass renderer_jclazz = reinterpret_cast<jclass>(renderer_cls.get());
    M2RuntimeState &s = m2_runtime_state();
    s.quit_requested.store(false);
    s.finishing.store(false);
    m2_set_rendered_frames(0);

    bool boot_failed = false;
    bool swap_failed = false;
    bool timed_out = false;
    int rendered = 0;
    bool resumed = false;
    CocosEgl egl;
    const int target_frames = (cfg->frames < 0) ? 5 : cfg->frames;
    cocos_native_init_fn native_init = nullptr;
    cocos_native_render_fn native_render = nullptr;
    cocos_native_resize_fn native_resize = nullptr;
    cocos_native_void_fn native_pause = nullptr;
    cocos_native_void_fn native_resume = nullptr;
    cocos_native_touch_fn touches_begin = nullptr;
    cocos_native_touch_fn touches_end = nullptr;
    cocos_native_touches_multi_fn touches_move = nullptr;
    cocos_native_touches_multi_fn touches_cancel = nullptr;
    cocos_native_keydown_fn key_down = nullptr;
    cocos_native_string_fn set_paths = nullptr;
    cocos_egl_swap_buffers_fn swap_buffers = nullptr;
    cocos_egl_get_error_fn get_error = nullptr;

    try {
        /* 1. JNI_OnLoad: primary first (fatal on failure), then auxiliary modules (tolerant). */
        for (int pass = 0; pass < 2 && !boot_failed; pass++) {
            for (size_t i = 0; i < mod_count; i++) {
                so_module *m = &mods[i];
                bool is_primary = (m == primary);
                if ((pass == 0) != is_primary) continue;
                uintptr_t addr = so_symbol(m, "JNI_OnLoad");
                if (!addr) {
                    if (is_primary) {
                        std::fprintf(stderr,
                                     "[Cocos2dx] Warning: %s has no JNI_OnLoad; calling JNI exports directly\n",
                                     m->name);
                    }
                    continue;
                }
                cocos_jni_onload_fn onload = (cocos_jni_onload_fn)addr;
                jint ver = onload(jvm, nullptr);
                std::printf("[Cocos2dx] %s JNI_OnLoad -> 0x%08x\n", m->name, (unsigned)ver);
                cocos_clear_jni_exception(jenv, "JNI_OnLoad");
                if (!valid_jni_onload_version(ver)) {
                    if (is_primary) {
                        std::fprintf(stderr, "[Cocos2dx] FAIL: %s JNI_OnLoad returned 0x%x\n",
                                     m->name, (unsigned)ver);
                        boot_failed = true;
                        break;
                    }
                    std::fprintf(stderr,
                                 "[Cocos2dx] Warning: %s JNI_OnLoad failed (0x%x); continuing\n",
                                 m->name, (unsigned)ver);
                }
            }
        }

        /* 2. Resolve required and optional guest JNI exports. */
        if (!boot_failed) {
            uintptr_t p_init = find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
            uintptr_t p_render = find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
            if (!p_init) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: missing required export %s\n",
                             "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
                boot_failed = true;
            } else if (!p_render) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: missing required export %s\n",
                             "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
                boot_failed = true;
            } else {
                native_init = (cocos_native_init_fn)p_init;
                native_render = (cocos_native_render_fn)p_render;
                native_resize = (cocos_native_resize_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeResize");
                native_pause = (cocos_native_void_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnPause");
                native_resume = (cocos_native_void_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnResume");
                touches_begin = (cocos_native_touch_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesBegin");
                touches_end = (cocos_native_touch_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesEnd");
                touches_move = (cocos_native_touches_multi_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesMove");
                touches_cancel = (cocos_native_touches_multi_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesCancel");
                key_down = (cocos_native_keydown_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeKeyDown");
                set_paths = (cocos_native_string_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxActivity_nativeSetPaths");
            }
        }

        /* 3. EGL setup over the active backend (M3 when use_external_egl, otherwise M2 stub). */
        if (!boot_failed) {
            const bool use_m3 = cfg->use_external_egl != 0;
            auto lookup = [use_m3](const char *name) -> void * {
                uintptr_t a = use_m3 ? m3_graphics_lookup_proc(name) : egl_gles_m2_lookup(name);
                return (void *)a;
            };
            cocos_egl_get_display_fn get_display = (cocos_egl_get_display_fn)lookup("eglGetDisplay");
            cocos_egl_initialize_fn initialize = (cocos_egl_initialize_fn)lookup("eglInitialize");
            cocos_egl_choose_config_fn choose_config = (cocos_egl_choose_config_fn)lookup("eglChooseConfig");
            cocos_egl_create_window_surface_fn create_window_surface =
                (cocos_egl_create_window_surface_fn)lookup("eglCreateWindowSurface");
            cocos_egl_create_context_fn create_context =
                (cocos_egl_create_context_fn)lookup("eglCreateContext");
            egl.make_current = (cocos_egl_make_current_fn)lookup("eglMakeCurrent");
            swap_buffers = (cocos_egl_swap_buffers_fn)lookup("eglSwapBuffers");
            egl.destroy_surface = (cocos_egl_destroy_surface_fn)lookup("eglDestroySurface");
            egl.destroy_context = (cocos_egl_destroy_context_fn)lookup("eglDestroyContext");
            egl.terminate = (cocos_egl_terminate_fn)lookup("eglTerminate");
            get_error = (cocos_egl_get_error_fn)lookup("eglGetError");
            if (!get_display || !initialize || !choose_config || !create_window_surface ||
                !create_context || !egl.make_current || !swap_buffers || !egl.destroy_surface ||
                !egl.destroy_context || !egl.terminate || !get_error) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: incomplete EGL backend symbol set\n");
                boot_failed = true;
            } else {
                const int cfg_attrs[] = {
                    0x3033, 4,          /* EGL_SURFACE_TYPE, EGL_WINDOW_BIT */
                    0x3040, 4,          /* EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT */
                    0x3024, 8,          /* EGL_RED_SIZE */
                    0x3023, 8,          /* EGL_GREEN_SIZE */
                    0x3022, 8,          /* EGL_BLUE_SIZE */
                    0x3021, 8,          /* EGL_ALPHA_SIZE */
                    0x3025, 16,         /* EGL_DEPTH_SIZE */
                    0x3026, 8,          /* EGL_STENCIL_SIZE */
                    TALOS_EGL_NONE
                };
                const int ctx_attrs[] = {0x3098 /* EGL_CONTEXT_CLIENT_VERSION */, 2, TALOS_EGL_NONE};
                int major = 0, minor = 0;
                int num_config = 0;
                void *config = nullptr;

                egl.dpy = get_display(nullptr);
                if (!egl.dpy || !initialize(egl.dpy, &major, &minor) ||
                    !(major > 1 || (major == 1 && minor >= 4))) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL initialize failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!choose_config(egl.dpy, cfg_attrs, &config, 1, &num_config) ||
                           !config || num_config < 1) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL choose config failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!(egl.surface = create_window_surface(egl.dpy, config, nullptr, nullptr))) {
                    std::fprintf(stderr,
                                 "[Cocos2dx] FAIL: EGL create window surface failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!(egl.context = create_context(egl.dpy, config, nullptr, ctx_attrs))) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL create context failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!egl.make_current(egl.dpy, egl.surface, egl.surface, egl.context)) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL make current failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else {
                    egl.initialized = true;
                    std::printf("[Cocos2dx] EGL %d.%d initialized (%s backend)\n",
                                major, minor, use_m3 ? "M3" : "M2");
                    if (!use_m3 &&
                        (s.display_width != TALOS_DEFAULT_WIDTH ||
                         s.display_height != TALOS_DEFAULT_HEIGHT)) {
                        std::fprintf(stderr,
                                     "[Cocos2dx] Warning: M2 headless surface fixed at %dx%d; requested %dx%d\n",
                                     TALOS_DEFAULT_WIDTH, TALOS_DEFAULT_HEIGHT,
                                     s.display_width, s.display_height);
                    }
                }
            }
        }

        /* 4. nativeSetPaths(apk_path), nativeInit(w, h), nativeResize(w, h), nativeOnResume(). */
        if (!boot_failed && set_paths) {
            if (s.apk_path.empty()) {
                std::fprintf(stderr,
                             "[Cocos2dx] Warning: no APK path configured; skipping nativeSetPaths\n");
            } else {
                std::printf("[Cocos2dx] Calling nativeSetPaths(\"%s\")...\n", s.apk_path.c_str());
                jstring jpath = jenv->NewStringUTF(s.apk_path.c_str());
                if (jpath) {
                    set_paths(jenv, reinterpret_cast<jclass>(activity_cls.get()), jpath);
                    jenv->DeleteLocalRef(jpath);
                }
                cocos_clear_jni_exception(jenv, "nativeSetPaths");
            }
        }
        if (!boot_failed) {
            std::printf("[Cocos2dx] Calling nativeInit(%d, %d)...\n",
                        s.display_width, s.display_height);
            native_init(jenv, renderer_jclazz, (jint)s.display_width, (jint)s.display_height);
            cocos_clear_jni_exception(jenv, "nativeInit");
            if (native_resize) {
                native_resize(jenv, renderer_jclazz, (jint)s.display_width, (jint)s.display_height);
                cocos_clear_jni_exception(jenv, "nativeResize");
            }
            if (native_resume) {
                native_resume(jenv, renderer_jclazz);
                cocos_clear_jni_exception(jenv, "nativeOnResume");
            }
            resumed = true;
        }

        /* 5. Frame loop mirroring native_activity_m2.cpp. */
        const int64_t start_ms = monotonic_ms();
        const int64_t timeout_ms = 60000;
        while (!boot_failed) {
            int poll_quit = 0;
            if (cfg->on_frame_poll) cfg->on_frame_poll(&poll_quit);
            if (poll_quit || jni_m2_is_quit_requested() || s.finishing.load()) break;

            if (cfg->pop_focus_event) {
                int has_focus = 1;
                while (cfg->pop_focus_event(&has_focus)) {
                    if (!has_focus && resumed) {
                        if (native_pause) {
                            native_pause(jenv, renderer_jclazz);
                            cocos_clear_jni_exception(jenv, "nativeOnPause");
                        }
                        resumed = false;
                    } else if (has_focus && !resumed) {
                        if (native_resume) {
                            native_resume(jenv, renderer_jclazz);
                            cocos_clear_jni_exception(jenv, "nativeOnResume");
                        }
                        resumed = true;
                    }
                }
            }

            if (cfg->pop_input_event) {
                m2_input_event_t ev{};
                for (int n = 0; n < 64 && cfg->pop_input_event(&ev); n++) {
                    if (cfg->on_filter_input) cfg->on_filter_input(&ev, user_data);
                    if (ev.type == M2_INPUT_NONE) continue;
                    bool injected = false;
                    if (ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN && key_down) {
                        key_down(jenv, renderer_jclazz, (jint)ev.keycode);
                        cocos_clear_jni_exception(jenv, "nativeKeyDown");
                        injected = true;
                    } else if (ev.type == M2_INPUT_MOTION &&
                               (ev.source & M5_SOURCE_TOUCHSCREEN) == M5_SOURCE_TOUCHSCREEN) {
                        int pc = ev.pointer_count;
                        if (pc < 1) pc = 1;
                        if (pc > 2) pc = 2;
                        if (ev.action == M5_ACTION_DOWN && touches_begin) {
                            touches_begin(jenv, renderer_jclazz, (jint)ev.pointer_ids[0],
                                          (jfloat)ev.x[0], (jfloat)ev.y[0]);
                            cocos_clear_jni_exception(jenv, "nativeTouchesBegin");
                            injected = true;
                        } else if (ev.action == M5_ACTION_UP && touches_end) {
                            touches_end(jenv, renderer_jclazz, (jint)ev.pointer_ids[0],
                                        (jfloat)ev.x[0], (jfloat)ev.y[0]);
                            cocos_clear_jni_exception(jenv, "nativeTouchesEnd");
                            injected = true;
                        } else if ((ev.action == M5_ACTION_MOVE && touches_move) ||
                                   (ev.action == 3 /* ACTION_CANCEL */ && touches_cancel)) {
                            jintArray ids = jenv->NewIntArray(pc);
                            jfloatArray xs = jenv->NewFloatArray(pc);
                            jfloatArray ys = jenv->NewFloatArray(pc);
                            if (ids && xs && ys) {
                                jint idbuf[2] = {(jint)ev.pointer_ids[0], (jint)ev.pointer_ids[1]};
                                jfloat xbuf[2] = {(jfloat)ev.x[0], (jfloat)ev.x[1]};
                                jfloat ybuf[2] = {(jfloat)ev.y[0], (jfloat)ev.y[1]};
                                jenv->SetIntArrayRegion(ids, 0, pc, idbuf);
                                jenv->SetFloatArrayRegion(xs, 0, pc, xbuf);
                                jenv->SetFloatArrayRegion(ys, 0, pc, ybuf);
                                if (ev.action == M5_ACTION_MOVE) {
                                    touches_move(jenv, renderer_jclazz, ids, xs, ys);
                                    cocos_clear_jni_exception(jenv, "nativeTouchesMove");
                                } else {
                                    touches_cancel(jenv, renderer_jclazz, ids, xs, ys);
                                    cocos_clear_jni_exception(jenv, "nativeTouchesCancel");
                                }
                                injected = true;
                            } else {
                                cocos_clear_jni_exception(jenv, "touch array allocation");
                            }
                            if (ids) jenv->DeleteLocalRef(ids);
                            if (xs) jenv->DeleteLocalRef(xs);
                            if (ys) jenv->DeleteLocalRef(ys);
                        }
                    }
                    if (injected && cfg->on_input_injected) cfg->on_input_injected();
                }
            }

            native_render(jenv, renderer_jclazz);
            cocos_clear_jni_exception(jenv, "nativeRender");
            if (!swap_buffers(egl.dpy, egl.surface)) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: eglSwapBuffers failed (err=0x%x)\n",
                             (unsigned)get_error());
                swap_failed = true;
                break;
            }
            rendered++;
            m2_set_rendered_frames(rendered);

            if (target_frames > 0) {
                if (rendered >= target_frames) break;
                if ((monotonic_ms() - start_ms) >= timeout_ms) {
                    std::fprintf(stderr,
                                 "[Cocos2dx] Timeout waiting for %d frame(s) (rendered=%d)\n",
                                 target_frames, rendered);
                    timed_out = true;
                    break;
                }
            }
            usleep(16000);
        }

        if (resumed && native_pause) {
            native_pause(jenv, renderer_jclazz);
            cocos_clear_jni_exception(jenv, "nativeOnPause");
            resumed = false;
        }
        egl.cleanup();

        uint32_t swaps = cfg->get_swap_count ? cfg->get_swap_count()
                                             : (cfg->use_external_egl ? m3_graphics_get_swap_count()
                                                                      : egl_m2_get_swap_count());
        uint32_t draws = cfg->get_draw_count ? cfg->get_draw_count()
                                             : (cfg->use_external_egl ? m3_graphics_get_draw_count()
                                                                      : gl_m2_get_draw_count());
        m2_set_rendered_frames(rendered);
        std::printf("[Cocos2dx] Completed %d nativeRender() frame(s) (swaps=%u draws=%u timed_out=%d)\n",
                    rendered, swaps, draws, timed_out ? 1 : 0);
        jni_m2_dump_classes(cfg->dump_jni_path);

        if (boot_failed) {
            egl.cleanup();
            return -1;
        }
        if (swap_failed) return -1;
        if (timed_out) {
            std::fprintf(stderr, "[Cocos2dx] FAIL: timed out waiting for %d frame(s) (rendered=%d)\n",
                         target_frames, rendered);
            return -1;
        }
        if (target_frames > 0 && (rendered == 0 || swaps == 0)) {
            std::fprintf(stderr, "[Cocos2dx] FAIL: 0 rendered/swapped frames produced\n");
            return -1;
        }
        return 0;
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: C++/JNI exception during Cocos2d-x boot: %s\n",
                     ex.what());
        cocos_clear_jni_exception(jenv, "boot");
        egl.cleanup();
        jni_m2_dump_classes(cfg->dump_jni_path);
        return -1;
    }
}
```
  Notes on the exact code:
  - `egl.cleanup()` is called inside the try after the loop and also on `boot_failed`; the destructor makes it idempotent (fields cleared).
  - `m2_get_cpp_env()` is declared in `jni/android_classes_m2.hpp:109` and defined in `jni_bridge_m2.cpp:614`.
  - `so_symbol` returns `uintptr_t` (0 if absent); `so_module.name` is a char array (`src/loader/so_util.c:564-580`).
  - All guest/EGL function pointers and `target_frames` are already hoisted to function scope before `try` in the snippet above so they remain in scope in the loop, post-loop, and `catch`; keep that layout.
  - `TALOS_EGL_NONE` is defined in `loader/talos_defaults.h` as `0x3038`.
  - `M5_ACTION_DOWN`/`M5_ACTION_UP`/`M5_ACTION_MOVE`/`M5_SOURCE_TOUCHSCREEN` come from `loader/m5_input.h`.
- **MIRROR**: `talos_boot_native_activity` loop/focus/input/timeout (`src/jni/native_activity_m2.cpp:91-236`); static free-lambda hooks (`src/jni/android_unity_m2.cpp:40-140`); `make_jstr`/`str_or` (`src/jni/android_classes_m2_internal.hpp:17-34`).
- **IMPORTS**: `"loader/abi_bionic.h"` (`ABI_SOFTFP`), `"loader/m2_runtime.h"`, `"loader/m3_graphics.h"`, `"loader/m5_input.h"`, `"loader/talos_defaults.h"`, `"jni/android_classes_m2_internal.hpp"`, `<jnivm.h>`, `<ctime>`, `<unistd.h>`, `<cstdio>`, `<cstring>`, `<memory>`, `<string>`, `<stdexcept>`.
- **GOTCHA**:
  - JNI exports in `libgame.so` are bound via `JNI_OnLoad`/`RegisterNatives`-style exports; libjnivm `Method::CallMethod` does not dispatch `RegisterNatives`-only natives. Calling guest functions through `so_symbol` + `ABI_SOFTFP` pointer typedefs is mandatory; do not try to route `nativeRender` through jnivm `CallStatic...`.
  - `nativeSetPaths` takes the APK `sourceDir` path as a `jstring`; pass `s.apk_path` (not `assets_dir`).
  - `JNI_OnLoad` version check must accept `JNI_VERSION_1_4` (HCR returns `0x00010004`) — unlike the Unity path which requires `JNI_VERSION_1_6`.
  - M2 stub EGL is fixed at `480x320`; M3 uses configured size. Create surface with `nullptr` window; both backends ignore it.
  - `eglChooseConfig` takes 5 arguments (including `num_config`). Do not call it with 4 args.
  - Backend selection: use `m3_graphics_lookup_proc` only when `cfg->use_external_egl != 0`; never mix M2/M3 symbol tables.
  - `MessageRunInUIThread` is registered as top-level `"org/cocos2dx/lib/MessageRunInUIThread"` — hooking `Cocos2dxActivity.runInUiThread` with a param type `std::shared_ptr<JavaMessageRunInUIThread>` requires that exact proxy type registration first.
  - Never annotate hook lambdas or methods with `ABI_SOFTFP`; jnivm handles softfp JNI dispatch for Java proxies. Only guest ELF function pointers use `ABI_SOFTFP`.
  - `std::shared_ptr<JavaAssetManager>` returned from a hook needs `JavaAssetManager` registered as proxy before hooking; it is done in Task 2.
  - Do not hardcode HCR's `hillclimbprefs` bucket; use the generic `cocos2dxprefs` bucket so the runtime stays game-agnostic.
  - `jni_m2_dump_classes` is a no-op unless `JNI_DEBUG` is enabled; still call it on success/failure paths to mirror Unity behavior.
  - If `nativeRender` drives its own EGL swap internally (some Cocos forks), `swaps` will be > rendered; the loop still counts `nativeRender` calls and only requires `swaps > 0` for nonzero target frames. HCR `libgame.so` exports no EGL, so host `eglSwapBuffers` is its only swap path.
- **VALIDATE**: Unit tests in Tasks 8-9 (`test_cocos2dx_boot_rejects_invalid_modules`, `test_cocos2dx_boot_loop_m2`); build `talos_runtime`.

### Task 6: Wire JNI bridge dispatch and default activity
- **ACTION**: Modify `src/jni/jni_bridge_m2.cpp` to include internal header, set Cocos default activity, and dispatch Cocos boot.
- **IMPLEMENT**:
  1. Add include near top (after `#include "jni/android_classes_m2.hpp"`):
```cpp
#include "jni/android_classes_m2_internal.hpp"
```
  2. In `jni_m2_init` (`src/jni/jni_bridge_m2.cpp:196-204`), replace the `else` branch setting the Unity default:
```cpp
    if (cfg->activity_class && *cfg->activity_class) {
        std::string cls = cfg->activity_class;
        for (char &ch : cls) {
            if (ch == '.') ch = '/';
        }
        s.activity_class = std::move(cls);
    } else if (s.runtime_mode == M2_RUNTIME_COCOS2DX) {
        s.activity_class = "org/cocos2dx/lib/Cocos2dxActivity";
    } else {
        s.activity_class = "com/unity3d/player/UnityPlayerActivity";
    }
```
  3. In `jni_m2_boot_and_run` (`src/jni/jni_bridge_m2.cpp:378-403`), after `on_boot_and_run` and NativeActivity dispatch:
```cpp
    if (cfg->runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY) {
        return talos_boot_native_activity(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
    }
    if (cfg->runtime_mode == M2_RUNTIME_COCOS2DX) {
        return talos_boot_cocos2dx(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
    }
```
- **MIRROR**: NativeActivity dispatch at `jni_bridge_m2.cpp:391-395`; activity default at `196-204`.
- **IMPORTS**: `android_classes_m2_internal.hpp` (Task 3 declares `talos_boot_cocos2dx`); `M2_RUNTIME_COCOS2DX` is in `loader/m2_runtime.h` included via `android_classes_m2.hpp`.
- **GOTCHA**: Keep `cfg->on_boot_and_run` precedence before mode dispatch (wrapper repos rely on it). `s.runtime_mode` is assigned earlier in `jni_m2_init` (`jni_bridge_m2.cpp:171`), so the default-activity check sees the Cocos mode. Do not alter Unity path JNI_OnLoad check.
- **VALIDATE**: `test_m2_state` init-defaults test; `test_m2_boot` dispatch test.

### Task 7: Add new TU to CMake and update CLI help
- **ACTION**: Add `src/jni/android_cocos2dx_m2.cpp` to `talos_runtime`; update usage text in `talos_app.c`.
- **IMPLEMENT**:
  1. `CMakeLists.txt` (`add_library(talos_runtime STATIC ...)` lines 89-99), after `${CMAKE_CURRENT_SOURCE_DIR}/src/jni/native_activity_m2.cpp`, add:
```cmake
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/android_cocos2dx_m2.cpp
```
  2. `src/loader/talos_app.c` `print_usage`:
     - Change line 19:
```c
            "  --m2                  Headless M2 JNI runtime boot check (Unity / Cocos2d-x)\n"
```
     - After the `--native-activity` line (line 54) add:
```c
            "  --cocos2dx            Boot via Cocos2d-x Java/JNI bridge instead of UnityPlayer\n"
```
- **MIRROR**: Existing source entry style in `CMakeLists.txt:89-99`; usage string style in `src/loader/talos_app.c:8-70`.
- **IMPORTS**: N/A.
- **GOTCHA**: `--cocos2dx` parsing already exists in `src/loader/talos_cli.c:210-211`; do not duplicate. Keep the 11 existing uncommitted prerequisite edits untouched (they include the CLI/INI/APK routing and this usage file is a separate file not yet modified — `talos_app.c` is clean). Preserve the exact help text expected by `tests/test_cli.cpp` or CLI smoke tests (they only check exit status `TALOS_CLI_HELP`).
- **VALIDATE**: Build both Release and Debug in armhf Docker; `talos_cli_help` test.

### Task 8: Extend M2 state and M2 boot tests
- **ACTION**: Add Cocos2d-x state/hook tests to `tests/test_m2_state.cpp` and boot tests to `tests/test_m2_boot.cpp`.
- **IMPLEMENT**:
  1. `tests/test_m2_state.cpp`:
     - Add `#include <cstdio>` already present; add `<fstream>` if reading persisted TSV.
     - Add `test_cocos2dx_state_and_hooks()`:
```cpp
static void test_cocos2dx_state_and_hooks(void) {
    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();
    std::string tmp = make_temp_dir("talos_m2_cocos_state");
    s.runtime_mode = M2_RUNTIME_COCOS2DX;
    s.activity_class = "com/test/cocos/MainActivity";
    s.package_name = "com.test.cocos";
    s.data_dir = tmp + "/data";
    s.files_dir = s.data_dir + "/files";
    s.cache_dir = s.data_dir + "/cache";
    s.ext_files_dir = s.data_dir + "/external_files";
    s.ext_cache_dir = s.data_dir + "/external_cache";
    s.device_model = "TestModel";
    s.build_release = "9.0";

    auto vm = std::unique_ptr<jnivm::VM>(new jnivm::VM(true, false));
    vm->initialize();
    auto env = vm->GetEnv();
    TEST_CHECK(env != nullptr);
    m2_register_all_classes(env.get());
    JNIEnv *jenv = env->GetJNIEnv();
    TEST_CHECK(jenv != nullptr);

    /* Cocos instantiation populates native_activity, not Unity singletons. */
    TEST_CHECK(s.native_activity != nullptr);
    TEST_CHECK(s.activity == nullptr);
    TEST_CHECK(s.unity_player == nullptr);
    TEST_CHECK(g_unity_current_activity != nullptr);
    TEST_CHECK(m2_get_activity_obj() == s.native_activity);
    TEST_CHECK(m2_get_unity_player_obj() == nullptr);
    jobject gref = m2_get_activity_global_ref(jenv);
    TEST_CHECK(gref != nullptr);
    jenv->DeleteGlobalRef(gref);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        TEST_CHECK(s.prefs_buckets.find("playerprefs") == s.prefs_buckets.end());
    }

    /* Custom activity inherits Cocos2dxActivity. */
    auto main_cl = env->GetClass("com/test/cocos/MainActivity");
    auto cocos_base_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(main_cl != nullptr && cocos_base_cl != nullptr);
    TEST_CHECK(main_cl->baseclasses != nullptr);
    bool has_cocos_base = false;
    for (auto &b : main_cl->baseclasses(env.get())) {
        if (b == cocos_base_cl) has_cocos_base = true;
    }
    TEST_CHECK(has_cocos_base);

    /* Static hook behavior. */
    jclass act_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(act_cls != nullptr);
    jmethodID m_pkg = jenv->GetStaticMethodID(act_cls, "getCocos2dxPackageName", "()Ljava/lang/String;");
    jmethodID m_files = jenv->GetStaticMethodID(act_cls, "getFilesDirectory", "()Ljava/lang/String;");
    jmethodID m_lang = jenv->GetStaticMethodID(act_cls, "getCurrentLanguage", "()Ljava/lang/String;");
    jmethodID m_ver = jenv->GetStaticMethodID(act_cls, "getAndroidVersion", "()Ljava/lang/String;");
    jmethodID m_model = jenv->GetStaticMethodID(act_cls, "getAndroidModel", "()Ljava/lang/String;");
    TEST_CHECK(m_pkg && m_files && m_lang && m_ver && m_model);
    auto jstr_eq = [&](jstring js, const char *expected) {
        if (!js) return false;
        const char *utf = jenv->GetStringUTFChars(js, nullptr);
        bool ok = utf && std::strcmp(utf, expected) == 0;
        if (utf) jenv->ReleaseStringUTFChars(js, utf);
        return ok;
    };
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_pkg), "com.test.cocos"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_files),
                       (s.data_dir + "/files").c_str()));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_lang), "en"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_ver), "9.0"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_model), "TestModel"));

    /* AssetManager helper proxy. */
    jclass helper_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxHelper");
    TEST_CHECK(helper_cls != nullptr);
    jmethodID m_am = jenv->GetStaticMethodID(helper_cls, "getAssetManager",
                                             "()Landroid/content/res/AssetManager;");
    TEST_CHECK(m_am != nullptr);
    TEST_CHECK(jenv->CallStaticObjectMethod(helper_cls, m_am) != nullptr);

    /* UserDefault persistence into <data_dir>/shared_prefs/cocos2dxprefs.tsv. */
    jclass ud_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    TEST_CHECK(ud_cls != nullptr);
    jmethodID ud_seti = jenv->GetStaticMethodID(ud_cls, "setIntegerForKey", "(Ljava/lang/String;I)V");
    jmethodID ud_geti = jenv->GetStaticMethodID(ud_cls, "getIntegerForKey", "(Ljava/lang/String;I)I");
    jmethodID ud_has = jenv->GetStaticMethodID(ud_cls, "hasValue", "(Ljava/lang/String;)Z");
    jmethodID ud_flush = jenv->GetStaticMethodID(ud_cls, "flush", "()V");
    TEST_CHECK(ud_seti && ud_geti && ud_has && ud_flush);
    jstring jk = jenv->NewStringUTF("best_distance");
    jenv->CallStaticVoidMethod(ud_cls, ud_seti, jk, (jint)1234);
    TEST_CHECK(jenv->CallStaticBooleanMethod(ud_cls, ud_has, jk) == JNI_TRUE);
    TEST_CHECK(jenv->CallStaticIntMethod(ud_cls, ud_geti, jk, (jint)-1) == 1234);
    jenv->CallStaticVoidMethod(ud_cls, ud_flush);
    {
        std::FILE *f = std::fopen((s.data_dir + "/shared_prefs/cocos2dxprefs.tsv").c_str(), "rb");
        TEST_CHECK(f != nullptr);
        char buf[512]{};
        size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        TEST_CHECK(std::string(buf, n).find("I\tbest_distance\t1234") != std::string::npos);
    }

    /* Lifecycle hooks flip state flags. */
    jmethodID m_end = jenv->GetStaticMethodID(act_cls, "end", "()V");
    jmethodID m_term = jenv->GetStaticMethodID(act_cls, "terminateProcess", "()V");
    TEST_CHECK(m_end && m_term);
    jenv->CallStaticVoidMethod(act_cls, m_end);
    TEST_CHECK(s.finishing.load());
    jenv->CallStaticVoidMethod(act_cls, m_term);
    TEST_CHECK(s.quit_requested.load());

    m2_runtime_reset_state();
    vm.reset();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_state_and_hooks\n");
}
```
     - Add `test_cocos2dx_init_defaults()`:
```cpp
static void test_cocos2dx_init_defaults(void) {
    std::string tmp = make_temp_dir("talos_m2_cocos_init");
    std::string data_dir = tmp + "/data";
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.cocos";
    cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
    cfg.frames = 1;

    M2RuntimeState &s = m2_runtime_state();
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(s.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(s.activity_class == "org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(s.native_activity != nullptr);
    TEST_CHECK(s.activity == nullptr);
    TEST_CHECK(s.unity_player == nullptr);
    TEST_CHECK(g_unity_current_activity != nullptr);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        TEST_CHECK(s.prefs_buckets.find("playerprefs") == s.prefs_buckets.end());
    }
    jni_m2_shutdown();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_init_defaults\n");
}
```
     - Call both in `main()` before final print.
  2. `tests/test_m2_boot.cpp`:
     - Add includes: `"loader/m3_graphics.h"`? not needed; already includes `loader/abi_bionic.h`, `loader/m2_runtime.h`, `loader/so_util.h`, `loader/talos_config.h`, `loader/talos_jni_ext.hpp`, `jni/android_classes_m2.hpp`, `<jnivm.h>`. Add `"loader/m5_input.h"`, `<algorithm>`/`<vector>` if needed, `<elf.h>` (Elf32_Sym/Elf32_Addr macros) — check `<elf.h>` already included via so_util? Include `<elf.h>` explicitly.
     - Add `test_cocos2dx_boot_rejects_invalid_modules()`:
```cpp
static void test_cocos2dx_boot_rejects_invalid_modules(void) {
    m2_config_t cfg{};
    cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
    so_module dummy{};
    TEST_CHECK(talos_boot_cocos2dx(nullptr, 0, &cfg, nullptr, nullptr) == -1);
    TEST_CHECK(talos_boot_cocos2dx(&dummy, 1, nullptr, nullptr, nullptr) == -1);
    TEST_CHECK(talos_boot_cocos2dx(&dummy, 1, &cfg, nullptr, nullptr) == -1);
    std::printf("[PASS] test_cocos2dx_boot_rejects_invalid_modules\n");
}
```
     - Add synthetic mock module test `test_cocos2dx_boot_loop_m2()`:
       - Create a fake `libgame.so` with `dynsym`/`dynstr` containing:
         * `JNI_OnLoad` -> `fake_jni_onload` returns `JNI_VERSION_1_4`, increments `g_cocos_onload`.
         * `Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit(JNIEnv*, jclass, jint, jint)` records w/h.
         * `..._nativeRender(JNIEnv*, jclass)` increments `g_cocos_render`.
         * `..._nativeResize`, `..._nativeOnResume`, `..._nativeOnPause` increment counters.
         * `..._nativeTouchesBegin(JNIEnv*, jclass, jint, jfloat, jfloat)` records pointer id and exact float values.
         * `..._nativeTouchesMove(JNIEnv*, jclass, jintArray, jfloatArray, jfloatArray)` records array lengths/values via `GetIntArrayRegion`/`GetFloatArrayRegion`.
         * `..._nativeKeyDown(JNIEnv*, jclass, jint)` increments counter, returns `JNI_TRUE`.
         * `Java_org_cocos2dx_lib_Cocos2dxActivity_nativeSetPaths(JNIEnv*, jclass, jstring)` copies UTF chars and records; returns.
         All fake functions defined `static ABI_SOFTFP ...` except JNI_OnLoad (pointer args don't need softfp; use `ABI_SOFTFP` anyway).
       - Build `Elf32_Sym` vector + string table helper:
```cpp
static void add_fake_sym(std::vector<Elf32_Sym> &syms, std::string &strtab,
                         const char *name, void *fn) {
    Elf32_Sym s{};
    s.st_name = (Elf32_Word)strtab.size();
    strtab += name;
    strtab.push_back('\0');
    s.st_value = (Elf32_Addr)(uintptr_t)fn;
    s.st_size = 0;
    s.st_info = ELF32_ST_INFO(STB_GLOBAL, STT_FUNC);
    s.st_other = 0;
    s.st_shndx = 1;
    syms.push_back(s);
}
```
       - `so_module fake{}; std::strcpy(fake.name, "libgame.so"); fake.dynsym = syms.data(); fake.num_dynsym = syms.size(); fake.dynstr = strtab.c_str(); fake.dynstr_size = strtab.size(); fake.load_base = 0;` (keep `syms`/`strtab` alive).
       - Create temp data dir and a real file `tmp + "/game.apk"` (contents arbitrary; `jni_m2_init` calls `to_absolute_path`, no APK read during boot). `std::string apk = tmp + "/game.apk";` write small file or use existing `std::fopen`.
       - Input queue: static vector/array of events returned by `fake_pop_input_event`: event 1 = touch DOWN `type=M2_INPUT_MOTION`, `source=M5_SOURCE_TOUCHSCREEN`, `action=M5_ACTION_DOWN`, `pointer_count=1`, `pointer_ids[0]=7`, `x[0]=123.5f`, `y[0]=234.25f`, `tool_type=1`; event 2 = touch MOVE with `pointer_count=1`, same id, x=130.5f y=240.25f; event 3 = key DOWN `type=M2_INPUT_KEY`, `source=M5_SOURCE_KEYBOARD`, `action=M5_ACTION_DOWN`, `keycode=4`; then empty. `fake_input_injected` increments counter. Focus: `fake_pop_focus_event` returns 0 (no focus change).
       - Config: `m2_config_t cfg{}` with `runtime_mode=M2_RUNTIME_COCOS2DX`, `data_dir`, `apk_path=apk.c_str()`, `package_name="com.test.cocos"`, `activity_class="com/test/CocosActivity"`, `display_width=640`, `display_height=480`, `frames=3`, `use_external_egl=0`, `pop_input_event=fake_pop_input_event`, `pop_focus_event=fake_pop_focus_event`, `on_input_injected=fake_input_injected`.
       - Run:
```cpp
    egl_gles_m2_reset_counters();
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(talos_boot_cocos2dx(&fake, 1, &cfg, nullptr, nullptr) == 0);
    TEST_CHECK(g_cocos_onload == 1);
    TEST_CHECK(g_cocos_init_calls == 1);
    TEST_CHECK(g_cocos_init_w == 640 && g_cocos_init_h == 480);
    TEST_CHECK(g_cocos_resize_calls >= 1);
    TEST_CHECK(g_cocos_resize_w == 640 && g_cocos_resize_h == 480);
    TEST_CHECK(g_cocos_render_calls == 3);
    TEST_CHECK(g_cocos_resume_calls >= 1);
    TEST_CHECK(g_cocos_pause_calls >= 1);
    TEST_CHECK(g_cocos_touch_begin_calls == 1);
    TEST_CHECK(g_cocos_touch_id == 7);
    TEST_CHECK(std::fabs(g_cocos_touch_x - 123.5f) < 0.001f);
    TEST_CHECK(std::fabs(g_cocos_touch_y - 234.25f) < 0.001f);
    TEST_CHECK(g_cocos_touch_move_calls == 1);
    TEST_CHECK(g_cocos_move_count == 1);
    TEST_CHECK(g_cocos_key_calls == 1 && g_cocos_key_code == 4);
    TEST_CHECK(g_cocos_input_injected == 3);
    TEST_CHECK(g_cocos_paths_calls == 1);
    TEST_CHECK(g_cocos_paths_value == apk);
    TEST_CHECK(jni_m2_get_rendered_frames() == 3);
    TEST_CHECK(egl_m2_get_swap_count() >= 3);
    jni_m2_shutdown();
    rm_rf_dir(tmp.c_str());
```
       - Call both tests in `main()` before final print.
- **MIRROR**: `test_m2_state.cpp:145-186` (manual VM) and `319-360` (init cycles); `test_m2_boot.cpp:491-547` (temp dir, init/shutdown) and softfp float verification pattern (`tests/test_m2_boot.cpp` `test_headless_egl_gles_softfp`, lines 97-217).
- **IMPORTS**: `tests/test_m2_boot.cpp` add `#include "loader/m5_input.h"`, `#include <elf.h>`, `#include <cmath>`, `#include <vector>`. `tests/test_m2_state.cpp` already has `<cstdio>`, `<cstring>`, `<memory>`, `<mutex>`, `<string>`, `<vector>`, `<unordered_map>`, `<jnivm.h>`.
- **GOTCHA**:
  - `so_symbol` requires `st_shndx != SHN_UNDEF`, `st_name != 0`, non-local binding, and `st_name < dynstr_size`; build symbols as shown.
  - The mock module's fake native functions MUST be declared `ABI_SOFTFP` so `nativeTouchesBegin(int,float,float)` receives floats correctly from the guest-ABI call (`pcs("aapcs")`); assert exact float values.
  - Use `jvalue`/`MethodA` variant or direct `CallStatic...` carefully for float/JNI calls in state tests; prefer `CallStatic...MethodA` with `jvalue` for `jfloat` args to avoid varargs promotion. For static hooks with `String`/int args, normal `CallStaticVoidMethod`/`CallStaticIntMethod` is fine.
  - Mock `fake_pop_input_event` should produce the two touch events and one key event then return 0; the frame loop drains up to 64 events per frame, so all 3 may be consumed in frame 1. `g_cocos_input_injected` == 3 if all dispatched (touch DOWN, touch MOVE, key DOWN).
  - `nativeSetPaths` receives `s.apk_path` converted to absolute path by `jni_m2_init` (`to_absolute_path`); compare against the same absolute path used (construct `apk` under `/tmp/...`; `to_absolute_path` returns it unchanged if already absolute).
  - `egl_gles_m2_reset_counters()` resets TLS/swap counters; call before boot. `jni_m2_init` with `use_external_egl=0` registers M2 EGL table.
  - `test_cocos2dx_state_and_hooks` must call `m2_runtime_reset_state()` before and after and destroy VM before `check_state_defaults(s)`.
  - No `playerprefs` bucket should be created in Cocos mode (Unity branch seeds it; Cocos branch returns before that).
- **VALIDATE**: Build and run `test_m2_state` and `test_m2_boot` inside armhf Docker.

### Task 9: Extend CLI, runtime-prepare, APK-config, and NDK tests
- **ACTION**: Add focused test cases for existing/added plumbing.
- **IMPLEMENT**:
  1. `tests/test_cli.cpp`:
     - In `test_mode_transitions` (around line 279) or a new helper called from it:
```cpp
    /* --cocos2dx selects Cocos2d-x runtime mode; last mode flag wins. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--native-activity", "--cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx", "--native-activity"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
```
     - Keep the existing `test_cli: all 8 tests passed` output count (extend existing test function, do not add a new top-level test count).
  2. `tests/test_runtime_prepare.cpp`:
     - Add `test_prepare_cocos2dx_ini_routing()` mirroring `test_prepare_ini_merge_and_order` setup:
```cpp
static void test_prepare_cocos2dx_ini_routing(void) {
    std::string dir = make_temp_dir("talos_rt_prep_cocos");
    std::string ini_path = dir + "/cocos.ini";
    write_file(ini_path,
               "[app]\n"
               "runtime_mode = cocos2dx\n"
               "width = 960\n"
               "height = 544\n"
               "dpi = 240\n");
    talos_game_profile_t profile;
    std::memset(&profile, 0, sizeof(profile));
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, &profile);
    opts.m2.lib_dir = dir.c_str();
    opts.config_path = ini_path.c_str();

    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, &profile) == 0);
    TEST_CHECK(ctx.tcfg_loaded == 1);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(opts.m3.width == 960 && opts.m3.height == 544);
    TEST_CHECK(opts.m2.display_width == 960 && opts.m2.display_height == 544);
    TEST_CHECK(opts.m2.display_dpi == 240);
    talos_runtime_shutdown(&ctx);
    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_cocos2dx_ini_routing\n");
}
```
     - Call it in `main()` before `test_runtime_prepare` final print (add before `test_prepare_sidecar_ini_detection` or after `test_prepare_ini_merge_and_order`; main's output string stays `ALL TALOS RUNTIME PREPARE TESTS PASSED`).
  3. `tests/test_apk_config.cpp`:
     - Inside `test_axml_utf8_and_utf16_manifest`, after case (h) and before `rm_rf_dir`, add cases:
```cpp
    /* (i) Cocos2d-x via libcocos2dcpp.so. */
    {
        std::string apk = tmp + "/i.apk";
        ManifestSpec ms;
        ms.package = "com.test.cocos";
        ms.activity_name = "org.cocos2dx.lib.Cocos2dxActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libcocos2dcpp.so", "cocos")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_COCOS2DX);
        TEST_CHECK(std::strcmp(info.selected_abi, "armeabi-v7a") == 0);
    }
    /* (j) Cocos2d-x via classes.dex marker only. */
    {
        std::string apk = tmp + "/j.apk";
        ManifestSpec ms;
        ms.package = "com.test.cocosdex";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("classes.dex", "dex\n035\0Lorg/cocos2dx/lib/Cocos2dxRenderer;\0")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_COCOS2DX);
    }
    /* (k) Unity takes precedence over Cocos dex marker. */
    {
        std::string apk = tmp + "/k.apk";
        ManifestSpec ms;
        ms.package = "com.test.uniprec";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libunity.so", "unity"),
                             zip_store("classes.dex", "Lorg/cocos2dx/lib/Cocos2dxRenderer;")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_UNITY);
    }
```
     - Note: `zip_store` takes string contents; embedded NUL bytes are fine if the helper uses `std::string` (verify `zip_store` accepts `std::string` with embedded NUL; if it uses `c_str()`, use a marker without NUL, e.g. `"Lorg/cocos2dx/lib/Cocos2dxRenderer;"` — the dex scanner searches bytes for that literal so no NUL needed). Keep case (j) using plain ASCII string to avoid helper NUL issues.
     - Keep main print `all 7 tests passed` unchanged (extending existing test).
  4. `tests/test_ndk_runtime.cpp`:
     - In `test_asset_manager_and_config`, after existing checks, add:
```cpp
    typedef void *(*asset_mgr_from_java_fn)(void *, void *);
    typedef int (*asset_open_fd_fn)(void *, long *, long *);
    auto f_from_java = (asset_mgr_from_java_fn)talos_lookup_dynlib("AAssetManager_fromJava");
    auto f_open_fd = (asset_open_fd_fn)talos_lookup_dynlib("AAsset_openFileDescriptor");
    TEST_CHECK(f_from_java && f_open_fd);
    TEST_CHECK(f_from_java(nullptr, mgr) == mgr);
    void *a4 = f_open(mgr, "stored.txt", 3);
    TEST_CHECK(a4 != nullptr);
    long start = -1, length = -1;
    int fd = f_open_fd(a4, &start, &length);
    TEST_CHECK(fd >= 0);
    TEST_CHECK(start == 0 && length == 12);
    char fdbuf[16]{};
    TEST_CHECK(pread(fd, fdbuf, 12, 0) == 12);
    TEST_CHECK(std::strcmp(fdbuf, "HELLO_STORED") == 0);
    close(fd);
    f_close(a4);
```
     - Note: `talos_lookup_dynlib("AAssetManager_fromJava")` must be called after NDK table registration; existing test already resolves `AAssetManager_open` via `talos_lookup_dynlib`, so the NDK dynlib entries are registered in this test setup (confirm around `tests/test_ndk_runtime.cpp` main setup; if `test_asset_manager_and_config` uses direct C symbols instead, insert `ndk_*` calls or register `k_ndk_m1` as existing test does). If `talos_lookup_dynlib` requires `talos_dynlib_register(ndk_entries, ...)`, mirror the existing setup in that file.
- **MIRROR**: `tests/test_cli.cpp:204-279`, `tests/test_runtime_prepare.cpp:104-195`, `tests/test_apk_config.cpp:781-927`, `tests/test_ndk_runtime.cpp:322-383`.
- **IMPORTS**: Test files already include required headers (`loader/m5_input.h` not needed in these); `test_ndk_runtime.cpp` already includes `<unistd.h>` for `pread`/`close`.
- **GOTCHA**: `test_apk_config.cpp` engine detection scans `.dex` entries at ZIP root (`strchr(name,'/') == NULL`) and looks for marker `"Lorg/cocos2dx/lib/"`; make sure the entry name is `classes.dex`. `apk_manifest_info_t.engine_kind` is an enum; include existing header already present. Preserve existing test count strings if any external docs reference them.
- **VALIDATE**: Run all 13 CTest cases in Release and Debug inside armhf Docker.

### Task 10: Update documentation
- **ACTION**: Document Cocos2d-x support, flags, runtime behavior, persistence bucket, and limitations in `README.md` and `docs/porting-guide.md`.
- **IMPLEMENT**:
  - `README.md`:
    - Overview bullet for runtime: mention Cocos2d-x runtime (`M2_RUNTIME_COCOS2DX`) with `Cocos2dxActivity`/renderer bridge and user-defaults persistence.
    - Layout `src/jni/` line include `android_cocos2dx_m2.cpp`/Cocos proxies.
    - Runner paragraph: mention Cocos2d-x detection (`org/cocos2dx/lib/` dex marker or `libcocos2d*`), auto-routing, `--cocos2dx`, and `JNI_OnLoad` version acceptance.
    - Testing section: count stays 13 CTest cases; note tests include Cocos state/boot coverage.
  - `docs/porting-guide.md`:
    - Section 1 engine detection: add Cocos2d-x APK routing to `cocos2dx` mode; note `SDLActivity` rejection remains.
    - Section 1 flags: add `./build-armhf/talos-loader --cocos2dx game.apk` and mention `--m2` for Cocos headless smoke.
    - Section 2 INI: `runtime_mode = "cocos2dx"` in `[app]`; note game-specific Java members (`MainActivity` helpers, ad/IAP/cloud SDKs) are not implemented and should be traced with `--generate-config` and filled via `[jni.hooks]`/`[jni.deny]` or wrapper `on_register_jni`.
    - New Cocos2d-x notes/limitations subsection: `nativeSetPaths(apk_path)`, `nativeInit/nativeRender` driven by host frame loop, host EGL over M3/M2 (M2 fixed 480x320; use M3 for other sizes), `Cocos2dxUserDefault` hooks persist to `<data-dir>/shared_prefs/cocos2dxprefs.tsv` (flushed on `flush()`), no IME/text-input or accelerometer wiring, `Cocos2dxBitmap.createTextBitmap` not implemented, audio hooks are no-ops (M4 audio backend remains available for guest NDK/OpenSL usage).
    - Mention `JNI_OnLoad` accepts `JNI_VERSION_1_1/1_2/1_4/1_6` (Cocos2d-x commonly returns `1.4`), auxiliary libraries' `JNI_OnLoad` failures are warnings.
- **MIRROR**: Existing README overview/layout/runner style (`README.md:7-16`, `18-28`, `38-58`); porting-guide section structure (`docs/porting-guide.md:13-20`, `47-116`).
- **IMPORTS**: N/A.
- **GOTCHA**: Don't claim features not implemented (text input, accelerometer, audio playback through Java hooks). Keep README test count accurate (still 13 CTest cases after extending existing suites). Do not mention HCR-specific bucket name; document generic `cocos2dxprefs` bucket.
- **VALIDATE**: Review rendered markdown; run `rg "13 CTest" README.md` if mentioned; no code build needed.

### Task 11: Build, test, and smoke-validate against HCR
- **ACTION**: Build both configurations in 32-bit armhf Docker, run full CTest, and run the HCR APK smoke test with `timeout`.
- **IMPLEMENT**:
  - Build Release + Debug + full CTest:
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && (cd build-armhf && ctest --output-on-failure)'
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-dbg -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-dbg --parallel 4 && (cd build-dbg && ctest --output-on-failure)'
```
  - HCR smoke (fixture at `/Volumes/Files/Programming/android-to-arm-linux/Testing/hcr/HCR.apk`, untracked; use isolated `/tmp/talos_hcr` data dir and `timeout`):
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'timeout 120 ./build-armhf/talos-loader --offscreen --audio dummy --frames 10 --data-dir /tmp/talos_hcr /src/Testing/hcr/HCR.apk'
```
  - Expected log lines: `[APK] package=com.fingersoft.hillclimb version=197 activity=com.fingersoft.game.MainActivity engine=4 abi=armeabi-v7a`; `[Cocos2dx] ... JNI_OnLoad -> 0x00010004`; `[Cocos2dx] Calling nativeSetPaths("/src/Testing/hcr/HCR.apk")...` (path as extracted/absolute); `[Cocos2dx] EGL 1.4 initialized (M3 backend)`; `[Cocos2dx] Calling nativeInit(480, 320)...` (or configured size); `[Cocos2dx] Completed 10 nativeRender() frame(s) (swaps=10 ...)`; `[M5] PASS: Cocos2d-x boot + 10 live GLES frame(s) succeeded ...` (or `[M2] PASS` when running `--m2 --cocos2dx`).
  - If HCR fails inside game-specific JNI calls, run with `--generate-config /tmp/hcr.ini` and inspect `[JNI-GEN]` probes; add temporary `[jni.hooks]` entries only for diagnostics, do not commit HCR-specific config files. Record any new framework gaps as follow-up issues rather than widening scope.
  - Manual headless M2 Cocos check:
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'timeout 120 ./build-armhf/talos-loader --m2 --cocos2dx --offscreen --audio dummy --frames 5 --data-dir /tmp/talos_hcr_m2 /src/Testing/hcr/HCR.apk'
```
  - Optional gcov coverage run: `bash tools/coverage.sh` in Docker; not required to pass a threshold.
- **MIRROR**: Validation commands in `README.md:62-75`; timeout/isolation conventions from prior porting work.
- **IMPORTS**: N/A.
- **GOTCHA**: Host is macOS arm64 and cannot execute ARM binaries — all builds/tests/game runs must happen in the `talos-armhf-buster` container. Never leave `Testing/` or `savedata/` artifacts staged; use `/tmp` inside container or external data dirs. Do not commit anything unless asked. Do not delete the 11 existing uncommitted prerequisite edits; verify `git status --short` and `git diff --stat` before/after.
- **VALIDATE**: All CTest cases pass Release + Debug; HCR log shows `nativeInit` + rendered frames + PASS line (or documented blocking failure with exact log).

---

## Testing Strategy

### Unit Tests

| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| `test_cocos2dx_state_and_hooks` (`test_m2_state`) | Manual VM/env, Cocos mode, custom `MainActivity`, prefs writes/flush, `end`/`terminateProcess` | `native_activity` set, no `activity`/`unity_player`/`playerprefs`; baseclass `Cocos2dxActivity`; static getters return state; `AssetManager` non-null; `cocos2dxprefs.tsv` contains `I\tbest_distance\t1234`; flags flip | No Unity singletons in Cocos mode |
| `test_cocos2dx_init_defaults` (`test_m2_state`) | `jni_m2_init` with `runtime_mode = M2_RUNTIME_COCOS2DX`, no activity override | default activity `org/cocos2dx/lib/Cocos2dxActivity`; state pointers and prefs as above | Repeated init/shutdown cleanup |
| `test_cocos2dx_boot_rejects_invalid_modules` (`test_m2_boot`) | null mods/cfg, empty dummy module | `talos_boot_cocos2dx` returns -1 without crash | Null/config validation |
| `test_cocos2dx_boot_loop_m2` (`test_m2_boot`) | Fake `libgame.so` dynsym table with `JNI_OnLoad` (1.4), renderer + touch/key/setPaths exports; M2 headless backend; 3 frames; touch DOWN, touch MOVE, key DOWN events | onload=1; init w/h=640x480; resize; render=3; resume/pause; touch begin records exact softfp floats 123.5/234.25; touch move arrays; key code 4; injected=3; paths=APK; `jni_m2_get_rendered_frames()==3`; swaps>=3 | Softfp float ABI, JNI_OnLoad 1.4, M2 backend |
| `test_mode_transitions` extension (`test_cli`) | `--cocos2dx`, combinations with `--native-activity` | `runtime_mode` last-flag-wins | Flag ordering |
| `test_prepare_cocos2dx_ini_routing` (`test_runtime_prepare`) | INI `runtime_mode = cocos2dx`, 960x544, dpi 240 | mode Cocos; display dims propagated to `opts.m2`/`opts.m3` | INI merge |
| `test_axml_utf8_and_utf16_manifest` cases (i)-(k) (`test_apk_config`) | libcocos2d lib, dex marker, Unity lib + dex marker | COCOS2DX, COCOS2DX, UNITY precedence | Engine detection precedence |
| `test_asset_manager_and_config` extension (`test_ndk_runtime`) | `AAssetManager_fromJava`, open stored asset + `AAsset_openFileDescriptor` | non-null manager; fd>=0; start=0; len=12; bytes `HELLO_STORED` | Temp fd cleanup |

### Edge Cases Checklist
- [ ] Null `mods`/`mod_count == 0`/null `cfg`/null `jnivm_env` (fallback to `m2_get_cpp_env`)
- [ ] Module without `nativeInit`/`nativeRender` -> explicit FAIL message, return -1
- [ ] Primary `JNI_OnLoad` returning invalid version -> fatal; auxiliary module failure -> warning and continue; missing primary `JNI_OnLoad` -> warning and continue
- [ ] Optional exports missing (`nativeResize`/pause/resume/touches/keyDown/setPaths) -> boot still works
- [ ] Missing `apk_path` -> skip `nativeSetPaths` with warning
- [ ] EGL setup partial failure (display/init/choose/config/surface/context/make current) -> cleanup, FAIL log, return -1
- [ ] M2 backend fixed 480x320 warning when configured dims differ
- [ ] Touch pointer_count 0/1/2 clamp; multi-touch MOVE/CANCEL arrays; non-touch joystick motion filtered out
- [ ] Key events only on `M5_ACTION_DOWN`; repeat events ignored; `ACTION_CANCEL` dispatched to `nativeTouchesCancel`
- [ ] Focus loss/gain transitions call `nativeOnPause`/`nativeOnResume` exactly on state change
- [ ] Quit via `on_frame_poll`, `jni_m2_is_quit_requested()`, `s.finishing` (`end()`), `terminateProcess()`
- [ ] `eglSwapBuffers` failure -> cleanup and return -1
- [ ] Timeout at 60s with partial frames -> FAIL and return -1
- [ ] Target frames 0 (continuous) with quit; target frames <0 (default 5)
- [ ] C++/JNI exception thrown during boot -> caught, EGL cleanup, dump classes, return -1
- [ ] Prefs getters default when key missing; `flush` before any read does not clobber existing TSV
- [ ] Prefs bucket `cocos2dxprefs` does not collide with Unity `playerprefs`
- [ ] Concurrent/thread-safe prefs usage via `prefs_io_mtx` -> `prefs_mtx` lock order

---

## Validation Commands

### Static Analysis
No dedicated linter/type-checker configured for C/C++; rely on CMake warnings (`-Wall -Wextra -Wno-unused-parameter` via `TALOS_ARM_TARGET_FLAGS`). Check zero new warnings in changed TUs.

```sh
# Optional grep sanity for scope/variable mistakes before Docker build
rg -n "M2_RUNTIME_COCOS2DX|register_cocos2dx_types|hook_cocos2dx|talos_boot_cocos2dx" src include tests
```
EXPECT: all symbols wired; no duplicate `--cocos2dx` parsing.

### Unit Tests
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && cd build-armhf && ctest --output-on-failure -R "test_m2_state|test_m2_boot|test_cli|test_runtime_prepare|test_apk_config|test_ndk_runtime"'
```
EXPECT: All selected suites pass, including new `[PASS]` lines and no `[FAIL]` assertions.

### Full Test Suite
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && (cd build-armhf && ctest --output-on-failure)'

docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -lc \
  'cmake -B build-dbg -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-dbg --parallel 4 && (cd build-dbg && ctest --output-on-failure)'
```
EXPECT: All 13 CTest cases pass in both Release and Debug; zero `[FAIL]` lines; Debug catches jnivm Debug-mode baseclass registration order errors.

### Database Validation
N/A — no database.

### Browser Validation
N/A — native ARM runtime; UI validation uses headless/offscreen rendering and logs.

### Manual Validation
- [ ] `talos-loader --help` (in Docker) lists `--cocos2dx` and updated `--m2` line.
- [ ] Synthetic mock module test proves guest JNI exports are invoked with softfp float args, `JNI_OnLoad` 1.4 accepted, EGL loop renders `frames` frames, input/focus/lifecycle paths exercised.
- [ ] HCR smoke (`--offscreen --audio dummy --frames 10`) logs APK engine=4, `JNI_OnLoad -> 0x00010004`, `nativeSetPaths`, EGL init, `nativeInit`, completed frames, and PASS line (or documented blocker with exact log).
- [ ] HCR M2 smoke (`--m2 --cocos2dx --frames 5`) shows M2 EGL init warning (if non-default dims) and PASS line `[M2] PASS: Cocos2d-x boot and ...`.
- [ ] `git status --short` shows only intended changes; the 11 pre-existing modified files remain intact; `Testing/` and `savedata/` remain untracked/unmodified.

---

## Acceptance Criteria
- [ ] `talos_boot_cocos2dx` boots a Cocos2d-x module set using host-owned EGL over M3 (`use_external_egl=1`) or M2 stub (`use_external_egl=0`) and drives guest `nativeInit`/`nativeRender`/touch/key/lifecycle exports via `ABI_SOFTFP`.
- [ ] `M2_RUNTIME_COCOS2DX` is dispatched in `jni_m2_boot_and_run`; default activity is `org/cocos2dx/lib/Cocos2dxActivity`; custom activity gets `baseclasses` pointing to it; no Unity/`playerprefs` side effects in Cocos mode.
- [ ] Framework proxies register `JavaAssetManager`, `JavaContext.getAssets`, `JavaCocos2dxActivity` in valid order; `Cocos2dxHelper`/`Cocos2dxBitmap`/`Cocos2dxUserDefault` hooks are installed; `Cocos2dxUserDefault` persistence and `flush()` work with `cocos2dxprefs` TSV.
- [ ] NDK asset stubs expose `AAssetManager_fromJava` and `AAsset_openFileDescriptor`.
- [ ] All new/updated unit tests pass in Release and Debug in armhf Docker; all 13 CTest cases pass.
- [ ] CLI/INI/APK detection tests cover `--cocos2dx`, `runtime_mode = cocos2dx`, and Cocos engine detection/precedence.
- [ ] Docs describe Cocos2d-x mode, flags, INI key, persistence/limitations, and `--generate-config` workflow.
- [ ] Existing 11 uncommitted prerequisite edits are preserved; no unrelated refactors; no secrets/artifacts added.

## Completion Checklist
- [ ] Code follows discovered patterns (free-lambda static hooks, leading `ENV*` only where string creation needs env, `make_jobj`/`make_jstr`/`str_or`, log prefixes `[Cocos2dx]`, `snprintf`-free C++ string handling in runtime TUs).
- [ ] Error handling matches codebase style (`fprintf(stderr, "[Cocos2dx] FAIL: ...")`, return -1, partial EGL cleanup via RAII, JNI exception clearing after every guest call).
- [ ] Logging follows conventions (`[Cocos2dx] Calling ...`, `[Cocos2dx] Completed ...`, `[M2]/[M5] PASS:` from existing runtime).
- [ ] Tests follow `TEST_CHECK`, temp dir + `rm_rf_dir`, `[PASS] test_...` pattern; existing test suite main banners preserved.
- [ ] No hardcoded game-specific values (no `hillclimbprefs`, no `com.fingersoft` classes in production code; generic `cocos2dxprefs` bucket).
- [ ] Documentation updated accurately without overclaiming unsupported features.
- [ ] No unnecessary scope additions (no text input/accelerometer/audio Java hooks, no bitmap text).
- [ ] Self-contained — no questions needed during implementation.

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| jnivm hook signature mismatch (e.g., `runInUiThread` param type, `int` vs `jint`, overloaded methods) causing registration abort/`Unknown class` runtime_error | Medium | High | Register all proxy types before hooks; keep `MessageRunInUIThread` exact top-level name; use exact C++ types in lambdas; Debug build catches baseclass/typecheck errors; state test calls each hooked method via JNI |
| Guest `libgame.so` uses JNI methods/probes not implemented (game-specific `MainActivity` helpers, ad SDKs, cloud helpers) leading to runtime failures in HCR | High | Medium | Design routes unknown calls through jnivm defaults + `--generate-config` tracing; document INI/`--deny`/wrapper workflow; HCR smoke records probes; do not hardcode game-specific logic |
| M2 stub EGL ignores requested dimensions / version, while M3 enforces ES context version | Medium | Medium | Use `use_external_egl` backend consistently; request ES2 config/context; warn on M2 fixed size; tests cover M2 backend; HCR smoke uses M3 (`--offscreen`) |
| HCR `libgame.so` renders via its own GL calls expecting GLES2 entrypoint table state / EGL context on calling thread | Medium | High | Host creates/makes current EGL before calling guest natives on same thread; M3 table registered globally before JNI init; check HCR log and add no extra EGL APIs unless smoke fails |
| Deadlock/lost data in shared-prefs wrappers | Low | High | Strict lock order `prefs_io_mtx` then `prefs_mtx`; call `ensure_shared_prefs_loaded` before mutations/flush; state test persists and verifies TSV |
| Test fixture HCR handling issues in `Testing/` or `savedata/` accidentally staged/committed | Low | Low | Keep untracked artifacts out of commits; use `/tmp` data dirs in Docker; verify `git status --short` before/after |
| Existing 11 uncommitted prerequisite edits accidentally overwritten/duplicated | Low | High | Inspect `git diff` before editing shared files (`talos_runtime.c` etc. are already modified; this plan only adds to unmodified files besides new TU/tests/docs); avoid touching existing routing blocks |
| C++ symbol visibility with new TU (hidden ABI policy) | Low | Medium | New functions called within the same static `talos_runtime` library and internal header; no new public exported symbols needed; CMake inherits `TALOS_ARM_TARGET_FLAGS`; check link succeeds with `--dynamic-list` |

## Notes
- **Existing prerequisite work to preserve (uncommitted, 11 files)**: `include/loader/abi_functions.h`, `include/loader/apk_inspect.h`, `include/loader/m2_runtime.h`, `include/loader/talos_app.h`, `src/abi/bionic_errno_stdio.c`, `src/abi/bionic_net_misc.c`, `src/abi/softfp_math_wrappers.c`, `src/loader/apk_inspect.c`, `src/loader/dynlib_table.c`, `src/loader/talos_cli.c`, `src/loader/talos_runtime.c`. These already provide `APK_ENGINE_COCOS2DX` detection, `M2_RUNTIME_COCOS2DX`, INI `runtime_mode = cocos2dx`, `--cocos2dx` flag, APK routing, and Cocos PASS logging/format. Do not re-implement or overwrite them.
- **HCR-specific evidence (for implementer reference only, not hardcoded)**: `Cocos2dxActivity.nativeSetPaths` is called from Java `setPackageName` with `ApplicationInfo.sourceDir` (the APK path); `MainActivity extends Cocos2dxActivity` declares natives `clearStoreItems`, `isTestingMode`, `onControllerConnectionEvent(Z,I)`, `onControllerKeyEvent(I,Z)`, `onPaymentWallAdsUpdated([Lcom/scientificrevenue/api/PaymentWallAd;)V`, `setCustomRewardVideoAdCompleted`, `setInAppItem`, `setInAppItemPrice`, `setPromoClosed`, `setServerTime`, and non-native helpers (`getFirebaseSettingInt(String,int)`, `getFirebaseSettingString(String,String)`, `isNewFsad()`, `useDynamicInAppItems()`, `getDeviceLanguage()`, `getApiLevel()`, `getUiVersion()`, etc.). Do not implement these in Talos core; use INI hooks/wrapper.
- **Feature-phone-style details**: `Cocos2dxRenderer` declares `nativeBeginFrame`, `nativeEndFrame(long)`, `nativeSleep(long)`, `nativeSyncFrameTiming(long)` in Java, but HCR `libgame.so` does NOT export them; do not require them. `nativeInsertText`, `nativeDeleteBackward`, `nativeGetContentText` are exported by HCR but intentionally not wired in this plan.
- **Scope/ordering guarantee in `talos_boot_cocos2dx`**: Because function pointers assigned inside the `if (!boot_failed)` EGL setup block are used later in the loop/post-loop, declare `swap_buffers`, `get_error`, all `native_*` pointers, `set_paths`, and `target_frames` at function scope before the `try` block to avoid out-of-scope compile errors.
- **Test asset**: HCR APK fixture lives at `Testing/hcr/HCR.apk` (untracked copy) with inspection artifacts under `Testing/hcr/inspection_output/`; never commit them.
- **Reference docs for implementers**: `docs/architecture.md`, `docs/bionic-abi.md`, `docs/build-armhf.md` remain valid; this plan only changes Cocos2d-x runtime behavior.
