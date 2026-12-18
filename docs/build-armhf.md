# Cross-Building for 32-bit ARM (`armhf`)

Talos targets 32-bit ARM Linux (`armhf`) with a conservative glibc >= 2.28 ceiling (compatible with Debian 10 Buster and Ubuntu 19.10 ArkOS / PortMaster handhelds).

## 1. Docker `armhf` Build Environment

Build the included Debian 10 Buster (`linux/arm/v7`) image once (it ships `ccache`; rebuild it
after changing the `Dockerfile`):

```sh
docker build -t talos-armhf-buster .
```

On Apple Silicon hosts these containers run under QEMU, so compiles are slow; the
[talos-ports](https://github.com/eldandelion/talos-ports) wrapper repository builds all game
ports from one aggregate CMake project with a persisted `ccache` volume to avoid recompiling
core per port. Leftover build containers also starve the Docker VM — check `docker ps` before
long builds.

Configure and build Talos (including `talos-loader` and asset-free tests):

```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'cmake -S . -B build-armhf -DCMAKE_BUILD_TYPE=Release && cmake --build build-armhf -j 4'
```

## 2. Running the Asset-Free Test Suite

```sh
docker run --rm --platform linux/arm/v7 -v "$PWD":/workspace -w /workspace talos-armhf-buster \
  bash -lc 'cd build-armhf && ctest --output-on-failure'
```

Registered CTest targets when `TALOS_BUILD_TESTS=ON` (15 cases total):
- `talos_abi_tests` (Bionic ABI shims, ARM softfp, ABI struct sizes)
- `talos_runtime_tests` (M2 UnityPlayer / IL2CPP boot)
- `talos_graphics_tests` (uses Mesa surfaceless offscreen EGL/GLESv2)
- `talos_audio_tests` (uses `TALOS_AUDIO_DUMMY` / SDL2 dummy driver)
- `talos_input_tests`
- `talos_ndk_tests`
- `talos_apk_config_tests` (INI config, APK/AXML inspection, ZIP extraction)
- `talos_cli_tests` (pure CLI parser)
- `talos_runtime_prepare_tests` (INI merge, sidecar detection, library ordering)
- `talos_loader_lifetime_tests` (unload/finalizers/atexit purge)
- `talos_m2_state_tests` (M2 state reset and defaults)
- `talos_engine_tests` (static engine descriptor registry: lookups, table integrity, per-mode init defaults, registration gating, SDL metadata-only descriptor)
- `talos_diag_tests` (fatal-signal crash reporter and watchdog diagnostics)
- `talos_cli_help`, `talos_cli_bad_flag` (CLI smoke tests, registered when `TALOS_BUILD_CLI=ON`)

See the README's "Testing & Coverage" section for exact Release/Debug Docker commands and the gcov coverage runner (`bash tools/coverage.sh`, summary in `build-cov/coverage/summary.txt`).

## 3. Verifying ELF ABI & Dynamic Symbols

Verify that produced binaries link only expected system libraries, require no symbols newer than `GLIBC_2.28`, do not leak `abi_*` symbols, and export `__gnu_Unwind_Find_exidx`:

```sh
readelf -d build-armhf/talos-loader | grep NEEDED
readelf --version-info build-armhf/talos-loader | grep GLIBC_ | sort -u
nm -D build-armhf/talos-loader | grep -E "abi_|__gnu_Unwind_Find_exidx"
```

Note `-static-libstdc++ -static-libgcc` is propagated by `talos::core` on non-Apple UNIX targets to avoid host `libstdc++` version mismatches on older `armhf` images.
