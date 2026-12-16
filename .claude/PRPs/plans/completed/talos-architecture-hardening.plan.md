# Plan: Talos Architecture Hardening

## Summary
A seven-phase hardening program for Talos that fixes the highest-risk findings from the architecture review: silently disabled Release ABI assertions, confirmed dead code, the 692-line `talos_run_cli` orchestration function, unsafe DSO unload/lifetime handling, incomplete M2 global-state resets, and duplicated constants/utilities. The plan deliberately sequences correctness and test-integrity work before structural refactors so every phase leaves the existing 7 CTest suites green and keeps all current CLI behavior and exit codes intact.

## User Story
As a Talos maintainer,
I want the loader, CLI, and JNI runtime decomposed into testable atomic units with complete init/shutdown ownership,
So that I can safely add game support, run reliable Release tests, unload/reload modules, and maintain the codebase without hidden state or dead code.

## Problem → Solution
Current state: `talos_run_cli` mixes parsing, config/APK resolution, subsystem init, manual rollback, signal handling, and `_exit`; `so_unload` never runs finalizers or purges DSO-scoped `atexit` entries; M2 state resets are incomplete; Release compiles away the ABI test suite; dead APIs and duplicated constants remain.

Desired state: a thin CLI delegates to a pure parser and a runtime context with staged init and strict LIFO teardown; DSO unload has a complete lifetime contract; M2 state resets are complete and tested; Release assertions are always active; dead code and duplicated defaults are removed; coverage and CLI smoke tests guard the new seams.

## Metadata
- **Complexity**: XL
- **Source PRD**: N/A
- **PRD Phase**: N/A
- **Estimated Files**: 32 (12 created, 20 updated)
- **Execution model**: Implement one phase per session with `/prp-implement <phase plan>`-style slicing. Phases 1–4 are strictly sequential; Phases 5–6 may start only after Phase 4 is green; Phase 7 is last. Do not reorder Phase 1 behind structural work.

---

## UX Design

### Before
```
┌─────────────────────────────────────────────────────────────────────────────┐
│ talos-loader game.apk                                                       │
│   talos_run_cli()                                                           │
│     ├─ parse argv + merge INI + inspect/extract APK + init M3/M4/M5/JNI     │
│     ├─ on failure: hand-written rollback branches in each block             │
│     ├─ on watchdog: SIGALRM handler reads mutable g_trace_mods              │
│     └─ on NativeActivity exit: _exit(rc) — skips destructors and atexit     │
│                                                                             │
│ Release build: talos_abi_tests built with -DNDEBUG → 116 assert() checks    │
│ compile out; the suite can pass without executing its body.                 │
└─────────────────────────────────────────────────────────────────────────────┘
```

### After
```
┌─────────────────────────────────────────────────────────────────────────────┐
│ talos-loader game.apk                                                       │
│   main() ──> talos_run_cli()                                                │
│     ├─ talos_cli_parse()        pure, unit-tested option struct             │
│     ├─ talos_runtime_prepare()  INI + APK resolution owned by one context   │
│     ├─ talos_runtime_init()     stage table: M3 → M4 → M5 → JNI             │
│     ├─ talos_runtime_run()      watchdog snapshot, stable read-only ranges  │
│     └─ talos_runtime_shutdown() JNI → M5 → M4 → M3 → modules (LIFO)        │
│                                                                             │
│ Release build: ABI assertions remain active; loader lifetime tests cover    │
│ fini/atexit ordering; CLI parser tests cover every flag and precedence.     │
└─────────────────────────────────────────────────────────────────────────────┘
```

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| `talos-loader --help` | Prints usage, returns 0 | Identical output and exit code | Parser returns a `HELP` status; caller prints usage |
| Invalid flag/config | Parses inline; partial init may unwind manually; returns 1 | Same exit code, all initialized stages unwind LIFO | Existing `[TAG]` error text preserved |
| NativeActivity shutdown | `_exit(rc)` inside library | Normal return after full shutdown; optional process-boundary exit only in `main.c` if required | Exit code unchanged |
| `talos_abi_tests` in Release | Assertions compiled out | All assertions execute in Release and Debug | Highest-priority test-integrity fix |
| Existing flags/positional inputs | Behavior as documented | Byte-for-byte behavior preserved | Parser extraction must not reorder stateful flags |

---

## Mandatory Reading

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `src/loader/talos_app.c` | 1–160, 262–953 | Current CLI parsing, config/APK merge, init/rollback, watchdog, teardown, `_exit`; this file is the primary refactor target |
| P0 (critical) | `include/loader/talos_app.h` | all | `talos_game_profile_t` callback contract that must remain backward-compatible |
| P0 (critical) | `src/loader/so_util.c` | 40–125, 300–370, 740–854 | Module registry, `so_unload`, `DT_FINI` parsing, symbol table registration and DT_NEEDED sort |
| P0 (critical) | `include/loader/so_util.h` | all | `so_module`, `so_default_dynlib`, loader and hook contracts |
| P0 (critical) | `src/abi/bionic_dl_unwind.c` | 300–360 | `__cxa_atexit` registry and the missing range purge for unload |
| P0 (critical) | `src/abi/bionic_pthread.c` | 18–100 | Guest-thread slot registry that must not outlive guest code |
| P0 (critical) | `src/loader/gc_bridge.c` | 1–130 | Process-wide GC interposer state; needs a shutdown contract |
| P0 (critical) | `src/jni/android_classes_m2.cpp` | 190–245, 1373–1490, 2427–2572 | `M2RuntimeState`, global reset gaps (`g_build_sdk_int`), registration and getters |
| P1 (important) | `src/jni/jni_bridge_m2.cpp` | 150–330, 373–607 | M2 VM lifecycle, hook registration result, boot/run path |
| P1 (important) | `src/stubs/jni_bridge_m1.cpp` | all | M1 VM lifecycle for the shared VM helper |
| P1 (important) | `src/loader/talos_zip.c` | 150–280 | Compressed entry buffering in `talos_zip_extract_to_file` |
| P1 (important) | `src/loader/talos_config.c` | all | `g_cfg_base_dir`, bounded string helpers, path resolution |
| P1 (important) | `CMakeLists.txt` | 1–110, 180–280 | Source grouping, target flags, test registration and link options |
| P1 (important) | `tests/test_m2_boot.cpp` | 1–45, main tail | `TEST_CHECK`, temp-dir cleanup, shutdown conventions |
| P1 (important) | `tests/test_m1_abi.c` | 1–45, 332–340 | Raw `assert()` suite disabled by Release `-DNDEBUG` |
| P2 (reference) | `tests/test_ndk_runtime.cpp` | 1–80, 403–420 | Synthetic harness and temp-dir leak to fix |
| P2 (reference) | `README.md` | line 9 | Relocation/TLS support claim to correct |

## External Documentation

| Topic | Source | Key Takeaway |
|---|---|---|
| Raw DEFLATE streaming | zlib manual, `inflateInit2(-MAX_WBITS)` | Feed compressed bytes in bounded chunks and drain output in `ZIP_CHUNK_SZ` blocks; do not allocate `comp_size` |
| ELF finalization order | ELF gABI / glibc `__libc_csu_fini` | Run `DT_FINI_ARRAY` entries in reverse order, then `DT_FINI`; `__cxa_finalize(dso_handle)` releases DSO-scoped destructors before unmapping |
| CMake test registration | CMake 3.13+ `add_test` | Mirror existing test target/link-option blocks exactly; every test gets `WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}` when it touches repo-relative paths |

---

## Patterns to Mirror

### NAMING_CONVENTION
```c
// SOURCE: include/loader/talos_app.h:17-54
typedef struct {
    const char                *app_name;                  /* Window title / banner (default "Talos") */
    ...
    int  (*on_parse_arg)(int argc, char **argv, int index, void *user_data);
    void (*print_extra_usage)(FILE *out, const char *prog, void *user_data);
    void                      *user_data;
} talos_game_profile_t;
```
- Public C functions use `snake_case` with the owning module prefix: `talos_cli_`, `talos_runtime_`, `so_`, `abi_`.
- C structs use `_t`; subsystem tags are uppercase bracketed strings (`[CFG]`, `[APK]`, `[M3]`, `[JNI-HOOK]`).

### ERROR_HANDLING
```c
// SOURCE: src/loader/talos_app.c:775-789
if (use_m3) {
    if (m3_graphics_init(&m3_cfg) != 0) {
        fprintf(stderr, "[M3] FAIL initializing graphics backend\n");
        return 1;
    }
    ...
}
```
- C APIs return `0` on success and `-1` on failure (or `NULL` for pointer helpers).
- Failures print a `[TAG] FAIL ...` line to `stderr`; status/progress goes to `stdout`.
- The new runtime context must convert the existing inline rollback branches into one stage-unwind function, not add another ad-hoc cleanup style.

### LOGGING_PATTERN
```c
// SOURCE: src/loader/talos_app.c:619,630
printf("[%s] Loading %s...\n", tag, mod_paths[i]);
printf("[%s] OK: base=0x%lx size=%zu rel_dyn=%zu rel_plt=%zu init_arr=%zu exidx=%d\n", ...);
```
- Keep exactly these prefixes and message shapes; the parser extraction must not change stdout ordering for successful runs.

### CLI_ARG_PARSING
```c
// SOURCE: src/loader/talos_app.c:344-380
if (strcmp(argv[i], "--m2") == 0) {
    use_m2 = 1;
    use_m3 = 0;
    use_m4 = 0;
    use_m5 = 0;
} else if (strcmp(argv[i], "--m3") == 0 ||
           strcmp(argv[i], "--m4") == 0 ||
           strcmp(argv[i], "--m5") == 0) {
    use_m2 = 1;
    use_m3 = 1;
    if (m4_cfg.backend != M4_AUDIO_DISABLED) use_m4 = 1;
    if (!disable_input) use_m5 = 1;
}
```
- The flags are order-sensitive (`--m2` clears M3/M4/M5; later `--m3` re-enables them). Preserve this state machine exactly when moving code.

### TEST_STRUCTURE
```cpp
// SOURCE: tests/test_m2_boot.cpp:21-28
#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)
```
```cpp
// SOURCE: tests/test_m2_boot.cpp:495-502
int main(void) {
    test_bionic_path_and_dirs();
    ...
    std::printf("ALL TALOS RUNTIME UNIT TESTS PASSED\n");
    return 0;
}
```
- Tests are aflat `main()` calling named `test_*` functions; no external test framework.
- Temporary directories use `mkdtemp("/tmp/<prefix>_XXXXXX")` and are removed with `nftw(FTW_DEPTH | FTW_PHYS)`.

### CMAKE_TEST_TARGET
```cmake
# SOURCE: CMakeLists.txt:203-213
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

### UNLOAD_ANTIPATTERN
```c
// SOURCE: src/loader/so_util.c:110-119
void so_unload(so_module *mod) {
    if (!mod) return;
    unregister_module(mod);
    if (mod->map_size > 0 && mod->load_base != (uintptr_t)0) {
        void *base = (void *)(mod->load_base + mod->min_vaddr);
        munmap(base, mod->map_size);
    }
    free(mod->page_prot);
    memset(mod, 0, sizeof(*mod));
}
```
- This is the code to replace: it never runs `fini_func`/`fini_array`, never purges `__cxa_atexit`, and does not check guest-thread/interposer state.

### M2_STATE_RESET
```cpp
// SOURCE: src/jni/android_classes_m2.cpp:200-237
void m2_runtime_reset_state(void) {
    M2RuntimeState &s = m2_runtime_state();
    s.package_name = "com.example.app";
    ...
    s.build_sdk_int = 23;
    ...
    reset_m2_class_globals();
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets.clear();
}
```
- `g_build_sdk_int` at `android_classes_m2.cpp:1411` is not reset by `reset_m2_class_globals`; Phase 5 must remove that stale static or make it state-owned.

### ZIP_STREAMING_ANTIPATTERN
```c
// SOURCE: src/loader/talos_zip.c:216-240
uint8_t *cbuf = (uint8_t *)malloc(entry->comp_size > 0 ? entry->comp_size : 1u);
...
if (entry->comp_size > 0 &&
    fread(cbuf, 1, entry->comp_size, zip->fp) != entry->comp_size) { ... }
```
- `talos_zip_extract_to_file` already streams uncompressed entries but buffers all compressed bytes. Replace with a chunked `fread` → `inflate` loop; leave `talos_zip_read_entry` allocating whole entries for small metadata (AXML).

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `tests/test_m1_abi.c` | UPDATE | Re-enable assertions when `NDEBUG` is defined |
| `src/jni/jni_softfp_hooks.cpp` / `.h` | UPDATE | Delete dead `jni_get_orig_hardfp_interface` |
| `include/loader/talos_jni_ext.hpp` | UPDATE | Delete dead aliases/helpers; keep live `talos_jni_get_unity_player` |
| `include/loader/m2_runtime.h` | UPDATE | Delete dead `jni_m2_request_quit`; add GC/VM shutdown declarations as needed |
| `include/loader/m5_input.h` | UPDATE | Delete dead setters/reset macros |
| `include/loader/jni_and_stubs.h` | UPDATE | Delete dead lookup accessors; keep live `*_get_entries` APIs |
| `include/loader/so_util.h` | UPDATE | Keep `fini_*` fields (now used); remove dead hook declarations; expose finalization helper if needed |
| `src/loader/so_util.c` | UPDATE | Implement finalization/unload lifetime; remove dead hooks |
| `src/abi/bionic_dl_unwind.c` / `abi_functions.h` | UPDATE | Add range-aware `__cxa_atexit` purge and unload hook |
| `src/abi/bionic_pthread.c` | UPDATE | Add active-thread/reset contract for unload safety |
| `src/loader/gc_bridge.c` | UPDATE | Add `gc_bridge_shutdown()` that clears interposer state safely |
| `src/stubs/egl_stubs_m1.c` | UPDATE | Remove dead `egl_m1_lookup` and use shared constants |
| `src/stubs/ndk_stubs_m1.c` | UPDATE | Remove dead `ndk_m1_lookup` and unused includes |
| `src/abi/softfp_math_wrappers.c` | UPDATE | Remove dead `softfp_math_lookup`; keep entry table |
| `src/audio/opensl_sdl2_m4.c` | UPDATE | Remove write-only `bytes_queued`; use shared defaults |
| `src/loader/talos_zip.c` | UPDATE | Stream compressed payload; remove dead `ZIP_EOCD_SIG` |
| `include/loader/talos_cli.h` | CREATE | Public CLI option struct and parse/init contract |
| `src/loader/talos_cli.c` | CREATE | Pure argv parser extracted from `talos_run_cli` |
| `include/loader/talos_defaults.h` | CREATE | Shared display/audio/EGL defaults |
| `src/loader/talos_strutil.c` / `.h` | CREATE | Shared bounded-string/LE helpers |
| `src/loader/talos_runtime_internal.h` | CREATE | Runtime context, stage enum, prepare/init/run/shutdown |
| `src/loader/talos_runtime.c` | CREATE | Config/APK preparation, staged init, LIFO teardown, watchdog |
| `src/jni/jni_vm_common.hpp` / `.cpp` | CREATE | Shared M1/M2 jnivm::VM construction/destruction |
| `src/jni/android_classes_m2_internal.hpp` | CREATE | Shared helpers/state access for split translation units |
| `src/jni/java_lang_m2.cpp` | CREATE | Java/lang/util classes and hooks moved from monolith |
| `src/jni/android_framework_m2.cpp` | CREATE | Android framework classes and hooks moved from monolith |
| `src/jni/android_unity_m2.cpp` | CREATE | Unity/Mojang classes, hooks and getters moved from monolith |
| `tests/test_util.h` | CREATE | Shared `TEST_CHECK`, temp-dir helpers |
| `tests/test_cli.cpp` | CREATE | CLI parser unit tests |
| `tests/test_loader_lifetime.cpp` | CREATE | Finalizer/atexit/unload contract tests |
| `tests/test_m2_state.cpp` | CREATE | Full reset and stale-global tests |
| `src/loader/talos_app.c` | UPDATE | Thin orchestration over CLI + runtime context |
| `src/jni/android_classes_m2.cpp` | UPDATE | Complete reset, remove stale statics, split by responsibility |
| `src/jni/jni_bridge_m2.cpp` | UPDATE | Use shared VM helper; propagate hook registration result |
| `src/stubs/jni_bridge_m1.cpp` | UPDATE | Use shared VM helper |
| `src/loader/talos_config.c` / `.h` | UPDATE | Config-owned base dir; shared string helpers |
| `CMakeLists.txt` | UPDATE | New sources/targets; no change to existing link contracts |
| `tests/test_m2_boot.cpp`, `test_m3_graphics.cpp`, `test_m4_audio.cpp`, `test_m5_input.cpp`, `test_ndk_runtime.cpp`, `test_apk_config.cpp` | UPDATE | Use shared test helpers; clean temp dirs; remove unused includes |
| `README.md` | UPDATE | Correct relocation/TLS support claim |

## NOT Building

- No Rust rewrite or language migration.
- No full ZIP64 support; only streaming the existing 32-bit ZIP path.
- No full M2/M3 EGL backend merger. Phase 6 shares constants and creates a backend seam; merging the simulated M2 table with the live surfaceless M3 backend remains a separate follow-up plan.
- No changes under `third_party/libjnivm`.
- No new game features, SDLActivity support, or runtime modes.
- No removal of `talos_game_profile_t` callbacks or existing CLI flags.
- No embedding ABI promise for the dead APIs being removed; removal is intentional.

---

## Step-by-Step Tasks

### Phase 1 — Test integrity and dead-code removal (start here)

#### Task 1.1: Make ABI assertions release-safe
- **ACTION**: Re-enable the `tests/test_m1_abi.c` assertion suite even when CMake passes `-DNDEBUG`.
- **IMPLEMENT**: At the top of [tests/test_m1_abi.c](file:///Volumes/Files/Programming/android-to-arm-linux/tests/test_m1_abi.c), before `#include <assert.h>`, add:
```c
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
```
Keep all 116 `assert(...)` calls unchanged; do not replace side-effecting asserts with no-ops.
- **MIRROR**: Existing flat `main()`/named-test structure at `test_m1_abi.c:332`.
- **IMPORTS**: None.
- **GOTCHA**: `#undef NDEBUG` must appear before `<assert.h>`; CMake `flags.make` currently shows `-O3 -DNDEBUG`. Do not remove `NDEBUG` globally for production targets.
- **VALIDATE**: Configure a Release build and run `talos_abi_tests`; confirm the same `[PASS]` lines print and ctest passes.

#### Task 1.2: Remove confirmed dead code and write-only state
- **ACTION**: Delete the dead APIs, wrappers, write-only fields, and dead macros identified in the review.
- **IMPLEMENT**:
  - Delete `jni_get_orig_hardfp_interface` from `src/jni/jni_softfp_hooks.cpp:161` and `.h:11`.
  - Delete aliases `talos_jni_send_unity_message`, `talos_jni_find_registered_native`, `talos_jni_get_activity`, and inline `talos_jni_str_or` from `include/loader/talos_jni_ext.hpp:24-32` and `src/jni/android_classes_m2.cpp:2556-2568`.
  - Delete `jni_m2_request_quit` (`m2_runtime.h:139`, `jni_bridge_m2.cpp:316`), `m5_input_set_display_size` / `m5_input_reset_stats` (`m5_input.h:86,105`, `sdl2_input_m5.c:585,781`).
  - Delete lookup wrappers `jni_bridge_dump_classes`, `egl_m1_lookup`, `ndk_m1_lookup`, `softfp_math_lookup`; keep `*_get_entries` tables.
  - Delete `hook_arm`, `hook_thumb`, `hook_addr` (`so_util.h:88-90`, `so_util.c:583-619`); they are an unused detour trio with no in-tree callers.
  - Delete `m4_audio_stats_t.bytes_queued` and its write at `opensl_sdl2_m4.c:892`.
  - Delete dead macros: `ZIP_EOCD_SIG`, unused M2/M3 EGL/GL constants, five unused `SL_*` constants, `M5_GAMEPAD_SOURCES`; keep `fini_*` fields because Phase 4 will use them.
  - Remove the unused includes listed in the review from implementation and test files (at minimum: `bionic_pthread.c:10`, `egl_gles_headless_m2.c:6-7`, `egl_stubs_m1.c:4`, `dynlib_table.c:7,9`, `so_util.c:5,12`, `egl_gles_m3.c:6,11`, `bionic_net_misc.c:14`, and the test includes called out in the plan).
- **MIRROR**: No new pattern; use existing deletion style (remove declaration, definition, and any now-empty guard/block together).
- **IMPORTS**: None.
- **GOTCHA**: Do not remove `abi_ldivmod_c` (called from assembly), `JNI_DEBUG` branches (live through libjnivm), exported ABI shims, or `fini_*` fields. Verify with `grep -R` for each removed symbol; the build must fail if a live caller remains.
- **VALIDATE**: Project tree-wide grep returns only intentional documentation/tests references; Release build has zero project warnings; ctest 7/7.

#### Task 1.3: Consolidate test harness helpers and fix temp-dir leaks
- **ACTION**: Create one shared C++ test utility header and use it across the five C++ suites.
- **IMPLEMENT**: Create `tests/test_util.h` with include guards, `<cstdio>`, `<cstdlib>`, `<cstring>`, `<ftw.h>`, `<sys/stat.h>`, `<unistd.h>`, and exactly these helpers:
  - `TEST_CHECK(cond)` copied verbatim from `test_m2_boot.cpp:21-28`.
  - `rm_nftw_cb`, `rm_rf_dir`, `make_temp_dir` copied from `test_m2_boot.cpp:31-44`.
  Then remove duplicates from `test_m2_boot.cpp`, `test_m3_graphics.cpp`, `test_m4_audio.cpp`, `test_m5_input.cpp`, `test_ndk_runtime.cpp`, and `test_apk_config.cpp`; include `"test_util.h"` instead.
  In `test_ndk_runtime.cpp`, track every created `/tmp/talos_ndk_test_*` directory and call `rm_rf_dir` before `main` returns, including on failure paths where practical.
- **MIRROR**: `TEST_STRUCTURE` and temp-dir pattern above.
- **IMPORTS**: Add `"test_util.h"` after the loader headers in each test.
- **GOTCHA**: `test_m1_abi.c` is C11; do not include the C++ helper header there. Keep `TEST_CHECK` behavior fatal (`abort`) so failures remain visible.
- **VALIDATE**: Build all test targets; ctest 7/7; run `find /tmp -maxdepth 1 -name 'talos_*_test_*'` before/after `talos_ndk_tests` and confirm no new leftovers.

#### Task 1.4: Correct documentation drift
- **ACTION**: Update the README loader claim that currently promises `REL`/`RELA` + TLS.
- **IMPLEMENT**: Replace the line at `README.md:9` with an accurate statement: supported relocations are `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_GLOB_DAT`, `R_ARM_JUMP_SLOT`; `R_ARM_IRELATIVE` is rejected; TLS is not supported.
- **MIRROR**: Existing README bullet style.
- **IMPORTS**: None.
- **GOTCHA**: Do not describe planned Phase 6 work as already implemented.
- **VALIDATE**: `grep -n 'REL\|RELA\|TLS\|IRELATIVE' README.md` matches the loader behavior in `src/loader/so_util.c:388-402`.

---

### Phase 2 — Extract a pure CLI parser

#### Task 2.1: Define the CLI options contract
- **ACTION**: Create `include/loader/talos_cli.h` with a copyable-in-place options struct and parser status.
- **IMPLEMENT**:
```c
typedef enum {
    TALOS_CLI_OK = 0,
    TALOS_CLI_HELP = 1,
    TALOS_CLI_ERROR = -1
} talos_cli_status_t;

typedef struct {
    m2_config_t          m2;
    m3_graphics_config_t m3;
    m4_audio_config_t    m4;
    m5_input_config_t    m5;
    m2_device_profile_t  device;
    int                  use_m2, use_m3, use_m4, use_m5;
    int                  disable_input;
    int                  force_m1_only;
    int                  input_is_libdir;
    const char          *cli_libs[TALOS_MAX_MODULES];
    size_t               cli_lib_count;
    const char          *config_path;
    const char          *generate_config_path;
    const char          *apk_path_positional;
    const char          *ini_path_positional;
} talos_cli_options_t;

void talos_cli_options_init(talos_cli_options_t *opts,
                            const talos_game_profile_t *profile);
talos_cli_status_t talos_cli_parse(talos_cli_options_t *opts,
                                   int argc, char **argv,
                                   const talos_game_profile_t *profile);
```
`talos_cli_options_init` must set defaults currently in `talos_run_cli:289-333`: `data_dir="./savedata"`, frames 5, width/height/DPI/GLEs, `M3_BACKEND_AUTO`, 44100/2/512 audio, M5 deadzone/right-stick/controller name, and `m2.device_profile = &opts->device`.
- **MIRROR**: `NAMING_CONVENTION` and `talos_game_profile_t` field layout.
- **IMPORTS**: `"loader/talos_app.h"` and the M2–M5 headers.
- **GOTCHA**: `m2.device_profile` points inside the same struct; never copy a `talos_cli_options_t` by value. Pass it by pointer and keep it alive for the entire run. Defaults must use the same values as the current code (480x320, 44100, 512) until Phase 6 replaces them with shared constants.
- **VALIDATE**: Compile-only check of the header in both C and C++ test translation units; no behavior change yet.

#### Task 2.2: Move the argv parser into `src/loader/talos_cli.c`
- **ACTION**: Extract the complete `for (int i = 1; i < argc; i++)` loop from `talos_run_cli` into `talos_cli_parse`.
- **IMPLEMENT**: Move all branches currently at `talos_app.c:344-524` in the same order, replacing local variables with `opts->use_m2`, `opts->m2.frames`, `opts->m3.width`, `opts->m4.backend`, `opts->m5.stick_deadzone`, `opts->cli_libs`, etc. Preserve:
  - `--m2` clears M3/M4/M5; `--m3/--m4/--m5` enable M2/M3 and conditionally M4/M5.
  - `--m1-only` clears all and sets `force_m1_only`.
  - `--m2-frames=` and `--m3-frames=` prefixes.
  - `--lib` overflow check at `TALOS_MAX_MODULES`.
  - `--deadzone` validation `[0.0, 0.5]`.
  - `--rstick` accepts only `rx_ry` or `z_rz`.
  - `--audio` accepts only `auto`, `live`, `dummy`, `none`.
  - Profile `on_parse_arg`: call after built-ins are exhausted; `>0` consumes, `0` means unknown, `<0` fails.
  - Positional `.apk`, `.ini` (case-insensitive suffix) and directory inputs.
  - `-h`/`--help` returns `TALOS_CLI_HELP` without printing; caller prints usage.
- **MIRROR**: `CLI_ARG_PARSING` and `ERROR_HANDLING`.
- **IMPORTS**: `"loader/talos_cli.h"`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<math.h>` if needed for `strtof`.
- **GOTCHA**: Do not normalize flags into an unordered struct; the current behavior is order-sensitive. Keep `print_usage` in `talos_app.c`; parser must not print help text. Return `TALOS_CLI_ERROR` on all current `return 1` paths with the same stderr messages.
- **VALIDATE**: `tests/test_cli.cpp` passes all cases in Task 2.3; a manual `talos-loader --m1-only --help` still exits 0 and prints usage.

#### Task 2.3: Adapt `talos_run_cli` and add CLI unit tests
- **ACTION**: Make `talos_run_cli` a thin adapter over `talos_cli_options_init` / `talos_cli_parse` without changing runtime behavior.
- **IMPLEMENT**: At the start of `talos_run_cli`, replace the defaults and parsing block with:
```c
talos_cli_options_t opts;
talos_cli_options_init(&opts, profile);
talos_cli_status_t st = talos_cli_parse(&opts, argc, argv, profile);
if (st == TALOS_CLI_HELP) { print_usage(argv[0], profile); return 0; }
if (st != TALOS_CLI_OK) return 1;
```
Then replace local `cfg`, `m3_cfg`, `m4_cfg`, `m5_cfg`, flag names and `cli_libs` with references to `opts.*`. Keep `print_usage` and all runtime logic unchanged for this task.
Create `tests/test_cli.cpp` with `"test_util.h"` and `"loader/talos_cli.h"`, tests:
- default values: dimensions 480x320, audio 44100/2/512, all modes off.
- `--m2` clears M3/M4/M5; `--m3` sets M2/M3/M4/M5; `--m1-only` clears all + force flag.
- `--m2-frames=2`, `--width`, `--height`, `--dpi`, `--frames`.
- `--lib` up to max and overflow returns error.
- positional `.apk`, `.ini`, directory classification.
- invalid `--rstick`, `--audio`, `--deadzone` return error.
- help returns `TALOS_CLI_HELP`.
Add a CMake target mirroring `talos_runtime_tests` but linking `talos_app`; also add `add_test(NAME talos_cli_tests ...)`.
- **MIRROR**: `TEST_STRUCTURE` and `CMAKE_TEST_TARGET`.
- **IMPORTS**: `#include "test_util.h"`, `"loader/talos_cli.h"` in the test; CMake `target_link_libraries(talos_cli_tests PRIVATE talos_app)`.
- **GOTCHA**: If `opts` is copied into a helper, `opts.m2.device_profile` will dangle. Keep it on the `talos_run_cli` stack and pass `&opts`. Do not add CLI tests that need real APK/assets; parser tests must be asset-free.
- **VALIDATE**: `talos_cli_tests` passes; existing 7 suites remain green; `talos-loader --help` output unchanged.

---

### Phase 3 — Runtime context, staged init, LIFO teardown

#### Task 3.1: Create the runtime context and config/APK preparation
- **ACTION**: Move INI loading, profile/CLI merge, APK inspection/extraction, OBB discovery, DT_NEEDED sort, and derived lib selection into one owned context.
- **IMPLEMENT**: Add `src/loader/talos_runtime_internal.h` and `src/loader/talos_runtime.c`:
```c
typedef enum {
    TALOS_STAGE_NONE = 0,
    TALOS_STAGE_M3   = 1u << 0,
    TALOS_STAGE_M4   = 1u << 1,
    TALOS_STAGE_M5   = 1u << 2,
    TALOS_STAGE_JNI  = 1u << 3
} talos_runtime_stage_t;

typedef struct {
    const talos_cli_options_t   *opts;
    const talos_game_profile_t *profile;
    talos_config_t              tcfg;
    int                         tcfg_loaded;
    const char                 *merged_deny[128];
    size_t                      merged_deny_count;
    m2_unity_setting_t          merged_settings[128];
    size_t                      merged_settings_count;
    apk_manifest_info_t         manifest;
    char                        extracted_lib_dir[512];
    char                        discovered_libs[TALOS_MAX_MODULES][128];
    size_t                      discovered_lib_count;
    char                        sidecar_ini[512];
    char                        obb_storage[512];
    const char                 *lib_names[TALOS_MAX_MODULES];
    char                        mod_paths[TALOS_MAX_MODULES][512];
    size_t                      lib_count;
    so_module                   mods[TALOS_MAX_MODULES];
    unsigned                    stages;
} talos_runtime_ctx_t;

int  talos_runtime_prepare(talos_runtime_ctx_t *ctx, const talos_cli_options_t *opts,
                           const talos_game_profile_t *profile);
int  talos_runtime_run(talos_runtime_ctx_t *ctx);
void talos_runtime_shutdown(talos_runtime_ctx_t *ctx);
```
Move the existing blocks at `talos_app.c:526-772` into `talos_runtime_prepare` with the same order and `[CFG]`/`[APK]` messages. Move `cfg` fields onto `opts->m2` or a local `m2_config_t` stored in the context; do not introduce a second copy of paths.
- **MIRROR**: `NAMING_CONVENTION` and existing `[CFG]`/`[APK]` logging.
- **IMPORTS**: `"loader/talos_cli.h"`, `"loader/talos_app.h"`, `"loader/apk_inspect.h"`, `"loader/talos_config.h"`, `"loader/so_util.h"`.
- **GOTCHA**: Current stack arrays `merged_deny`/`merged_settings` are referenced by `cfg` after parsing; putting them in the context fixes their lifetime. Preserve profile-first then INI append order. Keep `data_dir` default `"./savedata"` and sidecar INI detection rules (`<apk>.ini`, then `<apk_dir>/talos.ini`). Do not remove `g_cfg_base_dir` yet; Phase 6 owns that.
- **VALIDATE**: `talos_runtime_prepare` returns 1 on the same failures as current code; CLI smoke run of `.ini` positional input still prints `[CFG] Loaded` and cache hit/miss messages.

#### Task 3.2: Stage the subsystem init and make shutdown strictly LIFO
- **ACTION**: Replace the inline M3/M4/M5/JNI init and manual rollback branches with a stage table and one unwind function.
- **IMPLEMENT**: Implement `talos_runtime_init` inside `talos_runtime.c`:
  - Init order: M3 graphics → M3 dynlib registration → M4 audio → M5 input → JNI (`jni_m2_init` or `jni_bridge_init`) → EGL registration for non-M2.
  - After each successful init, OR the stage bit into `ctx->stages`.
  - On any failure, call `talos_runtime_shutdown(ctx)` and return the current exit code (1).
  - `talos_runtime_shutdown` must always unwind every initialized stage in reverse: JNI → M5 → M4 → M3, then loaded modules in reverse index order, then free config. Remove the `if (use_m2 && !talos_native_activity_did_exit())` early-return from `cleanup_all:126-138`.
  - Keep `jni_m2_shutdown` vs `jni_bridge_shutdown` selection based on `use_m2`.
- **MIRROR**: Current init sequence at `talos_app.c:775-840`; preserve exactly the nesting of setter assignments (`cfg.on_frame_poll`, input callbacks, `ndk_native_window_set_size`, etc.).
- **IMPORTS**: M2–M5 headers already included by `talos_runtime_internal.h`.
- **GOTCHA**: The current init failure paths call only a subset of shutdowns (for example, M3 failure returns without touching M4/M5 because they are uninitialized). The stage bits make this safe: never call a shutdown for an unset stage. `jni_m2_init` itself calls `jni_m2_shutdown` at entry; keep that behavior until Phase 5. Do not reorder module `DT_INIT` execution relative to JNI init.
- **VALIDATE**: Force each failure with a smoke command (invalid M3 backend, `--no-audio`/bad audio, invalid controller DB, missing lib) and confirm no double-shutdown or hang; ctest 7/7.

#### Task 3.3: Replace the watchdog globals with a stable snapshot and remove `_exit` from the library
- **ACTION**: Make the SIGALRM handler read only immutable snapshot data, disarm before unload, and return normally from `talos_run_cli`.
- **IMPLEMENT**:
  - Add to `talos_runtime.c`:
```c
typedef struct {
    uintptr_t base;
    uintptr_t end;
    char      name[64];
} talos_watchdog_range_t;

static volatile sig_atomic_t g_wd_range_count;
static talos_watchdog_range_t g_wd_ranges[TALOS_MAX_MODULES];
```
  - Copy ranges from `ctx->mods` only after each module is loaded; set `g_wd_range_count` last. Handler iterates `g_wd_ranges`, not `so_module` objects.
  - Disarm (`alarm(0)`) before `talos_runtime_shutdown`; zero the count before unmapping.
  - Keep `SO_WATCHDOG` / `SO_WATCHDOG_MAPS` behavior and PC/LR/SP output, but use the snapshot for module name/bounds. Keep `_exit(124)` only inside the watchdog handler (async-signal-safe termination).
  - At the end of `talos_run_cli`, call `talos_runtime_shutdown`, flush trace/config, and return `rc`. Delete the `_exit(rc)` block at `talos_app.c:944-950`. If the NativeActivity path needs a process-boundary exit to avoid hanging on guest threads, add it in `src/main.c` only after `talos_run_cli` returns, with a comment explaining the distinction.
- **MIRROR**: Existing handler diagnostics and `SO_WATCHDOG` parsing at `talos_app.c:852-866`.
- **IMPORTS**: `<signal.h>`, `<unistd.h>`, `<ucontext.h>` in `talos_runtime.c`; no new public header.
- **GOTCHA**: Do not let the handler dereference `ctx` (it may be on an unmapped stack during teardown). The snapshot must contain all values the handler needs. Do not remove the watchdog’s `_exit(124)`; that is the one intentionally async-signal-safe path. `alarm(0)` must happen before `so_unload`.
- **VALIDATE**: `SO_WATCHDOG=1` run still prints `[WATCHDOG]` and exits 124; a normal run returns through `main` (no `_exit`); ctest 7/7.

#### Task 3.4: Add CLI/lifecycle smoke coverage
- **ACTION**: Register asset-free CTest coverage for the new parser and CLI boundary.
- **IMPLEMENT**: In `CMakeLists.txt`, under `TALOS_BUILD_CLI`, add:
```cmake
add_test(NAME talos_cli_help COMMAND talos-loader --help)
add_test(NAME talos_cli_bad_flag COMMAND talos-loader --definitely-not-a-flag)
set_tests_properties(talos_cli_bad_flag PROPERTIES WILL_FAIL TRUE)
```
If `talos_runtime_prepare` can be exercised without assets, add a `tests/test_runtime_prepare.cpp` case for sidecar INI detection and APK-missing error using `mkdtemp`; otherwise keep this phase to the CLI tests and rely on the existing APK/config suite.
- **MIRROR**: `CMAKE_TEST_TARGET` and `TEST_STRUCTURE`.
- **IMPORTS**: `add_test` already available after `enable_testing()`.
- **GOTCHA**: Do not add tests that require a real game APK/OBB or a live GPU. The help test must not depend on working directory; use command name resolution from the build directory.
- **VALIDATE**: `ctest -R 'talos_cli_help|talos_cli_bad_flag'` passes; full ctest 7/7 + new tests.

---

### Phase 4 — Loader lifetime and safe unload

#### Task 4.1: Run ELF finalizers before unmapping
- **ACTION**: Implement `so_run_fini(so_module *mod)` and call it from `so_unload` before `munmap`.
- **IMPLEMENT**: Add to `so_util.c`:
```c
void so_run_fini(so_module *mod) {
    if (!mod) return;
    if (mod->fini_array) {
        for (size_t i = mod->fini_array_count; i > 0; i--) {
            void (*fn)(void) = (void (*)(void))mod->fini_array[i - 1];
            if (fn) fn();
        }
    }
    if (mod->fini_func) mod->fini_func();
}
```
Call it first in `so_unload`, before `unregister_module`/`munmap`. Keep the existing `fini_func`/`fini_array` fields and `DT_FINI` parsing at `so_util.c:334-345`; they are no longer dead.
- **MIRROR**: `UNLOAD_ANTIPATTERN` replaced with the standard ELF finalization order.
- **IMPORTS**: `<stddef.h>` already included.
- **GOTCHA**: `fini_array` entries are guest function pointers; no arguments means the softfp/hardfp calling convention is irrelevant. Run array entries in reverse, then `DT_FINI`. Do not run finalizers twice; `so_unload` must be idempotent after `memset(mod, 0, ...)`.
- **VALIDATE**: `tests/test_loader_lifetime.cpp` records order; a second `so_unload` on a zeroed module does nothing.

#### Task 4.2: Purge DSO-scoped `__cxa_atexit` entries before unmapping
- **ACTION**: Add a range-aware finalize/purge API and call it from `so_unload`.
- **IMPLEMENT**: In `bionic_dl_unwind.c`, add:
```c
ABI_HIDDEN int abi_cxa_atexit_purge_range(uintptr_t lo, uintptr_t hi);
```
Implementation: lock `g_cxa_mtx`; walk entries backwards; for each active entry, call it if `(uintptr_t)e->dso_handle` or `(uintptr_t)e->func` is in `[lo, hi)`, then mark inactive; compact the live entries afterward so repeated load/unload cannot exhaust `MAX_CXA_ATEXIT`. Expose the declaration in `include/loader/abi_functions.h`. `so_unload` calls it with `[load_base + min_vaddr, load_base + min_vaddr + map_size)` before `munmap`.
- **MIRROR**: Existing per-DSO `abi___cxa_finalize` loop at `bionic_dl_unwind.c:335-349`.
- **IMPORTS**: `<stdint.h>` already available; add declaration to the ABI header.
- **GOTCHA**: Call destructors before unmapping; never call an entry after `munmap`. Some guest handles may be NULL or outside the module; ignore those for the range purge. Do not run the whole global finalize list here. Keep the existing exact-handle `abi___cxa_finalize` behavior.
- **VALIDATE**: `tests/test_loader_lifetime.cpp` registers in-range and out-of-range fake destructors; only in-range runs once, and the array compacts.

#### Task 4.3: Add GC/interposer/thread shutdown contracts
- **ACTION**: Ensure no process-wide guest state survives runtime shutdown.
- **IMPLEMENT**:
  - Add `void gc_bridge_shutdown(void)` in `gc_bridge.c` and declare it in `m2_runtime.h`: lock `g_gc_mtx`, clear all function pointers, flags, and call `abi_dlsym_clear_interposers()`; leave `g_cxa` entries to the loader purge.
  - Call `gc_bridge_shutdown()` from `talos_runtime_shutdown` before unmapping modules.
  - Add `size_t abi_pthread_active_guest_count(void)` (or equivalent) to `bionic_pthread.c`/`abi_functions.h`; in `talos_runtime_shutdown`, log a warning if non-zero before `so_unload`, but do not clear live slots. Add `void abi_pthread_reset_registry(void)` only for tests/after all guest threads have joined.
  - Keep `abi_dlsym_clear_interposers()` in `jni_m2_shutdown`; document that M2 owns the interposer registry.
- **MIRROR**: Existing `abi_dlsym_clear_interposers` locking and `m2_runtime_reset_state` style.
- **IMPORTS**: `loader/abi_functions.h` from `gc_bridge.c`.
- **GOTCHA**: Clearing interposers while a guest thread is inside `dlsym` can race; do it only after the VM/guest code is stopped. Do not reset thread slots that may still be referenced by running guest threads. `so_unload` itself must not call `abi_pthread_reset_registry` unconditionally.
- **VALIDATE**: `test_loader_lifetime` calls `gc_bridge_shutdown` with no init and expects no crash; ctest 7/7.

#### Task 4.4: Add loader lifetime tests
- **ACTION**: Create `tests/test_loader_lifetime.cpp` linked to `talos_loader`.
- **IMPLEMENT**: Use `"test_util.h"` and `"loader/so_util.h"` / `"loader/abi_functions.h"`. Tests:
  1. Build a local `so_module m = {}` with a local `uintptr_t fini[3]` containing three functions that append to an order array; call `so_unload(&m)` with zero `load_base`/`map_size`; expect reverse order `3,2,1`.
  2. Register two fake `abi___cxa_atexit` entries: one with a fake/real local function and a `dso_handle` inside `[0x1000,0x2000)`, one outside; call `abi_cxa_atexit_purge_range(0x1000,0x2000)`; expect only the in-range function runs, and a second purge runs nothing.
  3. `m2_runtime_reset_state()` after manually setting `build_sdk_int` (see Phase 5) is covered by `test_m2_state.cpp`.
Add CMake target `talos_loader_lifetime_tests` with `talos_loader` link and standard `-static-libstdc++ -static-libgcc` link options, plus `add_test`.
- **MIRROR**: `CMAKE_TEST_TARGET` and `TEST_STRUCTURE`.
- **IMPORTS**: `#include "loader/so_util.h"` and `"loader/abi_functions.h"`; C++ `<cstdint>`, `<cstdio>`.
- **GOTCHA**: Do not create a real shared library fixture; the point is to test the contract without mapping guest ELF. Do not call `so_unload` on a module with `load_base != 0` and `map_size > 0` in this test, because the test has no mapped ELF.
- **VALIDATE**: Test passes in Release and Debug; `ctest -R talos_loader_lifetime_tests`.

#### Task 4.5 (conditional): Hash the dynlib lookup table
- **ACTION**: Replace the linear `talos_lookup_dynlib` scan with a hash index while preserving the public table accessor.
- **IMPLEMENT**: In `dynlib_table.c`, keep `g_combined_dynlib[1536]` and `g_combined_count`; add a fixed open-addressed index `uint32_t g_hash_slots[3072]` plus a used bitmap, rebuilt under `g_dynlib_mtx` whenever `g_combined_count` changes. Use FNV-1a over the symbol name; on collision, linear-probe. `talos_get_dynlib` still returns the contiguous array/count.
- **MIRROR**: Existing locking in `talos_dynlib_register` / `talos_get_dynlib`.
- **IMPORTS**: `<stdint.h>`, `<string.h>`.
- **GOTCHA**: `talos_get_dynlib` returns a pointer into a static array; keep append-only semantics and never reorder entries. Rebuild the hash after every `pthread_once` initialization and every `talos_dynlib_register`. Skip this task if the profile shows lookup is not hot; it is not required for correctness.
- **VALIDATE**: All suites pass; add a small unit test that registers/overrides a symbol and looks it up repeatedly with the same result.

---

### Phase 5 — M2 state ownership and JNI structure

#### Task 5.1: Complete `M2RuntimeState` reset
- **ACTION**: Remove/reset stale process-wide M2 values and add a regression test.
- **IMPLEMENT**:
  - Delete `static jint g_build_sdk_int = 23;` at `android_classes_m2.cpp:1411`; use `m2_runtime_state().build_sdk_int` in the Build.VERSION hook. `m2_runtime_reset_state` already resets `s.build_sdk_int = 23`.
  - Audit `reset_m2_class_globals` against every static global at `android_classes_m2.cpp:1373-1427`; ensure all `shared_ptr` strings are `.reset()` and every scalar that changes per-run is restored.
  - Make `m2_runtime_reset_state()` clear `lib_dir`, `apk_path`, `obb_path`, `data_dir`, `assets_dir`, and derived dirs, or explicitly document that path fields are set only by `jni_m2_init` and must not be reused. The preferred fix is to clear them so a failed init cannot leak stale paths into the next run.
  - Create `tests/test_m2_state.cpp` that includes `jni/android_classes_m2.hpp`, sets state fields and `m2_runtime_state().build_sdk_int = 99`, calls `m2_runtime_reset_state()`, and asserts all defaults (package, activity, version, 480x320x160, build_sdk_int 23, empty settings/denies, null activity/player, cleared prefs). Add CMake target linked to `talos_runtime`.
- **MIRROR**: `M2_STATE_RESET`.
- **IMPORTS**: `#include "jni/android_classes_m2.hpp"`, `"test_util.h"`.
- **GOTCHA**: `M2RuntimeState` is a C++ type in a `.hpp`; do not expose it through a C header. `m2_runtime_reset_state` is called from `jni_m2_shutdown`; make it safe when called before init. Do not reset mutexes by assignment; clear containers under their locks as the current code does.
- **VALIDATE**: `test_m2_state` passes; `test_m2_boot` still passes after repeated `jni_m2_init`/`jni_m2_shutdown` cycles.

#### Task 5.2: Share the M1/M2 jnivm VM lifecycle
- **ACTION**: Factor identical `jnivm::VM` construction/destruction into one internal helper.
- **IMPLEMENT**: Create `src/jni/jni_vm_common.hpp/.cpp`:
```cpp
using JniVmHook = std::function<void(JNINativeInterface &)>;
std::unique_ptr<jnivm::VM> jni_vm_create(JniVmHook hook);
void jni_vm_destroy(std::unique_ptr<jnivm::VM> &vm);
```
`jni_vm_create` allocates `new jnivm::VM(true, false)`, calls `AddHook(std::move(hook))`, `initialize()`, and returns it. Replace `g_vm.reset(new ...)` in `jni_bridge_m1.cpp:11-16` and `g_m2_vm.reset(new ...)` in `jni_bridge_m2.cpp:263-266` with the helper; replace shutdown resets with `jni_vm_destroy`.
- **MIRROR**: Existing calls at `jni_bridge_m1.cpp:11-16` and `jni_bridge_m2.cpp:263-266`; libjnivm `AddHook(std::function<void(JNINativeInterface&)>&&)` at `third_party/libjnivm/include/jnivm/vm.h:53`.
- **IMPORTS**: `#include <jnivm.h>`, `<functional>`, `<memory>`.
- **GOTCHA**: `jni_m2_init` calls `jni_m2_shutdown()` at entry; keep that idempotent behavior. Do not share a VM instance between M1 and M2; share only the construction/destruction mechanism. `JNINativeInterface` must be included before the hook type.
- **VALIDATE**: `test_m2_boot` (M2 paths) and `test_m1_abi` (M1 bridge) pass; `jni_m2_init`/`shutdown` twice in a row is clean.

#### Task 5.3: Split `android_classes_m2.cpp` by responsibility (mechanical, no behavior change)
- **ACTION**: Break the 2,572-line translation unit into focused files while keeping registration order and behavior identical.
- **IMPLEMENT**:
  - Create `src/jni/android_classes_m2_internal.hpp` with the shared `make_jobj`/`make_jstr`, `init_static_strings`, `reset_m2_class_globals`, static-string declarations, and the class registration declarations needed across TUs. Move `M2RuntimeState` access remains in the public `.hpp`; do not change it.
  - Move Java/lang/util classes (current `:318-540`) plus `hook_java_lang_and_util` (`:1568-1779`) to `src/jni/java_lang_m2.cpp`.
  - Move Android framework classes (current `:542-1348`) plus `hook_android_framework` (`:1781-2197`) and `find_method_relaxed`/`find_field_relaxed` (`:2198-2298`) to `src/jni/android_framework_m2.cpp`.
  - Move Unity/Mojang classes (`:1349-1367`), `hook_unity_core` (`:2299-2426`), and getters (`:2427-2572`) to `src/jni/android_unity_m2.cpp`.
  - Keep `m2_register_all_classes` in `android_classes_m2.cpp` or move it to `android_unity_m2.cpp`; it must call the phase hook functions in the same order as today.
  - Add the new `.cpp` files to `TALOS_RUNTIME_SOURCES`/`talos_runtime` in `CMakeLists.txt`.
- **MIRROR**: Existing class/hook organization and `register_phase1_types` ordering at `android_classes_m2.cpp:1488-1567`.
- **IMPORTS**: `"jni/android_classes_m2_internal.hpp"` in each new TU; keep `"loader/talos_jni_ext.hpp"` where getters live.
- **GOTCHA**: This is mechanical; do not rename classes, reorder registration, change hook semantics, or move `M2RuntimeState` out of the `.cpp` yet. Static globals that are shared across the new TUs must be declared once in the internal header with `extern` and defined in one TU. Compile after each file move, not after all moves. `find_method_relaxed`/`find_field_relaxed` are used by framework/unity code; keep them internal and declared in the internal header.
- **VALIDATE**: `talos_runtime_tests`, `talos_ndk_tests`, `talos_graphics_tests`, `talos_input_tests`, and `talos_apk_config_tests` pass after each move; line count of the remaining `android_classes_m2.cpp` drops below ~800 lines (target, not a hard gate).

#### Task 5.4: Propagate JNI hook registration failures
- **ACTION**: Stop ignoring the result of `talos_jni_runtime_register_hooks`.
- **IMPLEMENT**: In `jni_bridge_m2.cpp:277-281`, capture:
```cpp
int installed = talos_jni_runtime_register_hooks(...);
if (installed < 0 || (size_t)installed != cfg->jni_hook_count) {
    std::fprintf(stderr, "[JNI-HOOK] WARN: installed %d of %zu configured hook(s)\n",
                 installed, cfg->jni_hook_count);
}
```
Return `-1` from `jni_m2_init` only if `installed < 0`; partial installs remain non-fatal so games still boot, matching current tolerant behavior.
- **MIRROR**: `ERROR_HANDLING` and `[JNI-HOOK]` logging.
- **IMPORTS**: None.
- **GOTCHA**: `talos_jni_runtime_register_hooks` returns an installed count, not a boolean; do not treat a positive partial count as success silently. Do not fail the whole launch for a missing optional hook.
- **VALIDATE**: Add a CLI/unit case with one valid and one invalid hook spec; expect a warning and successful boot; `test_apk_config` hook roundtrip still passes.

---

### Phase 6 — Shared defaults, utilities, config ownership, streaming ZIP, EGL seam

#### Task 6.1: Introduce shared defaults and remove duplicated magic numbers
- **ACTION**: Create `include/loader/talos_defaults.h` and replace duplicated 480x320, 44100, 512, and EGL sentinel values.
- **IMPLEMENT**: Define:
```c
#define TALOS_DEFAULT_WIDTH        480
#define TALOS_DEFAULT_HEIGHT       320
#define TALOS_DEFAULT_DPI          160
#define TALOS_DEFAULT_SAMPLE_RATE  44100
#define TALOS_DEFAULT_CHANNELS     2
#define TALOS_DEFAULT_BUFFER_FRAMES 512
#define TALOS_EGL_NONE             0x3038
#define TALOS_MAX_EGL_ATTRS        64
```
Use it in `talos_app.c`/`talos_cli.c`, `android_classes_m2.hpp`, `jni_bridge_m2.cpp`, `egl_gles_headless_m2.c`, `egl_gles_m3.c`, `sdl2_input_m5.c`, `ndk_stubs_m1.c`, and tests that assert defaults. Keep the existing library-name lists but move the shared Unity default list into one `talos_defaults.h` constant if it removes the duplication between `talos_app.c:274-278` and `bionic_dl_unwind.c:104-115` without altering order.
- **MIRROR**: Header guard and `#define` style in `include/loader/so_util.h:16-18`.
- **IMPORTS**: Include `"loader/talos_defaults.h"` where 480/320/44100/512/0x3038/64 currently appear.
- **GOTCHA**: Do not change any runtime default values; this is a pure symbolic replacement. Do not merge library-name lists with different semantics; only share the exact identical ordered Unity list.
- **VALIDATE**: All existing tests pass; grep for `480`, `320`, `44100`, `0x3038`, and literal `64` attr bounds in the touched files shows no remaining duplicated default uses (comments/tests may still cite the values).

#### Task 6.2: Add shared string/LE utilities and config-owned base dir
- **ACTION**: Deduplicate bounded-string/path/LE helpers and remove `g_cfg_base_dir`.
- **IMPLEMENT**:
  - Create `src/loader/talos_strutil.c` and `include/loader/talos_strutil.h` with `talos_strdup`, `talos_trim_inplace`, `talos_append_str`, `talos_read_le16`, `talos_read_le32`, `talos_join_path_bounded`.
  - Replace `cfg_strdup`/`trim_inplace`/`cfg_append_str` in `talos_config.c`, `axml_strdup`/`read_le32` in `apk_inspect.c`, `join_path_bounded` in `talos_app.c`, and `read_le16`/`read_le32` in `talos_zip.c` with the shared functions.
  - Add `char base_dir[1024]` to `talos_config_t`; set it in `talos_config_load` instead of the file-scope `g_cfg_base_dir`; pass `cfg` to `cfg_resolve_path` so `~/`, absolute, `./savedata`, and relative paths resolve identically. Remove `g_cfg_base_dir` and reset the field in `talos_config_free`.
  - In the Phase 3 runtime context, keep `merged_deny`/`merged_settings` there; do not allocate them on the stack again.
- **MIRROR**: Current bounded helpers at `talos_config.c:69-84`, `talos_zip.c:15-22`, `apk_inspect.c:48-55,65-92`; preserve exact truncation behavior.
- **IMPORTS**: `#include "loader/talos_strutil.h"` in the four loaders.
- **GOTCHA**: `cfg_resolve_path` currently special-cases `"./savedata"` and absolute paths; preserve those exceptions exactly. `g_cfg_base_dir` is process-global but config `base_dir` must be captured at load time; if two configs can be loaded in one process, this fixes a real bug. Do not change path semantics or `snprintf` truncation.
- **VALIDATE**: `test_apk_config` path tests and the `.ini` positional smoke test pass; grep confirms `g_cfg_base_dir` is gone.

#### Task 6.3: Stream compressed ZIP extraction
- **ACTION**: Remove the whole-entry compressed buffer from `talos_zip_extract_to_file`.
- **IMPLEMENT**: Replace the `malloc(entry->comp_size)`/`fread` block at `talos_zip.c:247-260` with:
```c
uint8_t cbuf[ZIP_CHUNK_SZ];
z_stream zs = {0};
zs.next_in = cbuf;
if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { fclose(out); return -1; }
uint32_t remaining = entry->comp_size;
int zr = Z_OK;
while (remaining > 0 && zr != Z_STREAM_END) {
    size_t want = remaining < sizeof(cbuf) ? remaining : sizeof(cbuf);
    size_t got = fread(cbuf, 1, want, zip->fp);
    if (got != want) { inflateEnd(&zs); fclose(out); return -1; }
    remaining -= (uint32_t)got;
    zs.next_in = cbuf;
    zs.avail_in = (uInt)got;
    while (zs.avail_in > 0) {
        zs.next_out = obuf;
        zs.avail_out = ZIP_CHUNK_SZ;
        zr = inflate(&zs, Z_NO_FLUSH);
        if (zr != Z_OK && zr != Z_STREAM_END) { ... cleanup ... }
        size_t produced = ZIP_CHUNK_SZ - zs.avail_out;
        if (produced && fwrite(obuf, 1, produced, out) != produced) { ... cleanup ... }
        if (zr == Z_STREAM_END) break;
    }
}
inflateEnd(&zs);
```
Keep the existing uncompressed path as-is; fix the misleading "streaming" comment.
- **MIRROR**: Existing uncompressed chunk loop at `talos_zip.c:247-260` and `ZIP_CHUNK_SZ` constant.
- **IMPORTS**: `<zlib.h>` already included.
- **GOTCHA**: The inner `avail_in` loop must not drop compressed bytes between `fread` chunks; stop only on `Z_STREAM_END`. Preserve the `chmod(dest_path, mode)` at the end. Do not change `talos_zip_read_entry`, which intentionally returns a complete buffer for metadata/AXML.
- **VALIDATE**: Add a synthetic deflated entry larger than `ZIP_CHUNK_SZ` in `test_apk_config.cpp`; extract to a temp file and compare the full decompressed contents; existing ZIP/APK tests pass.

#### Task 6.4: Create an EGL backend seam and share M1/M2/M3 constants (partial consolidation)
- **ACTION**: Reduce duplication without merging the live M3 backend into the simulated M2 table.
- **IMPLEMENT**:
  - Create `src/graphics/egl_common.h` with EGL attribute sentinel/limit constants, display defaults, and a small `typedef struct { const so_default_dynlib *(*get_entries)(size_t *); uintptr_t (*lookup)(const char *); void (*reset_counters)(void); }` backend descriptor.
  - Add `egl_m1_get_backend`, `egl_gles_m2_get_backend`, and `m3_graphics_get_backend` accessors that return descriptors for the existing tables. Do not move function bodies yet; this creates the seam.
  - Replace duplicated `0x3057`/`0x3056` width/height literals and 480/320 defaults with `talos_defaults.h` constants where they are defaults, not EGL protocol constants (keep protocol constants named locally if needed).
  - Remove the dead EGL constants identified in Phase 1; keep live ones.
- **MIRROR**: Existing `egl_m1_get_entries` (`egl_stubs_m1.c:97`), `egl_gles_m2_get_entries` (`egl_gles_headless_m2.c:1031`), `m3_graphics_get_dynlib_entries` (`egl_gles_m3.c:1853`).
- **IMPORTS**: `"loader/so_util.h"`, `"loader/talos_defaults.h"`.
- **GOTCHA**: Do not force M1 to use the M2 headless table; M1 intentionally checks a minimal EGL surface before JNI_OnLoad. Do not merge M3’s real GL calls with M2’s simulated return values in this plan. This task is a seam + constants dedup only; the full backend merger is a separate follow-up.
- **VALIDATE**: `test_m2_boot` headless EGL checks, `test_m3_graphics` live GL checks, and M1 ABI suite pass; grep shows no duplicated 480x320 defaults in the EGL files.

---

### Phase 7 — Verification, coverage, and documentation

#### Task 7.1: Add repeatable coverage commands
- **ACTION**: Document/encode the gcov workflow used for the architecture review.
- **IMPLEMENT**: Add a `tools/coverage.sh` shell script (or a `docs/testing.md` section if no scripts directory exists) that runs in the armhf Docker image:
```bash
cmake -B build-cov -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON \
  -DCMAKE_C_FLAGS="--coverage -O0" \
  -DCMAKE_CXX_FLAGS="--coverage -O0" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"
cmake --build build-cov --parallel 4
(cd build-cov && ctest --output-on-failure)
find build-cov -name '*.gcda' -printf '%h\n' | sort -u | while read d; do (cd "$d" && gcov *.gcda); done
```
Keep the script inside the Docker invocation pattern used by the project; do not add a new CI dependency.
- **MIRROR**: Existing README command style and CMake options.
- **IMPORTS**: None.
- **GOTCHA**: The container has `gcov` but no lcov/gcovr; do not require them. Exclude `third_party/` from any summary. Keep qemu parallelism at 4 or lower.
- **VALIDATE**: Script produces `.gcov` files and a summary that shows the Phase 1 assertion suite executing.

#### Task 7.2: Add regression coverage for new seams and run full validation
- **ACTION**: Ensure the new parser/lifecycle/loader/state APIs are covered and document final baseline.
- **IMPLEMENT**: Add/extend tests listed above:
  - `test_cli.cpp`: every flag class and order-sensitive transition.
  - `test_loader_lifetime.cpp`: fini order, atexit range purge, idempotent unload.
  - `test_m2_state.cpp`: full reset/defaults.
  - `test_apk_config.cpp`: large deflated ZIP entry.
  - `test_ndk_runtime.cpp`: temp-dir cleanup.
  Run the full Docker Release and Debug suites; record the final ctest count in the phase report.
- **MIRROR**: `TEST_STRUCTURE` and `CMAKE_TEST_TARGET`.
- **IMPORTS**: Per test as listed.
- **GOTCHA**: Do not mark the phase complete until both Release and Debug pass; Release is where the original ABI assertion bug appeared. Do not add asset/GPU-dependent tests.
- **VALIDATE**: All tests pass; no project warning; `git diff --check` clean.

#### Task 7.3: Update project notes and final report
- **ACTION**: Record the new architecture and remaining follow-ups.
- **IMPLEMENT**: Update `README.md` run/test sections and add a short `docs/architecture.md` note (or append to existing architecture docs) covering: CLI/context split, LIFO stages, unload contract, M2 state ownership, shared defaults. List the deferred items from **NOT Building** (full EGL backend merger, ZIP64, Rust migration).
- **MIRROR**: Existing README/docs structure.
- **IMPORTS**: None.
- **GOTCHA**: Do not document planned work as implemented; mark deferred items explicitly.
- **VALIDATE**: README commands exactly match the validated Docker commands.

---

## Testing Strategy

### Unit Tests

| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| ABI Release assertions | Release build, all `assert`s active | All `[PASS]` lines; no silent no-op | Yes — original bug |
| CLI defaults | `talos_cli_options_init(NULL)` | 480x320/DPI 160, 44100/2/512, all modes off | Yes |
| CLI mode transitions | `--m2`, then `--m3`, then `--m1-only` | Order-sensitive flags match current code | Yes |
| CLI positional inputs | `.apk`, `.ini`, directory | Correct classification | Yes |
| CLI invalid values | bad rstick/audio/deadzone, `--lib` overflow | Error status, stderr message | Yes |
| Loader finalizers | local `fini_array[3]` | reverse order 3,2,1 | Yes |
| Atexit range purge | in-range and out-of-range fake entries | only in-range runs once | Yes |
| M2 reset | mutated state then reset | defaults restored, stale `build_sdk_int` gone | Yes |
| ZIP streaming | deflated entry > chunk size | byte-identical extraction | Yes |
| Existing 7 suites | full ctest | 7/7 plus new tests | Regression |

### Edge Cases Checklist
- [ ] Release `-DNDEBUG` build still executes ABI assertions.
- [ ] Empty/invalid `--lib` overflow and missing value flags.
- [ ] `--m2` followed by `--m3`/`--m4`/`--m5` ordering.
- [ ] Profile `on_parse_arg` consumes 0, >0, <0 correctly.
- [ ] INI values override profile defaults; CLI overrides INI where current code does.
- [ ] APK sidecar INI detection and missing APK error path.
- [ ] Init failure at each stage unwinds only initialized stages.
- [ ] Watchdog disarms before module unmap; snapshot count updated last.
- [ ] DSO finalizers and atexit entries run before munmap.
- [ ] Repeated `jni_m2_init`/`jni_m2_shutdown` cycles leave no stale state.
- [ ] ZIP compressed input larger than `ZIP_CHUNK_SZ`.
- [ ] Temp directories removed after tests, including failure paths.

---

## Validation Commands

### Static Analysis
```bash
# Configure a clean Release build (host is armhf via QEMU)
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c 'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && \
           cmake --build build-armhf --parallel 4'
```
EXPECT: zero project warnings; only known third-party output if any.

### Unit Tests
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c 'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && \
           cmake --build build-armhf --parallel 4 && \
           (cd build-armhf && ctest --output-on-failure)'
```
EXPECT: all suites pass, including `talos_cli_tests`, `talos_loader_lifetime_tests`, `test_m2_state`, and the existing 7 suites. Release must execute the ABI assertions.

### Focused Tests
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c 'cmake --build build-armhf --parallel 4 --target talos_cli_tests talos_loader_lifetime_tests && \
           ./build-armhf/talos_cli_tests && \
           ./build-armhf/talos_loader_lifetime_tests'
```
EXPECT: `ALL TALOS ... PASSED`; no temp dirs left in `/tmp`.

### Debug / Coverage
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c 'cmake -B build-cov -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON \
             -DCMAKE_C_FLAGS="--coverage -O0" -DCMAKE_CXX_FLAGS="--coverage -O0" \
             -DCMAKE_EXE_LINKER_FLAGS="--coverage" && \
           cmake --build build-cov --parallel 4 && \
           (cd build-cov && ctest --output-on-failure)'
```
EXPECT: Debug ctest passes with assertions active; coverage baseline recorded.

### CLI Smoke Tests
```bash
./build-armhf/talos-loader --help
./build-armhf/talos-loader --definitely-not-a-flag; test $? -ne 0
```
EXPECT: help usage exits 0; invalid flag exits nonzero with a diagnostic. Existing APK/INI smoke commands from the previous plan must still behave identically.

### Manual Validation
- [ ] Run a cached `.ini` positional launch and confirm `[CFG] Loaded`, cache hit/miss, M1 PASS.
- [ ] Run `--generate-config /tmp/gen.ini --m2 --m2-frames=2` on a known APK and confirm the same hook trace.
- [ ] Run `SO_WATCHDOG=1` against the M1 smoke input and confirm `[WATCHDOG]` diagnostics plus exit 124.
- [ ] Confirm normal runs return through `main` (no `_exit` path in the library).

---

## Acceptance Criteria
- [ ] All Phase 1 tasks complete and Release `talos_abi_tests` executes assertions.
- [ ] Phase 2 CLI parser matches existing behavior; `talos_cli_tests` pass.
- [ ] Phase 3 runtime context has staged init and LIFO shutdown; no `_exit` in `talos_app.c`; watchdog reads a stable snapshot.
- [ ] Phase 4 `so_unload` runs finalizers/atexit purge; loader lifetime tests pass.
- [ ] Phase 5 complete M2 reset and hook-registration warning; M2 state tests pass.
- [ ] Phase 6 shared defaults/utilities, config-owned base dir, streaming ZIP, and EGL seam are complete; existing tests pass.
- [ ] Full Release and Debug ctest suites pass; zero project warnings.
- [ ] README claims match implemented relocation behavior.
- [ ] No files under `third_party/libjnivm` changed.
- [ ] No new game features or CLI behavior changes beyond documented shutdown semantics.

## Completion Checklist
- [ ] Code follows discovered naming/error/logging patterns.
- [ ] New C APIs use `0/-1` and `[TAG]` diagnostics.
- [ ] Tests use the shared `TEST_CHECK` harness and clean temp dirs.
- [ ] New defaults are named constants, not repeated literals.
- [ ] No `g_cfg_base_dir`, `merged_deny` stack alias, or `_exit` remains in the library path.
- [ ] All new sources are listed in CMake; no dead targets.
- [ ] No `third_party` edits; no unrelated scope additions.
- [ ] Plan is self-contained: implementer does not need to search the codebase for the listed patterns.

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| CLI extraction changes order-sensitive flag behavior | Medium | Medium | Copy branch order verbatim; `test_cli` covers transitions; compare help/usage output |
| LIFO teardown exposes existing hidden shutdown dependencies | Medium | High | Stage bits; unwind only initialized stages; smoke each failure path; keep `jni_m2_init` self-shutdown behavior |
| Removing `_exit` makes NativeActivity exit hang on guest threads | Medium | High | Keep full shutdown first; if needed, move process-boundary exit to `main.c` only; verify with m2 smoke |
| Finalizer/atexit purge calls code after unmap | Low | High | Run finalizers and purge before `munmap`; range-check both handle and function pointer; tests |
| File split changes static initialization/registration order | Medium | High | Mechanical move only; compile after each move; keep `m2_register_all_classes` order; run runtime/NDK/graphics/input suites |
| QEMU build slowness discourages full validation | High | Medium | Build only affected targets per task; full suite at phase gates; `--parallel 4` max |
| Streaming ZIP loop drops compressed bytes | Medium | High | Drain `avail_in` before next `fread`; large-entry regression test |
| Full EGL merger scope creep | High | High | Explicitly out of scope; Phase 6 is seam/constants only |

## Notes
- Treat Phase 1 as non-negotiable: without always-on ABI asserts, every later phase can appear green while executing nothing.
- All current CLI stdout/stderr strings and exit codes are part of the observable contract; the parser/context split must be behavior-preserving.
- Build/test only inside the existing `shadowgun-armhf-buster` Docker image; the host is not the target architecture.
- The architecture review measured 55.5% line / 36.2% branch coverage before this plan. Re-measure after Phase 6 for a fair baseline.
- The full EGL backend merger and ZIP64 support remain follow-up plans; do not silently expand this program to include them.
