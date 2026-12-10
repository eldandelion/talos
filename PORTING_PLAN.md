# Shadowgun (v1.7.0 Mali, Unity 5.3.8f1 IL2CPP, `armeabi-v7a`) -> Anbernic RG351P (ArkOS `armhf`) Technical Architecture & Implementation Plan

> **Scope & Status:** This plan is grounded in **direct static analysis** of the workspace artifacts [SHADOWGUN-v1+7+0+Mali.apk](file:///Volumes/Files/Programming/android-to-arm-linux/SHADOWGUN-v1+7+0+Mali.apk) (`26,207,801` bytes) and [com.madfingergames.shadowgun_mali_ru.zip](file:///Volumes/Files/Programming/android-to-arm-linux/com.madfingergames.shadowgun_mali_ru.zip) (`302,170,708` bytes), alongside prior-art synthesis from `JohnnyonFlame/droidports` (`gmloader`/`gmloader-next`/`so_util`), `ChristopherHX/libjnivm`, `binarycounter/Bogodroid`, and PS Vita `so_loader` ports. No C/C++ implementation has been written yet.

---

## 0. Target Platform & Empirical Binary Baseline

### 0.1 Fixed Target Constraints (Anbernic RG351P / ArkOS)
- **CPU:** Rockchip RK3326 (Quad-core ARM Cortex-A35, ARMv8-A with `CONFIG_COMPAT=y` native 32-bit `armhf` / `armeabi-v7a` userland execution).
- **OS & `glibc` Ceiling:** ArkOS (Ubuntu 19.10 "Eoan Ermine" ARM64 base + `armhf` multilib `/lib/ld-linux-armhf.so.3`), fixing the system **`glibc` ceiling at `2.30`** (`GLIBC_2.30`).
- **GPU & Graphics Stack:** ARM Mali-G31 MP2 (Bifrost) with no X11 or Wayland; rendering goes directly to DRM/KMS/GBM via the monolithic **`r13p0`** blob `libmali-bifrost-g31-rxp0-gbm.so` in `/usr/lib/arm-linux-gnueabihf/` and `/usr/local/lib/arm-linux-gnueabihf/` (symlinked to `libMali.so`, `libEGL.so*`, `libGLESv1_CM.so*`, `libGLESv2.so*`, `libgbm.so*`). Pre-installed `libSDL2-2.0.so.0` uses KMSDRM + Mali GBM.
- **Display & Input:** 3.5" IPS at **480×320** (3:2); dual analog sticks, D-pad, ABXY, L1/L2/R1/R2 exposed via SDL2 `GameController` / Linux `evdev`.
- **Memory Budget:** 1 GB DDR3L (~800 MB free under ArkOS).

### 0.2 Major Empirical Discovery: Unity `5.3.8f1` IL2CPP (Not Unity 3.5 Mono)
Direct inspection of [SHADOWGUN-v1+7+0+Mali.apk](file:///Volumes/Files/Programming/android-to-arm-linux/SHADOWGUN-v1+7+0+Mali.apk) and [com.madfingergames.shadowgun_mali_ru.zip](file:///Volumes/Files/Programming/android-to-arm-linux/com.madfingergames.shadowgun_mali_ru.zip) revealed that *Shadowgun* v1.7.0 (`versionCode=170000014`) was upgraded by Madfinger Games to **Unity `5.3.8f1` IL2CPP** (`minSdkVersion=16`, `targetSdkVersion=27`, `glEsVersion=0x20000`, `GL_OES_compressed_ETC1_RGB8_texture`). This changes four foundational assumptions positively:
1. **No `libmono.so` & No `Assembly-CSharp.dll`:** `lib/armeabi-v7a/` ships **`libmain.so`**, **`libunity.so`**, and **`libil2cpp.so`** (`assets/bin/Data/Managed/Metadata/global-metadata.dat`, IL2CPP metadata v21). C# scripts are AOT-compiled into ARM machine code inside `libil2cpp.so`, so `Mono.Cecil` IL patching does not apply—any needed script-level overrides use **`Il2CppDumper` + `so_util` ARM/Thumb hooks** (`hook_arm`/`hook_thumb`) or `il2cpp_resolve_icall`.
2. **Zero JIT & Zero Inline `TPIDRURO` TLS:** Because there is no Mono JIT, `cacheflush` is absent from all `UND` tables, and full-binary scans confirmed **`0` `mrc p15, 0, Rt, c13, c0, 3` (`TPIDRURO`) instructions**, **`0` `PT_TLS` segments**, and **`0` `__aeabi_read_tp` / `__emutls_*` imports** across all 3 `.so` files.
3. **Statically-Linked Boehm GC Still Active in `libil2cpp.so`:** `libil2cpp.so` statically embeds Boehm GC (`576` `GC_*` symbols including `GC_stop_init`, `GC_add_roots`, `GC_get_maps`) using `SIGPWR`/`SIGXCPU`, `sigaction` (`16` bytes), `sigsuspend`, `pthread_sigmask`, `pthread_getattr_np`, `pthread_attr_getstack`, `sem_init`/`sem_wait`/`sem_post`, and `/proc/self/maps`—making our Bionic-to-glibc `pthread`/`sigset_t`/`sem_t` fixes essential.
4. **Built-in C# Gamepad Support & Dual Audio Backends:** `global-metadata.dat` already includes full gamepad mapping (`Game.CheckGamepadConnected()`, `PlayerControlsGamepad`, and `custom_inputs` presets for `"OUYA Game Controller"`, `"NVIDIA Corporation NVIDIA Controller v01"`, `"Xbox 360"` / `X360Default`, `"MogaPocket"` / `"MogaPro"`), while `libunity.so` embeds **both** FMOD OpenSL ES (`dlopen("libOpenSLES.so")` -> `slCreateEngine`) and FMOD AudioTrack (`org/fmod/FMODAudioDevice`).

### 0.3 Prior-Art Synthesis
- **`JohnnyonFlame/droidports` (`gmloader` / `gmloader-next`) & `Rinnegatamante/so_util`:** Custom ELF loader (`so_load`, `so_relocate`, `so_resolve`, `so_initialize`, `so_symbol`), `so_default_dynlib` Bionic-to-glibc wrappers, `-DARMHF=ON` / `ARCH=arm-linux-gnueabihf` + `STATIC_LIBSTDCXX` builds, `scripts/generate_libc.py` thunk generation, and `hook_arm` (`LDR PC, [PC, #-4]`) / `hook_thumb` (`0xbf00` + `0xf000f8df`) + `__builtin___clear_cache` runtime patching.
- **`ChristopherHX/libjnivm`:** C++ `JavaVM`/`JNIEnv` (`include/jnivm.h`), `std::shared_ptr` + `dynamic_cast` object model (`jnivm::Object*`), and `JNIVM_ENABLE_DEBUG=ON` + `JNIVM_ENABLE_RETURN_NON_ZERO=ON` + `jnivm::VM::GenerateClassDump()` to log missing Android classes/methods and generate C++ boilerplate automatically.
- **`binarycounter/Bogodroid` (`unityloader`):** Demonstrated `droidports` + `libjnivm` + `QEMU_LD_PREFIX` / `qemu-arm-static` + `gdb-multiarch` for Android Unity binaries, and exposed the exact failure mode to avoid: crashing during GC/thread creation when Bionic `pthread` / `sigset_t` / `sem_t` / `pthread_getattr_np` structs are bridged naively.
- **PS Vita `so_loader` / `vitaGL` Prior Art:** While *Dead Space*, *Mass Effect: Infiltrator*, and *Battlefield: Bad Company 2* are non-Unity engines (`Android2Vita-Candidate-Ports-List` excludes Unity), `FalsoNDK` (`ANativeWindow`/`ALooper`/`AConfiguration`), `FalsoJNI`, `soloader-boilerplate`, `darkmeadow-vita` (`reimpl/opensl.c`), `vitasdk-softfp` vs `__attribute__((pcs("aapcs")))`, and `UnityPlayer`/`ReflectionHelper` decompilations supply concrete patterns for EGL virtualization, OpenSL ES over host audio, and `pcs("aapcs")` float ABI bridging.

---

## 1. Static Analysis Findings (`SHADOWGUN-v1+7+0+Mali.apk` & Cache)

Full outputs reside in [audit_report.json](file:///Volumes/Files/Programming/android-to-arm-linux/inspection_output/audit_report.json), [il2cpp_metadata_audit.json](file:///Volumes/Files/Programming/android-to-arm-linux/inspection_output/il2cpp_metadata_audit.json), [aapt2_badging.txt](file:///Volumes/Files/Programming/android-to-arm-linux/inspection_output/aapt2_badging.txt), [manifest_tree.txt](file:///Volumes/Files/Programming/android-to-arm-linux/inspection_output/manifest_tree.txt), and [jadx_dex/sources](file:///Volumes/Files/Programming/android-to-arm-linux/inspection_output/jadx_dex/sources) (generated via [inspect_shadowgun.sh](file:///Volumes/Files/Programming/android-to-arm-linux/scripts/inspect_shadowgun.sh) and [audit_android_unity.py](file:///Volumes/Files/Programming/android-to-arm-linux/scripts/audit_android_unity.py)).

### 1.1 APK, OBB & Manifest Structure
- **Package / Version:** `com.madfingergames.shadowgun`, `versionCode=170000014`, `versionName=1.7.0`, `minSdkVersion=16`, `targetSdkVersion=27`, `glEsVersion=0x20000`, `supports-gl-texture: GL_OES_compressed_ETC1_RGB8_texture`.
- **Main Activity & Execution Path:** `com.madfingergames.unityplayer.MFUnityPlayerActivity` extends `com.unity3d.player.UnityPlayerActivity` (`android.app.Activity`, **not** `NativeActivity`). Although manifest metadata sets `unityplayer.ForwardNativeEventsToDalvik=true`, `UnityPlayer.c()` checks `this.p instanceof NativeActivity` (`false`), so the game uses the **`UnityPlayer` Java View/Surface path** (`SurfaceHolder.Callback` -> `nativeRecreateGfxState`, `"UnityMain"` thread -> `nativeRender()`, and `injectEvent()` -> `nativeInjectEvent()`), not `ANativeActivity_onCreate` + `ALooper`.
- **OBB Archive Layout:** `com.madfingergames.shadowgun_mali_ru.zip` contains `com.madfingergames.shadowgun/main.170000014.com.madfingergames.shadowgun.obb` (`305,662,990` bytes), a ZIP archive holding `1,017` entries (`1,016` files under `assets/bin/Data/*` including `86` `level*` and `305` `sharedassets*` assets + `assets/introHD.mp4`, and `0` `.dll`/`.so` files). APK `apk_metadata/settings.xml` sets `<bool name="useObb">True</bool>` (`UnityPlayer.j()` passes the OBB path to `nativeFile(str)`).

### 1.2 ELF32 & Bionic Symbol Audit (`lib/armeabi-v7a/`)

All 3 binaries have `PT_INTERP` (`/system/bin/linker`), `has_pt_arm_exidx: true`, `has_pt_tls: false`, `0` `mrc p15` TPIDRURO instructions, `0` `0xffff0ff0`/`0xffff0fe0` pointers, and omit `Tag_ABI_VFP_args` in `.ARM.attributes` (**`softfp` / AAPCS base-register float ABI**). Only 4 ARM relocation types occur across all 3 ELFs: `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_GLOB_DAT`, and `R_ARM_JUMP_SLOT`. `PT_LOAD` virtual address pages (`4KB`) are disjoint in all 3 ELFs (`libil2cpp.so` `0x92415c`->`0x92515c`, `libmain.so` `0x790c`->`0x890c`, `libunity.so` `0xead440`->`0xeae000`).

| Binary (Size) | `DT_NEEDED` | `INIT_ARRAY` / Relocs | `UND` Count & Key Categories | Key Exports |
| :--- | :--- | :--- | :--- | :--- |
| **`libmain.so`** (`33,260` B) | `libc.so`, `libm.so`, `libandroid.so`, `liblog.so`, `libstdc++.so`, `libdl.so` | `1` / `142` (`113` `JUMP_SLOT`, `16` `GLOB_DAT`, `13` `RELATIVE`) | **89 `UND`**: `16` Bionic (`__errno`, `__android_log_print`, `__gnu_Unwind_Find_exidx`, `dlopen`/`dlsym`), `14` pthread (`pthread_cond_timedwait_monotonic_np`), `40` NDK (`ALooper_*`, `AInputQueue_*`, `AConfiguration_*`, `AMotionEvent_*`, `AKeyEvent_*`), `19` libc | `JNI_OnLoad`, `ANativeActivity_onCreate`, `_MotionEvent_getAxisValue`, `_MotionEvent_getButtonState`, `_Z42ANativeActivity_forwardMotionEventToDalvik...` |
| **`libunity.so`** (`15,601,672` B) | `libmain.so`, `libc.so`, `libm.so`, `libandroid.so`, `libdl.so`, `liblog.so`, `libGLESv2.so`, `libstdc++.so`, `libz.so`, `libEGL.so` | `255` / `31,600` (`459` `JUMP_SLOT`, `12` `GLOB_DAT`, `31,129` `RELATIVE`) | **382 `UND`**: `40` Bionic (`__errno`, `__sF`, `__system_property_get`, `_ctype_`/`_tolower_tab_`/`_toupper_tab_`, `setjmp`/`longjmp`, `sigaction`, `stat`/`lstat`/`fstat`/`statfs`, `opendir`/`readdir`/`closedir`, `sysconf`, `__gnu_Unwind_Find_exidx`), `40` pthread/sem (`pthread_setname_np`, `sem_init`/`wait`/`post`/`destroy`), `19` `egl*` (GLES2 functions loaded dynamically via `eglGetProcAddress`/`dlsym`), `46` NDK (`ANativeWindow_*`, `ASensor*`, `ALooper_*`, `AInputQueue_*`), `237` libc/math/sockets/libmain C++ helpers | `JNI_OnLoad`, `JNI_OnUnload`, `UnitySendMessage` (+ `RegisterNatives` for `UnityPlayer`, `ReflectionHelper`, `WWW`, `UnityWebRequest`, `FMODAudioDevice`, `JNIBridge`) |
| **`libil2cpp.so`** (`9,986,540` B) | `libstdc++.so`, `libm.so`, `libdl.so`, `libc.so` | `35` / `85,639` (`1,871` `JUMP_SLOT`, `271` `GLOB_DAT`, `236` `ABS32`, `83,261` `RELATIVE`) | **235 `UND`**: `27` Bionic (`__errno`, `__sF`, `_ctype_`, `_tolower_tab_`, `setjmp`/`sigsetjmp`/`siglongjmp`, `sigaction`, `sigsuspend`, `stat`/`fstat`/`lstat`, `opendir`/`readdir`/`closedir`, `sysconf`, `__gnu_Unwind_Find_exidx`), `34` pthread/sem (`pthread_cond_timedwait_relative_np`, `pthread_getattr_np`, `pthread_attr_getstack`, `pthread_sigmask`, `sem_init`/`wait`/`post`/`destroy`/`getvalue`), `174` libc/math/sockets (`tkill`, `gettid`, `syscall`, `mmap`/`munmap`/`mprotect`) | `176` `il2cpp_*` APIs (`il2cpp_init`, `il2cpp_runtime_invoke`, `il2cpp_add_internal_call`), `576` Boehm `GC_*` symbols (`GC_stop_init`, `GC_add_roots`, `GC_get_maps`) |

### 1.3 Direct Disassembly Proofs (`__sF` & `struct sigaction`)
- **`__sF` stride = `84` (`0x54`) bytes:** Verified directly in `libil2cpp.so` (`_ZN9__gnu_cxx27__verbose_terminate_handlerEv` at `0x7dde6c`: `add r5, r4, #168` = `&__sF[2]` `stderr`) and `libunity.so` (`0x1e32c0`: `add r2, r2, #84` = `&__sF[1]` `stdout`; `0xba3c8`: `add r0, r0, #168` = `&__sF[2]` `stderr`).
- **`struct sigaction` size = `16` bytes:** Verified in `libil2cpp.so` `GC_stop_init` (`0x7b014c`: `sub sp, sp, #16`, `sa_sigaction` at `+0x0`, 4-byte `sa_mask` at `+0x4`, `sa_flags` `0x10000004` at `+0x8`) and `libunity.so` `_Rb_tree<int, pair<const int, sigaction>>` (`36`-byte node = 16B node base + 4B key + 16B `sigaction` copied via NEON `vst1.64 {d16, d17}`).

### 1.4 DEX / JNI & IL2CPP Metadata Surface Audit
- **Java Load Chain (`classes.dex`, `1,173` top-level classes):** `UnityPlayer.<clinit>` -> `System.loadLibrary("main")` -> `libmain.so` `JNI_OnLoad` (`RegisterNatives` on `NativeLoader`) -> `NativeLoader.load()` checks optional `libmono.so` (skipped) then `dlopen("libunity.so")` -> `libunity.so` `JNI_OnLoad` registers **23** methods on `UnityPlayer` (`nativeSetExtras` is declared in Java but unregistered in C++) and **2** on `ReflectionHelper` -> `libunity.so` resolves `ClassLoader.findLibrary("il2cpp")` and `dlopen`s `libil2cpp.so`.
- **Total Declared `native` Methods (`44` across 7 classes; `43` registered):** `NativeLoader` (2), `UnityPlayer` (24 declared / 23 registered), `ReflectionHelper` (2), `WWW` (5), `UnityWebRequest` (6), `org.fmod.FMODAudioDevice` (3: `fmodGetInfo`, `fmodProcess`, `fmodProcessMicData`), `bitter.jnibridge.JNIBridge` (2: `delete`, `invoke`).
- **Cached Java Proxies in `libunity.so` (`154` `jni_strings`):** `UnityPlayer`, `ReflectionHelper`, `JNIBridge`, `FMODAudioDevice`, `WWW`, `UnityWebRequest`, `KeyCharacterMap`, `InputDevice`, `InputDevice$MotionRange`, `InputEvent`, `KeyEvent`, `MotionEvent`, `Display`, `DisplayMetrics`, `DisplayManager`, `Window`, `WindowManager`, `AudioManager`, `AudioSystem`, `MediaRouter`, `Vibrator`, `Build$VERSION`, `Environment`, `SharedPreferences`, `PackageManager`, `ConnectivityManager`, `NetworkInfo`, `Settings$Secure`, `Settings$System`, `TelephonyManager`.
- **Third-Party Java Packages Present vs. Absent:**
  - *Present:* `com.madfingergames.{unityplayer, androidpermissions, crashreporter, googleplaygames}`, `com.unity3d.plugin.downloader`, `com.google.android.vending.{expansion, licensing}` (`CHECK_LICENSE`), `com.google.android.gms.*` (Play Games / Auth / Base).
  - *Explicitly Absent:* In-App Billing, Xperia Play Java SDK, MOGA Java SDK, Ouya SDK, NVIDIA Tegra Java SDK, `UnityAdsUnityEngineWrapper` (conditional string in `libunity.so`, absent from DEX), Tapjoy, Flurry, Chartboost.
- **IL2CPP Metadata v21 (`global-metadata.dat`):** `12` assemblies, `2,585` types, `18,455` methods, **`0` `[DllImport]` P/Invokes**, `UnityEngine.AndroidJNI` (145 InternalCalls) + `AndroidInput` (5 InternalCalls). Key C# systems:
  - *Built-in Gamepads:* `Game` (`CheckGamepadConnected`, `CurrentJoystickName`), `custom_inputs` (`X360Default`, `PS3Default`, `LogitechDualDefault`, `OUYA Game Controller`, `NVIDIA Corporation NVIDIA Controller v01`, `MogaPocket`, `MogaPro`), `PlayerControlsGamepad` (`UpdateMove`, `UpdateView`, `GetGpadAxis`).
  - *480×320 Scaling & HUD:* `CameraUpscaling`, `UpscalingAuxCam`, `MFGuiManager`, `MFGuiRenderer`, `GUIBase_Layout`, `GUIBase_Widget`, `GuiHUD`.

---

## 2. System Architecture Diagram (Component & Data Flow)

```mermaid
flowchart TD
    Host["shadowgun-loader (32-bit armhf host, glibc <= 2.30)"]

    subgraph Guest["Loaded Android ARM32 ELF Chain (so_util mmap + reloc)"]
        Main["libmain.so (33 KB, loaded 1st: NativeLoader, _MotionEvent_*)"]
        Unity["libunity.so (15.6 MB, loaded 2nd: Unity 5.3.8f1 + FMOD Ex)"]
        IL2CPP["libil2cpp.so (10.0 MB, dlopen'd 3rd: AOT C# + Boehm GC + global-metadata.dat)"]
        Main <-->|"DT_NEEDED + helpers"| Unity
        Unity <-->|"dlopen + il2cpp_* API"| IL2CPP
    end

    subgraph ABI["Hidden-Visibility Bionic-to-Glibc & ABI Shims (abi_*)"]
        Bionic["__errno, __sF[84B], stat/dirent, RTLD_DEFAULT=-1, _SC_*, _ctype_, jmp_buf[256B]"]
        Pthread["CAS pthread_mutex_t/cond_t + _np waits, 4B->16B sem_t, 24B->36B attr_t, 4B->128B sigset_t"]
        GCUnwind["__gnu_Unwind_Find_exidx (PT_ARM_EXIDX) + GC_add_roots (/proc/self/maps)"]
        Tramp["pcs('aapcs') softfp<->hardfp GLES2/libm shims + uint32/64 bitcast JNI float returns"]
    end

    subgraph Bridge["libjnivm + Virtualized EGL / Audio / OBB / Input"]
        JNIVM["jnivm::VM / JNIEnv (UnityPlayer, MFUnityPlayerActivity, ReflectionHelper, JNIBridge)"]
        OBB["APK/OBB Path Redirect (main.170000014.*.obb + ./savedata/)"]
        FakeEGL["Virtualized fake_egl (SDL2 Context Capture, MakeCurrent release, 1x1 Pbuffer Probe)"]
        Audio["libOpenSLES dlopen shim OR FMODAudioDevice (fmodProcess direct ByteBuffer) -> SDL2 Audio"]
        Input["SDL2 GameController -> InputDevice ('NVIDIA/OUYA/X360') + KeyEvent/MotionEvent -> nativeInjectEvent"]
    end

    subgraph ArkOS["ArkOS Native System Libraries (NEVER bundled in libs.armhf/)"]
        SDL2["libSDL2-2.0.so.0 (KMSDRM Video, AUDIO_S16LSB, GameController)"]
        Mali["libmali-bifrost-g31-rxp0-gbm.so (r13p0: libEGL, libGLESv2, libgbm)"]
        HW["DRM/KMS (/dev/dri/card0 -> 480x320 IPS) + ALSA + evdev"]
        SDL2 --> Mali
        Mali --> HW
        SDL2 --> HW
    end

    Host --> Guest
    Guest -->|"so_resolve()"| ABI
    Unity <-->|"JNI_OnLoad / RegisterNatives / FindClass"| JNIVM
    JNIVM --> OBB
    Unity -->|"egl* / eglGetProcAddress (softfp)"| FakeEGL
    FakeEGL -->|"SDL_GL_MakeCurrent / SwapWindow"| SDL2
    Unity <-->|"dlopen('libOpenSLES.so') or FMOD JNI"| Audio
    Audio -->|"PCM stream"| SDL2
    SDL2 -->|"evdev gamepad"| Input
    Input -->|"nativeInjectEvent"| Unity
```

---

## 3. Bionic-to-Glibc & `libil2cpp.so` Boehm GC Threading Strategy

### 3.1 Verified ABI Translation Table (32-bit Bionic vs. `armhf` `glibc 2.30`)

Every bridged symbol MUST be compiled with `-fvisibility=hidden` and an `abi_` prefix, bound exclusively through `so_util`'s `so_default_dynlib` table so host `libSDL2`, `libMali`, and `glibc` never enter Bionic wrappers.

| Symbol / Type | Observed in Shadowgun ELFs | 32-bit Bionic ABI | 32-bit `armhf` `glibc 2.30` ABI | Required Bridge Implementation |
| :--- | :--- | :--- | :--- | :--- |
| `__errno` | `libmain`, `libunity`, `libil2cpp` | `int* __errno(void)` | `int* __errno_location(void)` | Direct alias to `__errno_location`. |
| `__sF` | `libunity`, `libil2cpp` (**84B verified**) | `FILE __sF[3]` (`stdin=+0`, `stdout=+84`, `stderr=+168`) | `FILE* stdin/stdout/stderr` (`sizeof(_IO_FILE) == 148`) | Export 3×84B static dummy array; in `fopen`/`fread`/`fwrite`/`fprintf`/`vfprintf`/`fputs`/`fputc`/`fflush`/`fclose`/`fseek`/`ftell`/`ferror`/`clearerr`, translate `&__sF[0..2]` -> host `stdin/stdout/stderr`. |
| `stat`/`fstat`/`lstat`/`statfs` | `libunity`, `libil2cpp` | 104B struct (`64`-bit `st_size`, trailing `64`-bit `st_ino`, `st_atime_nsec`) | Non-LFS `stat` is 88B (`32`-bit `st_size`); LFS `stat64` is 104B | Compile bridge TUs with `_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64` and copy field-by-field into `_Static_assert(sizeof(bionic_stat) == 104)`. |
| `opendir`/`readdir`/`closedir` | `libunity`, `libil2cpp` | `8`-byte `d_ino` + `8`-byte `d_off` | Non-LFS `dirent` uses 4-byte `d_ino`/`d_off` (**8B `d_name` shift!**) | Call glibc `readdir64()` and copy into explicit `struct bionic_dirent`. |
| `pthread_t` | All 3 ELFs | 4B opaque handle (Bionic casts to `pthread_internal_t*`) | 4B NPTL handle | Thread map translating Bionic `pthread_t` <-> glibc `pthread_t` + `syscall(SYS_gettid)` (required by `libil2cpp.so`'s `tkill` & `gettid` calls!). |
| `pthread_mutex_t` | All 3 ELFs | **4B** (`{0}`, `0x4000` recursive, `0x8000` errorcheck) | **24B** (`union __pthread_mutex_s`) | Heap-allocate host `pthread_mutex_t*` into 4B slot; use **lock-free init-before-publish CAS** (`__atomic_load_n` + `__atomic_compare_exchange_n`) for static initializers so concurrent threads cannot double-allocate. |
| `pthread_cond_t` | All 3 ELFs | **4B** (`{0}`) | **48B** | Same CAS lazy-init pattern; implement Bionic `_np` variants observed in `UND`: `pthread_cond_timedwait_monotonic_np` (`libmain.so`) and `pthread_cond_timedwait_relative_np` (`libil2cpp.so`). |
| `pthread_attr_t` | All 3 ELFs | **24B** (`flags`, `stack_base`, `stack_size`, `guard_size`, `sched_*`) | **36B** opaque union | Mirror or store heap `pthread_attr_t*`; **`abi_pthread_getattr_np` must create a fresh glibc `pthread_attr_t` without reading uninitialized guest stack bytes** (Boehm GC calls `pthread_getattr_np` + `pthread_attr_getstack`). |
| `sem_t` | `libunity`, `libil2cpp` | **4B** | **16B** | Wrap `sem_init`/`sem_wait`/`sem_trywait`/`sem_post`/`sem_destroy`/`sem_getvalue` with heap `sem_t*` in the 4B slot (prevents Boehm GC semaphore overflow). |
| `sigset_t` & `struct sigaction` | `libunity`, `libil2cpp` (**16B verified**) | `sigset_t` = **4B**; `sigaction` = **16B** (`sa_sigaction +0x0`, `sa_mask +0x4`, `sa_flags +0x8`, `sa_restorer +0xc`) | `sigset_t` = **128B**; `sigaction` = **140B** | Translate 4B bitmask <-> 128B `sigset_t` across `sigaction`, `sigsuspend`, `pthread_sigmask`, and `bsd_signal`; preserves `SA_SIGINFO` so `libil2cpp.so` receives valid ARM32 `ucontext_t` (`uc_mcontext` offset `20`). |
| `setjmp`/`sigsetjmp`/`longjmp` | `libunity`, `libil2cpp` | `jmp_buf` = **256B** (`int[64]`) | `jmp_buf` = **392B** | Implement ARM/VFP assembly `abi_setjmp`/`abi_sigsetjmp`/`abi_longjmp`/`abi_siglongjmp` within Bionic's 256B buffer (forwarding to glibc overflows 136B!). |
| `RTLD_*` / `sysconf` / `_ctype_` / `__system_property_get` | `libunity`, `libil2cpp` | `RTLD_DEFAULT = (void*)-1`; `_SC_PAGESIZE = 39`, `_SC_NPROCESSORS_ONLN = 97`; `_ctype_`/`_tolower_tab_`/`_toupper_tab_` | `RTLD_DEFAULT = NULL` (`-1` is `RTLD_NEXT`!); `39` is `_SC_LINE_MAX` (`2048`!) | Translate `RTLD_DEFAULT`/`RTLD_NEXT` inside `abi_dlsym`; map Bionic `_SC_*` enums to glibc `_SC_*`; export Bionic `_ctype_` tables; implement `__system_property_get` (returning `"5.3.8"` / `"armeabi-v7a"` / `"Shadowgun"` props as queried). |

### 3.2 Boehm GC Signals, Unwinding, & Root Scanning (`libil2cpp.so`)
1. **Stop-the-World Signals (`SIGPWR` / `SIGXCPU`):** `libil2cpp.so` `GC_stop_init` (`0x7b014c`) registers `sigaction` handlers for `SIGPWR` and `SIGXCPU` with `SA_RESTART | SA_SIGINFO`, suspends mutators via `sigsuspend` + `pthread_sigmask` + `sem_wait`, and wakes/signals threads via `tkill` (`gettid` mapped from `abi_pthread_create`). Because our 16B<->140B `sigaction` + 4B<->128B `sigset_t` + 4B->16B `sem_t` wrappers keep stacks intact, Boehm GC thread suspension works cleanly.
2. **Boehm GC `.data`/`.bss` Root Discovery (`/proc/self/maps` + `GC_add_roots`):** `libil2cpp.so` does **not** import `dl_iterate_phdr`; instead `GC_cond_register_dynamic_libraries` / `GC_get_maps` parses `/proc/self/maps`. If `so_util` allocates ELF segments via anonymous `mmap(MAP_ANONYMOUS)`, Boehm GC can skip unnamed `rw-p` regions and prematurely collect static C# objects! **Mitigation:** Either back mapped segments via `memfd_create` / `dlopen`ed dummy file descriptors so `/proc/self/maps` lists named mappings, **or explicitly call `libil2cpp.so`'s exported `GC_add_roots(rw_start, rw_end)`** for `libil2cpp.so` and `libunity.so` writable segments immediately after `il2cpp_init`.
3. **C++ Exception Unwinding (`__gnu_Unwind_Find_exidx`):** All 3 `.so` files import `__gnu_Unwind_Find_exidx` and include `PT_ARM_EXIDX`. Interpose `abi___gnu_Unwind_Find_exidx` to search loaded `so_module` `PT_ARM_EXIDX` tables first before chaining to glibc (since glibc's internal `__gnu_Unwind_Find_exidx` bypasses public `dl_iterate_phdr`).
4. **File & `dlopen` Path Translation:** Intercept `abi_dlopen("libil2cpp.so")` / `abi_dlopen("libOpenSLES.so")` inside `so_util`, and wrap `open`/`fopen`/`stat`/`mkdir`/`access` to resolve APK/OBB paths and redirect `/data/data/com.madfingergames.shadowgun/` writes to `./savedata/`.

---

## 4. Minimal JNI Surface & `libil2cpp.so` Runtime Hook Split

> **Security & Licensing Scope Boundary:** Any runtime hooking in `libil2cpp.so` or stubbing in `libjnivm` is strictly limited to **non-DRM compatibility** (480×320 display/HUD tuning, input adaptation, offline analytics/Play Games stubs). This plan explicitly **excludes** and provides **no** instructions, scripts, or patches for circumventing DRM or Google Play Licensing (`com.android.vending.licensing.*` / `CHECK_LICENSE`); users must supply legitimately owned, DRM-free builds or leave licensing logic unmodified.

| Subsystem | Owner | Exact Empirical Targets | Concrete Implementation / Hook Plan |
| :--- | :--- | :--- | :--- |
| **`NativeLoader` & `UnityPlayer` Lifecycle** | **`libjnivm` C++** | `com.unity3d.player.NativeLoader` (`load`, `unload`), `UnityPlayer` (`initJni`, `nativeFile`, `nativeRecreateGfxState`, `nativeRender`, `nativeResume`, `nativeFocusChanged`, `nativeDone`, `nativeInitWWW`, `nativeInitWebRequest`, `executeGLThreadJobs`), `MFUnityPlayerActivity` | Boot sequence calls `libmain` `JNI_OnLoad`, `libunity` `JNI_OnLoad`, `initJni(activity)`, `nativeFile(apk_path)`, `nativeFile(obb_path)`, `nativeRecreateGfxState(0, fake_surface)`, then runs the `"UnityMain"` loop calling `nativeRender()`. |
| **Display Metrics & Environment** | **`libjnivm` C++** | `DisplayMetrics` (`480×320`, `density=1.0`, `densityDpi=160`), `WindowManager`/`Display`, `Context.getPackageCodePath`, `getFilesDir`, `Environment.getExternalStorageDirectory`, `Build$VERSION` (`SDK_INT=23`) | Report exact `480×320` landscape dimensions and point storage getters to local `./` and `./savedata/`. |
| **Reflection & `JNIBridge`** | **`libjnivm` C++** | `com.unity3d.player.ReflectionHelper` (`nativeProxyInvoke`, `nativeProxyFinalize`), `bitter.jnibridge.JNIBridge` (`invoke`, `delete`), `java.lang.reflect.Proxy` | Register in `jnivm::VM` with `JNIVM_ENABLE_DEBUG=ON` + `JNIVM_ENABLE_RETURN_NON_ZERO=ON`; inspect `GenerateClassDump()` logs to fill every queried `SharedPreferences` / `AudioManager` / `PackageManager` method. |
| **Graphics (`EGL` & `GLESv2`)** | **`fake_egl` C++ (`pcs("aapcs")`)** | `libunity.so`'s `19` `egl*` imports + `eglGetProcAddress` / `dlsym` GLESv2 extension queries | Create `SDL_WINDOW_OPENGL` (`480×320`, GLES 2.0) + `SDL_GLContext`, capture `EGLDisplay`/`EGLSurface`/`EGLConfig`, immediately call `SDL_GL_MakeCurrent(win, NULL)` so Unity's GL thread can bind it, virtualize temporary `1×1` `eglCreatePbufferSurface`/context probes, drive flips via `SDL_GL_SwapWindow`, and wrap **all** `eglGetProcAddress` + GLES2 functions with `__attribute__((pcs("aapcs")))` (using `uint32_t`/`uint64_t` bit-cast returns for any variadic float/double JNI wrappers). |
| **Audio (`OpenSLES` or `FMODAudioDevice`)** | **`libjnivm` / `abi_opensl` C++** | `dlopen("libOpenSLES.so")` (`slCreateEngine` in `fmod_output_opensl.cpp`) **or** `org.fmod.FMODAudioDevice` (`fmodGetInfo`, `fmodProcess`, `fmodProcessMicData`) | Preferred path: implement minimal `abi_opensl` (`reimpl/opensl.c` pattern: `slCreateEngine`, `SLObjectItf`, `SLPlayItf`, `SLVolumeItf`, `SLAndroidSimpleBufferQueueItf`) feeding SDL2 `AUDIO_S16LSB` (with `pcs("aapcs")` on any float helpers), OR fall back to a pull thread calling `fmodGetInfo`/`fmodProcess` over a direct `ByteBuffer`. |
| **APK & OBB Assets** | **`libunity.so` + `abi_io`** | `nativeFile(apk)` + `nativeFile(main.170000014.com.madfingergames.shadowgun.obb)` | Pass extracted/mounted `main.170000014.com.madfingergames.shadowgun.obb` directly to `nativeFile()` (already a store/deflate ZIP handled natively by `libunity.so`), keeping `assets/introHD.mp4` fallback stubbed in `showVideoPlayer`. |
| **RG351P Gamepad Input** | **`libjnivm` C++ (primary)** | `UnityPlayer.nativeInjectEvent(InputEvent)`, `InputDevice` (`getDevice`, `getName`, `getSources`, `getMotionRange`), `KeyEvent`, `MotionEvent`, C# `custom_inputs` presets | Expose SDL2 `GameController` as an `InputDevice` returning `SOURCE_GAMEPAD \| SOURCE_JOYSTICK` and a preset-matched name (e.g., `"NVIDIA Corporation NVIDIA Controller v01"` or `"OUYA Game Controller"`), synthesizing Android `KeyEvent` (ABXY/D-pad/L1/R1/Start/Select) and `MotionEvent` (`AXIS_X/Y`, `AXIS_Z/RZ`, `AXIS_LTRIGGER/RTRIGGER` for L2/R2) into `nativeInjectEvent()`. |
| **480×320 HUD, Touch Cleanup & Offline Stubs** | **`libjnivm` + optional `libil2cpp.so` hooks** | `MFGuiRenderer` / `GUIBase_Layout` / `CameraUpscaling`, `com.madfingergames.googleplaygames.*`, `CrashReporter`, `PermissionsActivity`, `api.uca.cloud.unity3d.com` | Stub `GooglePlayGames.*` (`isPlayServicesAvailable=false`, signed-out callbacks), `PermissionsActivity` (granted), and `CrashReporter` in `libjnivm`; fail/short-circuit unreachable analytics sockets fast. Use `Il2CppDumper` + `hook_arm`/`hook_thumb` on `libil2cpp.so` **only if** testing on RG351P shows touch overlays remain visible or `MFGuiRenderer` needs 480×320 scale adjustment. |
| **Licensing (`CHECK_LICENSE`)** | **Out of Scope (Unmodified)** | `com.google.android.vending.licensing.*` | **Do NOT strip or bypass.** Left unmodified per security/DRM policy. |

---

## 5. Build & Cross-Compilation Toolchain Plan

### 5.1 Host-to-Target Containerized Sysroot (macOS `arm64` -> ArkOS `armhf`)
Because this workspace host is **Apple Silicon macOS (`arm64-apple-darwin24.3.0`)** with **Docker 29.1.3** and ArkOS locks `glibc` at **`2.30`**, build inside a **Debian 10 Buster (`--platform linux/arm/v7`, `glibc 2.28`)** Docker container (or `qemu-debootstrap --arch armhf buster` sysroot with `gcc-arm-linux-gnueabihf`, `g++-arm-linux-gnueabihf`, `qemu-arm-static`, `gdb-multiarch`):
- **Target Flags:** `-march=armv7-a -mtune=cortex-a35 -mfpu=neon-vfpv4 -mfloat-abi=hard`
- **Bridge Compilation:** `-D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64 -fvisibility=hidden`
- **C++ Runtime Isolation:** Link `shadowgun-loader` (`libjnivm` C++14/17) with `-static-libstdc++ -static-libgcc` so it never hits ArkOS `GLIBCXX_*` mismatches while dynamically linking system C/graphics libraries.

### 5.2 ArkOS / PortMaster Linking & Packaging Rules
- **Dynamic Link Targets:** `-lSDL2 -lEGL -lGLESv2 -ldl -lpthread -lm` (plus `zlib`/`minizip` compiled statically or placed in `libs.armhf/`).
- **Mandatory Exclusion Policy:** **Never** bundle or statically link `libSDL2`, `libEGL`, `libGLESv2`, `libgbm`, `libmali`, `libc`, `libpthread`, `librt`, or `libstdc++.so.6` in `libs.armhf/`. ArkOS provides `libmali-bifrost-g31-rxp0-gbm.so` (`r13p0`) and KMSDRM `libSDL2-2.0.so.0` under `/usr/lib/arm-linux-gnueabihf/` and `/usr/local/lib/arm-linux-gnueabihf/`.
- **Launch Wrapper (`Shadowgun.sh`):**
  ```bash
  export PORT_32BIT="Y"
  export LD_LIBRARY_PATH="$GAMEDIR/libs.armhf:/usr/local/lib/arm-linux-gnueabihf:/usr/lib/arm-linux-gnueabihf:$LD_LIBRARY_PATH"
  export SDL_VIDEODRIVER=kmsdrm
  ./shadowgun-loader
  ```

### 5.3 Two-Tier Debugging Workflow
1. **Docker `armhf` / `qemu-arm-static` + `gdb-multiarch`:** Validate ELF loading, relocations, Bionic struct layout unit tests, and early `JNI_OnLoad` / `il2cpp_init` (`handle SIGXCPU SIGPWR nostop noprint` in GDB so Boehm GC pauses do not interrupt stepping; dump relocated `.so` offsets per `droidports`'s `debug.gdb`).
2. **Live RG351P Hardware via SSH (`gdbserver` / `LD_DEBUG=libs`):** Validate `libMali` GBM/KMSDRM context handoff, Boehm GC `SIGPWR`/`SIGXCPU`/`SIGSEGV` `ucontext_t` mutation, OpenSL ES/FMOD audio timing, and 800 MB RAM budget (`qemu-arm-static` cannot emulate Mali ioctls or `ucontext_t` mutation accurately).

---

## 6. Phased Milestones & Verification Criteria

| Milestone | Scope | Concrete Pass / Fail Criteria |
| :--- | :--- | :--- |
| **M1: ELF Loader & Bionic-Glibc ABI Foundation** | Build `so_util` (`mmap` + `PT_ARM_EXIDX` + `abi___gnu_Unwind_Find_exidx`, 4 ARM reloc types, `DT_INIT`->`DT_INIT_ARRAY`), `abi_*` shims (`__errno`, `__sF[84B]`, `stat64`/`dirent64`, `sigaction` 16B<->140B, `sigset_t` 4B<->128B, `sem_t` 4B<->16B, CAS `pthread_mutex_t`/`cond_t` + `_np` waits, `pthread_getattr_np`, `setjmp` 256B, `RTLD_DEFAULT=-1`, `_SC_*`, `_ctype_`, `tkill`), and `pcs("aapcs")` trampolines. | **PASS:** ABI unit tests pass under `qemu-arm-static`; `libmain.so` -> `libunity.so` -> `libil2cpp.so` load with **0 unresolved `UND` symbols** and all three `JNI_OnLoad` / `il2cpp_init` entry points complete without `SIGSEGV`. **FAIL:** Any missing symbol, `pthread` CAS deadlock, or `sigset_t` stack smash. |
| **M2: `libjnivm` Boot, Boehm GC Cycle & `UnityPlayer` Init** | Wire `libjnivm` (`JNIVM_ENABLE_DEBUG=ON`, `JNIVM_ENABLE_RETURN_NON_ZERO=ON`) for `NativeLoader`, `UnityPlayer`, `MFUnityPlayerActivity`, `ReflectionHelper`, `JNIBridge`; populate `GenerateClassDump()` stubs; register `libil2cpp.so` + `libunity.so` writable segments via `GC_add_roots` / backed `mmap`. | **PASS:** Passes `UnityPlayer.<init>` -> `nativeFile(apk)` -> `nativeFile(obb)`, initializes `libil2cpp.so` + `global-metadata.dat`, survives a full Boehm GC stop-the-world cycle (`SIGPWR`/`SIGXCPU`) across worker threads, and enters `nativeRender()`. **FAIL:** Crash/deadlock on first `pthread_create`, `pthread_getattr_np`, `sem_wait`, or `sigsuspend`. |
| **M3: SDL2 KMSDRM / `libMali` GBM `fake_egl` & First Frame** | Implement `fake_egl` (`SDL_WINDOW_OPENGL` 480×320 capture -> `SDL_GL_MakeCurrent(NULL)` handoff, temp `1×1` pbuffer probe virtualization, `pcs("aapcs")` GLES2 + `eglGetProcAddress` shims) and run `nativeRender()` on RG351P. | **PASS:** Menu/first 3D frame scans out cleanly to the RG351P 480×320 IPS display via KMS page-flip with zero `EGL_BAD_ACCESS`, `EGL_NOT_INITIALIZED`, black screen, or VFP register corruption. **FAIL:** Black screen, EGL access errors, or corrupted transforms (`aapcs` vs `aapcs-vfp` mismatch). |
| **M4: Audio (`OpenSLES`/`FMODAudioDevice`) & OBB Streaming** | Implement `abi_opensl` (`dlopen("libOpenSLES.so")` -> `reimpl/opensl.c` -> SDL2 `AUDIO_S16LSB`) or `FMODAudioDevice` (`fmodGetInfo`/`fmodProcess`) fallback, plus OBB `main.170000014.com.madfingergames.shadowgun.obb` streaming and `./savedata/` redirection. | **PASS:** Title/level audio plays smoothly without buffer underruns or mixer deadlocks, all `level*`/`sharedassets*` load from the 305 MB OBB, and peak RSS stays safely below ArkOS's ~800 MB limit. **FAIL:** Audio deadlock, distorted float volume (`pcs` bug), or OOM kill. |
| **M5: RG351P Gamepad Input & 480×320 HUD Polish** | Route SDL2 `GameController` (dual sticks, D-pad, ABXY, L1/L2/R1/R2) into `InputDevice`/`KeyEvent`/`MotionEvent` -> `nativeInjectEvent()` targeting Shadowgun's built-in `custom_inputs` preset; add offline Play Games/analytics stubs and (only if needed) `Il2CppDumper` RVAs to scale `MFGuiRenderer`/hide touch overlays. | **PASS:** Sustained 10+ minute playable level run on RG351P with responsive dual-stick aiming, triggers, legible 480×320 HUD, and working checkpoint save/reload in `./savedata/`. **FAIL:** Dead analog axes, clipped 480×320 HUD, or blocked menu from Play Services/network hangs. |

---

## 7. Top Technical Risks & Mitigations

1. **Boehm GC Signal Stack Smashing (`sigset_t`/`sigaction`), `sem_t` Overflow, & `pthread` Races (`libil2cpp.so`):**
   - *Risk:* Bionic `sigset_t` (4B) -> glibc (128B) smashes 124B of stack; `sem_t` (4B) -> glibc (16B) corrupts GC globals; uninitialized `pthread_getattr_np` reads stack garbage; naive mutex lazy-init races across threads.
   - *Mitigation:* Translate `sigset_t` + 16B `sigaction`, wrap `sem_t` + 24B `pthread_attr_t`, use lock-free CAS init-before-publish for mutexes/condvars, bridge `tkill`/`gettid` via the thread table, and explicitly call `GC_add_roots` on `libil2cpp.so`/`libunity.so` RW segments.
2. **`armeabi-v7a` `softfp` (`aapcs`) vs. `armhf` (`aapcs-vfp`) Register Mismatch:**
   - *Risk:* All 3 APK `.so`s omit `Tag_ABI_VFP_args` (`softfp`), whereas ArkOS `libMali`, `libSDL2`, and host code use `hardfp`. Unwrapped `eglGetProcAddress` pointers or variadic JNI float/double returns silently corrupt `r0..r3` vs `s0..s15`.
   - *Mitigation:* Annotate every GLES2, `libm`, OpenSL/FMOD, and JNI float thunk (including function pointer typedefs) with `__attribute__((pcs("aapcs")))`; bit-cast variadic float/double JNI returns via `uint32_t`/`uint64_t`.
3. **`libMali` Bifrost (`r13p0`) GBM + SDL2 KMSDRM Context Handoff:**
   - *Risk:* `libmali-bifrost-g31-rxp0-gbm.so` rejects `EGL_DEFAULT_DISPLAY` (`EGL_NOT_INITIALIZED`), requires `EGL_KHR_platform_gbm`, duplicates fds in `gbm_device_get_fd()`, binds `SDL_GL_CreateContext()` to the creator thread, and Unity probes `GL_EXTENSIONS` with temporary `1×1` pbuffers.
   - *Mitigation:* Own the KMSDRM/GBM surface exclusively inside SDL2, unbind via `SDL_GL_MakeCurrent(win, NULL)` before launching `"UnityMain"`, virtualize temporary `1×1` pbuffer/context creation inside `fake_egl`, and flip solely via `SDL_GL_SwapWindow()`.
4. **ARM32 C++ Unwinding (`__gnu_Unwind_Find_exidx`) & Bionic User-Space Traps:**
   - *Risk:* C++ exceptions bypass `dl_iterate_phdr` and call glibc's internal `__gnu_Unwind_Find_exidx`; `RTLD_DEFAULT` (`-1`) collides with glibc `RTLD_NEXT`; `sysconf(39)` returns `_SC_LINE_MAX` (2048); `dirent` shifts `d_name` by 8B; `setjmp` overflows 136B; `__sF` stride mismatches crash `stderr`.
   - *Mitigation:* Interpose `__gnu_Unwind_Find_exidx`; translate `RTLD_*` and `_SC_*`; implement 256B ARM `setjmp`/`longjmp`; export exact 3×84B `__sF` array; translate `stat64`/`dirent64` with `_LARGEFILE64_SOURCE`.
5. **1 GB DDR3L Memory Budget & Offline Play Services / Analytics Hangs:**
   - *Risk:* `main.170000014.com.madfingergames.shadowgun.obb` (`305` MB) + `libunity.so`/`libil2cpp.so` (`25.6` MB) + Mali textures could pressure 800 MB free RAM; Play Games sign-in or `api.uca.cloud.unity3d.com` telemetry could stall menus offline.
   - *Mitigation:* Stream assets lazily from OBB without full in-memory unzipping; return clean signed-out / offline responses from `com.madfingergames.googleplaygames.*` stubs in `libjnivm` and fast-fail non-essential telemetry HTTP calls.
