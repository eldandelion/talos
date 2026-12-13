# Cross-Building for 32-bit ARM (`armhf`)

Talos targets 32-bit ARM Linux (`armhf`) with a conservative glibc >= 2.28 ceiling (compatible with Debian 10 Buster and Ubuntu 19.10 ArkOS / PortMaster handhelds).

## 1. Docker `armhf` Build Environment

Build the included Debian 10 Buster (`linux/arm/v7`) image once:

```sh
docker build -t talos-armhf-buster .
```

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

Registered targets when `TALOS_BUILD_TESTS=ON`:
- `talos_abi_tests`
- `talos_runtime_tests`
- `talos_graphics_tests` (uses Mesa surfaceless offscreen EGL/GLESv2)
- `talos_audio_tests` (uses `TALOS_AUDIO_DUMMY` / SDL2 dummy driver)
- `talos_input_tests`

## 3. Verifying ELF ABI & Dynamic Symbols

Verify that produced binaries link only expected system libraries, require no symbols newer than `GLIBC_2.28`, do not leak `abi_*` symbols, and export `__gnu_Unwind_Find_exidx`:

```sh
readelf -d build-armhf/talos-loader | grep NEEDED
readelf --version-info build-armhf/talos-loader | grep GLIBC_ | sort -u
nm -D build-armhf/talos-loader | grep -E "abi_|__gnu_Unwind_Find_exidx"
```

Note `-static-libstdc++ -static-libgcc` is propagated by `talos::core` on non-Apple UNIX targets to avoid host `libstdc++` version mismatches on older `armhf` images.
