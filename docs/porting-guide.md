# Porting an Android Game with Talos

Talos is built around a drop-in workflow: point `talos-loader` at a 32-bit Android APK and it inspects the archive, configures the runtime, and launches the game on 32-bit `armhf` Linux. A small sidecar INI adds per-game tuning, and `--generate-config` can trace missing JNI calls into a starter INI without writing any C++.

A standalone wrapper repository is only needed for game-specific behavior that cannot be expressed in an INI (custom C++ Java hooks, binary patches, input filters, extra CLI flags). See [Advanced: Wrapper Repository](#advanced-wrapper-repository).

## 1. Drop In the APK and Run

```sh
./build-armhf/talos-loader game.apk
```

The runner configures the launch automatically:

- **Manifest parsing:** reads `AndroidManifest.xml` (AXML) and logs `[APK] package=... version=... activity=... engine=... abi=...`. Package name, version, and launch Activity are filled in automatically unless overridden.
- **Engine detection:** Unity apps (`UnityPlayer`, `libunity`/`libil2cpp`) boot through the Unity runtime; Cocos2d-x APKs (a `libcocos2d*` library or an `org/cocos2dx/lib/` marker in a root `.dex`) route to `cocos2dx` mode and boot through the Cocos2d-x Java/JNI bridge; `NativeActivity` APKs switch to `native_activity` mode automatically; `SDLActivity` / `libSDL2.so` APKs are detected and rejected with an explicit error for now. Unity detection takes precedence over Cocos2d-x markers.
- **Library extraction + cache:** `lib/armeabi-v7a/*.so` (falling back to `armeabi` with a warning) is extracted to `<data-dir>/lib_cache/<package>/` (default `./savedata/lib_cache/<package>/`) and stamped with APK size, mtime, and ABI (`[CACHE] Hit/Miss`). Later launches reuse the cache until the APK or ABI changes.
- **Module ordering:** the discovered `.so` files are sorted topologically by `DT_NEEDED`, replacing the built-in Unity list (`libmain.so`, `libunity.so`, `libil2cpp.so`) when libraries are found in the APK.
- **OBB discovery:** `main.<versionCode>.<package>.obb` is located next to the APK or under `<apk_dir>/obb/<package>/`, falling back to other `main.*.obb` / `*.obb` archives. Embedded `assets/o` / `*.obb` archives are served directly from the APK. An explicit `--obb` always wins.
- **Full runtime by default:** an APK (or INI) launch enables the full M5 stack (M3 graphics, M4 audio, M5 input) and changes the default frame limit from `5` to `0` (run until the game exits), unless you force `--m1-only`/`--m2`/`--m2-gl` or disable subsystems.

Useful launch flags (see `talos-loader --help` for the full list):

```sh
# Windowed with an explicit display profile
./build-armhf/talos-loader --windowed --width 960 --height 544 --dpi 240 game.apk

# Headless smoke test (offscreen renderer, dummy audio, 10 frames)
TALOS_OFFSCREEN=1 ./build-armhf/talos-loader --offscreen --audio dummy --frames 10 game.apk

# Keep saves and the library cache in a custom directory
./build-armhf/talos-loader --data-dir /path/to/saves game.apk

# Force the Cocos2d-x Java/JNI bridge (auto-detected from the APK normally)
./build-armhf/talos-loader --cocos2dx game.apk

# Right stick drives synthetic accelerometer tilt; L3 toggles the virtual cursor
./build-armhf/talos-loader --accel-stick right --cursor-hotkey l3 game.apk

# Headless M2 JNI boot check for a Cocos2d-x APK (stub GL)
./build-armhf/talos-loader --m2 --cocos2dx --frames 5 game.apk

# M2 JNI boot on the real M3 EGL/GLES backend (Mesa offscreen, no audio/input)
./build-armhf/talos-loader --m2-gl --offscreen --cocos2dx --frames 10 game.apk

# Run the headless smoke matrix (m2, m2-gl, m5) against any Talos loader
./tools/smoke_matrix.sh --apk game.apk

# M1-only ELF verification against an already extracted library directory
./build-armhf/talos-loader --m1-only ./inspection_output/extracted/lib/armeabi-v7a
```

Mode flags are order-sensitive. `--m2-gl` enables M2 JNI boot on the real M3 EGL/GLES backend with audio and input off; it leaves the graphics backend to `--offscreen` / `--sdl2` / `TALOS_OFFSCREEN=1` (Mesa surfaceless by default in offscreen runs). A later `--m2` returns to the stub-only M2 check, and a later `--m3` restores the full stack. The headless run logs `[M3] PASS: ... live GLES frame(s) succeeded (backend=..., renderer=...)`.

`tools/smoke_matrix.sh --apk <apk> [--loader <bin>] [--config <ini>] [--modes m2,m2-gl,m5] [--frames <N>] [--data-dir <dir>] [--keep-logs]` runs a loader through the headless modes (`m2` stub GL 2 frames, `m2-gl` and `m5` offscreen 10 frames by default) with fresh per-mode data dirs, prints `[SMOKE] <mode> PASS|FAIL rc=<n> log=<path>`, and exits non-zero if any mode fails. The loader defaults to the repo's `build-armhf/talos-loader`; pass `--loader` (and `--config`) for wrapper binaries.

Environment variables: `TALOS_OFFSCREEN=1` selects the Mesa surfaceless renderer when no backend flag is given, `TALOS_AUDIO_DUMMY=1` selects dummy audio, `TALOS_CRASH_REPORT=0` disables the fatal-signal crash reporter, `SO_WATCHDOG=<seconds>` arms the SIGALRM watchdog and `SO_WATCHDOG_MAPS=1` appends `/proc/self/maps` to diagnostics (see [Diagnosing crashes](#diagnosing-crashes)), and `TALOS_FONT_PATH=/path/to/font.ttf` overrides the TTF font used by `Cocos2dxBitmap.createTextBitmap` (otherwise `.ttf` font names resolve from APK/assets `fonts/` or system fallbacks).

### Requirements and Limits

- The APK must ship 32-bit `armeabi-v7a` (or `armeabi`) softfp native libraries; `arm64-v8a`-only APKs are not supported.
- The host must be 32-bit `armhf` Linux with glibc >= 2.28 (Debian 10 Buster / ArkOS / PortMaster class devices).
- Supported relocations are `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_GLOB_DAT`, and `R_ARM_JUMP_SLOT`; TLS is not supported and `R_ARM_IRELATIVE` is rejected.
- Only 32-bit ZIP archives are supported (no ZIP64).

### Cocos2d-x Runtime Notes

Cocos2d-x APKs boot through the `M2_RUNTIME_COCOS2DX` path (`cocos2dx` mode):

- **Java/JNI bridge:** Talos registers proxy classes for `Cocos2dxActivity`, `Cocos2dxRenderer`, `Cocos2dxHelper`, `Cocos2dxUserDefault`, `Cocos2dxBitmap`, `Cocos2dxGLSurfaceView`, and `MessageRunInUIThread`; the launch Activity defaults to `org.cocos2dx.lib.Cocos2dxActivity`, and a game's own `MainActivity` subclasses it automatically. `Cocos2dxBitmap.createTextBitmap` is implemented: it rasterizes UTF-8 text to a premultiplied-white RGBA8888 bitmap (stb_truetype) and forwards `(width, height, RGBA8888)` to the guest `Java_..._nativeInitBitmapDC` export. Guest `JNI_OnLoad` accepts `JNI_VERSION_1_1`, `1_2`, `1_4`, and `1_6` (Cocos2d-x commonly returns `1.4`). A primary module without `JNI_OnLoad` only warns; an invalid primary return value is fatal, while a missing or failing `JNI_OnLoad` in an auxiliary library is a warning and boot continues.
- **Boot sequence and frame loop:** Talos calls `nativeSetPaths(apk_path)`, `nativeInit(width, height)`, `nativeResize`, and `nativeOnResume`, then drives the guest `nativeRender()` export from a host frame loop that feeds touch/key events and focus pause/resume, and finally calls `nativeOnPause()` and tears down EGL. Optional exports (`nativeResize`, pause/resume, touch/key handlers, `nativeSetPaths`) are used when present; a module set without `nativeInit`/`nativeRender` is rejected.
- **EGL backend:** the host owns the EGL display, surface, and context over the active backend. Under `--m2` it uses the M2 headless stub, whose surface is fixed at 480x320 (a warning is logged when another size is configured); pass `--m2-gl` to boot the same M2 JNI path on the real M3 EGL/GLES backend (no audio/input; Mesa surfaceless with `--offscreen`/`TALOS_OFFSCREEN=1`, or SDL2 with `--sdl2`), or use the full M3/M5 runtime for other resolutions.
- **User defaults:** `Cocos2dxUserDefault` getters, setters, and `hasValue` are backed by `<data-dir>/shared_prefs/cocos2dxprefs.tsv` and flushed to disk on `flush()`.
- **Audio:** `Cocos2dxActivity` music and effect methods are backed by the M4 host OGG mixer (`Cocos2dxMusic`/`Cocos2dxSound` semantics: default `0.5` volumes, volumes clamped to `[0, 1]`, effect rate/pitch clamped to `[0.501, 1.99]`, background-music play/pause/resume/rewind/stop/loop, effect preload/unload and stop/pause/resume all). Audio assets load from the APK `assets/` tree, `<assets_dir>` (or absolute file paths), honoring `--audio off/dummy/live` and mute.
- **Game-specific Java:** members Talos does not implement (your `MainActivity` helpers, ad/IAP/cloud SDKs, Firebase helpers, etc.) go through the normal JNI trace path: run with `--generate-config` and fill `[jni.hooks]` / `[jni.deny]` entries (see section 3), or add C++ hooks in a wrapper's `on_register_jni` (see section 5).
- **Not implemented:** IME/text input (`nativeInsertText`, `nativeDeleteBackward`, `nativeGetContentText`), accelerometer event wiring, and the ShadowStroke bitmap-text variant (`createTextBitmapShadowStroke`; only the plain `Cocos2dxBitmap.createTextBitmap` overload is rendered).

## 2. Add a Sidecar INI When the Default Launch Needs Tweaks

Place `game.ini` next to `game.apk` (or `talos.ini` in the same directory) and `talos-loader game.apk` picks it up automatically: the resolver checks `<apk-stem>.ini` first, then `<apk_dir>/talos.ini`. You can also pass it explicitly with `--config game.ini`, or as a positional (`talos-loader game.ini`, where the INI's `[paths] apk` supplies the APK).

An INI is a flat `key = value` file; `#` and `;` start comments (an inline comment must follow whitespace and be outside quotes), and values may be double-quoted. Relative paths in `[paths]` resolve against the INI file's directory; absolute paths and the literal `./savedata` are kept as-is, and `~/` expands `$HOME`.

```ini
[app]
package = "com.vendor.game"
activity = "com.vendor.game.MainActivity"
version_code = 100
version_name = "1.0.0"
runtime_mode = "unity"          # "unity", "native_activity", "cocos2dx", or "sdl" (recognized, boot not implemented)
width = 960
height = 544
dpi = 240
gles = 2                        # 2 or 3
frames = 600                    # positive = stop after N frames
device_model = "Generic ARM Device"
device_manufacturer = "Talos"
device_hardware = "generic"
device_abi = "armeabi-v7a"
sdk_int = 30

[libraries]
order = ["libmain.so", "libunity.so", "libil2cpp.so"]
il2cpp_lib = "libil2cpp.so"

[paths]
apk = "game.apk"
obb = "main.100.com.vendor.game.obb"
data_dir = "./savedata"
assets_dir = "assets"

[jni.deny]
# Hide unused SDK classes from FindClass (class-name prefixes)
com/google/android/gms/ = true

[jni.settings]
# Extra UnityPlayer.getSettings() entries (typed values)
unity.settings.some_bool = true
some_int = 42
some_string = "value"

[jni.hooks]
# Stub missing Java/JNI members without native code (see section 3)
com/vendor/sdk/LicenseCheck#isLicensed()Z = true
static com/vendor/sdk/Util#getDeviceId()Ljava/lang/String; = "talos"
field com/vendor/Game#level:I = 10
```

Sections and keys:

| Section | Purpose |
|---|---|
| `[app]` | Identity (`package`, `activity`, `version_code`, `version_name`), runtime (`runtime_mode`, positive `frames`, `gles`), display (`width`, `height`, `dpi`), and device profile (`device_model`, `device_manufacturer`, `device_hardware`, `device_abi`, `sdk_int`). |
| `[libraries]` | `order` (comma-separated or bracketed list of `.so` names to load, in order) and `il2cpp_lib`. |
| `[paths]` | `apk`, `obb`, `data_dir`, `assets_dir`. |
| `[jni.deny]` | Class-name prefixes hidden from `FindClass`; each key is a prefix (value ignored unless `false`/`0`). Appended after wrapper-profile denylist entries. |
| `[jni.settings]` | Extra `UnityPlayer.getSettings()` entries; `true`/`false` parse as bool, integer literals (`strtol` base 0) as int, everything else as string. |
| `[jni.hooks]` | Config-driven JNI stubs; see section 3. |
| `[input]`, `[input.layer.<name>]`, `[input.stick.<id>]`, `[input.cursor]`, `[input.sensors]` | Config-driven control mappings (layers/bindings, stick modes, virtual cursor, synthetic sensors); see [Touch & Handheld Controls](#touch--handheld-controls-input) below. |

For Cocos2d-x APKs, set `runtime_mode = "cocos2dx"` in `[app]` (also selected automatically when engine detection reports `cocos2dx`; if that auto-selection overrides an explicit runtime mode, a `[APK] WARN: engine detection auto-selected ...` notice is printed). An engine without a runtime boot implementation (currently `sdl`) is rejected during preparation with `[M2] FAIL: engine '<id>' has no runtime boot implementation` before any APK cache extraction or other side effects. Game-specific Java members (`MainActivity` helpers, ad/IAP/cloud SDKs, etc.) are not implemented in Talos; trace them with `--generate-config` and fill `[jni.hooks]`/`[jni.deny]`, or add C++ hooks via a wrapper's `on_register_jni`.

Limits: 16 `[libraries] order` entries, 32 `[jni.deny]` prefixes, 64 `[jni.hooks]` entries, 32 `[jni.settings]` entries, 512 generic key/value entries, and 512-byte string values.

Precedence notes:

- `--apk`, `--obb`, `--package`, `--activity`, and `--lib` on the command line override the corresponding INI values (`[paths] apk/obb`, `[app] package/activity`, `[libraries] order`).
- Other values from a loaded INI (`width`, `height`, `dpi`, `gles`, `frames`, `runtime_mode`, `version_code`/`version_name`, device profile, `data_dir`, `assets_dir`, `il2cpp_lib`) are applied during preparation and take precedence over CLI flags and profile defaults.
- Control-profile settings layer as wrapper `profile.control_profile` defaults -> CLI (`--cursor-hotkey`, `--accel-stick`) -> INI `[input.*]` (INI wins). When none of them is present the runtime runs without a control profile (unchanged defaults).
- `runtime_mode` (from `--engine`, `--native-activity`, `--cocos2dx`, or INI `[app] runtime_mode`) is explicit: APK engine detection with auto-select (currently `cocos2dx`) may still override it, logging `[APK] WARN: engine detection auto-selected '<detected>', overriding explicit runtime_mode '<previous>'`, whereas the default Unity mode is switched silently. Explicit selection of an engine with no boot implementation (currently `sdl`) fails during preparation before any side effects. When no `[libraries] order`, `--lib`, or APK-discovered libs are present, default `.so` names come from the active engine descriptor (Unity: `libmain.so`, `libunity.so`, `libil2cpp.so`).
- Keys parsed by the INI loader but not applied to the runtime yet: `[app] name`, `[app] vsync`, `[app] fullscreen`. Use `--title`, `--no-vsync`, and `--fullscreen`/`--windowed` on the command line instead.
- Anything not set is inherited from the APK manifest (package/activity/version) and built-in defaults (`480x320`, `160` dpi, `./savedata`).

### Touch & Handheld Controls (`[input.*]`)

Games with touch-only UIs, partial gamepad support, or tilt mechanics can be played on handheld Linux devices by mapping gamepad input to touches, layers, a virtual cursor, and synthetic sensors directly from the sidecar INI. All `input` sections are applied in file order (later bindings win); non-input sections are ignored. Invalid keys/values and limit overflows print `[CFG] WARN: [input] <section>.<key>: <reason>` to stderr and are skipped — boot continues.

| Section | Purpose |
|---|---|
| `[input]` | Base layer button bindings (always active unless hidden by a layer with `suppress_unmapped = true`). |
| `[input.layer.<name>]` | Named overlay layer; `<name>` matches `[A-Za-z0-9_-]{1,31}`. Active layers stack over the base layer and the highest active layer wins; max 8 layers total (base + 7 named), ordered by first appearance in the file. |
| `[input.stick.left]`, `[input.stick.right]`, `[input.stick.dpad]` | Global analog-stick behavior (not per layer). |
| `[input.cursor]` | Virtual mouse cursor overlay: hotkey, driving stick, speed, logging. |
| `[input.sensors]` | Synthetic sensor enablement and smoothing. |

Per-layer button keys: `a`, `b`, `x`, `y`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3`, `start`, `select`, `guide`, `up`, `down`, `left`, `right`, `back` (`dpad_up`/`dpad_down`/`dpad_left`/`dpad_right` are aliases). Each layer also accepts `suppress_unmapped = true|false` (swallow unmapped physical buttons instead of passing them through). Max 32 bindings per layer. Button actions:

| Value | Meaning |
|---|---|
| `passthrough` | Default: forward the original gamepad event. |
| `key <keycode\|alias>` | Inject an Android keycode (`back=4`, `home=3`, `enter=66`, `dpad_up=19`, `dpad_down=20`, `dpad_left=21`, `dpad_right=22`, `space=62`, `escape=111`, `tab=61`, `volume_up=24`, `volume_down=25`, or numeric `0..65535`). |
| `touch <x> <y>` | Press/release a normalized `[0,1]` touch point on button down/up. |
| `swipe <x1> <y1> <x2> <y2> <ms>` | Constant-speed swipe from `(x1,y1)` to `(x2,y2)` on press (`0` ms clamps to `1` ms). |
| `layer_hold <name>` | Activate the named layer while the button is held. |
| `layer_toggle <name>` | Toggle the named layer on each press. |
| `cursor` | Toggle the virtual cursor on press. |
| `block` | Swallow the button. |

Virtual touches use pointer IDs `64..79`, kept disjoint from physical fingers (`0..31`); pointer ID `79` is reserved for the virtual cursor, and stuck virtual touches are released on focus loss and shutdown.

Stick keys (`[input.stick.<id>]`):

- `mode = passthrough | touch_joystick | touch_drag | sensor_accel | sensor_gyro` (default `passthrough`).
- `touch_joystick`: `center = <x> <y>`, `radius = <rx> <ry>` (normalized `[0,1]`), `recenter = true|false`.
- `touch_drag`: `anchor = <x> <y>`, `sensitivity = <float>`, `recenter = true|false`.
- `sensor_accel`: `max_tilt_g = <float>` (default `1.0`), `invert_x`, `invert_y`.
- `sensor_gyro`: `max_rad_s = <float>` (default `2.0`), `invert_x`, `invert_y`.

Cursor keys (`[input.cursor]`; applying any entry enables the cursor):

- `hotkey = <btn>` or `<btn1>+<btn2>` (e.g. `l3`, `select+x`) — toggles cursor visibility/control.
- `stick = left | right` (default `left`) — stick that drives the cursor.
- `speed = <px/s>` (default `240`, must be `> 0` and `<= 2000`).
- `start_active = true|false` — cursor visible at startup without a hotkey.
- `log_coords = true|false` (default `true`) — emit throttled `[M5-CURSOR] x=... y=...` logs (~250 ms) for authoring `touch`/`swipe`/stick coordinates.

Sensor keys (`[input.sensors]`, default all off):

- `accel = true|false`, `gyro = true|false`, `smoothing = <0..1>` (default `0.0`, `0` = raw).
- A stick in `sensor_accel` / `sensor_gyro` mode drives the synthetic sample. Samples are delivered through both the 104-byte ARM NDK `ASensorEvent` queue and Java `SensorManager`/`SensorEventListener` (`TYPE_ACCELEROMETER`, `TYPE_GYROSCOPE`, and `TYPE_GRAVITY` derived from the accel sample).

CLI equivalents (missing/invalid values print a diagnostic plus usage and exit non-zero):

- `--cursor-hotkey <spec>` — toggle hotkey (single button or `btn+btn` chord); implies cursor enabled. Invalid specs (`banana`, `a+`, `a+a`) are rejected.
- `--accel-stick left|right|none` (default `none`) — move the `sensor_accel` role to the chosen stick and enable `accel`, or clear any accel stick and disable `accel`.
- Precedence: wrapper `talos_game_profile_t.control_profile` defaults -> CLI flags -> INI `[input.*]` (INI wins). With no profile, CLI flags, or `[input.*]` entries the runtime runs without a control profile.

Example sidecar INI:

```ini
[input]
a = touch 0.85 0.80          # jump button in corner
b = touch 0.15 0.85
y = layer_hold aim
up = key dpad_up

[input.layer.aim]
l1 = swipe 0.50 0.80 0.50 0.20 250
x = block

[input.stick.left]
mode = touch_joystick
center = 0.20 0.75
radius = 0.12 0.12
recenter = true

[input.stick.right]
mode = touch_drag
anchor = 0.60 0.50
sensitivity = 1.5

[input.cursor]
hotkey = l3
stick = right
speed = 240

[input.sensors]
accel = true
smoothing = 0.2
```

Limits: 8 layers total (base + 7 named), 32 bindings per layer, and 3 stick configs.

## 3. Fix Missing JNI with `--generate-config`

When a game calls Java/JNI members that Talos does not implement yet, let the probe tracer record them:

```sh
./build-armhf/talos-loader --generate-config game.ini game.apk
```

During the run every unimplemented JNI call is logged (`[JNI-GEN] probe ...`) and, on exit, a starter INI is written to the given path (`game.ini` here) containing:

- `[app]` with the detected package/activity and `[paths] apk = "..."`,
- a `[jni.deny]` hint comment,
- a `[jni.hooks]` block with one commented entry per probed member, each ending in `= log`.

The `[app]` and `[paths]` blocks are already valid; add whatever else you need (display, device, libraries, deny list). Then uncomment the hooks and set their return specs:

| Hook kind | Key syntax |
|---|---|
| Instance method | `com/vendor/Cls#methodName(args)Ret = <return-spec>` |
| Static method | `static com/vendor/Cls#methodName(args)Ret = <return-spec>` |
| Instance field | `field com/vendor/Cls#fieldName:Type = <return-spec>` |
| Static field | `static_field com/vendor/Cls#fieldName:Type = <return-spec>` |

Dots in class names are normalized to `/`. Method signatures must match the exact JNI signature (including parentheses and return type, as emitted by `--generate-config`); fields use `:Type`. Supported return specs:

| Spec | Result |
|---|---|
| `void` | no-op |
| `null` | null object/array |
| `true` / `false` | boolean |
| `123`, `0x1F` | integer (base 0) |
| `1.5f` | float |
| `1.5` | double |
| `"text"` | string (`\n`, `\t`, `\r` escapes) |
| `argN` | return the N-th method parameter unchanged (1-based; `this` excluded) |
| `log` (or empty) | log the call and return the default value for the return type |

For `argN`, `N` is the 1-based position among the method's declared parameters (`this` is not counted); out-of-range indices and field hooks log a warning and return the type's default value. When a probed method's return type matches one or more parameter types, the generated `= log` line carries a trailing comment hint naming the matching pass-through specs, e.g. `# static com/vendor/Game#getSettingInt(Ljava/lang/String;I)I = log ; return matches param 2 (arg2)`. The hint is a comment: uncommenting the line and keeping `= log` (or switching to `= arg2`) both parse.

Save the edited file next to the APK as `game.ini` and re-run `./build-armhf/talos-loader game.apk`; the sidecar INI is auto-loaded and the hooks are installed (`[JNI-HOOK] registered ...`). Repeat the trace/run loop until no unknown JNI calls remain.

Bisect hook problems by commenting lines out: enable the whole `[jni.hooks]` block, then comment out entries one at a time to isolate the one that changes behavior. For example, a Cocos2d-x game whose `MainActivity` helpers are all unimplemented resolves to:

```ini
[jni.hooks]
static com/fingersoft/game/MainActivity#getSettingInt(Ljava/lang/String;I)I = arg2
static com/fingersoft/game/MainActivity#getFirebaseSettingInt(Ljava/lang/String;I)I = arg2
static com/fingersoft/game/MainActivity#getSettingString(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String; = arg2
static com/fingersoft/game/MainActivity#getFirebaseSettingString(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String; = arg2
static com/fingersoft/game/MainActivity#getDeviceLanguage()Ljava/lang/String; = "en"
static com/fingersoft/game/MainActivity#getMarketVariation()I = 0
static com/fingersoft/game/MainActivity#isTv()Z = false
static com/fingersoft/game/MainActivity#isScientificRevenueEnabled()Z = false
static com/fingersoft/game/MainActivity#unlockAchievement(Ljava/lang/String;)V = void
```

## 4. Optional: Audit the APK

If a drop-in run fails (missing symbol, unsupported engine, crash inside a specific library), the inspection pipeline produces a static report:

```sh
./tools/inspect_apk.sh path/to/game.apk path/to/main.obb ./inspection_output
```

Review `inspection_output/audit_report.json` for:

- Required `.so` load order inside `lib/armeabi-v7a/` (commonly `libmain.so`, `libunity.so`, `libil2cpp.so`, or `libmono.so`).
- Undefined (`UND`) external symbols that may need new Talos ABI shims.
- Hardcoded Java/JNI classes, methods, and fields — candidates for `[jni.hooks]` / `[jni.deny]`.

### Diagnosing Crashes

Talos installs fatal-signal handlers (`SIGSEGV`, `SIGBUS`, `SIGABRT`, `SIGILL`, `SIGFPE`) by default. On a crash the handler writes an async-signal-safe report to stderr and then restores the default action and re-raises the signal, so the process still dies by the original signal and core dumps keep working:

```text
[CRASH] SIGSEGV PC=0x00123456 LR=0x00123400 SP=0x7fffe000 fault=0x0000000c
[CRASH] PC inside libgame.so +0x00000120
[CRASH] LR inside libgame.so +0x00000240
[CRASH] STK libgame.so +0x00000340
```

- `PC inside <lib> +0x...` is the faulting instruction's offset from the module's load base — feed the offset to `objdump -d` / `addr2line` on the guest `.so` (same `+offset` convention as the watchdog).
- `LR inside ...` is the return address, and `STK` lines are stack words that point inside a loaded module.
- `fault=0x...` is the faulting address (`si_addr`) when the kernel reports one.
- `TALOS_CRASH_REPORT=0` disables the crash reporter (for debugger sessions or when the guest installs its own handlers).
- `SO_WATCHDOG=<seconds>` arms a SIGALRM watchdog that dumps the same format under the `[WATCHDOG]` tag and exits with code `124`; `SO_WATCHDOG_MAPS=1` appends `/proc/self/maps` to both watchdog and crash reports.
- The report reads only the immutable loaded-module snapshot (ranges are published per module and cleared at shutdown before modules are unmapped), so it works when the fault is inside guest code; only guest modules are listed, not host libc frames. The alternate signal stack covers the main thread; guest threads fall back to their own stacks.

## 5. Advanced: Wrapper Repository

If game-specific behavior cannot be expressed in an INI — custom Java hooks written in C++, `on_modules_loaded` binary patches, input filtering, extra CLI flags — keep those in a separate repository (`talos-<game>`) that links `talos::core`.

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

A wrapper binary built with `talos_run_cli` keeps the full `talos-loader` CLI and sidecar INI support. The profile supplies defaults and fallbacks (`package_name`, `activity_class`, `runtime_mode`, display/gamepad defaults, `default_libs`, `default_lib_dir`, `default_apk_path`, `default_obb_path`, `denied_class_prefixes`, `extra_settings`, `control_profile`) and optionally hooks into the lifecycle via `on_modules_loaded`, `on_register_jni`, `on_boot_and_run`, `on_filter_input`, `on_parse_arg`, and `print_extra_usage` (see `include/loader/talos_app.h`).
