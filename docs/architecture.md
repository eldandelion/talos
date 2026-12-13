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

## Extension Points for Game Repositories

`talos_game_profile_t` (`include/loader/talos_app.h`) and `m2_config_t` (`include/loader/m2_runtime.h`) provide:

- **App identity & package path redirection:** `package_name`, `activity_class`, `version_code`, `version_name`, `abi_set_package_name`.
- **Hardware / Android `Build.*` profile:** `m2_device_profile_t` and `abi_set_device_props`.
- **Custom Activity subclassing:** If `activity_class` differs from `com/unity3d/player/UnityPlayerActivity`, Talos automatically binds `baseclasses` in `libjnivm` so Java/JNI calls inherit `UnityPlayerActivity` -> `Activity` -> `Context`.
- **Binary patches (`on_modules_loaded`):** Inspect or patch loaded `so_module` memory regions after relocation and before `JNI_OnLoad`.
- **Plugin JNI hooks (`on_register_jni`):** Register third-party Java classes using `include/loader/talos_jni_ext.hpp`.
- **Unity settings & probe denylist:** `extra_settings` populates `UnityPlayer.getSettings()` and `denied_class_prefixes` extends `FindClass` suppression for unused SDKs.
