# Porting an Android Game with Talos

This guide outlines the workflow for inspecting a new Android `armeabi-v7a` game and building a standalone wrapper repository powered by `talos`.

## Step 1: Audit the APK & Native Libraries

Run the inspection suite against your APK (and optional OBB):

```sh
./tools/inspect_apk.sh path/to/game.apk path/to/main.obb ./inspection_output
```

Review `inspection_output/audit_report.json` for:
- Required `.so` load order inside `lib/armeabi-v7a/` (commonly `libmain.so`, `libunity.so`, `libil2cpp.so`, or `libmono.so`).
- Undefined (`UND`) external symbols and whether any missing NDK/POSIX symbols must be added to `talos`.
- Hardcoded Java/JNI classes, methods, and fields called from C++ or C#.

## Step 2: Test Boot with `talos-loader`

You can test initial M1 ELF loading and M2/M3/M5 booting before writing C++ wrapper code:

```sh
# M1 ELF relocation + symbol check
./build-armhf/talos-loader --m1-only ./inspection_output/extracted/lib/armeabi-v7a

# M5 offscreen test boot with custom identity flags
TALOS_OFFSCREEN=1 ./build-armhf/talos-loader --m5 --offscreen --audio dummy \
  --package com.vendor.game \
  --activity com.vendor.game.MainActivity \
  --apk path/to/game.apk \
  --obb path/to/main.obb \
  --frames 10 \
  ./inspection_output/extracted/lib/armeabi-v7a
```

## Step 3: Create a Standalone Wrapper Repository

Keep game-specific JNI stubs, C# plugin mocks, binary hotfixes, and PortMaster launcher scripts in a separate repository (`talos-<game>`), linking `talos::core`.

Minimal `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.13)
project(talos_mygame LANGUAGES C CXX)

set(TALOS_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(TALOS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${TALOS_DIR} talos-build)

add_executable(mygame-loader src/main.cpp src/mygame_hooks.cpp)
target_link_libraries(mygame-loader PRIVATE talos::core)
```

Minimal C++ entry point (`src/main.cpp`):

```cpp
#include "loader/talos_app.h"
#include "loader/talos_jni_ext.hpp"

static void register_game_jni(void *raw_env, void *user_data) {
    (void)user_data;
    jnivm::ENV *env = talos_jni_env(raw_env);
    auto helper = env->GetClass("com/vendor/sdk/LicenseCheck");
    helper->Hook(env, "isLicensed", +[]() -> jboolean { return JNI_TRUE; });
}

int main(int argc, char **argv) {
    static const char *const k_libs[] = {"libmain.so", "libunity.so", "libil2cpp.so"};
    talos_game_profile_t profile{};
    profile.app_name = "MyGame";
    profile.package_name = "com.vendor.mygame";
    profile.activity_class = "com/vendor/mygame/MainActivity";
    profile.version_code = 100;
    profile.version_name = "1.0.0";
    profile.default_width = 480;
    profile.default_height = 320;
    profile.default_dpi = 160;
    profile.default_libs = k_libs;
    profile.default_lib_count = 3;
    profile.right_stick_mode = M5_RSTICK_RX_RY;
    profile.on_register_jni = register_game_jni;
    return talos_run_cli(argc, argv, &profile);
}
```
