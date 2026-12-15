# Plan: Drop APK + Cache + Config (`talos.ini`) Runner

## Summary
Transform `talos-loader` from a manual `<lib_dir>` + wrapper-repo CLI into a self-configuring "drop APK + optional OBB + optional `talos.ini`" runner capable of launching ~80% of compatible `armeabi-v7a` Android games with zero C++ boilerplate. The loader extracts and caches native `.so` libraries with stamp-based invalidation, parses binary AXML `AndroidManifest.xml` for package/activity/runtime detection, sorts `.so` dependencies via ELF `DT_NEEDED` topological sorting, applies declarative `talos.ini` JNI hooks/settings/denies at runtime via `jnivm::MethodHandle` without modifying `third_party/libjnivm`, and supports `--generate-config <out.ini>` discovery tracing.

## User Story
As a handheld Linux user or Talos porter,
I want to drop an Android `.apk` (with optional `.obb` and `talos.ini`) and run `talos-loader game.apk` directly,
So that compatible games auto-configure, extract/cache native libraries, sort dependencies, and run with minimal manual tweaking.

## Problem → Solution
Manual workflow requiring APK unpacking, manifest/DEX inspection, writing a C++ wrapper repo (`CMakeLists.txt` + `main.cpp` + `*_hooks.cpp`), compiling, and passing explicit `--apk`/`--obb`/`--package`/`--activity` flags → Single-command `talos-loader game.apk` (or `talos-loader game.ini`, plus `--generate-config talos.ini` for probe discovery) with shared ZIP handling, binary AXML manifest parsing, stamped `.so` lib caching, `DT_NEEDED` topological sorting, and INI-driven runtime JNI hooking.

## Metadata
- **Complexity**: Large
- **Source PRD**: N/A
- **PRD Phase**: N/A
- **Estimated Files**: 16 (9 created, 7 updated)

---

## UX Design

### Before
```
┌───────────────────────────────────────────────────────────────────────────┐
│  1. User unzips game.apk manually to extract lib/armeabi-v7a/*.so         │
│  2. Runs ./tools/inspect_apk.sh, reads AndroidManifest.xml & DEX manually │
│  3. Authors custom CMakeLists.txt + main.cpp + *_hooks.cpp wrapper repo   │
│  4. Compiles custom wrapper binary against talos::core                    │
│  5. Invokes: wrapper <lib_dir> --m5 --apk game.apk --obb main.*.obb       │
│              --package com.foo.bar --activity com.foo.bar.MainActivity    │
└───────────────────────────────────────────────────────────────────────────┘
```

### After
```
┌───────────────────────────────────────────────────────────────────────────┐
│  Drop: game.apk (+ optional main.*.obb, optional sidecar talos.ini)       │
│                                                                           │
│  Fast path:                                                               │
│    talos-loader game.apk                                                  │
│      ├─ Parses AXML AndroidManifest.xml (package, version, activity, lib) │
│      ├─ Extracts lib/armeabi-v7a/*.so -> <data_dir>/lib_cache/<pkg>/      │
│      │   (skips extraction on repeat runs if .talos_cache.stamp matches)  │
│      ├─ Auto-discovers main.<vc>.<pkg>.obb / main.*.obb / *.obb           │
│      ├─ Sorts .so load order via ELF DT_NEEDED Kahn topological sort      │
│      ├─ Loads sidecar talos.ini (if present) for hooks/settings/denies    │
│      └─ Boots directly in --m5 mode (overrideable via --m1-only/--m2/etc) │
│                                                                           │
│  Discovery / Override paths:                                              │
│    talos-loader game.apk --generate-config talos.ini  (traces JNI probes) │
│    talos-loader talos.ini                              (config-driven run)│
│    talos-loader [flags] <lib_dir>                      (100% preserved)   │
└───────────────────────────────────────────────────────────────────────────┘
```

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| Positional CLI input | Only `<dir-containing-armeabi-v7a-so-files>` accepted (`talos_app.c:475-487`) | Accepts `<lib_dir>`, `<file.apk>`, or `<file.ini>` | Detected by extension / `stat()` directory vs file check |
| Default mode on `.apk`/`.ini` | M1 ELF/JNI check only unless `--m2`..`--m5` passed | Defaults to `--m5` when launching `.apk` or `.ini` unless `--m1-only`/`--m2`/`--m3`/`--m4` explicitly set | Existing `<lib_dir>` invocations keep M1 default for backward compatibility |
| Config file loading | None (`talos_game_profile_t` C struct only) | `--config <path>` or auto-detected `<apk_dir>/talos.ini` / `<apk_stem>.ini` | CLI flags always override INI values; `talos_game_profile_t` remains intact |
| Library selection & ordering | Hardcoded `libmain.so, libunity.so, libil2cpp.so` (`talos_app.c:245-249`) unless `--lib` given | Extracted `.so` files sorted by ELF `DT_NEEDED` Kahn topological sort | Unity canonical order (`libmain.so`, `libunity.so`, `libil2cpp.so`) preserved as tie-breaker |
| Missing/unknown JNI hooks | Requires editing C++ `on_register_jni` + recompiling | `[jni.hooks]` in `talos.ini` + `--generate-config <out.ini>` trace generator | Zero edits to `third_party/libjnivm`; uses `jnivm::MethodHandle` |
| `SDLActivity` APKs | Fails silently or attempts Unity/NativeActivity boot | Detected via AXML activity/libs and prints clear diagnostic + hint | Full `SDLActivity` Java shim is out of scope |

---

## Mandatory Reading

Files that MUST be read before implementing:

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `CMakeLists.txt` | 1-259 | C11/C++17 standards, `TALOS_ARM_TARGET_FLAGS`, `talos_loader` / `talos_runtime` / `talos_app` / `talos-loader` targets, test link flags (`--dynamic-list`, `-static-libstdc++`) |
| P0 (critical) | `src/loader/talos_app.c` | 141-696 | Existing CLI flag parsing, `talos_game_profile_t` wiring, M1–M5 setup, `so_load` loop, watchdog, exit codes |
| P0 (critical) | `src/stubs/ndk_stubs_m1.c` | 565-745 | Existing standalone ZIP EOCD/CD/LFH + `zlib` raw deflate reader to refactor into `talos_zip` |
| P0 (critical) | `include/loader/so_util.h` & `src/loader/so_util.c` | `so_util.h:1-70`, `so_util.c:306-352` | `SO_MAX_DT_NEEDED`, `so_module` struct, `PT_DYNAMIC` parsing loop where `DT_NEEDED` must be captured |
| P0 (critical) | `src/jni/jni_bridge_m2.cpp` | 1-200 | `g_m2_vm->AddHook(install_m2_jni_hooks)`, `m2_FindClass_hook`, `ReturnNull=false`, `m2_config_t` initialization |
| P0 (critical) | `third_party/libjnivm/include/jnivm/methodhandlebase.h` & `method.h` | `methodhandlebase.h:1-45`, `method.h:14-36` | Public `Method::name`, `signature`, `_static`, `nativehandle`, and `MethodHandleBase<T>` virtual methods |
| P1 (important) | `include/loader/m2_runtime.h` & `include/loader/talos_app.h` | all | Public C contracts (`m2_config_t`, `talos_game_profile_t`) that must remain backward-compatible |
| P1 (important) | `third_party/libjnivm/src/jnivm/internal/method.cpp` & `field.cpp` | `method.cpp:175-245,317-345`, `field.cpp:105-164` | Exact dispatch path for `Method::nativehandle` and `Field::getnativehandle`/`setnativehandle` |
| P1 (important) | `src/jni/jni_softfp_hooks.cpp` | 1-110 | Confirms float/double JNI calls route via `Call*MethodV`, compatible with `MethodHandleBase<jfloat>`/`<jdouble>` on `armhf` |
| P2 (reference) | `tests/test_m2_boot.cpp` & `tests/test_ndk_runtime.cpp` | `test_m2_boot.cpp:21-45`, `test_ndk_runtime.cpp:20-130` | `TEST_CHECK` macro, `mkdtemp`/`nftw` helpers, `write_test_zip` synthetic ZIP generator |

## External Documentation

| Topic | Source | Key Takeaway |
|---|---|---|
| Android Binary XML (`AXML`) format | Android `frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h` | `ResChunk_header` (`uint16 type, uint16 headerSize, uint32 size`): `RES_XML_TYPE=0x0003`, `RES_STRING_POOL_TYPE=0x0001` (UTF-8 flag `1<<8` uses 1–2 byte varint char/byte lengths; UTF-16LE uses 1–2 `uint16_t` length units), `RES_XML_RESOURCE_MAP_TYPE=0x0180`, `RES_XML_START_ELEMENT_TYPE=0x0102`, `RES_XML_END_ELEMENT_TYPE=0x0103`. Attribute value types (`Res_value.dataType`): `0x03` (`TYPE_STRING`), `0x10` (`TYPE_INT_DEC`), `0x11` (`TYPE_INT_HEX`), `0x12` (`TYPE_INT_BOOLEAN`). |
| APK ZIP64 / EOCD scanning | PKWARE APPNOTE.TXT | EOCD signature `0x06054b50` is located within the last `65535 + 22` bytes; Central Directory entries (`0x02014b50`) hold reliable `comp_size`, `uncomp_size`, `method` (`0`=STORE, `8`=DEFLATE), and `lfh_off` (`0x04034b50`). |
| `zlib` raw deflate (`-MAX_WBITS`) | zlib `zlib.h` | `inflateInit2(&zs, -MAX_WBITS)` parses raw DEFLATE streams inside ZIP entries without zlib/gzip headers. |

---

## Patterns to Mirror

Code patterns discovered in the codebase. Follow these exactly.

### NAMING_CONVENTION
```c
// SOURCE: include/loader/talos_app.h:17-54
typedef struct {
    const char                *app_name;                  /* Window title / banner (default "Talos") */
    const char                *package_name;              /* Android package name (default "com.example.app") */
    ...
    int  (*on_modules_loaded)(so_module *mods, size_t mod_count, void *user_data);
    ...
} talos_game_profile_t;

int talos_run_cli(int argc, char **argv, const talos_game_profile_t *profile);
```
```c
// SOURCE: include/loader/so_util.h:16-18,66-68
#define SO_MAX_RW_REGIONS 8
#define SO_MAX_DT_NEEDED  32
...
int so_load(so_module *mod, const char *path, uintptr_t prefer_base);
void so_unload(so_module *mod);
int so_is_loaded_module(const void *handle);
```
- C headers use `#ifndef LOADER_<NAME>_H` guards, `extern "C"` blocks, `snake_case` functions prefixed by module (`talos_zip_`, `apk_`, `talos_config_`, `so_`), and `_t` suffix on C structs/enums.
- C++ headers use `.hpp`, `#ifndef TALOS_<NAME>_HPP` guards, and `jnivm::` types.

### ERROR_HANDLING
```c
// SOURCE: src/loader/talos_app.c:521-532,620-628
    if (use_m3) {
        if (m3_graphics_init(&m3_cfg) != 0) {
            fprintf(stderr, "[M3] FAIL initializing graphics backend\n");
            return 1;
        }
        ...
    }
    ...
        if (so_load(&mods[i], mod_paths[i], 0) != 0 ||
            so_relocate(&mods[i]) != 0 ||
            so_resolve(&mods[i], table, total_n, 1 /* strict */) != 0 ||
            so_finalize_protections(&mods[i]) != 0) {
            fprintf(stderr, "[%s] FAIL loading/resolving %s\n", tag, mod_paths[i]);
            if (wd_env) alarm(0);
            cleanup_all(mods, (int)(i + 1), use_m2, use_m3, use_m4, use_m5);
            return 2;
        }
```
- C API functions return `0` on success, `-1` on failure (or `NULL` for pointer-returning helpers).
- CLI exit codes in `talos_run_cli`: `1` (usage/init/config/APK failure), `2` (ELF load/relocate/resolve failure), `3`/`5` (M1 entrypoint/JNI_OnLoad check failure), `6` (`jni_m2_boot_and_run` failure).

### LOGGING_PATTERN
```c
// SOURCE: src/jni/jni_bridge_m2.cpp:27,178
std::printf("[JNIVM-PROBE-DENY] FindClass(\"%s\") -> NULL\n", name);
std::fprintf(stderr, "[M2] FAIL: unable to register headless EGL/GLESv2 table\n");
```
```c
// SOURCE: src/loader/talos_app.c:619,630
printf("[%s] Loading %s...\n", tag, mod_paths[i]);
printf("[%s] OK: base=0x%lx size=%zu rel_dyn=%zu rel_plt=%zu init_arr=%zu exidx=%d\n", ...);
```
- Prefix all logs with bracketed uppercase subsystem tags: `[ZIP]`, `[APK]`, `[CACHE]`, `[SO]`, `[CFG]`, `[JNI-HOOK]`, `[JNI-GEN]`, `[M1]`–`[M5]`. Errors go to `stderr`; informational status goes to `stdout`.

### ZIP_PARSING_PATTERN
```c
// SOURCE: src/stubs/ndk_stubs_m1.c:637-740
    long eocd_rel = -1;
    for (long i = (long)tail_sz - 22; i >= 0; i--) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b &&
            tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd_rel = i;
            break;
        }
    }
    ...
    uint32_t cd_size = read_le32(&tail[eocd_rel + 12]);
    uint32_t cd_off  = read_le32(&tail[eocd_rel + 16]);
    ...
    while (pos + 46 <= cd_size) {
        if (read_le32(&cd[pos]) != 0x02014b50u) break;
        uint16_t method      = read_le16(&cd[pos + 10]);
        uint32_t comp_size   = read_le32(&cd[pos + 20]);
        uint32_t uncomp_size = read_le32(&cd[pos + 24]);
        uint16_t name_len    = read_le16(&cd[pos + 28]);
        uint16_t extra_len   = read_le16(&cd[pos + 30]);
        uint16_t comment_len = read_le16(&cd[pos + 32]);
        uint32_t lfh_off     = read_le32(&cd[pos + 42]);
        ...
```
- Notice `tail_sz = fsize < (65536u + 22u) ? fsize : (65536u + 22u);` and `inflateInit2(&zs, -MAX_WBITS)` for method `8` (DEFLATE), direct read for method `0` (STORE).

### ELF_DYNAMIC_PATTERN
```c
// SOURCE: src/loader/so_util.c:317-338
    for (size_t i = 0; i < dyn_max && dyn[i].d_tag != DT_NULL; i++) {
        uintptr_t dptr = dyn[i].d_un.d_ptr;
        int valid_va = (dptr >= min_va && dptr < max_va);
        switch (dyn[i].d_tag) {
            case DT_STRTAB:       if (valid_va) mod->dynstr = (const char *)(mod->load_base + dptr); break;
            case DT_STRSZ:        mod->dynstr_size = dyn[i].d_un.d_val; break;
            ...
        }
    }
```
- `DT_NEEDED` entries carry a string-table offset in `dyn[i].d_un.d_val`, and `DT_STRTAB` / `DT_STRSZ` may appear *after* `DT_NEEDED` in `.dynamic`. Capture `uint32_t needed_offsets[SO_MAX_DT_NEEDED]` inside the loop and resolve `mod->dynstr + off` (bounds-checked against `mod->dynstr_size`) immediately after the loop!

### JNIVM_HOOK_PATTERN
```cpp
// SOURCE: src/jni/jni_bridge_m2.cpp:24-42,183-191
static jclass m2_FindClass_hook(JNIEnv *env, const char *name) {
    if (m2_is_denied_class_probe(name)) {
        m2_runtime_state().denied_probe_count.fetch_add(1);
        std::printf("[JNIVM-PROBE-DENY] FindClass(\"%s\") -> NULL\n", name);
        return nullptr;
    }
    return g_orig_findclass_fn ? g_orig_findclass_fn(env, name) : nullptr;
}
...
static void install_m2_jni_hooks(JNINativeInterface &iface) {
    jni_install_softfp_hooks(iface);
    std::call_once(g_findclass_once, [&iface]() {
        g_orig_findclass_base = iface;
        g_orig_findclass_fn = g_orig_findclass_base.FindClass;
    });
    iface.FindClass = m2_FindClass_hook;
}
...
    g_m2_vm.reset(new jnivm::VM(true /* skipInit */, false /* ReturnNull */));
    g_m2_vm->AddHook(install_m2_jni_hooks);
    g_m2_vm->initialize();
    auto env = g_m2_vm->GetEnv();
    m2_register_all_classes(env.get());
    if (cfg->on_register_jni) {
        cfg->on_register_jni(env.get(), cfg->hook_user_data);
    }
```
```cpp
// SOURCE: third_party/libjnivm/include/jnivm/method.h:19-24
    public:
        std::string name;
        std::string signature;
        bool _static = false;
        void* native = nullptr;
        std::shared_ptr<MethodHandle> nativehandle;
```

### TEST_STRUCTURE
```cpp
// SOURCE: tests/test_m2_boot.cpp:21-44
#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)
...
static std::string make_temp_dir(const char *prefix) {
    char tpl[256];
    std::snprintf(tpl, sizeof(tpl), "/tmp/%s_XXXXXX", prefix);
    char *dir = ::mkdtemp(tpl);
    TEST_CHECK(dir != nullptr);
    return std::string(dir);
}
```
```cmake
# SOURCE: CMakeLists.txt:199-209
    add_executable(talos_runtime_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m2_boot.cpp)
    target_compile_options(talos_runtime_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_runtime_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_runtime_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_runtime_tests COMMAND talos_runtime_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
```

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `include/loader/talos_zip.h` | CREATE | Public C API for opening, listing, and extracting ZIP/APK entries |
| `src/loader/talos_zip.c` | CREATE | Shared EOCD/CD/LFH + `zlib` raw deflate ZIP reader refactored from `ndk_stubs_m1.c` |
| `src/stubs/ndk_stubs_m1.c` | UPDATE | Replace `load_asset_from_apk` ZIP parsing with `talos_zip_*` calls (zero duplicate ZIP code) |
| `include/loader/apk_inspect.h` | CREATE | Binary AXML manifest metadata struct, `.so` cache extraction API, and OBB auto-discovery API |
| `src/loader/apk_inspect.c` | CREATE | Binary AXML parser, `<data_dir>/lib_cache/<pkg_or_hash>/` stamped `.so` extractor, OBB finder |
| `include/loader/so_util.h` | UPDATE | Add `dt_needed` fields to `so_module`, `so_read_dt_needed()`, and `talos_sort_libs_by_deps()` |
| `src/loader/so_util.c` | UPDATE | Capture `DT_NEEDED` in `so_load()`, implement standalone `so_read_dt_needed()` & Kahn dependency sort |
| `include/loader/talos_config.h` | CREATE | `talos_config_t` model + INI parser/lookup/section-iteration API (extensible for Plan 2 `[input.*]`) |
| `src/loader/talos_config.c` | CREATE | Zero-dependency INI/TOML-lite parser for `[app]`, `[libraries]`, `[jni.*]`, `[paths]`, generic sections |
| `include/loader/talos_jni_runtime.hpp` | CREATE | Runtime `[jni.hooks]` installer and `--generate-config` JNI probe trace collector API |
| `src/jni/talos_jni_runtime.cpp` | CREATE | `TalosDynamicMethodHandle : public jnivm::MethodHandle` + field handlers + trace hook & INI emitter |
| `include/loader/m2_runtime.h` | UPDATE | Add `generate_config_path` and `on_jni_env_hook` / config hook fields to `m2_config_t` |
| `src/jni/jni_bridge_m2.cpp` | UPDATE | Wire `talos_jni_trace_*` into `install_m2_jni_hooks` when `--generate-config` active; invoke dynamic hook registration & dump on shutdown |
| `src/loader/talos_app.c` | UPDATE | Accept `<game.apk>` / `<game.ini>` / `--config` / `--generate-config`, run AXML + cache + OBB + `DT_NEEDED` sort + INI merge |
| `CMakeLists.txt` | UPDATE | Add `talos_zip.c`, `apk_inspect.c`, `talos_config.c`, `talos_jni_runtime.cpp`, and `tests/test_apk_config.cpp` |
| `tests/test_apk_config.cpp` | CREATE | Asset-free unit/integration tests for ZIP, AXML (UTF-8/16), `.so` cache stamp, `DT_NEEDED` sort, INI parser, dynamic `MethodHandle`, and `--generate-config` |

*(Note: 16 files total: 9 created, 7 updated — including `m2_runtime.h` and `talos_jni_runtime.hpp` separated cleanly for C vs C++ boundaries.)*

## NOT Building
- Do NOT implement a DEX bytecode parser/interpreter or Dalvik/ART runtime.
- Do NOT implement encrypted OBB decryption in Java.
- Do NOT add 64-bit (`arm64-v8a` / ELF64) loader support; only `armeabi-v7a` (with `armeabi` fallback).
- Do NOT implement a full `SDLActivity` Java/SDL bridge (detect `SDLActivity` and emit a clear diagnostic + fallback hint instead).
- Do NOT modify any file inside `third_party/libjnivm/`.

---

## Step-by-Step Tasks

### Task 1: Extract Shared ZIP Reader (`talos_zip`) & Deduplicate `ndk_stubs_m1.c`
- **ACTION**: Create `include/loader/talos_zip.h` and `src/loader/talos_zip.c`; refactor `load_asset_from_apk` in `src/stubs/ndk_stubs_m1.c` to call `talos_zip_*`.
- **IMPLEMENT**:
  - Structs in `include/loader/talos_zip.h`:
    ```c
    typedef struct talos_zip_entry {
        char     name[512];
        uint16_t method;      /* 0 = STORE, 8 = DEFLATE */
        uint32_t comp_size;
        uint32_t uncomp_size;
        uint32_t crc32;
        uint32_t lfh_off;
    } talos_zip_entry_t;

    typedef struct talos_zip talos_zip_t;

    talos_zip_t *talos_zip_open(const char *path);
    void talos_zip_close(talos_zip_t *zip);
    size_t talos_zip_entry_count(const talos_zip_t *zip);
    const talos_zip_entry_t *talos_zip_entry_at(const talos_zip_t *zip, size_t index);
    const talos_zip_entry_t *talos_zip_find(const talos_zip_t *zip, const char *name);
    int talos_zip_read_entry(talos_zip_t *zip, const talos_zip_entry_t *entry,
                             uint8_t **out_buf, size_t *out_len);
    int talos_zip_extract_to_file(talos_zip_t *zip, const talos_zip_entry_t *entry,
                                  const char *dest_path, int mode);
    ```
  - Move `read_le16`, `read_le32`, EOCD scan (`0x06054b50`), Central Directory parse (`0x02014b50`), Local File Header (`0x04034b50`), and raw DEFLATE (`inflateInit2(&zs, -MAX_WBITS)`) from `src/stubs/ndk_stubs_m1.c:565-745` into `src/loader/talos_zip.c`.
  - Handle multi-entry streaming to file (`talos_zip_extract_to_file`) using a 64 KiB chunk buffer when inflating large `.so` files (avoids huge temporary RAM spikes for big `libil2cpp.so` / `libunity.so` binaries) and `chmod(dest_path, mode)`.
  - Update `load_asset_from_apk` in `src/stubs/ndk_stubs_m1.c` to open `talos_zip_open(apk_path)`, find `"assets/<rel_name>"`, call `talos_zip_read_entry`, and wrap into `talos_asset_t`.
- **MIRROR**: `ZIP_PARSING_PATTERN` (`src/stubs/ndk_stubs_m1.c:610-745`), `ERROR_HANDLING` (`0` / `-1` or `NULL`).
- **IMPORTS**: `<stdint.h>`, `<stddef.h>`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<sys/stat.h>`, `<zlib.h>`.
- **GOTCHA**:
  - Some APKs have zip-aligned `extra_len` in the Local File Header that differs from Central Directory `extra_len`. Always read `lfh[26..29]` (`l_name`, `l_extra`) from the LFH at `lfh_off` before seeking to compressed payload, just like `ndk_stubs_m1.c:691-693`.
  - ZIP64 or directory entries (`uncomp_size == 0` with trailing `/`): reject `method != 0 && method != 8` cleanly with `-1` and `[ZIP]` warning; handle `uncomp_size == 0` without `malloc(0)` pitfalls (`malloc(1)` or empty file).
  - Do not reject entries with ZIP data descriptor bit (`flags & 0x08`) if CD already holds valid `comp_size` and `uncomp_size`.
- **VALIDATE**: Existing `talos_ndk_tests` (`test_ndk_runtime.cpp` tests `AAssetManager` via `write_test_zip`) compiles and passes after refactor.

---

### Task 2: Binary AXML `AndroidManifest.xml` Parser, `.so` Cache Extractor & OBB Discovery (`apk_inspect`)
- **ACTION**: Create `include/loader/apk_inspect.h` and `src/loader/apk_inspect.c`.
- **IMPLEMENT**:
  - Types & functions in `include/loader/apk_inspect.h`:
    ```c
    typedef enum {
        APK_ENGINE_UNKNOWN = 0,
        APK_ENGINE_UNITY   = 1,
        APK_ENGINE_NATIVE_ACTIVITY = 2,
        APK_ENGINE_SDL     = 3
    } apk_engine_kind_t;

    typedef struct {
        char              package_name[256];
        int               version_code;
        char              version_name[64];
        char              activity_class[256]; /* dotted or slash normalized as parsed; caller normalizes */
        char              native_lib_name[128]; /* android.app.lib_name if present */
        int               has_code;             /* default 1 unless android:hasCode="false" */
        apk_engine_kind_t engine_kind;
        int               has_embedded_obb;     /* 1 if assets/o or assets/*.obb present */
        char              selected_abi[32];     /* "armeabi-v7a" or "armeabi" */
    } apk_manifest_info_t;

    int apk_inspect_archive(const char *apk_path, apk_manifest_info_t *out_info);
    int apk_extract_libs_cached(const char *apk_path, const char *data_dir,
                                const apk_manifest_info_t *info,
                                char *out_lib_dir, size_t out_lib_dir_sz,
                                char out_libs[][128], size_t max_libs, size_t *out_lib_count);
    int apk_find_obb(const char *apk_path, const apk_manifest_info_t *info,
                     char *out_obb_path, size_t out_obb_sz);
    ```
  - **AXML parser (`parse_axml_manifest`)**:
    - Validate header `type == 0x0003` (`RES_XML_TYPE`), `headerSize == 8`, total `size <= buf_len`.
    - Walk chunks (`chunk_type`, `header_size`, `chunk_size`, guarding `chunk_size >= 8` and bounds):
      - `0x0001` (`RES_STRING_POOL_TYPE`): store string table offsets; check `flags & (1u << 8)` for UTF-8 vs UTF-16LE. For UTF-8: decode 1-or-2 byte char length and 1-or-2 byte UTF-8 byte length, copy directly. For UTF-16LE: decode 1-or-2 `uint16_t` length, convert BMP code units to UTF-8 (ASCII fast-path + 2/3-byte UTF-8 encoder).
      - `0x0180` (`RES_XML_RESOURCE_MAP_TYPE`): store `uint32_t res_ids[]` so attribute names whose string-pool entry is empty can still be identified by Android `R.attr` ID (`0x01010003` = `name`, `0x0101000f` = `hasCode`, `0x0101021b` = `versionCode`, `0x0101021c` = `versionName`).
      - `0x0102` (`START_ELEMENT`) / `0x0103` (`END_ELEMENT`): track element stack (`<manifest>`, `<application>`, `<activity>`, `<activity-alias>`, `<intent-filter>`, `<action>`, `<category>`, `<meta-data>`):
        - On `<manifest>`: read `package` (attribute name `"package"`, `TYPE_STRING`), `versionCode` (`TYPE_INT_DEC`/`HEX`), `versionName` (`TYPE_STRING`).
        - On `<application>`: read `hasCode` (`TYPE_INT_BOOLEAN`, `data != 0`), and `<meta-data android:name="android.app.lib_name" android:value="..."/>`.
        - On `<activity>` / `<activity-alias>`: capture `android:name` (resolve leading `.` relative to `package_name`, e.g. `.MainActivity` -> `<package>.MainActivity`; for `<activity-alias>`, prefer `android:targetActivity` if present) and `<meta-data android:name="android.app.lib_name" .../>` inside that activity. Record it as `activity_class` when nested `<intent-filter>` contains both `<action android:name="android.intent.action.MAIN"/>` and `<category android:name="android.intent.category.LAUNCHER"/>` (keep first `<activity>` as fallback if no `MAIN`+`LAUNCHER` filter exists).
    - **Engine detection** (using `talos_zip` entry scan + parsed activity):
      - Check `lib/armeabi-v7a/` entries first; if none exist, fall back to `lib/armeabi/`. Log `[APK] Warning: no armeabi-v7a .so; falling back to armeabi` or fail cleanly if neither exists.
      - Unity: `lib/*/libunity.so` OR `assets/bin/Data/` prefix present -> `APK_ENGINE_UNITY`.
      - SDL: `activity_class` contains `SDLActivity` OR `lib/*/libSDL2.so` present -> `APK_ENGINE_SDL`.
      - NativeActivity: `activity_class` contains `NativeActivity` OR (`has_code == 0` / `native_lib_name[0] != '\0'`) -> `APK_ENGINE_NATIVE_ACTIVITY`.
      - Otherwise if `lib/*/libmain.so` exists without Unity -> `APK_ENGINE_NATIVE_ACTIVITY` (or `UNKNOWN` with helpful log).
      - Embedded OBB check: entry equals `assets/o` or matches `assets/*.obb`.
  - **`.so` Cache Extractor (`apk_extract_libs_cached`)**:
    - Compute cache directory `<data_dir>/lib_cache/<sanitized_pkg_or_fnv1a64_hex>/` using `abi_ensure_dir_recursive` (or internal `mkdir -p` helper so `apk_inspect.c` has no cyclic dependency if needed—note `talos_loader` already includes `abi_bionic.h`).
    - Read `stat(apk_path)` (`st_size`, `st_mtime`) and compare against `<cache_dir>/.talos_cache.stamp` (format: `size=<llu> mtime=<lld> abi=<str>\n`).
    - On cache hit: enumerate `*.so` files inside `<cache_dir>` via `opendir`/`readdir` and return `out_libs` + `out_lib_count` without touching the ZIP!
    - On cache miss: extract all `lib/<selected_abi>/*.so` entries (basename only, reject path traversal containing `/` or `..` in basename) with mode `0755`, then atomically write `.talos_cache.stamp` last.
  - **OBB Auto-Discovery (`apk_find_obb`)**:
    - Search order around `dirname(apk_path)` and `<dirname>/obb/<pkg>/`:
      1. `main.<version_code>.<package_name>.obb`
      2. First `main.*.obb` matching `*<package_name>.obb`
      3. First `main.*.obb`
      4. First `*.obb` in APK directory
    - Also log `[APK] Embedded assets/o detected; NDK AAssetManager will serve it from APK` if `info->has_embedded_obb`.
- **MIRROR**: `LOGGING_PATTERN` (`[APK]` / `[CACHE]`), `ERROR_HANDLING` (`0` / `-1`).
- **IMPORTS**: `"loader/talos_zip.h"`, `"loader/abi_bionic.h"`, `<dirent.h>`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<sys/stat.h>`.
- **GOTCHA**:
  - Android Studio / `aapt2` sometimes stores `versionName` as an integer or resource reference (`TYPE_REFERENCE = 0x01`) instead of `TYPE_STRING`. Guard `dataType == 0x03` before indexing the string pool, and bounds-check all string pool indices (`idx < string_count`).
  - Handle both `.Activity` shorthand and already-qualified `com.foo.Activity` in `android:name`; if `android:name` starts with `.`, prepend `package_name`; if it has no `.`, prepend `package_name + "."`.
  - Write `.talos_cache.stamp` *after* all `.so` files succeed so an interrupted extraction never leaves a poisoned cache stamp.
- **VALIDATE**: Unit tests in `test_apk_config.cpp` pass for both UTF-8 and UTF-16LE synthetic AXML manifests, cache hit/invalidation on APK size/mtime change, and OBB discovery priority.

---

### Task 3: ELF `DT_NEEDED` Parsing & Topological Dependency Sort (`so_util`)
- **ACTION**: Update `include/loader/so_util.h` and `src/loader/so_util.c`.
- **IMPLEMENT**:
  - In `include/loader/so_util.h`:
    - Add to `struct so_module`:
      ```c
      char   dt_needed[SO_MAX_DT_NEEDED][128];
      size_t dt_needed_count;
      ```
    - Declare:
      ```c
      int so_read_dt_needed(const char *path, char out_needed[][128],
                            size_t max_needed, size_t *out_count);
      int talos_sort_libs_by_deps(const char *lib_dir, char libs[][128], size_t count);
      ```
  - In `src/loader/so_util.c`:
    - In `so_load()` (`src/loader/so_util.c:317-337`): collect `uint32_t needed_offs[SO_MAX_DT_NEEDED]` and `size_t needed_cnt = 0` when `dyn[i].d_tag == DT_NEEDED`. After the `PT_DYNAMIC` loop (once `mod->dynstr` and `mod->dynstr_size` are finalized), resolve each offset `off < mod->dynstr_size` with `strnlen` bounded by `mod->dynstr_size - off`, storing into `mod->dt_needed[mod->dt_needed_count++]`.
    - Implement `so_read_dt_needed(path, ...)`: lightweight file-only ELF32 header + program header + `PT_DYNAMIC` + section/string-table reader (no `mmap` / no `mprotect` / no `register_module`!) that reads `DT_STRTAB` (translated via `PT_LOAD` `vaddr -> p_offset`!), `DT_STRSZ`, and `DT_NEEDED` entries directly using `pread_exact`.
    - Implement `talos_sort_libs_by_deps(lib_dir, libs, count)`:
      - Filter out standard Bionic/NDK/Android system libs (`libc.so`, `libm.so`, `libdl.so`, `libpthread.so`, `liblog.so`, `libz.so`, `libandroid.so`, `libEGL.so`, `libGLESv1_CM.so`, `libGLESv2.so`, `libGLESv3.so`, `libOpenSLES.so`, `libstdc++.so`, `libjnigraphics.so`, `libmediandk.so`, `libvulkan.so`) — only edges pointing to libs present in `libs[0..count-1]` create graph dependencies (`dep -> lib`).
      - Pre-sort input `libs` using canonical priority tie-breaker: `libmain.so` (if Unity/present), `libunity.so`, `libil2cpp.so`, then lexicographical order (or `libc++_shared.so` / `libgnustl_shared.so` naturally pulled ahead by `DT_NEEDED` edges!).
      - Run Kahn's algorithm picking the lowest-priority-index node with `indegree == 0` at each step so dependencies always precede dependents while preserving canonical order among unrelated libs.
      - If a dependency cycle leaves remaining nodes (`sorted < count`), log `[SO] Warning: DT_NEEDED cycle detected; appending remaining %zu lib(s) in canonical order` and append remaining nodes deterministically instead of failing.
- **MIRROR**: `src/loader/so_util.c:45-60` (`pread_exact`), `src/loader/so_util.c:317-338` (`PT_DYNAMIC` loop).
- **IMPORTS**: Existing `<elf.h>`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<unistd.h>`.
- **GOTCHA**:
  - In `so_read_dt_needed()`, `DT_STRTAB` is a virtual address, NOT a file offset! Convert `d_ptr` to file offset using the matching `PT_LOAD` segment (`vaddr >= p_vaddr && vaddr < p_vaddr + p_filesz` -> `p_offset + (vaddr - p_vaddr)`).
  - Do NOT load `libil2cpp.so` before `libunity.so` if neither lists the other in `DT_NEEDED`: Unity canonical tie-breaker (`libmain.so` < `libunity.so` < `libil2cpp.so` < others) guarantees `libunity.so` precedes `libil2cpp.so` when edges are absent.
  - Note `talos_sort_libs_by_deps` must never drop any library from `libs[]`.
- **VALIDATE**: `test_apk_config.cpp` constructs synthetic ELF32 files with `PT_LOAD` + `PT_DYNAMIC` (`DT_NEEDED` pointing to `libc++_shared.so`, `libc.so`, `libfoo.so`) and verifies topological order and cycle fallback.

---

### Task 4: Zero-Dependency `talos.ini` Config Parser (`talos_config`)
- **ACTION**: Create `include/loader/talos_config.h` and `src/loader/talos_config.c`.
- **IMPLEMENT**:
  - Data model in `include/loader/talos_config.h` (all owned strings bounded or heap-allocated and freed by `talos_config_free()`):
    - `[app]`: `name`, `package`, `activity`, `version_code`, `version_name`, `runtime_mode` (`""` | `"unity"` | `"native_activity"`), `width`, `height`, `dpi`, `gles` (`2` or `3`), `frames`, `vsync` (`-1`/`0`/`1`), `fullscreen` (`-1`/`0`/`1`), `device_model`, `device_manufacturer`, `device_hardware`, `device_abi`, `sdk_int`.
    - `[libraries]`: `order[]` (`TALOS_MAX_MODULES`), `order_count`, `il2cpp_lib`, `preload_env[]` (`KEY=VAL` optional).
    - `[paths]`: `data_dir`, `obb`, `assets_dir`, `apk`.
    - `[jni.deny]`: `prefixes[]` (supports either `prefix = true` or bare line `com/google/android/gms/`).
    - `[jni.settings]`: `m2_unity_setting_t` entries (`bool` for `true`/`false`, `int` for integer literal, `string` for quoted or non-numeric string).
    - `[jni.hooks]`: entries parsed from `"<class>#<method_or_field><signature> = <return_spec>"` (or `"static <class>#..."` / `"field <class>#<field>:<type> = <val>"` / `"static_field <class>#<field>:<type> = <val>"`):
      ```c
      typedef enum {
          TALOS_HOOK_METHOD        = 0,
          TALOS_HOOK_STATIC_METHOD = 1,
          TALOS_HOOK_FIELD         = 2,
          TALOS_HOOK_STATIC_FIELD  = 3
      } talos_jni_hook_kind_t;

      typedef struct {
          talos_jni_hook_kind_t kind;
          char *class_name;   /* slash-normalized e.g. "com/example/Foo" */
          char *member_name;
          char *signature;    /* JNI sig e.g. "(II)I" or field type "Ljava/lang/String;" */
          char *return_spec;  /* "void", "null", "true", "false", "123", "1.5f", "\"str\"", "log" */
      } talos_jni_hook_entry_t;
      ```
    - Generic section storage so future plans (e.g., Plan 2 `[input.*]`) can read arbitrary sections/keys without changing `talos_config.c`:
      ```c
      typedef struct { char *section; char *key; char *value; } talos_config_kv_t;
      const char *talos_config_get_value(const talos_config_t *cfg, const char *section, const char *key);
      size_t talos_config_get_section(const talos_config_t *cfg, const char *section,
                                      const talos_config_kv_t **out_items, size_t max_items);
      ```
  - Parser rules in `src/loader/talos_config.c`:
    - Strip UTF-8 BOM if present, `#` or `;` comments (respecting double-quoted strings `"..."` so `#` inside quotes or `[jni.hooks]` LHS `com/foo/Bar#baz()V` is NOT treated as a comment!).
    - Wait — critical detail! In `[jni.hooks]`, keys look like `com/example/Ads#showBanner()V = void` or `"com/example/Ads#showBanner()V" = void`. Only treat `#` or `;` as a comment if it starts a line (after whitespace) OR appears *outside* quotes after whitespace (`" # "` / `" ; "`) AND on the RHS or outside a key containing `#`! Specifically: in `[section]` and `key = value`, split on the *first* unquoted `=`, strip unquoted trailing ` # ...` / ` ; ...` (preceded by whitespace) on `value`, and only treat `#` as a whole-line comment if the first non-whitespace character of the line is `#` or `;`.
    - Support comma-separated `[libraries]` `order = libmain.so, libunity.so, libil2cpp.so` or TOML-style array `["libmain.so", "libunity.so"]`.
    - Support `~` or relative paths in `[paths]` resolved relative to the `.ini` file's parent directory when relative (unless `./savedata` default).
- **MIRROR**: `ERROR_HANDLING` (`0` / `-1` with line number logged to `stderr` via `[CFG]`), `NAMING_CONVENTION`.
- **IMPORTS**: `"loader/m2_runtime.h"`, `"loader/talos_app.h"`, `<ctype.h>`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`.
- **GOTCHA**:
  - `talos_jni_hook_entry_t::class_name` must normalize `.` to `/` so both `com.foo.Bar#baz()V` and `com/foo/Bar#baz()V` work identically with `jnivm::ENV::GetClass`.
  - Remember `#` is the delimiter between class and member in `[jni.hooks]`! Only treat `#` at the start of trimmed line (or ` #` after `value`) as a comment, never inside the LHS key.
- **VALIDATE**: `test_apk_config.cpp` parses multi-section `talos.ini` with `[app]`, `[libraries]`, `[jni.deny]`, `[jni.settings]`, `[jni.hooks]`, `[paths]`, `[input.keymap]` (via generic `talos_config_get_section`), quoted values, comments, and reports line numbers on syntax errors.

---

### Task 5: Runtime JNI Hook Engine & `--generate-config` Probe Tracer (`talos_jni_runtime`)
- **ACTION**: Create `include/loader/talos_jni_runtime.hpp`, `src/jni/talos_jni_runtime.cpp`, and update `include/loader/m2_runtime.h` & `src/jni/jni_bridge_m2.cpp`.
- **IMPLEMENT**:
  - In `include/loader/talos_jni_runtime.hpp` (plus C-callable entrypoints for `m2_runtime` / `talos_app.c`):
    ```cpp
    extern "C" {
    int  talos_jni_runtime_register_hooks(void *jnivm_env, const talos_jni_hook_entry_t *hooks, size_t count);
    void talos_jni_trace_enable(const char *output_ini_path, const char *apk_path,
                                const char *package_name, const char *activity_class);
    int  talos_jni_trace_flush_to_file(void);
    void talos_jni_trace_reset(void);
    }
    ```
  - **Dynamic `MethodHandle` (`TalosDynamicMethodHandle : public jnivm::MethodHandle`)**:
    - Parse return type from JNI method signature (the substring after `)`) or field type string (`V`, `Z`, `B`, `C`, `S`, `I`, `J`, `F`, `D`, `Ljava/lang/String;`, `[...` or `L...;`).
    - Parse `return_spec` into typed values (`void`, `null`, `bool`, `int64`, `double`, `string`, `log_only`).
    - Override `InstanceInvoke`, `NonVirtualInstanceInvoke`, `StaticInvoke`, `InstanceGet`, `StaticGet`, `InstanceSet`, `StaticSet` for each `MethodHandleBase<T>` (`jobject, jboolean, jbyte, jchar, jshort, jint, jlong, jfloat, jdouble, void`).
    - For `jobject`: if signature/field type is `Ljava/lang/String;` and `return_spec` is non-null string, return `env->GetJNIEnv()->NewStringUTF(str_val.c_str())`; if `"null"`, return `nullptr`.
    - For `"log"` (or optional logging flag): log `[JNI-HOOK] <class>#<name><sig>` on invocation and return type-appropriate default (`0`/`false`/`nullptr`/`void`).
    - Register on `env->GetClass(class_name)`:
      - For methods: find existing `jnivm::Method` matching `(name, signature, _static)` in `cl->methods` or create a new `std::make_shared<jnivm::Method>()` with `name`, `signature`, `_static`, and `nativehandle = handle`, pushing to `cl->methods` under `cl->mtx` (`std::lock_guard<std::recursive_mutex>`).
      - For fields: find or create `jnivm::Field` with `name`, `type`, `_static`, `getnativehandle = handle`, `setnativehandle = handle` (supporting writes updating an internal mutable `TalosFieldStorage` or returning configured constant).
      - **Crucial**: if `talos_jni_runtime_register_hooks` registers a hook for a method that *already* exists in `m2_register_all_classes`, overwriting `existing->nativehandle` lets `talos.ini` override built-in stubs too!
  - **Probe Trace Collector (`--generate-config <out.ini>`)**:
    - In `src/jni/jni_bridge_m2.cpp`:
      - Add `const char *generate_config_path; const talos_jni_hook_entry_t *jni_hooks; size_t jni_hook_count;` to `m2_config_t` in `include/loader/m2_runtime.h`.
      - In `install_m2_jni_hooks(JNINativeInterface &iface)`: save original `FindClass`, `GetMethodID`, `GetStaticMethodID`, `GetFieldID`, `GetStaticFieldID` via `std::call_once` (just like `g_findclass_once` at `jni_bridge_m2.cpp:33-42`).
      - When trace mode is enabled, hook wrappers record:
        - Denied or unknown `FindClass(name)` probes (ignoring built-in `m2_register_all_classes` classes that already have `Instantiate` or methods, or tagging them as `# stubbed` vs `# unimplemented`).
        - Any `GetMethodID` / `GetStaticMethodID` / `GetFieldID` / `GetStaticFieldID` whose returned `Method*`/`Field*` has `nativehandle == nullptr` (or `getnativehandle == nullptr`), storing `(kind, class_name, member_name, sig)` in a mutex-protected `std::set` / `std::vector` in `talos_jni_runtime.cpp`.
      - In `jni_m2_init()`: after `m2_register_all_classes` and `cfg->on_register_jni`, call `talos_jni_runtime_register_hooks(env.get(), cfg->jni_hooks, cfg->jni_hook_count)`.
      - In `jni_m2_shutdown()` (and before `_exit(rc)` in `talos_app.c:690`!): call `talos_jni_trace_flush_to_file()` so `--generate-config` writes a clean, commented starter `talos.ini` containing `[app]`, `[libraries]`, `[jni.deny]`, and commented/defaulted `[jni.hooks]` entries even on early `_exit()`.
- **MIRROR**: `JNIVM_HOOK_PATTERN` (`src/jni/jni_bridge_m2.cpp:24-42,183-192`), `third_party/libjnivm/include/jnivm/methodhandlebase.h:10-44`.
- **IMPORTS**: `<jnivm.h>`, `"loader/talos_jni_ext.hpp"`, `"loader/m2_runtime.h"`, `<mutex>`, `<set>`, `<string>`, `<vector>`.
- **GOTCHA**:
  - `talos_app.c:690-694` calls `_exit(rc)` when `!talos_native_activity_did_exit()`, skipping `jni_m2_shutdown()`! Make sure `talos_jni_trace_flush_to_file()` is explicitly called right before `_exit(rc)` in `talos_app.c` as well as inside `jni_m2_shutdown()`.
  - Inside `m2_GetMethodID_hook(env, clazz, name, sig)`, `clazz` is a `jclass` (`std::shared_ptr<jnivm::Class>*` or `jnivm::Class*` via `JNITypes<std::shared_ptr<jnivm::Class>>::JNICast`). Use `jnivm::ENV::FromJNIEnv(env)` + `JNITypes<std::shared_ptr<jnivm::Class>>::JNICast` to read `cl->nativeprefix` safely without dereferencing raw opaque `jclass`.
  - When a `TalosDynamicMethodHandle` returns `jfloat` or `jdouble`, `src/jni/jni_softfp_hooks.cpp` routes through `g_orig_jni.Call*MethodV` -> `jnivm::MDispatchBase2<jfloat>::CallMethod` -> `MethodHandleBase<jfloat>::InstanceInvoke` / `StaticInvoke`. Because `MethodHandleBase<jfloat>` uses hardfp C++ ABI inside host `talos_loader`, simply returning `static_cast<jfloat>(val)` / `static_cast<jdouble>(val)` works seamlessly with the existing softfp bridge!
- **VALIDATE**: `test_apk_config.cpp` boots a `jnivm::VM`, registers dynamic `[jni.hooks]` (static & instance `V`, `Z`, `I`, `J`, `F`, `D`, `Ljava/lang/String;`, and static/instance fields), calls them via `JNIEnv` (`CallStaticFloatMethod`, `CallObjectMethod`, `CallBooleanMethod`, `GetStaticIntField`, etc.), and tests `--generate-config` recording an unhooked `GetMethodID` + writing a valid parseable `.ini`.

---

### Task 6: Integrate Drop-APK / Config Flow into `talos_app.c` & Build System
- **ACTION**: Update `src/loader/talos_app.c` and `CMakeLists.txt`.
- **IMPLEMENT**:
  - Update `print_usage()` in `src/loader/talos_app.c` to document:
    - Positional arg `<lib_dir | game.apk | game.ini>`
    - `--config <talos.ini>`
    - `--generate-config <out.ini>`
  - Add pre-pass / CLI parsing in `talos_run_cli`:
    - Detect positional argument type (`stat()`):
      - Ends with `.apk` (case-insensitive) or is a regular ZIP file -> `input_is_apk = 1`, set `apk_path`.
      - Ends with `.ini` (case-insensitive) -> `input_is_ini = 1`, set `config_path`.
      - Directory -> existing `<lib_dir>` behavior (`input_is_libdir = 1`).
    - Auto-load config precedence (lowest to highest):
      1. Built-in defaults / `talos_game_profile_t`
      2. APK AXML inspection (`apk_inspect_archive`) when `apk_path` is known
      3. `talos.ini`: explicit `--config <path>` > positional `<game.ini>` > sidecar `<apk_stem>.ini` > sidecar `<apk_dir>/talos.ini`
      4. Explicit CLI flags (`--width`, `--height`, `--package`, `--activity`, `--obb`, `--lib`, `--data-dir`, `--m1-only`/`--m2`/`--m3`/`--m4`/`--m5`, etc.)
    - Default mode rule: if launching an `.apk` or `.ini` and the user did NOT pass `--m1-only`, `--m2`, `--m2-frames=*`, `--m3`, `--m4`, or `--m5`, default to full runtime (`use_m2 = 1; use_m3 = 1; use_m4 = (m4_cfg.backend != M4_AUDIO_DISABLED); use_m5 = !disable_input;`) and continuous frames (`cfg.frames = 0` unless `--frames` or `[app] frames` is set!). Keep `cfg.frames = 5` and M1 default for legacy `<lib_dir>` invocations so no existing tests/scripts change behavior.
    - When `apk_path` is set and `cfg.lib_dir` is not explicitly provided:
      - Call `apk_extract_libs_cached(apk_path, cfg.data_dir, &manifest, extracted_lib_dir, ..., discovered_libs, ...)`.
      - If `manifest.engine_kind == APK_ENGINE_SDL`: log `[APK] Detected SDLActivity / libSDL2.so — SDLActivity Java shim is not yet supported; use --native-activity or a custom wrapper if applicable.` and return `1` unless user forced `--native-activity` or `--m1-only`.
      - If `manifest.engine_kind == APK_ENGINE_NATIVE_ACTIVITY` and user didn't force Unity: set `cfg.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY`.
      - If `cfg.obb_path` not set: call `apk_find_obb(...)`.
      - Determine `lib_names` / `lib_count`: `--lib` > `[libraries] order` > `discovered_libs` sorted by `talos_sort_libs_by_deps(cfg.lib_dir, ...)` > `profile->default_libs`.
      - If `generate_config_path` is set: call `talos_jni_trace_enable(generate_config_path, cfg.apk_path, cfg.package_name, cfg.activity_class)` before `jni_m2_init(&cfg)`.
      - Merge `[jni.deny]` prefixes and `[jni.settings]` entries with `profile->extra_settings` / `profile->denied_class_prefixes`.
      - Ensure `talos_config_free(&tcfg)` and `talos_jni_trace_flush_to_file()` run on both normal cleanup and before `_exit(rc)`.
  - In `CMakeLists.txt`:
    - Add `src/loader/talos_zip.c`, `src/loader/apk_inspect.c`, `src/loader/talos_config.c` to `talos_loader` (all C11, link `z` already in `talos_loader`).
    - Add `src/jni/talos_jni_runtime.cpp` to `talos_runtime`.
    - Register `talos_apk_config_tests` (`tests/test_apk_config.cpp`) linking `talos_app` (and `talos_runtime`, `z`) with the exact same `if(UNIX AND NOT APPLE)` `--dynamic-list=${TALOS_EXPORTS_LIST} -static-libstdc++ -static-libgcc` flags.
- **MIRROR**: `src/loader/talos_app.c:250-520,686-696`, `CMakeLists.txt:59-88,199-209`.
- **IMPORTS**: `"loader/apk_inspect.h"`, `"loader/talos_config.h"`, `"loader/talos_jni_runtime.hpp"` (C header declarations in `m2_runtime.h` or `talos_jni_runtime.hpp` guarded by `#ifdef __cplusplus` / `extern "C"`).
- **GOTCHA**:
  - Keep `talos_app.c` pure C11! Expose `talos_jni_runtime_*` / `talos_jni_trace_*` functions with `extern "C"` prototypes in a small C-compatible section or include header (`talos_config.h` / `m2_runtime.h`), NOT C++ STL headers inside `talos_app.c`.
  - When `cfg.data_dir` is overridden by `[paths] data_dir` or `--data-dir`, compute `data_dir` *before* calling `apk_extract_libs_cached()`, because the cache lives inside `<data_dir>/lib_cache/...`.
  - If `talos-loader` is invoked with `game.ini` that contains `[paths] apk = game.apk` and no `lib_dir`, run the exact same APK inspection + extraction + sort flow!
- **VALIDATE**:
  - `ctest --output-on-failure` passes all suites including `talos_apk_config_tests`.
  - Synthetic CLI smoke test: `talos-loader /tmp/synth.apk --m1-only --data-dir /tmp/synth_data` extracts `lib_cache`, parses manifest, sorts libs, and executes M1 verification.

---

### Task 7: Comprehensive Test Suite (`tests/test_apk_config.cpp`)
- **ACTION**: Create `tests/test_apk_config.cpp` and verify all behaviors without external game assets.
- **IMPLEMENT**:
  - Reuse `write_test_zip` pattern (generalized to N entries with STORE + DEFLATE) from `tests/test_ndk_runtime.cpp:54-130` and `make_temp_dir`/`rm_rf_dir` from `tests/test_m2_boot.cpp:29-44`.
  - Synthetic ELF32 builder helper: constructs valid minimal `ET_DYN` `EM_ARM` ELF32 files with `PT_LOAD` + `PT_DYNAMIC` containing `DT_STRTAB`, `DT_STRSZ`, and N `DT_NEEDED` entries for `so_read_dt_needed()` / `talos_sort_libs_by_deps()` tests.
  - Synthetic AXML builder helpers for both UTF-8 and UTF-16LE `AndroidManifest.xml` binaries (`<manifest package="..." versionCode="42" versionName="2.1">`, `<application hasCode="true">`, `<activity android:name=".GameActivity">` with `MAIN` + `LAUNCHER`, and `android.app.lib_name`).
  - Test cases:
    1. `test_talos_zip_and_ndk_asset`: STORE + DEFLATE read, extract to file, `AAssetManager` integration.
    2. `test_axml_utf8_and_utf16_manifest`: verifies package, versionCode, versionName, `.Activity` resolution, `NativeActivity` vs `Unity` vs `SDL` detection, and embedded `assets/o` flag.
    3. `test_so_cache_stamp_and_invalidation`: extracts `.so` to `lib_cache`, verifies second call skips extraction (sentinel file in cache stays untouched), then modifies APK size/mtime and verifies re-extraction occurs.
    4. `test_obb_autodiscovery`: tests `main.<vc>.<pkg>.obb` priority over `main.*.obb` and `*.obb`.
    5. `test_dt_needed_topological_sort`: tests `libfoo.so -> libc++_shared.so`, system lib filtering (`libc.so`, `liblog.so`), Unity canonical tie-breaking, and cycle fallback.
    6. `test_talos_config_ini`: tests `[app]`, `[libraries]`, `[jni.deny]`, `[jni.settings]`, `[jni.hooks]` (with `#` in LHS key and `#` comments), `[paths]`, generic `[input.keymap]` section lookup, and malformed-line error reporting.
    7. `test_dynamic_jni_hooks_and_trace_gen`: initializes `jni_m2_init` with `talos_jni_hook_entry_t` entries (`()V`, `(IF)F`, `()Z`, `()Ljava/lang/String;`, static + instance, static field getter/setter) and `generate_config_path`, invokes via `JNIEnv`, asserts exact return values, calls an unhooked `GetMethodID`, flushes trace, and re-parses the generated `.ini` with `talos_config_load()`!
- **MIRROR**: `tests/test_m2_boot.cpp:21-44`, `tests/test_ndk_runtime.cpp:20-130`.
- **IMPORTS**: `"loader/talos_zip.h"`, `"loader/apk_inspect.h"`, `"loader/so_util.h"`, `"loader/talos_config.h"`, `"loader/talos_jni_runtime.hpp"`, `"loader/m2_runtime.h"`, `<jnivm.h>`, `<zlib.h>`.
- **GOTCHA**: Clean up temp directories in `/tmp/` with `rm_rf_dir` and call `jni_m2_shutdown()` between JNI subtests because `g_m2_vm` is a process-wide singleton.
- **VALIDATE**: `ctest --output-on-failure -R talos_apk_config_tests` passes 100% of assertions.

---

## Testing Strategy

### Unit Tests
| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| `test_talos_zip` | Synthetic ZIP with STORE + DEFLATE + subdir | Exact byte-for-byte read & extracted file `0755` | Yes (0-byte entry, missing entry) |
| `test_axml_utf8` | UTF-8 `RES_XML_TYPE` manifest w/ `.MainActivity` | `package="com.test.game"`, `versionCode=42`, `com.test.game.MainActivity` | Yes (short activity name) |
| `test_axml_utf16` | UTF-16LE `RES_XML_TYPE` manifest w/ `UnityPlayerActivity` | `APK_ENGINE_UNITY`, `has_embedded_obb=1` | Yes (UTF-16LE string pool) |
| `test_lib_cache` | APK extracted twice, then touched/resized | 1st miss extracts; 2nd hit keeps stamp; 3rd invalidates | Yes (mtime/size change) |
| `test_obb_discovery` | Dir with `foo.obb`, `main.1.other.obb`, `main.42.com.test.game.obb` | Picks `main.42.com.test.game.obb` | Yes (multiple OBBs) |
| `test_dt_needed_sort` | Synthetic ELF32s: `libgame -> libdep`, `libunity`, `libil2cpp`, cycle `A <-> B` | `libdep` before `libgame`; `libunity` before `libil2cpp`; cycle completes without infinite loop | Yes (cycle + system lib filter) |
| `test_talos_config` | Full `talos.ini` + `[input.keymap]` + malformed INI | All typed sections populated; `#` in hook key preserved; line error on bad syntax | Yes (`#` delimiter vs comment) |
| `test_dynamic_jni_hooks` | Hooks for `V/Z/I/J/F/D/String` + static/instance fields + trace mode | Exact returns via `JNIEnv`, generated `.ini` re-parses cleanly | Yes (softfp float + String local ref) |

### Edge Cases Checklist
- [ ] Empty input / missing file / non-ZIP file passed as `.apk`
- [ ] APK with only `lib/armeabi/` (no `armeabi-v7a`) or no `.so` files at all
- [ ] APK without `AndroidManifest.xml` or with `TYPE_REFERENCE` attribute values
- [ ] `DT_NEEDED` cycle or `DT_STRTAB` appearing after `DT_NEEDED` in `.dynamic`
- [ ] `[jni.hooks]` key containing `#` and `/` without triggering comment stripping
- [ ] `talos-loader game.apk` default `--m5` vs explicit `--m1-only` override

---

## Validation Commands

### Docker `armhf` Build & Full Test Suite (Primary Target)
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c "cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release && cmake --build build-armhf -j 4 && (cd build-armhf && ctest --output-on-failure)"
```
EXPECT: Zero compiler warnings/errors in new/modified files; all CTest targets (`talos_abi_tests`, `talos_runtime_tests`, `talos_graphics_tests`, `talos_audio_tests`, `talos_input_tests`, `talos_ndk_tests`, `talos_apk_config_tests`) pass.

### Targeted Unit Test Run
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c "(cd build-armhf && ctest --output-on-failure -R 'talos_apk_config_tests|talos_ndk_tests|talos_runtime_tests')"
```
EXPECT: All 3 suites pass with 0 failures.

### Host Compile Check (macOS, if SDL2 available)
```bash
cmake -B build-host -DCMAKE_BUILD_TYPE=Debug && cmake --build build-host -j 4 && (cd build-host && ctest --output-on-failure)
```
EXPECT: Clean build and unit tests pass on host (or verify cross-platform C11/C++17 portability).

### Manual / CLI Smoke Validation
- [ ] Run `./build-armhf/talos-loader --help` and verify new `<game.apk | game.ini>`, `--config`, and `--generate-config` options appear.
- [ ] Run `./build-armhf/talos-loader <sample_or_synthetic.apk> --m1-only --data-dir /tmp/talos_smoke` twice inside `shadowgun-armhf-buster`; confirm 1st run logs cache extraction + AXML metadata + `DT_NEEDED` order, and 2nd run logs cache hit skipping extraction.
- [ ] Run `./build-armhf/talos-loader <sample.apk> --m2 --m2-frames=2 --generate-config /tmp/generated.ini --data-dir /tmp/talos_smoke` and verify `/tmp/generated.ini` is created and re-readable with `--config /tmp/generated.ini`.
- [ ] Run existing `<lib_dir>` invocation (`./build-armhf/talos-loader <lib_dir> --m1-only`) to confirm 100% backward compatibility.

---

## Acceptance Criteria
- [ ] All 7 tasks completed and integrated cleanly
- [ ] `talos_zip` eliminates duplicate ZIP/EOCD/CD/LFH parsing from `src/stubs/ndk_stubs_m1.c`
- [ ] `talos-loader game.apk` parses AXML manifest, extracts & caches `armeabi-v7a` `.so` files with `.talos_cache.stamp`, discovers OBBs, sorts `.so` dependencies via `DT_NEEDED`, loads sidecar `talos.ini`, and defaults to `--m5`
- [ ] `talos-loader game.ini` and `--config <path>` apply `[app]`, `[libraries]`, `[paths]`, `[jni.deny]`, `[jni.settings]`, and `[jni.hooks]` without modifying `third_party/libjnivm`
- [ ] `--generate-config <out.ini>` captures unresolved JNI probes and writes a valid starter `talos.ini` before exit
- [ ] All CTest suites including `talos_apk_config_tests` pass in `shadowgun-armhf-buster`
- [ ] Existing `<lib_dir>` CLI and `talos_game_profile_t` C API remain 100% backward-compatible

## Completion Checklist
- [ ] Code follows discovered patterns (`talos_*` / `apk_*` / `so_*` naming, `0`/`-1` error returns, `[TAG]` logging)
- [ ] Error handling matches codebase style
- [ ] Logging follows codebase conventions
- [ ] Tests follow `TEST_CHECK` + `mkdtemp`/`nftw` patterns
- [ ] No hardcoded game-specific paths or assumptions
- [ ] `third_party/libjnivm` untouched
- [ ] No unnecessary scope additions (no DEX interpreter, no arm64, no SDLActivity shim)
- [ ] Self-contained — no questions needed during implementation

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| AXML manifest quirks across older/newer APKs (resource IDs vs pool strings, UTF-8 vs UTF-16LE, `<activity-alias>`) | Medium | Medium | Support both `RES_XML_RESOURCE_MAP_TYPE` IDs and string pool names, both UTF-8 and UTF-16LE encodings, `<activity-alias>` `targetActivity`, and fall back gracefully to first `<activity>` or CLI/`talos.ini` override |
| Softfp `jfloat`/`jdouble` return ABI mismatch for dynamic `TalosDynamicMethodHandle` on `armhf` | Low | High | `src/jni/jni_softfp_hooks.cpp` wraps `Call*Method` / `Call*MethodV` / `Call*MethodA` before calling `jnivm::MDispatchBase2<jfloat|jdouble>`, which invokes hardfp `MethodHandleBase<jfloat|jdouble>`; verify explicitly in `test_apk_config.cpp` |
| `talos_app.c` calling `_exit(rc)` skips `--generate-config` file flush | High (if missed) | High | Explicitly invoke `talos_jni_trace_flush_to_file()` and `talos_config_free()` before `_exit(rc)` at `talos_app.c:693` as well as in `jni_m2_shutdown()` |
| `DT_NEEDED` cycle or missing shared dependency in third-party games | Medium | Low | Filter standard Android/Bionic libs, use Unity canonical order as Kahn tie-breaker, and fall back to appending remaining nodes on cycle with a warning |
| `SDLActivity` APK booted accidentally with Unity/NativeActivity stubs | Medium | Medium | Detect `SDLActivity` / `libSDL2.so` during `apk_inspect_archive` and emit a clear actionable diagnostic before aborting |

## Notes
- `talos_config_get_section()` is intentionally generic so a follow-up plan for customizable controller/touch keymaps (`[input.*]` sections) can consume `talos.ini` directly without altering the parser.
- `abi_set_data_root()` and `abi_ensure_dir_recursive()` live in `talos_abi` (`talos_loader`), so `apk_inspect.c` can reuse `abi_ensure_dir_recursive()` directly for `<data_dir>/lib_cache/...`.
