# Talos Architecture

Talos is organized into modular static libraries and an umbrella `talos::core` CMake interface target.

## Library Dependency Stack

```text
+-------------------------------------------------------------------+
|                   Game Wrapper / talos-loader                     |
|         talos_game_profile_t + game hooks (C / C++)               |
+-------------------------------------------------------------------+
                                 |
                                 v
+-------------------------------------------------------------------+
|                        talos::app (talos_app.c)                   |
|        CLI flags, ELF module loading, lifecycle orchestration     |
+--------+-------------------+-------------------+------------------+
         |                   |                   |
         v                   v                   v
+----------------+  +-----------------+  +-----------------+
| talos::graphics|  |  talos::audio   |  |  talos::input   |
|  EGL/GLESv2/3  |  |  OpenSL ES 1.0  |  | GameController/ |
|  SDL2 / Mesa   |  |  -> SDL2 Audio  |  |  Key/MotionEvt  |
+--------+-------+  +--------+--------+  +--------+--------+
         |                   |                   |
         +-------------------+-------------------+
                             |
                             v
+-------------------------------------------------------------------+
|                   talos::runtime (M2 + libjnivm)                  |
|  Android framework Java classes, softfp JNI hooks, Boehm GC bridge|
+-------------------------------------------------------------------+
                             |
                             v
+-------------------------------------------------------------------+
|              talos::loader + talos_abi (-fvisibility=hidden)      |
|  ELF32 mmap loader, ARM relocations, Bionic-to-glibc ABI shims    |
+-------------------------------------------------------------------+
```

## Symbol Resolution Model

Guest Android `.so` binaries never link against host glibc symbols directly for translated APIs:

1. `talos_abi` is compiled with `-fvisibility=hidden` and defines `abi_*` wrappers so none leak into dynamic symbol exports.
2. `cmake/exports.list` restricts exported host dynamic symbols (including `__gnu_Unwind_Find_exidx` for C++ exception unwinding across loaded ELF objects).
3. `src/loader/dynlib_table.c` maps Android Bionic symbol names to `abi_*` host wrappers, POSIX/glibc functions, softfp math wrappers, and dynamic module tables (`talos_dynlib_register`).
4. `so_resolve(..., strict=1)` resolves every `UND` entry strictly at load time before `so_finalize_protections` and `so_initialize` run.

## Hardened Runtime Structure

- **CLI / runtime context split:** `src/loader/talos_cli.c` is a pure, unit-tested argv parser that fills `talos_cli_options_t` (order-sensitive mode flags preserved; `--help` returns `TALOS_CLI_HELP` and the caller prints usage). `src/loader/talos_runtime.c` owns preparation (`talos_runtime_prepare`: INI merge, APK inspection/extraction, OBB discovery, `DT_NEEDED` ordering), staged initialization, the run loop, and teardown through one `talos_runtime_ctx_t`. `src/loader/talos_app.c` is a thin adapter over both.
- **Control-profile layering:** `src/loader/talos_input_config.c` parses `[input.*]` sidecar INI sections into an `m5_control_profile_t`. `talos_runtime_prepare` allocates one heap-owned profile only when a wrapper default, a CLI control flag, or any `[input.*]` entry exists, layering wrapper `profile.control_profile` defaults -> CLI (`--cursor-hotkey`, `--accel-stick`) -> INI `[input.*]` (INI wins), and installs it through `opts->m5.control_profile`. During M5 init the runtime installs a frame-poll wrapper that mirrors `m5_input_get_cursor_state` into `m3_graphics_set_cursor`, and registers `m5_input_get_sensor_sample` as the M2 sensor callback and NDK sensor provider; shutdown clears the provider and cursor, then `m5_input_shutdown` runs, and the context frees the profile.
- **LIFO stage teardown:** initialized stages are tracked as bits (`TALOS_STAGE_M3`, `M4`, `M5`, `JNI`). On any init failure or normal return, `talos_runtime_shutdown` unwinds only initialized stages in reverse order (`JNI -> M5 -> M4 -> M3`), then (when guest code is stopped) calls `gc_bridge_shutdown`, unloads modules in reverse index order, and frees the config. If the NativeActivity guest thread is still alive after the destroy grace period, JNI teardown and module unmapping are skipped and `src/main.c` terminates the process with `_exit(rc)` once `talos_run_cli` returns; inside the library the only `_exit(124)` lives in the SIGALRM watchdog handler.
- **Diagnostics snapshot and crash reporter:** `src/loader/talos_runtime.c` publishes each loaded module into the immutable `g_wd_ranges` snapshot (`base`/`end`/`load_base`/`name` filled per module, count published last with a release store, via `talos_runtime_diag_publish_range`). The `SO_WATCHDOG` SIGALRM handler and the default-on fatal-signal handlers (`SIGSEGV`/`SIGBUS`/`SIGABRT`/`SIGILL`/`SIGFPE`, installed before guest init with a static 64 KiB alternate stack for the main thread; `TALOS_CRASH_REPORT=0` opts out) share the async-signal-safe `diag_dump_context` dump (`write()`-only helpers, no printf/malloc) and never dereference the runtime context. Fatal handlers print `[CRASH] ... fault=0x...`, then restore `SIG_DFL`, unblock and re-raise so the process still dies by signal and core dumps stay intact. The alarm is disarmed and the snapshot count zeroed before shutdown unmaps modules; `SO_WATCHDOG` / `SO_WATCHDOG_MAPS` output is unchanged, and `SO_WATCHDOG_MAPS` also appends `/proc/self/maps` to crash reports.
- **Unload contract:** `so_unload` runs `so_run_fini` (`DT_FINI_ARRAY` in reverse, then `DT_FINI`, only for modules that reached `so_initialize`), purges `__cxa_atexit` entries whose handle or function pointer lies inside the module mapping via `abi_cxa_atexit_purge_range` (the registry compacts so repeated load/unload cannot exhaust it), then `munmap`s. `gc_bridge_shutdown()` clears process-wide interposers; `abi_pthread_active_guest_count()` reports live guest threads for shutdown warnings without clearing slots still in use.
- **M2 state ownership:** `M2RuntimeState` is the single owner of per-run JNI/Android state (paths, display profile, `Build.*` fields, class globals, callbacks, SharedPreferences buckets). `m2_runtime_reset_state()` restores every field to defaults and clears containers under their locks; `jni_m2_shutdown` and entry to `jni_m2_init` route through it, and `Build.VERSION.SDK_INT` reads the state instead of a stale static.
- **Shared utilities and defaults:** `include/loader/talos_defaults.h` is the single source for display/audio/EGL defaults; `include/loader/talos_strutil.h` provides the bounded string/LE helpers shared by config, APK, and ZIP code; `talos_config_t` owns its `base_dir` instead of a process global; `include/graphics/egl_common.h` exposes backend descriptors (`egl_backend_desc_t` plus `*_get_backend` accessors) without merging the M2 and M3 implementations; compressed ZIP entries stream through fixed-size chunks.
- **Test integrity:** Release builds keep `tests/test_m1_abi.c` assertions active (`#undef NDEBUG` before `<assert.h>`), and `tools/coverage.sh` reproduces the gcov line/branch summary with `third_party/` excluded.

### Deferred Follow-ups

Explicitly out of scope for the architecture-hardening program:

- Full M2/M3 EGL backend merger (the descriptor seam and shared constants exist; the simulated M2 table and the live M3 surfaceless backend stay separate implementations).
- ZIP64 archive support (only the existing 32-bit ZIP path streams compressed entries).
- Rust rewrite or language migration.

## Extension Points for Game Repositories

`talos_game_profile_t` (`include/loader/talos_app.h`) and `m2_config_t` (`include/loader/m2_runtime.h`) provide:

- **App identity & package path redirection:** `package_name`, `activity_class`, `version_code`, `version_name`, `abi_set_package_name`.
- **Hardware / Android `Build.*` profile:** `m2_device_profile_t` and `abi_set_device_props`.
- **Custom Activity subclassing:** If `activity_class` differs from `com/unity3d/player/UnityPlayerActivity`, Talos automatically binds `baseclasses` in `libjnivm` so Java/JNI calls inherit `UnityPlayerActivity` -> `Activity` -> `Context`.
- **Binary patches (`on_modules_loaded`):** Inspect or patch loaded `so_module` memory regions after relocation and before `JNI_OnLoad`.
- **Plugin JNI hooks (`on_register_jni`):** Register third-party Java classes using `include/loader/talos_jni_ext.hpp`.
- **Unity settings & probe denylist:** `extra_settings` populates `UnityPlayer.getSettings()` and `denied_class_prefixes` extends `FindClass` suppression for unused SDKs.
- **Input control profile:** `control_profile` (`m5_control_profile_t`, `include/loader/m5_input.h`) supplies wrapper-default control mappings (action layers, stick modes, virtual cursor, synthetic sensors); CLI flags and sidecar INI `[input.*]` sections override it.
