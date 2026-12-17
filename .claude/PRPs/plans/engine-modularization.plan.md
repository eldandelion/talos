# Plan: Engine Modularization — Static Engine Descriptor Table & Engine Packs

## Summary
Introduce a static `talos_engine_desc_t` descriptor table (mirroring `egl_backend_desc_t`) that replaces the scattered `m2_runtime_mode_t` / `APK_ENGINE_*` branching in `talos_runtime.c`, `jni_bridge_m2.cpp`, `android_classes_m2.cpp` and `android_framework_m2.cpp`, and moves the Unity, Cocos2d-x and NativeActivity engine implementations into `src/engines/<name>/` packs. SDL becomes the first new engine registered only through the seam (metadata-only descriptor: APK detection routes it to the registry, boot stays unimplemented until a follow-up) and a new `--engine <id>` CLI flag selects engines by descriptor id.

## User Story
As a Talos developer/porting engineer, I want each game engine to be a self-contained pack behind one static descriptor table, so that adding a new engine (starting with SDL) touches one directory + one table entry instead of five core files, engine JNI classes only register when that engine is active, and the set of supported engines has a single source of truth shared by the CLI, INI, APK detection and the `[M2] PASS` reporting.

## Problem → Solution
**Problem (current state):** engine support is a thin mode enum smeared across OS-subsystem layering:
- Two parallel enums (`APK_ENGINE_*` in `include/loader/apk_inspect.h:11-17`, `m2_runtime_mode_t` in `include/loader/m2_runtime.h:65-69`) with hand-written `if/else` mapping and a hardcoded SDL rejection in `src/loader/talos_runtime.c:194-202, 285-297, 622-641`.
- Unity boot body is inlined in `src/jni/jni_bridge_m2.cpp:382-598`; default activity chosen by mode ternary at `:197-206`.
- `m2_register_all_classes()` (`src/jni/android_classes_m2.cpp:122-135`) unconditionally registers and hooks **all** engines' classes.
- `m2_instantiate_runtime_objects()` (`src/jni/android_framework_m2.cpp:1752-1838`) switches on `s.runtime_mode` with three branches; `hook_android_framework` reaches into Unity's Activity class at `:1613-1614`.
- Engine sources (`android_unity_m2.cpp`, `android_cocos2dx_m2.cpp`, `cocos_text_m2.cpp/.hpp`, `native_activity_m2.cpp`) live mixed with core JNI in `src/jni/`.
- Adding a 4th engine today touches ~5 core files, both enums, boot dispatch, defaults, registration and public headers.

**Solution (desired state):**
- One C-compatible descriptor struct `talos_engine_desc_t` + lookup table (`talos_engine_find`, `talos_engine_find_mode`, `talos_engine_find_apk_kind`, `talos_engine_default`, `talos_engine_count`, `talos_engine_at`) in `include/loader/talos_engine.h` / `src/engines/talos_engine_registry.cpp`.
- Four static descriptors: `unity`, `native_activity`, `cocos2dx` (fully implemented, behavior-preserving) and `sdl` (`boot == NULL`, metadata only).
- Engine TUs move under `src/engines/unity/`, `src/engines/cocos2dx/`, `src/engines/native_activity/`, `src/engines/sdl/`; each pack owns its descriptor, boot loop, class registration/hook/instantiate thunks.
- Core (`talos_runtime.c`, `jni_bridge_m2.cpp`, `android_classes_m2.cpp`) drives engines exclusively through descriptor lookups — no `switch`/`if` on mode enums for dispatch, defaults or register hooks.
- `--engine <id>` CLI flag + INI `runtime_mode` resolve through the same registry.
- SDL is detected in APKs and rejected via its descriptor (`!desc->boot` → generic "not implemented" message) with zero SDL-specific code in core.

---

## Metadata
- **Complexity**: Large
- **Source PRD**: N/A
- **PRD Phase**: standalone (design notes: `docs/roadmap.md` §2 "Engine Modularization")
- **Estimated Files**: 25 (5 CREATE, 5 MOVE, 15 UPDATE)
- **Also updates**: `CMakeLists.txt` (sources + new test target), `README.md`, `docs/build-armhf.md`

---

## UX Design

Feature is primarily an internal refactoring. User-facing surfaces that change (CLI/INI/log lines) are listed below.

### Before
```
CLI:   talos-loader [--native-activity | --cocos2dx] ...
INI:   runtime_mode = "unity" | "native_activity" | "cocos2dx"   (unknown values silently ignored)
APK:   SDL APK      -> stderr: "[APK] Detected SDLActivity / libSDL2.so — not yet supported."
       NativeActivity APK with no manifest/CLI activity -> jni_m2_init defaults to
                           "com/unity3d/player/UnityPlayerActivity" (wrong, unused fallback)
       Cocos2d-x APK -> mode auto-switches to cocos2dx; NativeActivity APK -> auto-switches
--m2:  NativeActivity PASS line says "UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle..."
```

### After
```
CLI:   talos-loader [--engine <id> | --native-activity | --cocos2dx] ...   (--engine: unity|native_activity|cocos2dx|sdl)
INI:   runtime_mode = <engine id>  (resolved via registry; unknown value -> "[CFG] WARN: unknown runtime_mode '<x>' ignored")
APK:   SDL APK      -> stderr: "[APK] Detected SDL engine — runtime support not implemented yet."  (driven by desc->boot == NULL)
       NativeActivity APK, no explicit activity -> default activity "android/app/NativeActivity"
       Cocos2d-x / NativeActivity detection auto-select unchanged; Unity detection never overrides explicit mode (auto_select=0)
--m2:  PASS lines generated from desc->m2_pass_message:
         unity:   "[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, and N nativeRender() frame(s) succeeded!"
         cocos:   "[M2] PASS: Cocos2d-x boot and N nativeRender() frame(s) succeeded!"
         native:  "[M2] PASS: NativeActivity boot and N frame(s) succeeded!"
```

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| `talos-loader --engine <id>` | did not exist (`Unknown option`) | selects engine descriptor by id; unknown id → `Unknown --engine id '<x>'`, `TALOS_CLI_ERROR` (+usage via existing caller behavior) | `--native-activity` / `--cocos2dx` stay; last flag wins |
| INI `[app] runtime_mode` | hardcoded strcmp chain in `talos_runtime.c` | `talos_engine_find(value)` → `desc->mode`; unknown logs `[CFG] WARN: unknown runtime_mode '<value>' ignored` and leaves mode untouched | `runtime_mode = sdl` now parses (was silently ignored) |
| SDL APK launch | `[APK] Detected SDLActivity / libSDL2.so — not yet supported.` rc=1 | `[APK] Detected SDL engine — runtime support not implemented yet.` rc=1 | text generated from descriptor label, no SDL code in core |
| NativeActivity M2 default activity | `com/unity3d/player/UnityPlayerActivity` when no activity supplied (bug) | `android/app/NativeActivity` (`desc->default_activity`) | matches the fallback already used by `m2_instantiate_native_activity` |
| `--m2` PASS summary | mode ternary (+ wrong Unity wording for native) | `printf(desc->m2_pass_message, rendered)` with `%s boot and %d frame(s)` fallback | unity/cocos strings unchanged byte-for-byte |
| `--help` usage | no `--engine` line | adds `--engine <id>         Select engine by id (unity, native_activity, cocos2dx)` | wrapper binaries embedding `talos_run_cli` inherit it |

---

## Mandatory Reading

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `include/graphics/egl_common.h` | 14-19 | `egl_backend_desc_t` — the static descriptor pattern this plan mirrors |
| P0 (critical) | `include/loader/m2_runtime.h` | 65-118 | `m2_runtime_mode_t` (add `M2_RUNTIME_SDL = 3`), `m2_config_t`, `jni_m2_init/boot_and_run`, `gc_bridge_*` decls, `talos_boot_native_activity` |
| P0 (critical) | `include/loader/apk_inspect.h` | 11-29 | `apk_engine_kind_t` enum values and `apk_manifest_info_t` |
| P0 (critical) | `src/jni/jni_bridge_m2.cpp` | 1-40, 161-300, 342-379, 382-598, 620-622 | Unity boot body to move; `jni_m2_init` default-activity ternary (197-206); `m2_register_all_classes` call (277); static helpers `new_jstr`/`clear_pending_jni_exception`/`find_module_by_name_or_symbol` (342-379); dispatch (404-410); `g_m2_rendered_frames` writes (517, 571); `has_gc` verify (571-590); `m2_get_cpp_env` |
| P0 (critical) | `src/jni/android_classes_m2.cpp` | 1-135 | state reset defaults (26-28), `m2_find_registered_native` (93-104), `m2_send_unity_message` (106-120) → moves to unity TU, `m2_register_all_classes` (122-135) |
| P0 (critical) | `src/jni/android_classes_m2_internal.hpp` | all | proxy type forward decls, extern globals, decl block (282-292), cocos decls (305-309); add new split-function decls |
| P0 (critical) | `src/jni/android_framework_m2.cpp` | 1148-1197, 1199-1615 (tail 1613-1614), 1718-1750, 1752-1838, 1983-1996 | `register_framework_types` tail (engine classes), `hook_android_framework` tail (`mUnityPlayer` hook), `hook_unity_player`, `m2_instantiate_runtime_objects` three branches, `hook_cocos2dx_framework` |
| P0 (critical) | `src/loader/talos_runtime.c` | 1-21, 145-210, 265-300, 615-645 | includes; INI `runtime_mode` block (193-201); APK detection/SDL reject/auto-select (268-299); `[M2] PASS` block (621-640) |
| P0 (critical) | `src/loader/talos_cli.c` | 1-20, 130-150, 195-240 | `cfg->runtime_mode = profile->runtime_mode` (33), `--native-activity`/`--cocos2dx` clauses (208-211), `--rstick` value-error pattern (137-146) |
| P1 (important) | `src/jni/android_unity_m2.cpp` | all (137 lines) | unity pack TU: `register_unity_core_types`, `hook_unity_core`, `talos_jni_get_unity_player` |
| P1 (important) | `src/jni/android_cocos2dx_m2.cpp` | 1-30, 100-130, 301-330 | cocos pack TU: include of `cocos_text_m2.hpp` (line 2), `register_cocos2dx_types`, `hook_cocos2dx` (calls `hook_cocos2dx_framework`), `talos_boot_cocos2dx` signature (301) |
| P1 (important) | `src/jni/native_activity_m2.cpp` | 1-16, 100-140 | native pack TU: includes (1-5), `talos_native_activity_did_exit`, `talos_boot_native_activity` (112) |
| P1 (important) | `src/jni/cocos_text_m2.hpp` / `.cpp` | header; cpp line 8 | header guard `TALOS_JNI_COCOS_TEXT_M2_HPP`; cpp includes `"jni/cocos_text_m2.hpp"` |
| P1 (important) | `tests/test_m2_state.cpp` | 1-15, 380-460, `main` | includes `"jni/cocos_text_m2.hpp"` (line 3 → update); tests `m2_register_all_classes` / cocos hooks |
| P1 (important) | `tests/test_cli.cpp` | 15-35, 265-305, `main` | `parse_args` helper, `test_mode_transitions`, `talos_cli_options_init` usage |
| P1 (important) | `tests/test_runtime_prepare.cpp` | 13-23, 104-180, `main` | `write_file` helper, INI test pattern (`opts.m2.lib_dir`, `opts.config_path`, `talos_runtime_prepare(&ctx, &opts, &profile)`) |
| P1 (important) | `tests/test_apk_config.cpp` | 1-25, 46-75, 174-260, 800-925, `main` | `capture_stderr` (51), `write_test_zip` (174), `ManifestSpec`/`build_axml_manifest`, SDL/NativeActivity/Unity/Cocos fixtures (826-925) |
| P2 (reference) | `src/loader/talos_app.c` | 8-68 | usage text to extend |
| P2 (reference) | `CMakeLists.txt` | 88-107, 328-338 | `talos_runtime` source list; test target template (`talos_m2_state_tests`) |
| P2 (reference) | `tests/test_util.h` | all | `TEST_CHECK`, `make_temp_dir`, `rm_rf_dir` |
| P2 (reference) | `README.md`, `docs/build-armhf.md` | README:17-35, 60-66; build-armhf:23-40 | layout bullet, test-case count (13 → 14), test list |

## External Documentation

| Topic | Source | Key Takeaway |
|---|---|---|
| SDL2 Android activity interface | libsdl-org/SDL GitHub — `android-project/app/src/main/java/org/libsdl/app/SDLActivity.java`, SDL issue #13012 ("SDL_main not found in release-2.32.x"), PvZ-Portable Android port notes | SDL APK default activity class is `org.libsdl.app.SDLActivity` (JNI name `org/libsdl/app/SDLActivity`); `SDLActivity.nativeRunMain(library, function, arguments)` + `Java_org_libsdl_app_SDLActivity_*` exports are the eventual boot contract — recorded here only to justify `default_activity = "org/libsdl/app/SDLActivity"` in the SDL descriptor. Full SDL runtime is out of scope (see NOT Building). |
| Internal pattern | `include/graphics/egl_common.h:14-19` + `src/graphics/egl_gles_m3.c` backend table | Agreed design model: static descriptor struct + const table + lookup, no dlopen plugins. |

---

## Patterns to Mirror

Code patterns discovered in the codebase. Follow these exactly.

### DESCRIPTOR_PATTERN (NAMING_CONVENTION + table lookup)
// SOURCE: include/graphics/egl_common.h:14-19
```c
typedef struct {
    const char *name;
    const so_default_dynlib *(*get_entries)(size_t *out_count);
    uintptr_t (*lookup)(const char *name);
    void (*reset_counters)(void);
} egl_backend_desc_t;
```
// SOURCE: include/loader/apk_inspect.h:11-17
```c
typedef enum {
    APK_ENGINE_UNKNOWN = 0,
    APK_ENGINE_UNITY   = 1,
    APK_ENGINE_NATIVE_ACTIVITY = 2,
    APK_ENGINE_SDL     = 3,
    APK_ENGINE_COCOS2DX = 4
} apk_engine_kind_t;
```
// SOURCE: include/loader/m2_runtime.h:65-69
```c
typedef enum {
    M2_RUNTIME_UNITY           = 0,
    M2_RUNTIME_NATIVE_ACTIVITY = 1,
    M2_RUNTIME_COCOS2DX        = 2
} m2_runtime_mode_t;
```

### ERROR_HANDLING (stderr message + non-zero return; CLI value error)
// SOURCE: src/jni/jni_bridge_m2.cpp:382-391 (entry guard style) & dispatch to replace (404-410)
```cpp
int jni_m2_boot_and_run(so_module *mods, size_t mod_count, const m2_config_t *cfg) {
    ...
    if (cfg->runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY) {
        return talos_boot_native_activity(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
    }
    if (cfg->runtime_mode == M2_RUNTIME_COCOS2DX) {
        return talos_boot_cocos2dx(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
    }
```
// SOURCE: src/loader/talos_cli.c:137-146 (CLI value validation error pattern)
```c
        } else if (strcmp(argv[i], "--rstick") == 0 && i + 1 < argc) {
            const char *rm = argv[++i];
            if (strcmp(rm, "rx_ry") == 0) {
                m5_cfg->right_stick_mode = M5_RSTICK_RX_RY;
            } else if (strcmp(rm, "z_rz") == 0) {
                m5_cfg->right_stick_mode = M5_RSTICK_Z_RZ;
            } else {
                fprintf(stderr, "Unknown --rstick mode '%s' (expected z_rz or rx_ry)\n", rm);
                return TALOS_CLI_ERROR;
            }
```
// SOURCE: src/loader/talos_runtime.c:285-297 (APK rejection + auto-select to replace)
```c
        if (ctx->manifest.engine_kind == APK_ENGINE_SDL) {
            fprintf(stderr, "[APK] Detected SDLActivity / libSDL2.so — not yet supported.\n");
            free_loaded_config(ctx);
            return 1;
        }
        if (ctx->manifest.engine_kind == APK_ENGINE_NATIVE_ACTIVITY &&
            opts->m2.runtime_mode != M2_RUNTIME_NATIVE_ACTIVITY) {
            opts->m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
        }
        if (ctx->manifest.engine_kind == APK_ENGINE_COCOS2DX &&
            opts->m2.runtime_mode != M2_RUNTIME_COCOS2DX) {
            opts->m2.runtime_mode = M2_RUNTIME_COCOS2DX;
        }
```

### LOGGING_PATTERN (bracket-tag prefixes, printf to stdout / fprintf stderr)
// SOURCE: src/loader/talos_runtime.c:193-201 (INI mode block to replace)
```c
            if (tcfg->runtime_mode[0]) {
                if (strcmp(tcfg->runtime_mode, "native_activity") == 0)
                    opts->m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
                else if (strcmp(tcfg->runtime_mode, "unity") == 0)
                    opts->m2.runtime_mode = M2_RUNTIME_UNITY;
                else if (strcmp(tcfg->runtime_mode, "cocos2dx") == 0)
                    opts->m2.runtime_mode = M2_RUNTIME_COCOS2DX;
            }
```
// SOURCE: src/loader/talos_runtime.c:621-640 (PASS block to replace)
```c
            const char *mode_label =
                opts->m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY ? "NativeActivity" :
                (opts->m2.runtime_mode == M2_RUNTIME_COCOS2DX ? "Cocos2d-x" : "UnityPlayer");
            if (opts->use_m3) {
                printf("[%s] PASS: %s boot + %d live GLES frame(s) succeeded "
                       "(backend=%s, renderer=\"%s\", swaps=%u, draws=%u)!\n",
                       opts->use_m5 ? "M5" : (opts->use_m4 ? "M4" : "M3"),
                       mode_label,
                       rendered, m3_graphics_get_backend_name(),
                       m3_graphics_get_renderer_string(),
                       m3_graphics_get_swap_count(), m3_graphics_get_draw_count());
            } else if (opts->m2.runtime_mode == M2_RUNTIME_COCOS2DX) {
                printf("[M2] PASS: Cocos2d-x boot and %d nativeRender() frame(s) succeeded!\n",
                       rendered);
            } else {
                printf("[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
                       "and %d nativeRender() frame(s) succeeded!\n", rendered);
            }
```
Prefixes: `[APK]`, `[CFG]`, `[M2]`, `[M2] FAIL:` (stderr), `[M2] PASS:` (stdout), `[M3]/[M4]/[M5]`.

### REGISTRATION_PATTERN (core class/hook/instantiate phases)
// SOURCE: src/jni/android_classes_m2.cpp:122-135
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
// SOURCE: src/jni/android_framework_m2.cpp:1188-1196 (tail of register_framework_types)
```cpp
    env->GetClass<JavaNativeActivity>("android/app/NativeActivity");
    env->GetClass<JavaCocos2dxActivity>("org/cocos2dx/lib/Cocos2dxActivity");
    env->GetClass<JavaApplicationErrorReport>("android/app/ApplicationErrorReport");
    env->GetClass<JavaUnityPlayer>("com/unity3d/player/UnityPlayer");
    env->GetClass<JavaUnityPlayerActivity>("com/unity3d/player/UnityPlayerActivity");
```
// SOURCE: src/jni/android_framework_m2.cpp:1613-1614 (tail of hook_android_framework — Unity-specific)
```cpp
    auto upa_cl = env->GetClass("com/unity3d/player/UnityPlayerActivity");
    upa_cl->Hook(env, "mUnityPlayer", &JavaUnityPlayerActivity::mUnityPlayer);
```
// SOURCE: src/jni/android_classes_m2.cpp:93-104 (class/method access idiom used by tests + gating)
```cpp
std::shared_ptr<jnivm::Method> m2_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                         const char *name,
                                                         const char *sig) {
    if (!cl || !name || !sig) return nullptr;
    std::lock_guard<std::recursive_mutex> lock(cl->mtx);
    for (auto &m : cl->methods) {
        if (m && m->native && m->name == name && m->signature == sig) {
            return m;
        }
    }
    return nullptr;
}
```

### CONFIG_RESOLUTION_PATTERN (default activity / state reset — keep as-is)
// SOURCE: src/jni/jni_bridge_m2.cpp:197-206
```cpp
    if (cfg->activity_class && *cfg->activity_class) {
        ... /* dots -> slashes conversion, unchanged */
        s.activity_class = std::move(cls);
    }
    else if (s.runtime_mode == M2_RUNTIME_COCOS2DX) {
        s.activity_class = "org/cocos2dx/lib/Cocos2dxActivity";
    }
    else {
        s.activity_class = "com/unity3d/player/UnityPlayerActivity";
    }
```
`m2_runtime_reset_state()` (`src/jni/android_classes_m2.cpp:26-28`) keeps `runtime_mode = M2_RUNTIME_UNITY` and default `activity_class` — unchanged.

### TEST_STRUCTURE
// SOURCE: tests/test_m2_state.cpp:1-15 + main
```cpp
#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "jni/cocos_text_m2.hpp"          /* -> "engines/cocos2dx/cocos_text_m2.hpp" */
#include "loader/m4_audio.h"
#include "loader/m4_sound.h"
#include "test_util.h"
...
int main(void) {
    test_reset_before_init_is_safe();
    ...
    std::printf("ALL TALOS M2 STATE TESTS PASSED\n");
    return 0;
}
```
// SOURCE: tests/test_runtime_prepare.cpp:104-118, 140-149 (INI prepare test pattern)
```cpp
    std::string dir = make_temp_dir("talos_rt_prep_ini");
    std::string ini_path = dir + "/config.ini";
    write_file(ini_path, "[app]\nwidth = 800\n...");
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, &profile);
    opts.m2.lib_dir = dir.c_str();
    opts.config_path = ini_path.c_str();
    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, &profile) == 0);
```
// SOURCE: tests/test_cli.cpp:278-291 (flag tests)
```cpp
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
```
// SOURCE: tests/test_apk_config.cpp:870-881 (synthetic SDL APK fixture)
```cpp
        std::string apk = tmp + "/e.apk";
        ManifestSpec ms;
        ms.package = "com.test.sdl";
        ms.activity_name = ".SDLActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libSDL2.so", "sdl")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_SDL);
```
Test executables: each suite prints `[PASS] ...` / `ALL ... PASSED`; failures abort via `TEST_CHECK` in `tests/test_util.h`.

### CMAKE_TARGET_PATTERN
// SOURCE: CMakeLists.txt:328-338
```cmake
    add_executable(talos_m2_state_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m2_state.cpp)
    target_compile_options(talos_m2_state_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_m2_state_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_m2_state_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_m2_state_tests COMMAND talos_m2_state_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
```
Include roots: `talos_loader` has PUBLIC include dirs `include`, `src`, `third_party/libjnivm/include` (`CMakeLists.txt:76-80`), so `"engines/cocos2dx/cocos_text_m2.hpp"` and `"engines/talos_engine_packs.hpp"` resolve from `src/`.

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `include/loader/talos_engine.h` | CREATE | C-compatible `talos_engine_desc_t` + lookup API (single source of truth) |
| `include/loader/m2_runtime.h` | UPDATE | add `M2_RUNTIME_SDL = 3` to `m2_runtime_mode_t` (only public-header change besides new header) |
| `src/engines/talos_engine_packs.hpp` | CREATE | `extern const talos_engine_desc_t` decls for the four packs (fixes C++ `const` internal-linkage trap) |
| `src/engines/talos_engine_registry.cpp` | CREATE | static table + `talos_engine_find/find_mode/find_apk_kind/default/count/at` |
| `src/engines/sdl/sdl_engine_m2.cpp` | CREATE | metadata-only SDL descriptor (`boot == NULL`) |
| `src/engines/unity/android_unity_m2.cpp` | MOVE from `src/jni/` + UPDATE | unity pack: add descriptor/thunks, moved Unity boot (`unity_engine_boot`), moved `m2_send_unity_message`, helpers |
| `src/engines/cocos2dx/android_cocos2dx_m2.cpp` | MOVE from `src/jni/` + UPDATE | cocos pack: include path, descriptor/thunks |
| `src/engines/cocos2dx/cocos_text_m2.cpp` | MOVE from `src/jni/` + UPDATE | include path `"engines/cocos2dx/cocos_text_m2.hpp"` |
| `src/engines/cocos2dx/cocos_text_m2.hpp` | MOVE from `src/jni/` | header unchanged (guard `TALOS_JNI_COCOS_TEXT_M2_HPP`) |
| `src/engines/native_activity/native_activity_m2.cpp` | MOVE from `src/jni/` + UPDATE | native pack: descriptor + instantiate thunk |
| `src/jni/android_framework_m2.cpp` | UPDATE | split engine classes/hooks/instantiate out of core phases (Task 2); delete interim dispatcher (Task 5) |
| `src/jni/android_classes_m2_internal.hpp` | UPDATE | declare `register_unity_framework_types`, `register_cocos2dx_framework_types`, `m2_instantiate_unity`, `m2_instantiate_cocos2dx`, `m2_instantiate_native_activity` |
| `src/jni/android_classes_m2.cpp` | UPDATE | descriptor-driven `m2_register_all_classes` + `m2_instantiate_runtime_objects`; remove `m2_send_unity_message` (moved) |
| `src/jni/jni_bridge_m2.cpp` | UPDATE | remove inline Unity boot + moved helpers; `jni_m2_init` mode validation & descriptor default activity; descriptor boot dispatch |
| `src/loader/talos_runtime.c` | UPDATE | INI `runtime_mode` via registry; SDL rejection + auto-select via descriptor; PASS label/message via descriptor |
| `src/loader/talos_cli.c` | UPDATE | add `--engine <id>` flag via `talos_engine_find` |
| `src/loader/talos_app.c` | UPDATE | usage line for `--engine` |
| `CMakeLists.txt` | UPDATE | move source paths in `talos_runtime`; add registry + sdl sources; add `talos_engine_tests` target |
| `tests/test_engine_registry.cpp` | CREATE | registry lookup/table integrity, init defaults per mode, SDL boot rejection, mode gating of class registration |
| `tests/test_m2_state.cpp` | UPDATE | include path `"engines/cocos2dx/cocos_text_m2.hpp"` |
| `tests/test_cli.cpp` | UPDATE | `test_engine_flag` (`--engine` ok/unknown/missing value) |
| `tests/test_runtime_prepare.cpp` | UPDATE | `test_prepare_ini_runtime_mode_registry` (sdl accepted, unknown ignored, native_activity still works) |
| `tests/test_apk_config.cpp` | UPDATE | `test_prepare_apk_engine_routing` (SDL reject message, native auto-select + manifest activity, cocos auto-select overrides explicit, unity never overrides) |
| `README.md` | UPDATE | repo layout (`src/jni/` slimmed, `src/engines/` new, `talos_engine.h` header), test count 13 → 14 and test description |
| `docs/build-armhf.md` | UPDATE | "13 cases total" → "14 cases total", add `talos_engine_tests` bullet |

## NOT Building

- **Full SDL runtime boot** (`SDLActivity.nativeRunMain` / `Java_org_libsdl_app_SDLActivity_*` JNI contract, `libSDL2.so` loading, SDL main loop integration). SDL is registered metadata-only; `boot == NULL` → clean rejection. Follow-up plan builds it through this seam (roadmap migration step 4).
- **Moving framework proxy structs / hooks into engine packs** — `JavaUnityPlayer`, `JavaUnityPlayerActivity`, `JavaCocos2dxActivity`, `JavaUnityPlayerActivity` fields, `hook_unity_player`, `hook_unity_core` creation helpers, `hook_cocos2dx_framework` stay in `src/jni/android_framework_m2.cpp` because of the heavy proxy-type dependency cascade (`JavaActivity → JavaContext → JavaPackageManager` …). Engine packs own the descriptor and the `void*`-typed thunks that call these framework helpers; struct extraction is a later staged migration.
- **`default_libs` in descriptor** (roadmap sketch): the default fallback list `k_default_unity_libs` in `talos_runtime.c:17-21` stays core-side (used whenever nothing else specifies libs, for any mode); introducing per-engine default lib sets is deferred.
- **Recipe hub / version-tolerant identification / config-driven touch controls** (roadmap §1, §3, §4).
- **Dynamic plugin loading** (`dlopen`); **no `exports.list` change** (engine registry is statically linked; not exported).
- **`m2_input_event_t` multi-touch expansion**, any gameplay behavior.
- **Removing legacy `--native-activity` / `--cocos2dx` flags** (they stay and simply set the same modes as `--engine`).
- **SDL detection in `apk_inspect.c`** already exists and is unchanged.

---

## Step-by-Step Tasks

> **Build/test commands**: all compilation and test execution happens inside the `armhf` Docker image (`docs/build-armhf.md`). Define in your shell:
> ```sh
> TALOS_DOCKER='docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster'
> ```
> Incremental build: `eval "$TALOS_DOCKER bash -lc 'cmake --build build-armhf -j 4'"` (configure first with `cmake -S . -B build-armhf -DCMAKE_BUILD_TYPE=Release`).

### Task 1: Descriptor header + `M2_RUNTIME_SDL` enum
- **ACTION**: Create `include/loader/talos_engine.h` and add `M2_RUNTIME_SDL = 3` to `m2_runtime_mode_t`.
- **IMPLEMENT**:
  - `include/loader/m2_runtime.h` lines 65-69 →
    ```c
    typedef enum {
        M2_RUNTIME_UNITY           = 0,
        M2_RUNTIME_NATIVE_ACTIVITY = 1,
        M2_RUNTIME_COCOS2DX        = 2,
        M2_RUNTIME_SDL             = 3
    } m2_runtime_mode_t;
    ```
  - New `include/loader/talos_engine.h` (guard `LOADER_TALOS_ENGINE_H`), mirroring `egl_backend_desc_t` as a static const table:
    ```c
    #ifndef LOADER_TALOS_ENGINE_H
    #define LOADER_TALOS_ENGINE_H

    #include "loader/apk_inspect.h"
    #include "loader/m2_runtime.h"

    #include <stddef.h>

    #ifdef __cplusplus
    extern "C" {
    #endif

    /* Static engine descriptor (mirrors egl_backend_desc_t: const table, no dlopen). */
    typedef struct talos_engine_desc_s {
        const char        *id;               /* "unity", "native_activity", "cocos2dx", "sdl" */
        const char        *label;            /* "UnityPlayer", "NativeActivity", "Cocos2d-x", "SDL" */
        m2_runtime_mode_t  mode;             /* runtime mode serviced by this descriptor */
        apk_engine_kind_t  apk_kind;         /* APK manifest detection kind */
        int                auto_select;      /* 1 = APK detection switches runtime_mode to mode */
        const char        *default_activity; /* JNI class name, '/' separated */
        void (*register_classes)(void *jnivm_env);
        void (*hook_classes)(void *jnivm_env);
        void (*instantiate)(void *jnivm_env);
        int  (*boot)(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                     void *jnivm_env, void *user_data);
        const char        *m2_pass_message;  /* printf format for M2-only PASS line (one %d), or NULL */
    } talos_engine_desc_t;

    const talos_engine_desc_t *talos_engine_find(const char *id);
    const talos_engine_desc_t *talos_engine_find_mode(m2_runtime_mode_t mode);
    const talos_engine_desc_t *talos_engine_find_apk_kind(apk_engine_kind_t kind);
    const talos_engine_desc_t *talos_engine_default(void);
    size_t talos_engine_count(void);
    const talos_engine_desc_t *talos_engine_at(size_t index);

    #ifdef __cplusplus
    }
    #endif

    #endif /* LOADER_TALOS_ENGINE_H */
    ```
    (`so_module` comes via `loader/m2_runtime.h` → `loader/so_util.h`; `apk_engine_kind_t` via `loader/apk_inspect.h`.)
- **MIRROR**: DESCRIPTOR_PATTERN (`egl_backend_desc_t`).
- **IMPORTS**: none new for existing files.
- **GOTCHA**: Keep header valid in both C11 (`talos_runtime.c`, `talos_cli.c`) and C++17. No callback parameters of C++ types — all engine callbacks take `void *`.
- **VALIDATE**: `cmake --build build-armhf -j 4` succeeds with zero new warnings.

### Task 2: Framework split — engine-neutral core phases + split helpers (behavior-preserving)
- **ACTION**: In `src/jni/android_framework_m2.cpp` split engine-specific registration/hook/instantiation into dedicated functions, and declare them in `src/jni/android_classes_m2_internal.hpp`; keep behavior identical by temporarily calling the helpers directly from `m2_register_all_classes`.
- **IMPLEMENT**:
  1. `register_framework_types` (ends at line ~1197): remove lines 1193 (`JavaCocos2dxActivity`), 1195 (`JavaUnityPlayer`), 1196 (`JavaUnityPlayerActivity`). Keep `JavaNativeActivity` and `JavaApplicationErrorReport`. Immediately after the function add:
     ```cpp
     void register_unity_framework_types(jnivm::ENV *env) {
         env->GetClass<JavaUnityPlayer>("com/unity3d/player/UnityPlayer");
         env->GetClass<JavaUnityPlayerActivity>("com/unity3d/player/UnityPlayerActivity");
     }

     void register_cocos2dx_framework_types(jnivm::ENV *env) {
         env->GetClass<JavaCocos2dxActivity>("org/cocos2dx/lib/Cocos2dxActivity");
     }
     ```
  2. `hook_android_framework`: delete lines 1613-1614 (`auto upa_cl = env->GetClass("com/unity3d/player/UnityPlayerActivity"); upa_cl->Hook(env, "mUnityPlayer", &JavaUnityPlayerActivity::mUnityPlayer);`). Append those two lines at the end of `hook_unity_player` (function at lines 1718-1750).
  3. `m2_instantiate_runtime_objects` (lines 1752-1838): split its three `if (s.runtime_mode == ...)` branch bodies into three standalone functions (move code verbatim, dropping the branch `if`, the inner `return;` for native/cocos, and starting each with `M2RuntimeState &s = m2_runtime_state();` — keep all assignments incl. `s.native_activity = act_obj; s.activity.reset(); s.unity_player.reset(); g_unity_current_activity = act_obj;` and for unity `ensure_shared_prefs_loaded(s, "playerprefs")`, screen defaults):
     ```cpp
     void m2_instantiate_native_activity(jnivm::ENV *env) { M2RuntimeState &s = m2_runtime_state(); /* native branch body (was ~1755-1777) */ }
     void m2_instantiate_cocos2dx(jnivm::ENV *env)       { M2RuntimeState &s = m2_runtime_state(); /* cocos branch body (was ~1780-1801) */ }
     void m2_instantiate_unity(jnivm::ENV *env)          { M2RuntimeState &s = m2_runtime_state(); /* unity branch body (was ~1803-1837) */ }
     ```
     and replace the old function body with a temporary mode-switch wrapper (deleted in Task 5):
     ```cpp
     void m2_instantiate_runtime_objects(jnivm::ENV *env) {
         if (!env) return;
         M2RuntimeState &s = m2_runtime_state();
         if (s.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY) {
             m2_instantiate_native_activity(env);
         } else if (s.runtime_mode == M2_RUNTIME_COCOS2DX) {
             m2_instantiate_cocos2dx(env);
         } else {
             m2_instantiate_unity(env);
         }
     }
     ```
  4. `src/jni/android_classes_m2_internal.hpp` decl block (~282-292): add
     ```cpp
     void register_unity_framework_types(jnivm::ENV *env);
     void register_cocos2dx_framework_types(jnivm::ENV *env);
     void m2_instantiate_unity(jnivm::ENV *env);
     void m2_instantiate_cocos2dx(jnivm::ENV *env);
     void m2_instantiate_native_activity(jnivm::ENV *env);
     ```
     (existing `hook_unity_player`, `hook_unity_core`, `register_unity_core_types`, `hook_cocos2dx`, `register_cocos2dx_types`, `hook_cocos2dx_framework`, `talos_boot_cocos2dx`, `m2_instantiate_runtime_objects` decls stay).
  5. `src/jni/android_classes_m2.cpp` `m2_register_all_classes` interim body (preserves original call order semantics; Task 5 replaces it):
     ```cpp
     void m2_register_all_classes(jnivm::ENV *env) {
         if (!env) return;
         init_static_strings(env);
         register_java_lang_types(env);
         register_framework_types(env);
         register_unity_framework_types(env);
         register_cocos2dx_framework_types(env);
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
- **MIRROR**: REGISTRATION_PATTERN snippets (original lines above).
- **IMPORTS**: none new (all inside existing TUs; `android_classes_m2_internal.hpp` already included by `android_classes_m2.cpp`).
- **GOTCHA**: `register_cocos2dx_framework_types` must run before `register_cocos2dx_types`, and `register_unity_framework_types` before Unity hooks — matches original ordering where framework classes were registered first. Do **not** change behavior of `m2_instantiate_*` bodies while moving them (tests `test_cocos2dx_init_defaults`, `test_sdk_int_hook_tracks_state` depend on `g_unity_current_activity`, prefs buckets, singletons).
- **VALIDATE**: build; `eval "$TALOS_DOCKER bash -lc 'cd build-armhf && ctest --output-on-failure -R \"talos_runtime_tests|talos_m2_state_tests\"'"` passes.

### Task 3: Move engine sources to `src/engines/...`
- **ACTION**: `git mv` engine TUs/sources into pack directories, fix include paths and `CMakeLists.txt` source paths.
- **IMPLEMENT**:
  ```sh
  mkdir -p src/engines/unity src/engines/cocos2dx src/engines/native_activity src/engines/sdl
  git mv src/jni/android_unity_m2.cpp src/engines/unity/android_unity_m2.cpp
  git mv src/jni/android_cocos2dx_m2.cpp src/engines/cocos2dx/android_cocos2dx_m2.cpp
  git mv src/jni/cocos_text_m2.cpp src/engines/cocos2dx/cocos_text_m2.cpp
  git mv src/jni/cocos_text_m2.hpp src/engines/cocos2dx/cocos_text_m2.hpp
  git mv src/jni/native_activity_m2.cpp src/engines/native_activity/native_activity_m2.cpp
  ```
  Include updates:
  - `src/engines/cocos2dx/android_cocos2dx_m2.cpp` line 2: `#include "jni/cocos_text_m2.hpp"` → `#include "engines/cocos2dx/cocos_text_m2.hpp"`.
  - `src/engines/cocos2dx/cocos_text_m2.cpp` line 8: same replacement.
  - `tests/test_m2_state.cpp` line 3: `#include "jni/cocos_text_m2.hpp"` → `#include "engines/cocos2dx/cocos_text_m2.hpp"`.
  - `CMakeLists.txt` `talos_runtime` sources (lines 89-101): replace lines 95, 97, 98, 99 with:
    ```cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/unity/android_unity_m2.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/native_activity/native_activity_m2.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/cocos2dx/android_cocos2dx_m2.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/cocos2dx/cocos_text_m2.cpp
    ```
- **MIRROR**: existing `src/loader`/`src/jni` path style in `CMakeLists.txt:62-101`.
- **IMPORTS**: `src/` is on the include path via `talos_loader` PUBLIC dirs, so `"engines/cocos2dx/cocos_text_m2.hpp"` resolves; `"jni/android_classes_m2*.hpp"` includes inside moved files are unchanged (those headers did not move).
- **GOTCHA**: `src/jni/native_activity_m2.cpp` becomes empty of `src/jni` after move; verify nothing else includes `"jni/cocos_text_m2.hpp"`: `grep -rn "cocos_text_m2" src/ tests/ CMakeLists.txt`.
- **VALIDATE**: `cmake --build build-armhf -j 4` succeeds; `ctest -R "talos_m2_state_tests|talos_runtime_tests"` passes.

### Task 4: Registry, packs header, SDL descriptor, engine descriptors + Unity boot extraction
- **ACTION**: Create the registry/packs header/SDL descriptor, append descriptors+thunks to the unity/cocos2dx/native_activity TUs, move the Unity boot body (and `m2_send_unity_message`) into the unity TU, wire new sources into CMake. (Core call sites still use the old paths until Task 5.)
- **IMPLEMENT**:
  1. `src/engines/talos_engine_packs.hpp`:
     ```cpp
     #ifndef TALOS_ENGINE_PACKS_HPP
     #define TALOS_ENGINE_PACKS_HPP

     #include "loader/talos_engine.h"

     extern const talos_engine_desc_t g_unity_engine_desc;
     extern const talos_engine_desc_t g_native_activity_engine_desc;
     extern const talos_engine_desc_t g_cocos2dx_engine_desc;
     extern const talos_engine_desc_t g_sdl_engine_desc;

     #endif /* TALOS_ENGINE_PACKS_HPP */
     ```
  2. `src/engines/talos_engine_registry.cpp`:
     ```cpp
     #include "loader/talos_engine.h"
     #include "engines/talos_engine_packs.hpp"

     #include <cstring>

     static const talos_engine_desc_t *const k_engines[] = {
         &g_unity_engine_desc,
         &g_native_activity_engine_desc,
         &g_cocos2dx_engine_desc,
         &g_sdl_engine_desc,
     };

     const talos_engine_desc_t *talos_engine_find(const char *id) {
         if (!id) return nullptr;
         for (size_t i = 0; i < talos_engine_count(); i++) {
             const talos_engine_desc_t *e = k_engines[i];
             if (e && e->id && std::strcmp(e->id, id) == 0) return e;
         }
         return nullptr;
     }

     const talos_engine_desc_t *talos_engine_find_mode(m2_runtime_mode_t mode) {
         for (size_t i = 0; i < talos_engine_count(); i++) {
             const talos_engine_desc_t *e = k_engines[i];
             if (e && e->mode == mode) return e;
         }
         return nullptr;
     }

     const talos_engine_desc_t *talos_engine_find_apk_kind(apk_engine_kind_t kind) {
         if (kind == APK_ENGINE_UNKNOWN) return nullptr;
         for (size_t i = 0; i < talos_engine_count(); i++) {
             const talos_engine_desc_t *e = k_engines[i];
             if (e && e->apk_kind == kind) return e;
         }
         return nullptr;
     }

     const talos_engine_desc_t *talos_engine_default(void) { return &g_unity_engine_desc; }

     size_t talos_engine_count(void) { return sizeof(k_engines) / sizeof(k_engines[0]); }

     const talos_engine_desc_t *talos_engine_at(size_t index) {
         if (index >= talos_engine_count()) return nullptr;
         return k_engines[index];
     }
     ```
  3. `src/engines/sdl/sdl_engine_m2.cpp`:
     ```cpp
     #include "engines/talos_engine_packs.hpp"

     /* Metadata-only descriptor: APK detection routes SDL APKs through the registry so
      * talos_runtime rejects them with a single generic "not implemented" message.
      * Full SDL runtime support is a follow-up built through this same seam. */
     extern const talos_engine_desc_t g_sdl_engine_desc = {
         "sdl",
         "SDL",
         M2_RUNTIME_SDL,
         APK_ENGINE_SDL,
         0,
         "org/libsdl/app/SDLActivity",
         nullptr,
         nullptr,
         nullptr,
         nullptr,
         nullptr,
     };
     ```
  4. **Unity pack** (`src/engines/unity/android_unity_m2.cpp`):
     - Add includes: `"loader/m2_runtime.h"`, `"loader/talos_engine.h"`, `"engines/talos_engine_packs.hpp"`, `<jnivm.h>`, `<cstdio>`, `<cstring>` (keep existing `"jni/android_classes_m2_internal.hpp"` and `"loader/talos_jni_ext.hpp"`, `<memory>`, `<mutex>`, `<string>`).
     - Copy static helpers from `src/jni/jni_bridge_m2.cpp`: `new_jstr` (lines 342-346), `clear_pending_jni_exception` (348-354), and a copy of `find_module_by_name_or_symbol` (356-379) into this TU (file-scope `static`). (jni_bridge keeps its own copy of `find_module_by_name_or_symbol` because the IL2CPP GC-bridge detection at line ~385 still uses it; its copies of `new_jstr`/`clear_pending_jni_exception` are deleted in Task 5.)
     - Move `m2_send_unity_message` definition (currently `src/jni/android_classes_m2.cpp:106-120`) verbatim here (signature declared in `jni/android_classes_m2.hpp`); delete it from `android_classes_m2.cpp` in this task.
     - Create `unity_engine_boot` from the Unity inline path of `jni_m2_boot_and_run` (`src/jni/jni_bridge_m2.cpp:411-596`, everything after the `on_boot_and_run` hook check):
       ```cpp
       static int unity_engine_boot(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                                    void *jnivm_env, void *user_data) {
           (void)user_data;
           if (!jnivm_env || !cfg) return -1;
           jnivm::ENV *env = static_cast<jnivm::ENV *>(jnivm_env);
           /* ...verbatim body of jni_bridge_m2.cpp:411-596 with the transforms below... */
       }
       ```
       Transforms while copying:
       - every `env.get()` → `env` (env is now a raw `jnivm::ENV *`)
       - `g_m2_rendered_frames = 0;` → `m2_set_rendered_frames(0);`
       - `g_m2_rendered_frames = rendered;` → `m2_set_rendered_frames(rendered);`
       - `if (has_gc && gc_bridge_verify_roots_and_collect() != 0)` → `if (gc_bridge_is_initialized() && gc_bridge_verify_roots_and_collect() != 0)` (no local `has_gc` here; GC bridge setup stays in core `jni_m2_boot_and_run` before dispatch)
       - leave everything else identical (JNI_OnLoad check, `NativeLoader.load(s.lib_dir)`, UnityPlayer method sequence, render loop with `on_frame_poll`/`pop_focus_event`/`pop_input_event`/`m2_create_input_event_obj`, pause/resume, `jni_m2_dump_classes`, return codes).
     - Append thunks + descriptor at end of file:
       ```cpp
       static void unity_register_classes(void *env_raw) {
           jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
           if (!env) return;
           register_unity_framework_types(env);
           register_unity_core_types(env);
       }

       static void unity_hook_classes(void *env_raw) {
           jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
           if (!env) return;
           hook_unity_player(env);
           hook_unity_core(env);
       }

       static void unity_instantiate(void *env_raw) {
           jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
           if (env) m2_instantiate_unity(env);
       }

       extern const talos_engine_desc_t g_unity_engine_desc = {
           "unity",
           "UnityPlayer",
           M2_RUNTIME_UNITY,
           APK_ENGINE_UNITY,
           0,                                   /* Unity is the default mode: detection never overrides an explicit mode */
           "com/unity3d/player/UnityPlayerActivity",
           unity_register_classes,
           unity_hook_classes,
           unity_instantiate,
           unity_engine_boot,
           "[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
           "and %d nativeRender() frame(s) succeeded!\n",
       };
       ```
  5. **Cocos2d-x pack** (`src/engines/cocos2dx/android_cocos2dx_m2.cpp`): add includes `"loader/talos_engine.h"`, `"engines/talos_engine_packs.hpp"`; append:
     ```cpp
     static void cocos2dx_register_classes(void *env_raw) {
         jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
         if (!env) return;
         register_cocos2dx_framework_types(env);
         register_cocos2dx_types(env);
     }

     static void cocos2dx_hook_classes(void *env_raw) {
         jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
         if (env) hook_cocos2dx(env);
     }

     static void cocos2dx_instantiate(void *env_raw) {
         jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
         if (env) m2_instantiate_cocos2dx(env);
     }

     extern const talos_engine_desc_t g_cocos2dx_engine_desc = {
         "cocos2dx",
         "Cocos2d-x",
         M2_RUNTIME_COCOS2DX,
         APK_ENGINE_COCOS2DX,
         1,
         "org/cocos2dx/lib/Cocos2dxActivity",
         cocos2dx_register_classes,
         cocos2dx_hook_classes,
         cocos2dx_instantiate,
         talos_boot_cocos2dx,
         "[M2] PASS: Cocos2d-x boot and %d nativeRender() frame(s) succeeded!\n",
     };
     ```
     (`talos_boot_cocos2dx` signature already matches `boot`; its declaration remains in `jni/android_classes_m2_internal.hpp`.)
  6. **NativeActivity pack** (`src/engines/native_activity/native_activity_m2.cpp`): add includes `"jni/android_classes_m2_internal.hpp"`, `"loader/talos_engine.h"`, `"engines/talos_engine_packs.hpp"` (file currently only includes `jni/android_classes_m2.hpp`); append:
     ```cpp
     static void native_activity_instantiate(void *env_raw) {
         jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
         if (env) m2_instantiate_native_activity(env);
     }

     extern const talos_engine_desc_t g_native_activity_engine_desc = {
         "native_activity",
         "NativeActivity",
         M2_RUNTIME_NATIVE_ACTIVITY,
         APK_ENGINE_NATIVE_ACTIVITY,
         1,
         "android/app/NativeActivity",
         nullptr,
         nullptr,
         native_activity_instantiate,
         talos_boot_native_activity,
         "[M2] PASS: NativeActivity boot and %d frame(s) succeeded!\n",
     };
     ```
     (`talos_boot_native_activity` is already declared in `include/loader/m2_runtime.h:140-141` with matching signature.)
  7. `CMakeLists.txt` `talos_runtime` sources: append
     ```cmake
         ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/talos_engine_registry.cpp
         ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/sdl/sdl_engine_m2.cpp
     ```
- **MIRROR**: DESCRIPTOR_PATTERN; ERROR_HANDLING (`if (!env) return;` guards).
- **IMPORTS**: listed per file above.
- **GOTCHA**:
  - C++ namespace-scope `const` objects have **internal linkage** unless declared `extern`. Define every descriptor as `extern const talos_engine_desc_t g_XXX_engine_desc = { ... };` and include `"engines/talos_engine_packs.hpp"` (matching extern decl) in the defining TU.
  - Positional aggregate initialization must match the struct field order exactly (C++17: no designated initializers). Field order: `id, label, mode, apk_kind, auto_select, default_activity, register_classes, hook_classes, instantiate, boot, m2_pass_message`.
  - `m2_set_rendered_frames` is declared in `jni/android_classes_m2.hpp:100-101` (via internal header).
  - `m2_send_unity_message` definition must exist in exactly one TU (delete from `android_classes_m2.cpp` here to avoid duplicate-symbol link errors).
  - Unity boot body uses `jni_m2_get_javavm_softfp()`, `jni_m2_dump_classes()`, `gc_bridge_*()` (all in `loader/m2_runtime.h`) — no direct access to `g_m2_vm` or `g_m2_rendered_frames` after the move.
- **VALIDATE**: build succeeds with zero warnings (`unity_engine_boot` is referenced by the descriptor so no `-Wunused-function`); `ctest -R "talos_runtime_tests|talos_m2_state_tests"` passes (old code path still active in jni_bridge until Task 5).

### Task 5: Switch core orchestration to descriptors
- **ACTION**: Remove the old mode branches and inline Unity boot from core; make `jni_bridge_m2.cpp`, `android_classes_m2.cpp`, `android_framework_m2.cpp` dispatcher-only.
- **IMPLEMENT**:
  1. `src/jni/jni_bridge_m2.cpp`:
     - add `#include "loader/talos_engine.h"`.
     - `jni_m2_init` (after the `if (!cfg) return -1;` guard): insert
       ```cpp
       const talos_engine_desc_t *engine = talos_engine_find_mode(cfg->runtime_mode);
       if (!engine) {
           std::fprintf(stderr, "[M2] FAIL: unknown runtime_mode %d\n", (int)cfg->runtime_mode);
           return -1;
       }
       ```
     - replace the default activity `else if (COCOS2DX) ... else ...` (lines ~199-206) with:
       ```cpp
       } else {
           s.activity_class = engine->default_activity
                                  ? engine->default_activity
                                  : talos_engine_default()->default_activity;
       }
       ```
       (the `if (cfg->activity_class && *cfg->activity_class) { ... }` branch is unchanged).
     - delete static helpers `new_jstr` and `clear_pending_jni_exception` (moved in Task 4). Keep `find_module_by_name_or_symbol` (still used for IL2CPP GC-bridge detection `gc_bridge_init`).
     - in `jni_m2_boot_and_run`: keep the IL2CPP GC detection / `on_modules_loaded` / `GetEnv()` / `on_boot_and_run` prefix; replace everything from the `if (cfg->runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY)` dispatch through the end of the old Unity inline path (lines ~404-596) with:
       ```cpp
       const talos_engine_desc_t *engine = talos_engine_find_mode(cfg->runtime_mode);
       if (!engine) {
           std::fprintf(stderr, "[M2] FAIL: no engine descriptor for runtime_mode %d\n",
                        (int)cfg->runtime_mode);
           return -1;
       }
       if (!engine->boot) {
           std::fprintf(stderr, "[M2] FAIL: engine '%s' has no runtime boot implementation\n",
                        engine->id);
           return -1;
       }
       return engine->boot(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
       ```
     - compile and remove any locals that become unused (`-Wall -Wextra`).
  2. `src/jni/android_classes_m2.cpp`:
     - add `#include "loader/talos_engine.h"`.
     - replace `m2_register_all_classes` with the final descriptor-driven version:
       ```cpp
       void m2_register_all_classes(jnivm::ENV *env) {
           if (!env) return;
           init_static_strings(env);
           register_java_lang_types(env);
           register_framework_types(env);
           const talos_engine_desc_t *engine = talos_engine_find_mode(m2_runtime_state().runtime_mode);
           if (engine && engine->register_classes) engine->register_classes(env);
           hook_java_lang_and_util(env);
           hook_android_framework(env);
           if (engine && engine->hook_classes) engine->hook_classes(env);
           m2_instantiate_runtime_objects(env);
       }
       ```
     - add the engine-driven instantiate dispatcher (replacing the one deleted from `android_framework_m2.cpp`):
       ```cpp
       void m2_instantiate_runtime_objects(jnivm::ENV *env) {
           if (!env) return;
           const talos_engine_desc_t *engine = talos_engine_find_mode(m2_runtime_state().runtime_mode);
           if (engine && engine->instantiate) engine->instantiate(env);
       }
       ```
  3. `src/jni/android_framework_m2.cpp`: delete the interim `m2_instantiate_runtime_objects` mode-switch wrapper added in Task 2 (the three `m2_instantiate_*` functions stay).
- **MIRROR**: ERROR_HANDLING (`[M2] FAIL:` stderr + `return -1`), REGISTRATION_PATTERN.
- **IMPORTS**: `"loader/talos_engine.h"` in `jni_bridge_m2.cpp` and `android_classes_m2.cpp`.
- **GOTCHA**:
  - `m2_register_all_classes` is invoked from `jni_m2_init` **after** `s.runtime_mode = cfg->runtime_mode` (line ~174) — descriptor lookup by mode is valid at that point.
  - Mode `M2_RUNTIME_SDL`: `register_classes`/`hook_classes`/`instantiate` are `NULL` → only core Android/Java classes register, no activity object is created (`s.activity/unity_player/native_activity` stay null).
  - `jni_m2_init` must validate the mode before touching `jni_m2_shutdown()`/state so `(m2_runtime_mode_t)42` returns -1 cleanly.
  - `has_gc` check in the remaining GC-bridge detection block stays (`find_module_by_name_or_symbol(mods, mod_count, cfg->il2cpp_lib_name, "il2cpp_init")` → `gc_bridge_init`).
- **VALIDATE**: build (zero warnings); `ctest -R "talos_runtime_tests|talos_m2_state_tests|talos_graphics_tests|talos_ndk_tests"` passes.

### Task 6: `talos_runtime.c` registry integration
- **ACTION**: Replace hardcoded mode logic in `src/loader/talos_runtime.c` with descriptor lookups.
- **IMPLEMENT**:
  - Add `#include "loader/talos_engine.h"` after `#include "loader/talos_jni_runtime.hpp"` (line 7).
  - INI `runtime_mode` block (lines 193-201) →
    ```c
            if (tcfg->runtime_mode[0]) {
                const talos_engine_desc_t *eng = talos_engine_find(tcfg->runtime_mode);
                if (eng) {
                    opts->m2.runtime_mode = eng->mode;
                } else {
                    fprintf(stderr, "[CFG] WARN: unknown runtime_mode '%s' ignored\n",
                            tcfg->runtime_mode);
                }
            }
    ```
  - APK detection block (lines 285-297) →
    ```c
        const talos_engine_desc_t *detected =
            talos_engine_find_apk_kind(ctx->manifest.engine_kind);
        if (detected && !detected->boot) {
            fprintf(stderr, "[APK] Detected %s engine — runtime support not implemented yet.\n",
                    detected->label);
            free_loaded_config(ctx);
            return 1;
        }
        if (detected && detected->auto_select && opts->m2.runtime_mode != detected->mode) {
            opts->m2.runtime_mode = detected->mode;
        }
    ```
  - PASS block (lines 621-640) →
    ```c
            const talos_engine_desc_t *mode_eng =
                talos_engine_find_mode(opts->m2.runtime_mode);
            const char *mode_label = mode_eng ? mode_eng->label : "Unknown";
            if (opts->use_m3) {
                printf("[%s] PASS: %s boot + %d live GLES frame(s) succeeded "
                       "(backend=%s, renderer=\"%s\", swaps=%u, draws=%u)!\n",
                       opts->use_m5 ? "M5" : (opts->use_m4 ? "M4" : "M3"),
                       mode_label,
                       rendered, m3_graphics_get_backend_name(),
                       m3_graphics_get_renderer_string(),
                       m3_graphics_get_swap_count(), m3_graphics_get_draw_count());
            } else if (mode_eng && mode_eng->m2_pass_message) {
                /* Descriptor-owned format string with exactly one %d (frame count). */
                printf(mode_eng->m2_pass_message, rendered);
            } else {
                printf("[M2] PASS: %s boot and %d frame(s) succeeded!\n",
                       mode_label, rendered);
            }
    ```
  - Leave `k_default_unity_libs` fallback untouched (see NOT Building).
- **MIRROR**: LOGGING_PATTERN, ERROR_HANDLING (`free_loaded_config(ctx); return 1;`).
- **IMPORTS**: `"loader/talos_engine.h"`.
- **GOTCHA**: keep the unified PASS outputs byte-identical for unity/cocos (descriptors carry the exact old strings, including `"nativeRender()"` and the trailing `!)`/newline); the `printf(fmt, rendered)` call passes an argument, so GCC `-Wformat-security` does not fire under `-Wall -Wextra`.
- **VALIDATE**: build; `ctest -R "talos_runtime_prepare_tests|talos_apk_config_tests"` passes.

### Task 7: CLI `--engine <id>` + usage text
- **ACTION**: Add engine selection by descriptor id to `src/loader/talos_cli.c` and document it in `src/loader/talos_app.c`.
- **IMPLEMENT**:
  - `src/loader/talos_cli.c`: add `#include "loader/talos_engine.h"`; insert before the `--native-activity` clause (line 208):
    ```c
        } else if (strcmp(argv[i], "--engine") == 0 && i + 1 < argc) {
            const char *engine_id = argv[++i];
            const talos_engine_desc_t *engine = talos_engine_find(engine_id);
            if (!engine) {
                fprintf(stderr, "Unknown --engine id '%s'\n", engine_id);
                return TALOS_CLI_ERROR;
            }
            cfg->runtime_mode = engine->mode;
    ```
    (Missing value falls through to the existing `Unknown option: --engine` branch — same behavior as `--rstick`.)
  - `src/loader/talos_app.c` usage (after the `--cocos2dx` line, line ~54):
    ```c
            "  --engine <id>         Select engine by id (unity, native_activity, cocos2dx)\n"
    ```
- **MIRROR**: ERROR_HANDLING (`--rstick` pattern `src/loader/talos_cli.c:137-146`).
- **IMPORTS**: `"loader/talos_engine.h"` (talos_cli.c compiled into `talos_app`, which PUBLIC-links `talos_runtime` where the registry lives).
- **GOTCHA**: static-archive link order works because `talos_app` links `talos_runtime` PUBLIC (`CMakeLists.txt:172-177`); do not place `talos_engine_registry.cpp` in `talos_app`.
- **VALIDATE**: build; `ctest -R "talos_cli_tests|talos_cli_help|talos_cli_bad_flag"` passes; manual `--help` output lists `--engine`.

### Task 8: Tests — new engine registry suite + extend existing suites
- **ACTION**: Add `tests/test_engine_registry.cpp` (+ CMake target) and extend `test_cli.cpp`, `test_runtime_prepare.cpp`, `test_apk_config.cpp`.
- **IMPLEMENT**:
  1. `tests/test_engine_registry.cpp` (include `"test_util.h"`, `"loader/apk_inspect.h"`, `"loader/m2_runtime.h"`, `"loader/talos_engine.h"`, `"jni/android_classes_m2.hpp"`, `"jni/android_classes_m2_internal.hpp"`, `<cstdio>`, `<cstring>`, `<memory>`, `<mutex>`, `<string>`):
     ```cpp
     static bool class_has_method(const std::shared_ptr<jnivm::Class> &cl, const char *name) {
         if (!cl || !name) return false;
         std::lock_guard<std::recursive_mutex> lock(cl->mtx);
         for (const auto &m : cl->methods) {
             if (m && m->name == name) return true;
         }
         return false;
     }
     ```
     - `test_engine_lookup_by_id`: `talos_engine_find("unity"|"native_activity"|"cocos2dx"|"sdl")` non-null with `mode`, `apk_kind`, `label`, `default_activity`, `auto_select` (unity 0, native 1, cocos 1, sdl 0) asserted; unity/cocos all callbacks non-null; native `instantiate`/`boot` non-null and `register_classes==nullptr`, `hook_classes==nullptr`; sdl all callbacks nullptr; `talos_engine_find("bogus"|""|nullptr) == nullptr`.
     - `test_engine_lookup_mode_and_kind`: `talos_engine_find_mode(M2_RUNTIME_UNITY/NATIVE_ACTIVITY/COCOS2DX/SDL)` returns matching descriptors; `talos_engine_find_mode((m2_runtime_mode_t)99) == nullptr`; `talos_engine_find_apk_kind(APK_ENGINE_UNITY/NATIVE_ACTIVITY/SDL/COCOS2DX)` returns matching descriptors; `talos_engine_find_apk_kind(APK_ENGINE_UNKNOWN) == nullptr`.
     - `test_engine_table_integrity`: `talos_engine_count() == 4`; `talos_engine_default() == talos_engine_find("unity")`; loop `talos_engine_at(i)` non-null with non-null `id`/`label`/`default_activity`; unique ids/modes/apk_kinds; `talos_engine_at(talos_engine_count()) == nullptr`.
     - `test_engine_init_rejects_unknown_mode`: `m2_config_t cfg{}; cfg.runtime_mode = (m2_runtime_mode_t)42; TEST_CHECK(jni_m2_init(&cfg) == -1); TEST_CHECK(jni_m2_get_javavm_softfp() == nullptr);`
     - `test_engine_init_defaults_per_mode`: temp dir via `make_temp_dir("talos_engine_init")`, `data = tmp + "/data"`; for each mode construct `m2_config_t cfg{}` with `cfg.runtime_mode`, `cfg.data_dir = data.c_str()`, `TEST_CHECK(jni_m2_init(&cfg) == 0)`, then inspect `M2RuntimeState &s = m2_runtime_state();`:
       - UNITY: `s.activity_class == "com/unity3d/player/UnityPlayerActivity"`, `s.activity != nullptr`, `s.unity_player != nullptr`, `s.native_activity == nullptr`, `m2_get_unity_player_obj() != nullptr`, `m2_get_activity_obj() != nullptr`.
       - NATIVE_ACTIVITY: `s.activity_class == "android/app/NativeActivity"`, `s.native_activity != nullptr`, `s.activity == nullptr`, `s.unity_player == nullptr`.
       - COCOS2DX: `s.activity_class == "org/cocos2dx/lib/Cocos2dxActivity"`, `s.native_activity != nullptr`, `s.activity == nullptr`, `s.unity_player == nullptr`.
       - SDL: `s.activity_class == "org/libsdl/app/SDLActivity"`, all three singletons `== nullptr`; additionally with `so_module fake{};` (zero-initialized — `so_symbol` is null-safe because `dynsym == nullptr`) call `TEST_CHECK(jni_m2_boot_and_run(&fake, 1, &cfg) == -1);` (descriptor `boot == NULL` → clean failure).
       - Explicit override: init UNITY with `cfg.activity_class = "com.vendor.MainActivity"` → `s.activity_class == "com/vendor/MainActivity"`.
       - `jni_m2_shutdown()` after every init; `rm_rf_dir(tmp.c_str())` at end.
     - `test_engine_class_registration_gated_by_mode`:
       - init UNITY (temp data dir): `jnivm::ENV *env = m2_get_cpp_env(); TEST_CHECK(env != nullptr);` `TEST_CHECK(class_has_method(env->GetClass("com/unity3d/player/UnityPlayer"), "getSettings"));` `TEST_CHECK(!class_has_method(env->GetClass("org/cocos2dx/lib/Cocos2dxActivity"), "getCocos2dxPackageName"));` then `jni_m2_shutdown()`.
       - init COCOS2DX: fresh env; `TEST_CHECK(class_has_method(env->GetClass("org/cocos2dx/lib/Cocos2dxActivity"), "getCocos2dxPackageName"));` `TEST_CHECK(!class_has_method(env->GetClass("com/unity3d/player/UnityPlayer"), "getSettings"));` then `jni_m2_shutdown()`.
     - `main` calls all six tests in order and prints `"ALL TALOS ENGINE REGISTRY TESTS PASSED\n"` (mirror `tests/test_m2_state.cpp` main).
     - `CMakeLists.txt`: add after `talos_m2_state_tests` block (lines 328-338), mirroring it exactly:
       ```cmake
           add_executable(talos_engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_engine_registry.cpp)
           target_compile_options(talos_engine_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
           target_link_libraries(talos_engine_tests PRIVATE talos_runtime)
           if(UNIX AND NOT APPLE)
               target_link_options(talos_engine_tests PRIVATE
                   -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
                   -static-libstdc++
                   -static-libgcc
               )
           endif()
           add_test(NAME talos_engine_tests COMMAND talos_engine_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
       ```
  2. `tests/test_cli.cpp`: add `test_engine_flag()` (mirror `test_mode_transitions` style):
     ```cpp
     talos_cli_options_t opts;
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "cocos2dx"}) == TALOS_CLI_OK);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "native_activity"}) == TALOS_CLI_OK);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx", "--engine", "unity"}) == TALOS_CLI_OK);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_UNITY);
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "sdl"}) == TALOS_CLI_OK);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_SDL);
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "bogus"}) == TALOS_CLI_ERROR);
     talos_cli_options_init(&opts, nullptr);
     TEST_CHECK(parse_args(&opts, nullptr, {"--engine"}) == TALOS_CLI_ERROR);
     std::printf("[PASS] test_engine_flag\n");
     ```
     register `test_engine_flag();` in `main` and bump the summary to `all 9 tests passed`.
  3. `tests/test_runtime_prepare.cpp`: add `test_prepare_ini_runtime_mode_registry()`:
     ```cpp
     std::string dir = make_temp_dir("talos_rt_engine_mode");
     std::string ini_sdl = dir + "/sdl.ini";
     write_file(ini_sdl, "[app]\nruntime_mode = sdl\n");
     std::string ini_unknown = dir + "/unknown.ini";
     write_file(ini_unknown, "[app]\nruntime_mode = no_such_engine\n");

     talos_cli_options_t opts;
     talos_cli_options_init(&opts, nullptr);
     opts.m2.lib_dir = dir.c_str();
     opts.config_path = ini_sdl.c_str();
     talos_runtime_ctx_t ctx;
     TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_SDL);
     talos_runtime_shutdown(&ctx);

     talos_cli_options_init(&opts, nullptr);
     opts.m2.lib_dir = dir.c_str();
     opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
     opts.config_path = ini_unknown.c_str();
     talos_runtime_ctx_t ctx2;
     TEST_CHECK(talos_runtime_prepare(&ctx2, &opts, nullptr) == 0);
     TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY); /* unknown ignored */
     talos_runtime_shutdown(&ctx2);

     rm_rf_dir(dir.c_str());
     std::printf("[PASS] test_prepare_ini_runtime_mode_registry\n");
     ```
     register in `main` (before the final printf).
  4. `tests/test_apk_config.cpp`:
     - add `#include "loader/talos_runtime_internal.h"` to includes.
     - add `test_prepare_apk_engine_routing()`:
       ```cpp
       std::string tmp = make_temp_dir("talos_apk_engine_routing");
       std::string data = tmp + "/savedata";

       /* (a) SDL APK: descriptor has no boot -> generic "not implemented" rejection. */
       {
           std::string apk = tmp + "/sdl.apk";
           ManifestSpec ms;
           ms.package = "com.test.sdl";
           ms.activity_name = ".SDLActivity";
           write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                                zip_store("lib/armeabi-v7a/libSDL2.so", "sdl")});
           talos_cli_options_t opts;
           talos_cli_options_init(&opts, nullptr);
           opts.m2.apk_path = apk.c_str();
           opts.m2.data_dir = data.c_str();
           talos_runtime_ctx_t ctx;
           int rc = 0;
           std::string err = capture_stderr([&]() {
               rc = talos_runtime_prepare(&ctx, &opts, nullptr);
           });
           TEST_CHECK(rc == 1);
           TEST_CHECK(err.find("SDL") != std::string::npos);
           TEST_CHECK(err.find("not implemented") != std::string::npos);
           talos_runtime_shutdown(&ctx);
       }

       /* (b) NativeActivity APK auto-selects native_activity; manifest activity adopted. */
       {
           std::string apk = tmp + "/native.apk";
           ManifestSpec ms;
           ms.package = "com.test.nativeapp";
           ms.activity_name = "android.app.NativeActivity";
           write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                                zip_store("lib/armeabi-v7a/libgame.so", "fake")});
           talos_cli_options_t opts;
           talos_cli_options_init(&opts, nullptr);
           opts.m2.apk_path = apk.c_str();
           opts.m2.data_dir = data.c_str();
           talos_runtime_ctx_t ctx;
           TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
           TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
           TEST_CHECK(opts.m2.activity_class != nullptr &&
                      std::strcmp(opts.m2.activity_class, "android.app.NativeActivity") == 0);
           TEST_CHECK(ctx.discovered_lib_count == 1);
           talos_runtime_shutdown(&ctx);
       }

       /* (c) Cocos2d-x detection overrides an explicit non-cocos mode (auto_select=1). */
       {
           std::string apk = tmp + "/cocos.apk";
           ManifestSpec ms;
           ms.package = "com.test.cocosgame";
           ms.activity_name = ".MainActivity";
           write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                                zip_store("lib/armeabi-v7a/libcocos2dcpp.so", "cocos")});
           talos_cli_options_t opts;
           talos_cli_options_init(&opts, nullptr);
           opts.m2.apk_path = apk.c_str();
           opts.m2.data_dir = data.c_str();
           opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
           talos_runtime_ctx_t ctx;
           TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
           TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
           talos_runtime_shutdown(&ctx);
       }

       /* (d) Unity detection never overrides an explicit mode (auto_select=0). */
       {
           std::string apk = tmp + "/unity.apk";
           ManifestSpec ms;
           ms.package = "com.test.unitygame";
           ms.activity_name = "com.unity3d.player.UnityPlayerActivity";
           write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                                zip_store("lib/armeabi-v7a/libunity.so", "unity")});
           talos_cli_options_t opts;
           talos_cli_options_init(&opts, nullptr);
           opts.m2.apk_path = apk.c_str();
           opts.m2.data_dir = data.c_str();
           opts.m2.runtime_mode = M2_RUNTIME_COCOS2DX;
           talos_runtime_ctx_t ctx;
           TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
           TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
           talos_runtime_shutdown(&ctx);
       }

       rm_rf_dir(tmp.c_str());
       std::printf("[PASS] test_prepare_apk_engine_routing\n");
       ```
     - register `test_prepare_apk_engine_routing();` in `main` and bump summary to `all 9 tests passed`.
- **MIRROR**: TEST_STRUCTURE snippets.
- **IMPORTS**: per-test includes listed above; `test_apk_config.cpp` already includes `<sys/stat.h>`, `capture_stderr`, `ManifestSpec`, `build_axml_manifest`, `write_test_zip`, `zip_store`.
- **GOTCHA**:
  - `opts.m2.data_dir` must point into the temp dir (avoid polluting `./savedata`); `apk_extract_libs_cached` creates the cache dir itself (no pre-mkdir needed — see `test_so_cache_stamp_and_invalidation`).
  - In `test_prepare_apk_engine_routing` (a), stderr message uses an em dash `—`; assert on substrings `"SDL"` and `"not implemented"` only (UTF-8 safety).
  - `test_engine_class_registration_gated_by_mode`: `env->GetClass(const char*)` returns `std::shared_ptr<jnivm::Class>` and creates an empty class for unknown names (safe negative check); fetch a fresh `m2_get_cpp_env()` after each `jni_m2_init` (the VM/ENV is recreated).
  - `test_engine_init_defaults_per_mode` SDL sub-case: zero-initialize `so_module fake{}` (its `dynsym` is null → `so_symbol` returns 0 safely) and reuse the init'd `cfg` for `jni_m2_boot_and_run(&fake, 1, &cfg)`.
  - `talos_runtime_ctx_t` is `memset` to 0 at the top of `talos_runtime_prepare` (`talos_runtime.c:151`), so `talos_runtime_shutdown(&ctx)` is safe after a failed prepare.
- **VALIDATE**: build; `ctest --output-on-failure` (all 14 cases) passes.

### Task 9: Documentation updates
- **ACTION**: Update `README.md` and `docs/build-armhf.md` to reflect the new layout, test count and suite.
- **IMPLEMENT**:
  - `README.md`:
    - Repository Layout `include/loader/` bullet: add `talos_engine.h` (e.g. after `m2_runtime.h`).
    - `src/jni/` bullet → ``- `src/jni/` — `libjnivm` Android/Unity class hierarchy, Java framework bridge hooks, `softfp` JNI wrappers, and JNI runtime bridge (`jni_bridge_m2.cpp`)``.
    - add bullet after `src/jni/`: ``- `src/engines/` — static engine descriptor registry (`talos_engine_registry.cpp`) and per-engine packs under `unity/`, `cocos2dx/`, `native_activity/`, `sdl/` (engine descriptors, JNI class registration/hooks, and boot loops)``.
    - Testing & Coverage paragraph: add "engine registry dispatch" to the covered list; change `All 13 CTest cases (11 unit suites plus ...)` → `All 14 CTest cases (12 unit suites plus ...)`.
  - `docs/build-armhf.md`:
    - `(13 cases total)` → `(14 cases total)`.
    - add bullet after `- talos_m2_state_tests (...)`:
      ``- `talos_engine_tests` (static engine descriptor registry: lookups, table integrity, per-mode init defaults, registration gating, SDL metadata-only descriptor)``.
- **MIRROR**: existing bullet style/wording in both files.
- **IMPORTS**: N/A.
- **GOTCHA**: do not modify `docs/roadmap.md` (design record; see Notes) or `docs/porting-guide.md` (SDL still rejected — only the message text changes; no factual change needed).
- **VALIDATE**: `grep -n "14 CTest\|14 cases\|talos_engine_tests\|src/engines" README.md docs/build-armhf.md` shows the updates.

---

## Testing Strategy

### Unit Tests

| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| `test_engine_lookup_by_id` | `"unity"`, `"native_activity"`, `"cocos2dx"`, `"sdl"`, `"bogus"`, `""`, `NULL` | 4 descriptors with expected `label`/`mode`/`apk_kind`/`auto_select`/`default_activity`/callbacks; unknown/null → `NULL` | NULL/empty id |
| `test_engine_lookup_mode_and_kind` | each valid enum, invalid `(m2_runtime_mode_t)99`, `APK_ENGINE_UNKNOWN` | matching descriptor or `NULL`; `APK_ENGINE_UNKNOWN` → `NULL` | invalid enum value |
| `test_engine_table_integrity` | `count()`, `at(i)`, `default()` | count 4; unique ids/modes/kinds; non-null labels/activities; `default()==find("unity")`; out-of-range `at()` → `NULL` | out-of-range index |
| `test_engine_init_rejects_unknown_mode` | `m2_config_t{ .runtime_mode = 42 }` | `jni_m2_init == -1`, `jni_m2_get_javavm_softfp() == nullptr` | unknown mode before shutdown |
| `test_engine_init_defaults_per_mode` | `jni_m2_init` per mode (tmp data_dir), SDL + `jni_m2_boot_and_run(&fake,1,&cfg)` | per-mode `activity_class` default; singletons populated/null as specified; SDL boot returns -1; explicit `activity_class` override normalized with `/` | missing activity class; SDL boot |
| `test_engine_class_registration_gated_by_mode` | `jni_m2_init` UNITY then COCOS2DX; query hook methods via `env->GetClass(...)->methods` | UNITY has `getSettings` on UnityPlayer and no `getCocos2dxPackageName`; COCOS has the reverse | cross-engine leakage |
| `test_engine_flag` (test_cli) | `--engine cocos2dx/native_activity/sdl/unity/bogus` (missing value) | mode set per descriptor; last-wins with `--cocos2dx`; bogus/missing value → `TALOS_CLI_ERROR` | missing value, unknown id |
| `test_prepare_ini_runtime_mode_registry` (test_runtime_prepare) | INI `runtime_mode = sdl`; INI unknown with preset `M2_RUNTIME_NATIVE_ACTIVITY` | sdl → `M2_RUNTIME_SDL`; unknown → mode unchanged | unknown INI value |
| `test_prepare_apk_engine_routing` (test_apk_config) | synthetic SDL / NativeActivity / Cocos2d-x / Unity APKs | SDL rc=1 + stderr "SDL"+"not implemented"; native auto-select + manifest activity; cocos overrides explicit native; unity keeps explicit cocos | SDL reject; detection precedence |
| Existing suites | `talos_runtime_tests`, `talos_m2_state_tests`, `talos_cli_tests`, `talos_runtime_prepare_tests`, `talos_apk_config_tests`, `talos_loader_lifetime_tests`, `talos_graphics_tests`, `talos_audio_tests`, `talos_input_tests`, `talos_ndk_tests`, `talos_abi_tests`, CLI smoke | unchanged pass | regressions in boot/state/registration |

### Edge Cases Checklist
- [ ] `talos_engine_find(NULL)` / empty string → `NULL` (no crash)
- [ ] `talos_engine_find_mode((m2_runtime_mode_t)99)` / `jni_m2_init` with unknown mode → clean `-1` + `[M2] FAIL:` stderr
- [ ] `talos_engine_find_apk_kind(APK_ENGINE_UNKNOWN)` → `NULL` (no rejection, default mode kept)
- [ ] SDL mode: `register_classes`/`hook_classes`/`instantiate` NULL → `m2_register_all_classes` works; `jni_m2_boot_and_run` fails cleanly with `[M2] FAIL: engine 'sdl' has no runtime boot implementation`
- [ ] `--engine` at end of argv without value → treated as unknown option (`TALOS_CLI_ERROR`)
- [ ] INI `runtime_mode` unknown value leaves previously chosen mode intact and logs warning
- [ ] NativeActivity APK with no manifest activity / no `--activity`: `jni_m2_init` default becomes `android/app/NativeActivity`
- [ ] `talos_engine_at(count())` → `NULL`
- [ ] Multiple `jni_m2_init`/`jni_m2_shutdown` cycles across modes (no leaked state, `m2_runtime_reset_state` still resets to unity defaults)

---

## Validation Commands

### Static Analysis
```sh
# 1. No remaining scattered mode dispatch in core (expected: only legacy CLI flags + state reset default)
grep -rn "M2_RUNTIME_" src/ include/ | grep -v "src/engines/" | grep -v "include/loader/m2_runtime.h"

# 2. No stale includes of moved headers
grep -rn "jni/cocos_text_m2\|src/jni/android_unity_m2\|src/jni/android_cocos2dx_m2\|src/jni/native_activity_m2" src/ tests/ CMakeLists.txt README.md docs/build-armhf.md

# 3. No SDL-specific engine logic left in core
grep -rn "SDLActivity\|APK_ENGINE_SDL\|M2_RUNTIME_SDL" src/loader/ src/jni/
```
EXPECT:
1. Only `src/loader/talos_cli.c` (`--native-activity` / `--cocos2dx` legacy flags) and `src/jni/android_classes_m2.cpp` (`runtime_mode = M2_RUNTIME_UNITY` reset default).
2. No hits.
3. No hits.
Plus zero compiler warnings from `-Wall -Wextra` across all `talos_runtime`/`talos_app`/test targets.

### Unit Tests
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'cd build-armhf && ctest --output-on-failure -R "talos_engine_tests|talos_m2_state_tests|talos_runtime_tests|talos_runtime_prepare_tests|talos_cli_tests|talos_apk_config_tests|talos_cli_help|talos_cli_bad_flag"'
```
EXPECT: All listed tests pass.

### Full Test Suite
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'cmake -S . -B build-armhf -DCMAKE_BUILD_TYPE=Release && cmake --build build-armhf -j 4 && cd build-armhf && ctest --output-on-failure'
```
EXPECT: 14/14 tests pass (12 unit suites + `talos_cli_help` / `talos_cli_bad_flag`), no regressions, zero new warnings.

### ABI / Dynamic Symbol Sanity (from `docs/build-armhf.md` §3)
```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'readelf -d build-armhf/talos-loader | grep NEEDED; nm -D build-armhf/talos-loader | grep -E "abi_|__gnu_Unwind_Find_exidx"'
```
EXPECT: unchanged from baseline (no new `NEEDED`, no leaked `abi_*`, `__gnu_Unwind_Find_exidx` present). `cmake/exports.list` must be untouched.

### Database Validation
N/A — no database.

### Browser Validation
N/A — no web surface.

### Manual Validation
- [ ] `./build-armhf/talos-loader --help` lists `--engine <id>         Select engine by id (unity, native_activity, cocos2dx)`
- [ ] `./build-armhf/talos-loader --engine bogus game.apk` prints `Unknown --engine id 'bogus'` and exits non-zero
- [ ] If a real SDL APK is available: `./build-armhf/talos-loader sdl_game.apk` prints `[APK] Detected SDL engine — runtime support not implemented yet.` and exits 1
- [ ] If a real Unity/Cocos2d-x/NativeActivity APK is available: `--m2 --frames 5` PASS line matches the old wording (unity/cocos) or the new NativeActivity wording

---

## Acceptance Criteria
- [ ] All tasks completed
- [ ] `talos_engine_desc_t` registry in `include/loader/talos_engine.h` + `src/engines/talos_engine_registry.cpp` with 4 descriptors (unity, native_activity, cocos2dx, sdl) and all lookup APIs
- [ ] Core files contain no engine `if/else` dispatch for registration, hooks, instantiation, defaults, INI/CLI mode mapping, APK routing or PASS messages — only descriptor lookups (grep checks above pass)
- [ ] Engine TUs live under `src/engines/<name>/` and own their descriptor, boot function and thunks
- [ ] SDL is detected via APK inspection and rejected through the descriptor (`boot == NULL`), with no SDL-specific code in core
- [ ] `--engine <id>` works for all four ids; `--native-activity`/`--cocos2dx` still work; INI `runtime_mode` resolved by id with warning on unknown
- [ ] All validation commands pass (14/14 ctest, zero warnings, static greps clean)
- [ ] Tests written and passing (`tests/test_engine_registry.cpp` + extended `test_cli`/`test_runtime_prepare`/`test_apk_config`)
- [ ] README + `docs/build-armhf.md` updated; `docs/roadmap.md` untouched

## Completion Checklist
- [ ] Code follows discovered patterns (descriptor table like `egl_backend_desc_t`, `[TAG]` logging, stderr + non-zero errors, `TEST_CHECK` tests)
- [ ] Error handling matches codebase style
- [ ] Logging follows codebase conventions
- [ ] Tests follow test patterns
- [ ] No hardcoded values (engine data lives in descriptors only; `k_default_unity_libs` documented as core fallback)
- [ ] Documentation updated
- [ ] No unnecessary scope additions
- [ ] Self-contained — no questions needed during implementation

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| Registration-order / proxy-type regression when gating engine class registration (e.g., a framework hook still expects Unity/Cocos classes) | Medium | High | Exhaustive grep already confirmed only `hook_android_framework:1613-1614` referenced an engine class; split preserves order (framework types → engine framework types → engine core types → hooks); Task 2 is behavior-preserving and validated with existing `talos_runtime_tests`/`talos_m2_state_tests` before Task 5 gating; new gating test asserts cross-engine absence |
| Unity boot extraction breaks something subtle (shared_ptr `env`, `g_m2_rendered_frames`, `has_gc` GC verify) | Medium | High | Explicit transform list in Task 4 (`env.get()`→`env`, `m2_set_rendered_frames`, `gc_bridge_is_initialized()`); duplicated boot logic only exists between Task 4 and Task 5, validated by `talos_runtime_tests` after both |
| NativeActivity M2 default activity changes from `UnityPlayerActivity` to `android/app/NativeActivity` | Low | Low | Verified no test asserts the old fallback; semantically correct (matches `m2_instantiate_native_activity` fallback); documented in UX table |
| C++ `const` internal-linkage trap silently producing undefined references for descriptors | Medium | Medium | Define with `extern const ... = {...};` + include `engines/talos_engine_packs.hpp`; link failure is immediate and loud |
| Header/include breakage after moving `cocos_text_m2.(hpp|cpp)` (tests + cocos TU include `"jni/cocos_text_m2.hpp"`) | Low | Low | `src` include root already PUBLIC; Task 3 lists all 3 include updates; grep check in Validation Commands |
| Log message text changes break external expectations (SDL message, native PASS line) | Low | Low | Only SDL rejection text and native PASS line change; no in-repo test asserts old text (verified); README/porting-guide need no semantic edits |
| `-Wall -Wextra` warnings from unused helpers after boot move (`new_jstr`, `clear_pending_jni_exception`) | Medium | Low | Task 4/5 explicitly delete moved helpers from `jni_bridge_m2.cpp` and keep `find_module_by_name_or_symbol` (still used by IL2CPP GC detection); build validated per task |
| Static-archive link order when `talos_app`/tests call `talos_engine_*` (registry lives in `talos_runtime`) | Low | Medium | `talos_app` PUBLIC-links `talos_runtime` (`CMakeLists.txt:172-177`); registry source added to `talos_runtime` only; build verification after Task 4 |

## Notes
- **Staged boundary (deliberate):** engine proxy structs (`JavaUnityPlayer`, `JavaUnityPlayerActivity`, `JavaCocos2dxActivity`, `JavaUnityPlayerActivity` fields) and `hook_unity_player`/`hook_cocos2dx_framework` proxy creation stay in `src/jni/android_framework_m2.cpp` because of the cascading proxy-type dependency closure (`JavaActivity → JavaContext → …`). Packs own descriptor + `void*`-typed thunks + boot; core owns generic Android framework classes. Full struct/hook extraction can be a later migration.
- **`GC bridge stays in core`** per `docs/roadmap.md` §2: IL2CPP detection (`find_module_by_name_or_symbol` + `gc_bridge_init`) remains in `jni_m2_boot_and_run` before engine `boot` dispatch; Unity boot checks `gc_bridge_is_initialized()` instead of the old local `has_gc`.
- **`default_libs` deferred:** roadmap sketch lists `default_libs` in the descriptor; this plan keeps `k_default_unity_libs` in `talos_runtime.c` (applies whenever no APK/INI/CLI/profile libs are given, regardless of mode) to avoid behavior change; revisit when an engine needs its own default lib list.
- **`m2_pass_message` field:** chosen so `talos_runtime.c` emits identical Unity/Cocos2d-x M2 PASS text byte-for-byte while removing mode branches; it is a printf format with exactly one `%d` (rendered frame count) and includes the `[M2] PASS: ` prefix and trailing `\n`.
- **SDL follow-up contract (recorded, not implemented):** `org/libsdl/app/SDLActivity`, `SDLActivity.nativeRunMain(library, function, arguments)`, `Java_org_libsdl_app_SDLActivity_*` JNI exports — the first engine to implement `register_classes`/`hook_classes`/`instantiate`/`boot` on `g_sdl_engine_desc`.
- **`docs/roadmap.md` is intentionally left untouched** — it remains the design record; migration steps 1-3 of its §2 sketch are covered by this plan, step 4 (SDL runtime) is the follow-up.
- **No `cmake/exports.list` change** — `talos_engine_*` is statically linked; the public header change is additive (`talos_engine.h` new, `M2_RUNTIME_SDL` enum value appended; `m2_config_t` untouched).
- **Build environment reminder:** all builds/tests must run in the `talos-armhf-buster` arm/v7 Docker image; host cannot execute the ARM test binaries.
