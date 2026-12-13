# Bionic ABI & ARM Softfp Bridging

Android `armeabi-v7a` binaries use the ARM EABI soft-float calling convention (`softfp`, `pcs("aapcs")`) and Android Bionic C library struct layouts, whereas 32-bit ARM Linux distributions (`armhf`) use hard-float (`pcs("aapcs-vfp")`) and glibc.

## Calling Convention Bridging (`softfp` vs `hardfp`)

- Floating-point and `double` arguments/returns in `hardfp` use VFP `s0`/`d0` registers, while Android `armeabi-v7a` passes them in `r0`-`r3` and stack slots.
- Talos marks guest-facing floating-point shims (`src/abi/softfp_math_wrappers.c`, `src/graphics/egl_gles_m3.c`, `src/jni/jni_softfp_hooks.cpp`, `include/loader/abi_bionic.h`) with `ABI_SOFTFP` (`__attribute__((pcs("aapcs")))` on `__arm__`).
- For GLES/math/JNI entrypoints (`Call*Float*Method`, `Call*Double*Method`, `Get/Set*Float/DoubleField`, `glClearColor`, `glDepthRangef`, `sinf`, etc.), wrappers marshal register bit patterns safely across ABI boundaries.

## Key Bionic vs Glibc Struct Translations

Talos compiles C structs matching 32-bit Bionic ABI sizes (verified in `tests/test_m1_abi.c` on `__arm__`):

| Type | Bionic 32-bit ARM Size | Translation Strategy |
| :--- | :--- | :--- |
| `__sF` (`FILE`) | 84 bytes (`0x54`) | `abi_bionic_sF[3]` sentinel array routed in `abi_fopen`/`abi_fflush`/`abi_fprintf`/etc. to host `stdin`/`stdout`/`stderr` |
| `struct stat64` | 104 bytes | Converted in `abi_stat`, `abi_fstat`, `abi_lstat`, `abi_fstatat` |
| `struct statfs` | 88 bytes | Converted in `abi_statfs`, `abi_fstatfs` |
| `struct dirent` | 280 bytes | Converted in `abi_readdir`, `abi_readdir_r` |
| `struct addrinfo` | 32 bytes | Converted in `abi_getaddrinfo`, `abi_freeaddrinfo` |
| `sigset_t` / `sigaction` | 4 bytes / 16 bytes | Converted with `SA_SIGINFO`/`SA_RESTART` signal handlers + ARM unwinding checks |
| `pthread_mutex_t` / `pthread_cond_t` / `sem_t` | 4 bytes each | Pointer-indirected 32-bit handles backed by host glibc objects |
| `pthread_attr_t` | 24 bytes | Converted stack/detach attributes |
| `sigjmp_buf` / `jmp_buf` | 256 bytes | Native ARM assembly implementation (`src/abi/bionic_setjmp_arm.S`) |

## Boehm GC Signal Handling

IL2CPP (`libil2cpp.so`) embeds Boehm GC, which relies on Linux signals (`SIGPWR`/`SIGXCPU` or configured suspend/restart signals) and `pthread_kill`/`sigaction` for stop-the-world stack scanning:

- `src/loader/gc_bridge.c` hooks `il2cpp_init` and registers static data roots cleanly via `GC_add_roots`.
- `src/abi/bionic_signal_setjmp.c` translates Bionic `sigset_t` bitmasks and signal numbers cleanly to glibc `sigaction`, `pthread_sigmask`, and `sigsuspend`.

## Path Translation

`abi_set_package_name()`, `abi_set_data_root()`, and `abi_set_obb_root()` configure thread-safe path rewriting in `src/abi/bionic_stat_dirent.c`. Android paths under `/data/data/<pkg>`, `/data/user/0/<pkg>`, `/sdcard/Android/data/<pkg>`, `/storage/emulated/0/Android/data/<pkg>`, and `/.../Android/obb/<pkg>` transparently map to host `--data-dir` and OBB directories.
