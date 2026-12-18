# Talos

A game-agnostic Android-to-ARM-Linux (`armeabi-v7a` `softfp` to 32-bit ARM Linux `armhf`) ELF translation layer, Bionic-to-glibc ABI shim, and Unity/Cocos2d-x/NDK runtime host built on `libjnivm` and SDL2.

## Overview

Talos loads unmodified 32-bit Android ARMv7 (`armeabi-v7a`, EABI soft-float ABI) `.so` shared libraries directly inside a native 32-bit ARM Linux (`armhf`, hard-float ABI) process:

- **ELF32 ARM Loader & Resolver (`talos::loader`):** Custom `mmap` loader, supported relocations `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_GLOB_DAT`, `R_ARM_JUMP_SLOT` (`R_ARM_IRELATIVE` is rejected, TLS is not supported), `DT_INIT`/`DT_INIT_ARRAY`, and strict Bionic symbol resolution (`talos_lookup_dynlib`, `talos_dynlib_register`).
- **Hidden-Visibility Bionic-to-glibc ABI (`talos_abi`):** 32-bit Android Bionic struct layouts (`__sF` stride 84B, `stat64`, `statfs`, `dirent`, `pthread_t`/`pthread_mutex_t`/`pthread_cond_t`/`sem_t`/`pthread_attr_t`, `sigset_t`/`sigaction`, `sigjmp_buf`, `addrinfo`), ARM `softfp` (`aapcs`) <-> `hardfp` (`aapcs-vfp`) math/JNI thunks, Boehm GC signal forwarding, and thread-safe package path redirection.
- **Android Framework, Unity & Cocos2d-x Runtime (`talos::runtime`):** Configurable `libjnivm` JVM/JNI environment, `UnityPlayer`/`UnityPlayerActivity` lifecycle orchestration, a Cocos2d-x Java/JNI bridge (`M2_RUNTIME_COCOS2DX`) driving `Cocos2dxActivity`/`Cocos2dxRenderer` exports in a host EGL frame loop with `Cocos2dxUserDefault` persistence, bitmap text rendering (`Cocos2dxBitmap.createTextBitmap` via stb_truetype), Cocos2d-x Java audio via the M4 OGG mixer (stb_vorbis, APK asset loading), IL2CPP Boehm GC bridge, per-file TSV `SharedPreferences` persistence, custom Activity subclassing, and game hook extension callbacks (`on_modules_loaded`, `on_register_jni`).
- **Graphics, Audio, Input & CLI (`talos::graphics`, `talos::audio`, `talos::input`, `talos::app`):**
  - OpenGL ES 2.0/3.x and EGL 1.4 over SDL2 (`KMSDRM`/Mali GBM or desktop OpenGL) plus Mesa Surfaceless offscreen mode (`TALOS_OFFSCREEN=1`).
  - OpenSL ES 1.0.1 PCM output over SDL2 (`AUDIO_S16LSB`) with dummy/null mode (`TALOS_AUDIO_DUMMY=1`).
  - SDL2 GameController, keyboard, and touch translation to Android `KeyEvent`/`MotionEvent` (up to 8 simultaneous touch pointers; `M5_RSTICK_Z_RZ` or `M5_RSTICK_RX_RY`), plus declarative control profiles (`[input.*]` INI / `--cursor-hotkey`, `--accel-stick`): button → key/touch/swipe/layer bindings, stick → touch joystick/drag/synthetic tilt, GLES2 virtual cursor overlay, and synthetic accelerometer/gyroscope/gravity via NDK `ASensorEvent` and Java `SensorManager`.
  - Drop-in `talos-loader` runner: pass `game.apk` (or `game.ini`) and it auto-configures from the APK manifest (package, activity, engine, ABI), extracts libraries into a stamped cache, discovers OBBs, applies sidecar INI settings (`[app]`, `[libraries]`, `[paths]`, `[jni.deny]`, `[jni.settings]`, `[jni.hooks]`, `[input.*]`), traces unimplemented JNI members with `--generate-config`, and boots the full M5 runtime; `talos_run_cli(..., const talos_game_profile_t *)` embeds the same runner in wrapper repositories.
- **Diagnostics (`talos::runtime`):** default-on fatal-signal crash reporter (`SIGSEGV`/`SIGBUS`/`SIGABRT`/`SIGILL`/`SIGFPE`) printing `[CRASH]` PC/LR/SP, fault address, `module + offset` matches and a stack scan before re-raising (`TALOS_CRASH_REPORT=0` opts out), sharing the async-signal-safe loaded-module snapshot dump with the `SO_WATCHDOG` / `SO_WATCHDOG_MAPS` SIGALRM watchdog; `--m2-gl` boots the M2 JNI path on the real M3 EGL/GLES backend without audio/input.

## Repository Layout

- `include/loader/` — Public headers (`so_util.h`, `abi_bionic.h`, `m2_runtime.h`, `talos_engine.h`, `m3_graphics.h`, `m4_audio.h`, `m4_sound.h`, `m5_input.h`, `talos_app.h`, `talos_cli.h`, `talos_config.h`, `talos_jni_ext.hpp`)
- `src/abi/` — Bionic-to-glibc ABI wrappers and ARM assembly helpers (`-fvisibility=hidden`)
- `src/loader/` — ELF loader, dynamic symbol registry (`dynlib_table.c`), Boehm GC bridge, runtime orchestration (`talos_runtime.c`), APK/INI auto-configuration (`apk_inspect.c`, `talos_config.c`), `[input.*]` control-mapping parser (`talos_input_config.c`), CLI parser (`talos_cli.c`), and `talos_app.c`
- `src/jni/` — `libjnivm` Android/Unity class hierarchy, Java framework bridge hooks, `softfp` JNI wrappers, and JNI runtime bridge (`jni_bridge_m2.cpp`)
- `src/engines/` — static engine descriptor registry (`talos_engine_registry.cpp`) and per-engine packs under `unity/`, `cocos2dx/`, `native_activity/`, `sdl/` (engine descriptors, JNI class registration/hooks, and boot loops)
- `src/graphics/`, `src/audio/`, `src/input/` — SDL2 EGL/GLES, OpenSL ES (`opensl_sdl2_m4.c`), and input backends, plus the host OGG file mixer (`m4_sound_m4.c`)
- `src/stubs/` — M1 NDK/EGL diagnostic stubs
- `third_party/stb/` — Vendored single-header `stb_truetype` (bitmap text) and `stb_vorbis` (OGG decoding)
- `tools/` — APK/ELF/IL inspection scripts (`inspect_apk.sh`, `audit_android_unity.py`), the headless mode-matrix smoke runner (`smoke_matrix.sh`), and the gcov coverage runner (`coverage.sh`)
- `tests/` — CTest unit and synthetic integration suite; self-contained fixtures under `tests/fixtures/` (Lato OFL font, generated 440 Hz OGG)
- `docs/` — Architecture, Bionic ABI, ARMhf cross-build, and game porting documentation

## Quick Start (32-bit `armhf` Docker Environment)

```sh
docker build -t talos-armhf-buster .
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'cmake -S . -B build-armhf -DCMAKE_BUILD_TYPE=Release && cmake --build build-armhf -j 4 && (cd build-armhf && ctest --output-on-failure)'
```

## Running a Game (Drop-In APK / INI Runner)

`talos-loader` takes an unmodified 32-bit Android APK and runs it without configuration:

```sh
./build-armhf/talos-loader game.apk
```

**No compiler needed:** prebuilt `armhf` loader tarballs (binary + quickstart + starter
`game.ini.example` + porting guide) are attached to each
[release](https://github.com/eldandelion/talos/releases). Extract and run
`./talos-loader game.apk` on an `armhf` device with SDL2. Games needing game-specific C++
hooks live in the [talos-ports](https://github.com/eldandelion/talos-ports) catalog.

It parses `AndroidManifest.xml` automatically (package, activity, version, engine, ABI), extracts `armeabi-v7a` libraries into a stamped cache under `<data-dir>/lib_cache/<package>/` (default `./savedata`), discovers a matching OBB next to the APK or in `obb/<package>/`, sorts libraries by `DT_NEEDED`, and boots the full M3/M4/M5 runtime (frame limit defaults to continuous). Unity, Cocos2d-x (a `libcocos2d*` library or an `org/cocos2dx/lib/` marker in a root `.dex`), and NativeActivity APKs are routed automatically; SDLActivity APKs are rejected for now. `--cocos2dx` forces the Cocos2d-x Java/JNI bridge, whose boot accepts guest `JNI_OnLoad` versions `1.1`, `1.2`, `1.4`, and `1.6` (Cocos2d-x libraries commonly return `1.4`).

For per-game tuning, drop a `game.ini` next to `game.apk` (or `talos.ini` in the APK directory); it is auto-loaded and can set the display/device profile, library order, JNI hooks (including `argN` pass-through return specs), denied class prefixes, Unity settings, and `[input.*]` control mappings (button/stick bindings, virtual cursor, synthetic sensors). When a game needs unimplemented JNI members, trace them into a starter INI:

```sh
# Trace missing JNI members and write a starter INI next to the APK
./build-armhf/talos-loader --generate-config game.ini game.apk

# Headless smoke test
TALOS_OFFSCREEN=1 ./build-armhf/talos-loader --offscreen --audio dummy --frames 10 game.apk

# M2 JNI boot on the real EGL/GLES backend (Mesa offscreen, no audio/input)
./build-armhf/talos-loader --m2-gl --offscreen --frames 10 game.apk

# Headless mode matrix (m2, m2-gl, m5) with per-mode PASS/FAIL
./tools/smoke_matrix.sh --apk game.apk
```

See [docs/porting-guide.md](docs/porting-guide.md) for the INI reference, `[input.*]` control-mapping schema (including `--cursor-hotkey` / `--accel-stick`), `[jni.hooks]` return-spec syntax, and the troubleshooting flow.

## Testing & Coverage

The asset-free CTest suite (ABI shims, config/APK/ZIP, loader lifetime, CLI parser, runtime preparation, engine registry dispatch, M2 runtime/boot incl. Cocos2d-x state/boot, bitmap-text rasterization, M2 state/audio hooks, M3/M4/M5 backends, NDK runtime, fatal-signal crash reporter diagnostics, and `[jni.hooks]` `argN` pass-through) must run inside the 32-bit `armhf` Docker image; the host cannot execute the produced ARM binaries. All 15 CTest cases (13 unit suites plus `talos_cli_help` / `talos_cli_bad_flag` smoke tests) run in both configurations, and Release builds keep the `tests/test_m1_abi.c` assertions active:

```sh
# Release
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -c \
  'cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4 && (cd build-armhf && ctest --output-on-failure)'

# Debug
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -c \
  'cmake -B build-dbg -DCMAKE_BUILD_TYPE=Debug -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-dbg --parallel 4 && (cd build-dbg && ctest --output-on-failure)'

# gcov line/branch coverage (summary: build-cov/coverage/summary.txt)
docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -c 'bash tools/coverage.sh'
```

## Integrating a Game Wrapper Repository (Advanced)

A separate wrapper repository is only needed for game-specific behavior that cannot be expressed in an INI (custom C++ Java hooks, binary patches, input filters, custom flags). Published wrappers are collected in the [talos-ports](https://github.com/eldandelion/talos-ports) monorepo (one directory per game: Hill Climb Racing, Hotline Miami, Shadowgun), which shares the build tooling and CI; a new game can start from `templates/wrapper/` there. Downstream game ports consume Talos via CMake (`add_subdirectory` or `FetchContent`):

```cmake
set(TALOS_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(TALOS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/talos)

add_executable(mygame-loader src/main.cpp)
target_link_libraries(mygame-loader PRIVATE talos::core)
```

See [docs/porting-guide.md](docs/porting-guide.md) for configuring `talos_game_profile_t`, custom binary patches (`on_modules_loaded`), and game-specific JNI hooks (`on_register_jni`).

## Documentation

- [Architecture](docs/architecture.md)
- [Bionic ABI & Softfp Strategy](docs/bionic-abi.md)
- [ARMhf Cross-Build Guide](docs/build-armhf.md)
- [Game Porting Guide](docs/porting-guide.md)
- [Port Catalog (talos-ports)](https://github.com/eldandelion/talos-ports)

## License

Licensed under the MIT License. See [LICENSE](LICENSE). Notice that `third_party/libjnivm` is separately licensed under its own MIT License.
